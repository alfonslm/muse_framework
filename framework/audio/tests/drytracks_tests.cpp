/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * FontDaw
 * The notation-first DAW
 *
 * Copyright (C) 2026 FontDaw contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

//! FontDaw (FD-282): live notes play dry (design: docs/fontdaw/design/fd-282-realtime-playback, section 2).
//!
//! A real AudioContext with a fake audio factory, as in delaycompensation_tests.cpp. The tracks are event
//! tracks whose fake instrument plays a constant in every mode (also while idle, like a held preview note).
//! The factory keeps each track's off-stream callback, so a test delivers a "preview" with firePreview().
//! The fake effect scales its input by a gain and may delay it (a latent effect).
//!
//! The levels: the source plays SOURCE_LEVEL; an effect of gain 0.5 makes it 0.5 * SOURCE_LEVEL; a send of
//! 1.0 to an aux without effects adds a second copy of what the strip plays.

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "global/async/asyncable.h"
#include "global/async/channel.h"
#include "global/async/notification.h"
#include "global/async/processevents.h"
#include "global/io/buffer.h"

#include "muse_framework_config.h"

#include "audio/common/audiosanitizer.h"
#include "audio/common/audiotypes.h"
#include "audio/common/iaudiotaskscheduler.h"
#include "audio/engine/iaudioengineconfiguration.h"
#include "audio/engine/ifxprocessor.h"
#include "audio/engine/internal/audiocontext.h"
#include "audio/engine/internal/codecs/audiodecoder.h"
#include "audio/engine/internal/iaudiofactory.h"
#include "audio/engine/internal/iexecoperation.h"
#include "audio/engine/internal/iprocesstiming.h"
#include "audio/engine/internal/nodes/audiosourcenode.h"
#include "audio/engine/internal/nodes/fxchain.h"

#include "mocks/rpcchannelmock.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;

namespace {
constexpr sample_rate_t RATE = 48000;
constexpr samples_t BLOCK = 64;
constexpr samples_t LATENCY = 99;
constexpr float SOURCE_LEVEL = 0.4f;
constexpr float GAIN = 0.5f;
constexpr float TOLERANCE = 1e-5f;
constexpr int64_t TIMING_BASE_NS = 5000000000;

const secs_t EXPORT_DURATION = 0.1;
constexpr samples_t DATA_FRAMES = 4800;

// ---------------------------------------------------------------------------------------------
// The fake effect, instrument, factory and the rest of the environment
// ---------------------------------------------------------------------------------------------

//! What the test sets on an effect (shared by the instances the factory makes of it)
struct FxSettings {
    std::atomic<float> gain { GAIN };
    std::atomic<samples_t> latency { 0 };
    std::atomic<bool> processDuringSilence { false };
};
using FxSettingsPtr = std::shared_ptr<FxSettings>;

//! Delays its input by `latency` frames (reported as its latency) and scales it by `gain`
class TestFx : public IFxProcessor
{
public:
    TestFx(const AudioFxParams& params, FxSettingsPtr settings, const OutputSpec& spec)
        : m_params(params), m_settings(settings), m_channels(spec.audioChannelCount)
    {
        m_latency = m_settings->latency.load();
        m_buffer.assign(static_cast<size_t>(m_latency) * m_channels, 0.f);
    }

    AudioFxType type() const override { return AudioFxType::MuseFx; }
    std::string name() const override { return "TestFx"; }
    const AudioFxParams& params() const override { return m_params; }
    async::Channel<AudioFxParams> paramsChanged() const override { return m_paramsChanged; }

    void setOutputSpec(const OutputSpec&) override {}

    bool active() const override { return m_params.active; }
    void setActive(bool active) override { m_params.active = active; }

    void setMode(const ProcessMode) override {}
    bool shouldProcessDuringSilence() const override { return m_settings->processDuringSilence.load(); }

    void process(float* buffer, samples_t frames, samples_t) override
    {
        const float gain = m_settings->gain.load();
        for (samples_t f = 0; f < frames; ++f) {
            for (size_t ch = 0; ch < m_channels; ++ch) {
                float& io = buffer[f * m_channels + ch];
                if (m_latency > 0) {
                    float& slot = m_buffer[m_pos * m_channels + ch];
                    const float in = io;
                    io = slot;
                    slot = in;
                }
                io *= gain;
            }
            if (m_latency > 0) {
                m_pos = (m_pos + 1) % m_latency;
            }
        }
    }

    void resetState() override { std::fill(m_buffer.begin(), m_buffer.end(), 0.f); m_pos = 0; }

    samples_t latencySamples() const override { return m_latency; }

    //! The params of a toggle (the factory keeps the instance, as the real one does)
    void setParams(const AudioFxParams& params) { m_params = params; }

    //! FontDaw (FD-349): the user edits the effect, and it reports its new state
    void edit(const std::string& state)
    {
        m_params.configuration["state"] = state;
        m_paramsChanged.send(m_params);
    }

private:
    AudioFxParams m_params;
    FxSettingsPtr m_settings;
    async::Channel<AudioFxParams> m_paramsChanged;

    size_t m_channels = 0;
    samples_t m_latency = 0;
    std::vector<float> m_buffer;
    samples_t m_pos = 0;
};
using TestFxPtr = std::shared_ptr<TestFx>;

//! A fake instrument: adds `level` to every frame, in every mode (also while idle, like a held preview note)
class ConstantSource : public AudioSourceNode
{
public:
    explicit ConstantSource(float level)
        : m_level(level) {}

    void setLevel(float level) { m_level = level; }

    void seek(const TimePosition&, const bool = true) override {}
    void flush() override {}

    const AudioInputParams& inputParams() const override { return m_params; }
    void applyInputParams(const AudioInputParams& params) override { m_params = params; }
    async::Channel<AudioInputParams> inputParamsChanged() const override { return m_paramsChanged; }

    void prepareToPlay() override {}
    bool readyToPlay() const override { return true; }
    async::Notification readyToPlayChanged() const override { return m_readyChanged; }

    bool hasPendingChunks() const override { return false; }
    void processInput() override {}
    InputProcessingProgress inputProcessingProgress() const override { return InputProcessingProgress(); }
    void clearCache() override {}

protected:
    void doSelfProcess(float* buffer, samples_t frames) override
    {
        const size_t size = static_cast<size_t>(frames) * m_outputSpec.audioChannelCount;
        for (size_t i = 0; i < size; ++i) {
            buffer[i] += m_level;
        }
    }

private:
    float m_level = 0.f;
    AudioInputParams m_params;
    async::Channel<AudioInputParams> m_paramsChanged;
    async::Notification m_readyChanged;
};

//! Gives a chain the TestFx the test configured for each effect id (AudioFxParams::resourceMeta.id).
//! The processors of a track are kept between calls, as the real resolver does. Keeps the off-stream
//! callback of every event track it makes a source for.
class FakeAudioFactory : public IAudioFactory
{
public:
    explicit FakeAudioFactory(const OutputSpec& creationSpec)
        : m_creationSpec(creationSpec) {}

    FxSettingsPtr fx(const std::string& fxId, float gain = GAIN, samples_t latency = 0)
    {
        auto settings = std::make_shared<FxSettings>();
        settings->gain = gain;
        settings->latency = latency;
        m_settings[fxId] = settings;
        return settings;
    }

    //! What the engine does when a preview event reaches the track's off-stream
    void firePreview(TrackId trackId)
    {
        auto it = m_offStream.find(trackId);
        ASSERT_TRUE(it != m_offStream.end());
        it->second();
    }

    //! Changes what the fake instrument of an event track plays from now on
    void setSourceLevel(TrackId trackId, float level)
    {
        auto it = m_sources.find(trackId);
        ASSERT_TRUE(it != m_sources.end());
        it->second->setLevel(level);
    }

    //! FontDaw (FD-349): the effects that carry this state
    std::vector<TestFxPtr> fxWithState(const std::string& state) const
    {
        std::vector<TestFxPtr> result;
        for (const auto& [_, fx] : m_instances) {
            const AudioUnitConfig& config = fx->params().configuration;
            const auto it = config.find("state");
            if (it != config.end() && it->second == state) {
                result.push_back(fx);
            }
        }
        return result;
    }

    AudioResourceMetaList availableInputResources() const override { return {}; }
    SoundPresetList availableSoundPresets(const AudioResourceMeta&) const override { return {}; }
    AudioResourceMetaList availableOutputResources() const override { return {}; }

    RetVal<synth::ISynthesizerPtr> makeSynth(const TrackId, const AudioInputParams&, const PlaybackSetupData&) const override
    {
        return RetVal<synth::ISynthesizerPtr>::make_ret(Ret::Code::NotSupported);
    }

    RetVal<synth::ISynthesizerPtr> makeDefaultSynth(const TrackId) const override
    {
        return RetVal<synth::ISynthesizerPtr>::make_ret(Ret::Code::NotSupported);
    }

    void clearSynthSources() override {}

    RetVal<AudioSourceNodePtr> makeEventSource(const TrackId trackId, const mpe::PlaybackData&, const AudioInputParams&,
                                               const std::function<void()> onOffStreamReceived) const override
    {
        m_offStream[trackId] = onOffStreamReceived;
        auto source = std::make_shared<ConstantSource>(SOURCE_LEVEL);
        m_sources[trackId] = source;
        return RetVal<AudioSourceNodePtr>::make_ok(source);
    }

    FxChainPtr makeMasterFxChain(const AudioFxChain& fxChain) const override
    {
        return makeChain(MASTER_TRACK_ID, fxChain, false);
    }

    FxChainPtr makeTrackFxChain(const TrackId trackId, const AudioFxChain& fxChain) const override
    {
        return makeChain(trackId, fxChain, false);
    }

    FxChainPtr makeFxChainCopy(const TrackId copyId, const AudioFxChain& fxChain) const override
    {
        return makeChain(copyId, fxChain, true);
    }

    void releaseFxChainCopy(const TrackId, const AudioFxChain&) const override {}
    void clearAllFx() override {}

private:
    FxChainPtr makeChain(const TrackId id, const AudioFxChain& fxChain, bool isCopy) const
    {
        std::vector<IFxProcessorPtr> fxList;
        for (const auto& [order, params] : fxChain) {
            auto settings = m_settings.find(params.resourceMeta.id);
            if (settings == m_settings.end()) {
                continue;
            }

            const std::pair<TrackId, AudioFxChainOrder> key { id, order };

            TestFxPtr fx;
            if (!isCopy) {
                auto kept = m_instances.find(key);
                if (kept != m_instances.end() && kept->second->params().resourceMeta == params.resourceMeta) {
                    fx = kept->second;
                    fx->setParams(params);
                }
            }

            if (!fx) {
                fx = std::make_shared<TestFx>(params, settings->second, m_creationSpec);
                if (!isCopy) {
                    m_instances[key] = fx;
                }
            }

            fxList.push_back(fx);
        }

        FxChainPtr chain = std::make_shared<FxChain>();
        chain->setFxList(fxList);
        chain->setFxChainSpec(fxChain);
        return chain;
    }

    OutputSpec m_creationSpec;
    std::map<std::string, FxSettingsPtr> m_settings;

    mutable std::map<std::pair<TrackId, AudioFxChainOrder>, TestFxPtr> m_instances;
    mutable std::map<TrackId, std::function<void()> > m_offStream;
    mutable std::map<TrackId, std::shared_ptr<ConstantSource> > m_sources;
};

class FakeEngineConfiguration : public IAudioEngineConfiguration
{
public:
    void setConfig(const AudioEngineConfig&) override {}
    bool autoProcessOnlineSoundsInBackground() const override { return false; }
    async::Channel<bool> autoProcessOnlineSoundsInBackgroundChanged() const override { return {}; }
    bool isLazyProcessingOfOnlineSoundsEnabled() const override { return m_lazy; }
    void setIsLazyProcessingOfOnlineSoundsEnabled(bool enabled) override { m_lazy = enabled; }
    async::Channel<bool> isLazyProcessingOfOnlineSoundsEnabledChanged() const override { return {}; }
    bool useSoundFontLowPassFilter() const override { return false; }
    async::Channel<bool> useSoundFontLowPassFilterChanged() const override { return {}; }
    AudioInputParams defaultAudioInputParams() const override { return {}; }

private:
    bool m_lazy = false;
};

//! Runs an operation at once, marked as an operation, as the engine does (the sanitizer checks it)
class ImmediateExecOperation : public IExecOperation
{
public:
    void execOperation(OperationType type, const Operation& func) override
    {
        AudioSanitizer::setOperationType(type);
        func();
        AudioSanitizer::setOperationType(OperationType::QuickOperation);
    }
};

class FixedProcessTiming : public IProcessTiming
{
public:
    int64_t blockPresentationTimeNs() const override { return TIMING_BASE_NS; }
};

//! The mixer's task scheduler, on the calling thread
class SequentialScheduler : public IAudioTaskScheduler
{
public:
    void submitRealtimeTasksAndWait(const std::vector<Task>& tasks) override
    {
        for (const Task& task : tasks) {
            task();
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Signals and helpers
// ---------------------------------------------------------------------------------------------

//! Every frame of `out` is `value`
void expectLevel(const std::vector<float>& out, float value, const std::string& what)
{
    ASSERT_FALSE(out.empty()) << what;
    for (size_t i = 0; i < out.size(); ++i) {
        ASSERT_NEAR(out[i], value, TOLERANCE) << what << ": frame " << i;
    }
}

AudioFxChain fxChainOf(const std::string& fxId, const AudioFxCategories& categories = {})
{
    AudioFxParams fx;
    fx.resourceMeta.id = fxId;
    fx.resourceMeta.type = resourceTypeName(AudioResourceType::NativeEffect);
    fx.chainOrder = 0;
    fx.active = true;
    fx.categories = categories;
    return { { 0, fx } };
}

TrackParams withFx(const std::string& fxId, const AudioFxCategories& categories = {})
{
    TrackParams params;
    params.fxChain = fxChainOf(fxId, categories);
    return params;
}

//! The track sends all of its signal to the first aux channel
TrackParams withSend(TrackParams params)
{
    params.auxSends = { AuxSendParams { 1.f, true } };
    return params;
}

SoundTrackFormat floatWav()
{
    SoundTrackFormat format;
    format.type = SoundTrackType::WAV;
    format.outputSpec.sampleRate = RATE;
    format.outputSpec.audioChannelCount = 2;
    format.outputSpec.samplesPerChannel = BLOCK;
    format.sampleFormat = AudioSampleFormat::Float32;
    return format;
}

//! What an export wrote, read back from the file (left channel)
struct Exported {
    Ret ret = make_ret(Ret::Code::UnknownError);
    std::vector<float> left;
    samples_t frames = 0;
};

Exported decodeFile(io::Buffer& file, const RetVal<SoundTrackResult>& result)
{
    Exported e;
    e.ret = result.ret;
    EXPECT_TRUE(result.ret) << result.ret.toString();

    const ByteArray& data = file.data();
    RetVal<codec::IAudioDecoderPtr> decoder = codec::makeDecoder(data.constData(), data.size());
    EXPECT_TRUE(decoder.ret) << decoder.ret.toString();
    if (!decoder.ret) {
        return e;
    }

    RetVal<codec::PcmAudio> audio = codec::decodeAll(*decoder.val);
    EXPECT_TRUE(audio.ret) << audio.ret.toString();
    if (!audio.ret || audio.val.channels == 0) {
        return e;
    }

    e.frames = audio.val.frames();
    e.left.reserve(e.frames);
    for (samples_t i = 0; i < e.frames; ++i) {
        e.left.push_back(audio.val.samples[i * audio.val.channels]);
    }
    return e;
}
}

class Audio_DryTracks : public ::testing::Test, public async::Asyncable
{
protected:
    void SetUp() override
    {
        m_rpcChannel = std::make_shared<::testing::NiceMock<rpc::RpcChannelMock> >();
        m_factory = std::make_shared<FakeAudioFactory>(OutputSpec { RATE, BLOCK, 2 });
        m_scheduler = std::make_shared<SequentialScheduler>();

        modularity::globalIoc()->registerExport<rpc::IRpcChannel>("utests", m_rpcChannel);
        modularity::globalIoc()->registerExport<IAudioFactory>("utests", m_factory);
        modularity::globalIoc()->registerExport<IAudioEngineConfiguration>("utests", std::make_shared<FakeEngineConfiguration>());
        modularity::globalIoc()->registerExport<IAudioTaskScheduler>("utests", m_scheduler);

        //! NOTE The engine runs every command it receives as an operation; the test's calls are such commands
        AudioSanitizer::setOperationType(OperationType::QuickOperation);

        m_context = std::make_shared<AudioContext>(0, &m_execOperation, &m_timing);
        ASSERT_TRUE(m_context->init());
        m_context->setOutputSpec(OutputSpec { RATE, BLOCK, 2 });
        m_context->setDuration(EXPORT_DURATION);

        //! The engine is idle until the player runs (the latch works only then)
        m_context->setMode(ProcessMode::Idle);
    }

    void TearDown() override
    {
        async_disconnectAll();
        m_context->deinit();
        m_context.reset();
        AudioSanitizer::setOperationType(OperationType::Undefined);

        modularity::globalIoc()->unregister<IAudioTaskScheduler>("utests");
        modularity::globalIoc()->unregister<IAudioEngineConfiguration>("utests");
        modularity::globalIoc()->unregister<IAudioFactory>("utests");
        modularity::globalIoc()->unregister<rpc::IRpcChannel>("utests");
    }

    //! An instrument track; the app marks it as one that may go dry unless `canGoDry` is false (the metronome)
    TrackId addInstrument(const TrackParams& params = TrackParams(), bool canGoDry = true)
    {
        mpe::PlaybackData data;
        data.setupData = mpe::PlaybackSetupData(mpe::SoundId::Accordion, mpe::SoundCategory::Keyboards);
        auto added = m_context->addTrack("synth", data, params);
        EXPECT_TRUE(added.ret) << added.ret.toString();
        const TrackId trackId = added.ret ? added.val1 : INVALID_TRACK_ID;

        if (canGoDry) {
            m_context->setTrackCanGoDry(trackId, true);
        }
        return trackId;
    }

    TrackId addAux(const TrackParams& params = TrackParams())
    {
        auto added = m_context->addAuxTrack("aux", params);
        EXPECT_TRUE(added.ret) << added.ret.toString();
        return added.ret ? added.val1 : INVALID_TRACK_ID;
    }

    void setMuted(TrackId trackId, bool muted)
    {
        ControlParams control = m_context->params(trackId).val.control;
        control.muted = muted;
        m_context->setControlParams(trackId, control);
    }

    //! The left channel of `frames` frames of the context's output; `frames` is a multiple of the block
    std::vector<float> render(samples_t frames = BLOCK)
    {
        EXPECT_EQ(frames % BLOCK, 0u);

        std::vector<float> left;
        left.reserve(frames);
        std::vector<float> block(BLOCK * 2);
        for (samples_t done = 0; done + BLOCK <= frames; done += BLOCK) {
            //! NOTE The mixer mixes additively; the caller clears the buffer (real time: AudioEngine::fillSilent)
            std::fill(block.begin(), block.end(), 0.f);
            m_context->process(block.data(), BLOCK);

            for (samples_t f = 0; f < BLOCK; ++f) {
                left.push_back(block[f * 2]);
            }
        }
        return left;
    }

    Exported exportSingle()
    {
        io::Buffer file;
        EXPECT_TRUE(file.open(io::IODevice::ReadWrite));

        RetVal<SoundTrackResult> result;
        result.ret = make_ret(Ret::Code::UnknownError);
        m_context->saveSoundTrack(file, floatWav()).onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
            result = r;
        });
        async::processMessages();

        return decodeFile(file, result);
    }

    std::vector<Exported> exportFiles(const std::vector<TrackIdList>& files)
    {
        std::vector<std::unique_ptr<io::Buffer> > buffers;
        SoundTrackTargetList targets;
        for (const TrackIdList& ids : files) {
            buffers.push_back(std::make_unique<io::Buffer>());
            EXPECT_TRUE(buffers.back()->open(io::IODevice::ReadWrite));

            SoundTrackTarget target;
            target.trackIds = ids;
            target.dstDevice = buffers.back().get();
            targets.push_back(target);
        }

        RetVal<SoundTrackResult> result;
        result.ret = make_ret(Ret::Code::UnknownError);
        //! The fake instrument plays without notes, so it has no first note: with the default option the
        //! writer would never process it (see ParallelSoundTrackWriter::write)
        SoundTracksExportOptions options;
        options.idleUntilFirstNote = false;
        m_context->saveSoundTracks(targets, floatWav(), options)
        .onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
            result = r;
        });
        async::processMessages();

        std::vector<Exported> exported;
        for (size_t i = 0; i < buffers.size(); ++i) {
            exported.push_back(decodeFile(*buffers[i], result));
        }
        return exported;
    }

    //! A preview on the track, with the flag on: the track goes dry
    void latch(TrackId trackId)
    {
        m_context->setLiveNotesSkipFx(true);
        m_factory->firePreview(trackId);
    }

    std::shared_ptr<rpc::RpcChannelMock> m_rpcChannel;
    std::shared_ptr<FakeAudioFactory> m_factory;
    std::shared_ptr<IAudioTaskScheduler> m_scheduler;
    ImmediateExecOperation m_execOperation;
    FixedProcessTiming m_timing;
    std::shared_ptr<AudioContext> m_context;
};

// ---------------------------------------------------------------------------------------------
// The latch
// ---------------------------------------------------------------------------------------------

//! A (can go dry, with a send) plays the source as it is and sends nothing to the aux; B (cannot go dry, the
//! metronome case, with a send) is still wet: its effect and its send. The effect's gain is 0.25 here, so that
//! every wrong result differs from the right one: A with its effect (not bypassed) gives 0.75 x in all, A with
//! its send (not skipped) gives 2.5 x, "everything wet" gives 1 x. (x is SOURCE_LEVEL.)
TEST_F(Audio_DryTracks, OffStreamInIdle_WithFlag_BypassesInsertsAndSkipsSends)
{
    m_factory->fx("quarter", 0.25f);
    addAux();
    const TrackId a = addInstrument(withSend(withFx("quarter")));
    const TrackId b = addInstrument(withSend(withFx("quarter")), false);

    m_context->setLiveNotesSkipFx(true);
    m_factory->firePreview(a);
    m_factory->firePreview(b);

    // A: x (dry, no send). B: the effect (0.25 x) plus the send of the wet signal (0.25 x)
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL + 2 * 0.25f * SOURCE_LEVEL, "A dry, B wet");

    // A may not go dry any more: it is wet again, with its send
    m_context->setTrackCanGoDry(a, false);
    expectLevel(render(BLOCK * 4), 2 * 2 * 0.25f * SOURCE_LEVEL, "both wet");
}

TEST_F(Audio_DryTracks, WithoutFlag_NothingChanges)
{
    m_factory->fx("gain");
    const TrackId a = addInstrument(withFx("gain"));

    m_factory->firePreview(a);
    expectLevel(render(BLOCK * 4), GAIN * SOURCE_LEVEL, "flag off");
}

//! The metronome case: a track that was never marked stays wet; a track marked and then unmarked goes wet again
TEST_F(Audio_DryTracks, CannotGoDry_NothingChanges)
{
    m_factory->fx("gain");
    const TrackId metronome = addInstrument(withFx("gain"), false);

    latch(metronome);
    expectLevel(render(BLOCK * 4), GAIN * SOURCE_LEVEL, "not marked");

    m_context->setTrackCanGoDry(metronome, true);
    m_factory->firePreview(metronome);
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL, "marked: dry");

    m_context->setTrackCanGoDry(metronome, false);
    expectLevel(render(BLOCK * 4), GAIN * SOURCE_LEVEL, "unmarked: wet again");

    m_factory->firePreview(metronome);
    expectLevel(render(BLOCK * 4), GAIN * SOURCE_LEVEL, "unmarked: no new latch");
}

TEST_F(Audio_DryTracks, ModeChange_ClearsEveryDryTrack)
{
    m_factory->fx("gain");
    const TrackId a = addInstrument(withFx("gain"));
    const TrackId b = addInstrument(withFx("gain"));

    latch(a);
    m_factory->firePreview(b);
    expectLevel(render(BLOCK * 4), 2 * SOURCE_LEVEL, "both dry");

    m_context->setMode(ProcessMode::Playing);
    expectLevel(render(BLOCK * 4), 2 * GAIN * SOURCE_LEVEL, "playing: effects back");

    // Idle again: wet until a new preview. The flag itself stays on
    m_context->setMode(ProcessMode::Idle);
    expectLevel(render(BLOCK * 4), 2 * GAIN * SOURCE_LEVEL, "idle again: still wet");

    m_factory->firePreview(a);
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL + GAIN * SOURCE_LEVEL, "new preview on A: A dry, B wet");
}

//! An export is a mode change too (PlayingOffline): the chains are un-bypassed before anything is rendered
TEST_F(Audio_DryTracks, ModeOffline_ClearsEveryDryTrack)
{
    m_factory->fx("gain");
    const TrackId a = addInstrument(withFx("gain"));

    latch(a);
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL, "dry");

    m_context->setMode(ProcessMode::PlayingOffline);
    expectLevel(render(BLOCK * 4), GAIN * SOURCE_LEVEL, "offline: effects back");
}

TEST_F(Audio_DryTracks, FlagOff_ClearsEveryDryTrack)
{
    m_factory->fx("gain");
    const TrackId a = addInstrument(withFx("gain"));
    const TrackId b = addInstrument(withFx("gain"));

    latch(a);
    m_factory->firePreview(b);
    expectLevel(render(BLOCK * 4), 2 * SOURCE_LEVEL, "both dry");

    m_context->setLiveNotesSkipFx(false);
    expectLevel(render(BLOCK * 4), 2 * GAIN * SOURCE_LEVEL, "flag off: both wet");

    // With the flag off a preview does not latch
    m_factory->firePreview(a);
    expectLevel(render(BLOCK * 4), 2 * GAIN * SOURCE_LEVEL, "flag off: no new latch");
}

// ---------------------------------------------------------------------------------------------
// Generator inserts, chain rebuilds
// ---------------------------------------------------------------------------------------------

TEST_F(Audio_DryTracks, GeneratorInsert_NeverGoesDry)
{
    // An insert that reports shouldProcessDuringSilence() (a bound ARA insert) ...
    FxSettingsPtr silent = m_factory->fx("silent");
    silent->processDuringSilence = true;
    const TrackId a = addInstrument(withFx("silent"));

    // ... and one in the generator category
    m_factory->fx("generator");
    const TrackId b = addInstrument(withFx("generator", { AudioFxCategory::FxGenerator }));

    latch(a);
    m_factory->firePreview(b);
    expectLevel(render(BLOCK * 4), 2 * GAIN * SOURCE_LEVEL, "both stay wet");
}

TEST_F(Audio_DryTracks, GeneratorInsert_AddedToALatchedTrack_UnlatchesIt)
{
    m_factory->fx("gain");
    FxSettingsPtr silent = m_factory->fx("silent");
    silent->processDuringSilence = true;
    const TrackId a = addInstrument(withFx("gain"));

    latch(a);
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL, "dry");

    m_context->setFxChainParams(a, fxChainOf("silent"));
    expectLevel(render(BLOCK * 4), GAIN * SOURCE_LEVEL, "the new insert is heard, the track is wet");

    // And a preview does not latch it again
    m_factory->firePreview(a);
    expectLevel(render(BLOCK * 4), GAIN * SOURCE_LEVEL, "no new latch");
}

//! Changing the effects of a dry track makes a new chain: it must be bypassed too
TEST_F(Audio_DryTracks, ChainRebuild_KeepsTheTrackDry)
{
    m_factory->fx("gain");
    m_factory->fx("quarter", 0.25f);
    const TrackId a = addInstrument(withFx("gain"));

    latch(a);
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL, "dry");

    m_context->setFxChainParams(a, fxChainOf("quarter"));
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL, "new chain, still dry");

    m_context->setMode(ProcessMode::Playing);
    expectLevel(render(BLOCK * 4), 0.25f * SOURCE_LEVEL, "playing: the new effect is heard");
}

// ---------------------------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------------------------

TEST_F(Audio_DryTracks, Export_AfterALatch_HasItsEffects)
{
    m_factory->fx("gain");
    const TrackId a = addInstrument(withFx("gain"));

    latch(a);
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL, "dry before the export");

    const Exported e = exportSingle();
    ASSERT_TRUE(e.ret);
    ASSERT_EQ(e.frames, DATA_FRAMES);
    expectLevel(e.left, GAIN * SOURCE_LEVEL, "single-file export");
}

//! The multi-file export renders each track by its own chain, never through Mixer::process
TEST_F(Audio_DryTracks, Export_MultiFile_AfterALatch_HasItsEffects)
{
    m_factory->fx("gain");
    const TrackId a = addInstrument(withFx("gain"));
    const TrackId b = addInstrument(withFx("gain"));

    latch(a);
    m_factory->firePreview(b);

    const std::vector<Exported> files = exportFiles({ { a }, { b } });
    ASSERT_EQ(files.size(), 2u);
    for (const Exported& e : files) {
        ASSERT_TRUE(e.ret);
        ASSERT_EQ(e.frames, DATA_FRAMES);
        expectLevel(e.left, GAIN * SOURCE_LEVEL, "stem");
    }
}

// ---------------------------------------------------------------------------------------------
// Delay compensation
// ---------------------------------------------------------------------------------------------

//! Two tracks: L has a latent effect (so the plan delays the plain one by LATENCY), P is the plain one.
//! Wet, P comes out LATENCY frames late; dry, it comes out at once and L's latency does not touch it.
TEST_F(Audio_DryTracks, DryTrack_IsNotDelayedByCompensation)
{
    m_factory->fx("latent", GAIN, LATENCY);
    const TrackId latent = addInstrument(withFx("latent"));
    const TrackId plain = addInstrument();
    setMuted(latent, true); // keeps the plan: the max stays

    ASSERT_EQ(m_context->compensationPlan().trackMax, LATENCY);
    ASSERT_EQ(m_context->compensationPlan().trackDelays.count(plain), 1u);
    ASSERT_EQ(m_context->compensationPlan().trackDelays.at(plain), LATENCY);

    //! A seek ends the crossfade to the plan's delays and empties the lines
    m_context->seek(0.0);

    // Wet (flag off): the first LATENCY frames are silent
    m_factory->firePreview(plain);
    const std::vector<float> wet = render(BLOCK * 4);
    for (samples_t i = 0; i < wet.size(); ++i) {
        ASSERT_NEAR(wet[i], i < LATENCY ? 0.f : SOURCE_LEVEL, TOLERANCE) << "wet: frame " << i;
    }

    // Dry: no delay, and nothing of the old line comes out
    latch(plain);
    expectLevel(render(BLOCK * 4), SOURCE_LEVEL, "dry: not delayed");

    // The mode change brings the line back: a new delay is not applied to old audio
    m_context->setMode(ProcessMode::Playing);
    const std::vector<float> playing = render(BLOCK * 4);
    for (samples_t i = 0; i < LATENCY; ++i) {
        ASSERT_NEAR(playing[i], 0.f, TOLERANCE) << "playing: frame " << i;
    }
    ASSERT_NEAR(playing.back(), SOURCE_LEVEL, TOLERANCE);
}

//! Pause, preview, Resume: the effect holds old audio from before the latch (its look-ahead). While the
//! track is dry the effect does not run, so the old audio stays inside; the reset at the end of the latch
//! clears it. Frames of the old level coming out at Resume are the bug.
//! One track only: the plan adds no delay for it (the effect's own latency is the track's latency), so the
//! output is the effect's: LATENCY frames of silence, then GAIN * the new level.
TEST_F(Audio_DryTracks, DryTrack_ResumeAfterALatch_LatentEffectStartsClean)
{
    constexpr float OLD_LEVEL = 0.3f;
    static_assert(OLD_LEVEL != SOURCE_LEVEL, "the two levels must differ");

    m_factory->fx("latent", GAIN, LATENCY);
    const TrackId t = addInstrument(withFx("latent"));
    m_context->seek(0.0);

    // Wet: the look-ahead fills with the old level
    m_factory->setSourceLevel(t, OLD_LEVEL);
    m_context->setMode(ProcessMode::Playing);
    render(BLOCK * 4);
    m_context->setMode(ProcessMode::Idle);

    latch(t);
    render(BLOCK * 3);

    m_factory->setSourceLevel(t, SOURCE_LEVEL);
    m_context->setMode(ProcessMode::Playing);
    const std::vector<float> resumed = render(BLOCK * 4);
    for (samples_t i = 0; i < resumed.size(); ++i) {
        ASSERT_NEAR(resumed[i], i < LATENCY ? 0.f : GAIN * SOURCE_LEVEL, TOLERANCE) << "resumed: frame " << i;
    }
}

//! The same with an inactive effect: it is replaced by its bypass line (FD-232), which delays by the latency
//! and holds the old audio too. The latch marks the lines stale (they are not fed while the chain is
//! bypassed), so they restart empty: LATENCY frames of silence, then the new level as it is (no gain).
TEST_F(Audio_DryTracks, DryTrack_ResumeAfterALatch_InactiveLatentEffect_BypassLineStartsClean)
{
    constexpr float OLD_LEVEL = 0.3f;
    static_assert(OLD_LEVEL != SOURCE_LEVEL, "the two levels must differ");

    m_factory->fx("latent", GAIN, LATENCY);
    TrackParams params = withFx("latent");
    params.fxChain.at(0).active = false;
    const TrackId t = addInstrument(params);
    m_context->seek(0.0);

    m_factory->setSourceLevel(t, OLD_LEVEL);
    m_context->setMode(ProcessMode::Playing);
    render(BLOCK * 4);
    m_context->setMode(ProcessMode::Idle);

    latch(t);
    render(BLOCK * 3);

    m_factory->setSourceLevel(t, SOURCE_LEVEL);
    m_context->setMode(ProcessMode::Playing);
    const std::vector<float> resumed = render(BLOCK * 4);
    for (samples_t i = 0; i < resumed.size(); ++i) {
        ASSERT_NEAR(resumed[i], i < LATENCY ? 0.f : SOURCE_LEVEL, TOLERANCE) << "resumed: frame " << i;
    }
}

//! FontDaw (FD-349 shared-master-fx): two windows with the same effect in the same slot of their masters. Each has a
//! processor of its own: an edit in one project must not reach the other's settings, which the next save writes
TEST_F(Audio_DryTracks, TwoWindowsWithTheSameMasterEffectDoNotShareIt)
{
    m_factory->fx("limiter");
    AudioFxChain first = fxChainOf("limiter");
    first.at(0).configuration["state"] = "first";
    AudioFxChain second = fxChainOf("limiter");
    second.at(0).configuration["state"] = "second";

    AudioContext other(1, &m_execOperation, &m_timing);
    ASSERT_TRUE(other.init());
    other.setOutputSpec(OutputSpec { RATE, BLOCK, 2 });

    m_context->setFxChainParams(MASTER_TRACK_ID, first);
    other.setFxChainParams(MASTER_TRACK_ID, second);

    EXPECT_EQ(m_factory->fxWithState("first").size(), 1u);
    ASSERT_EQ(m_factory->fxWithState("second").size(), 1u);

    m_factory->fxWithState("second").front()->edit("second, edited");

    EXPECT_EQ(m_context->params(MASTER_TRACK_ID).val.fxChain, first);
    EXPECT_EQ(other.params(MASTER_TRACK_ID).val.fxChain.at(0).configuration.at("state"), "second, edited");

    other.deinit();
}
