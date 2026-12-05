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

//! FontDaw (FD-232): plugin delay compensation, through a real AudioContext.
//!
//! The tests are numbered as in docs/fontdaw/design/delay-compensation/README.md, "Tests".
//! The plan and the delay line have unit tests of their own (latencycompensation_tests.cpp).
//!
//! A real AudioContext with a fake audio factory, as in exportmasterchain_tests.cpp. The tracks are
//! audio clips from in-memory WAV files (a constant plus single-frame spikes). The fake effect
//! LatentFx delays its input by N frames inside and reports N as its latency, like a look-ahead
//! limiter. Real-time output is driven by calling process() on the context block by block; export
//! goes through saveSoundTrack() and saveSoundTracks() and is decoded from the file.
//!
//! The delays are not multiples of the block (64 frames): 99 is 1.5 blocks plus 3 (test 17).

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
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
#include "audio/common/playbackpositionanchor.h"
#ifdef MUSE_THREADS_SUPPORT
#include "audio/common/audiotaskscheduler.h"
#endif
#include "audio/engine/iaudioengineconfiguration.h"
#include "audio/engine/ifxprocessor.h"
#include "audio/engine/internal/audiocontext.h"
#include "audio/engine/internal/codecs/audiodecoder.h"
#include "audio/engine/internal/iaudiofactory.h"
#include "audio/engine/internal/iexecoperation.h"
#include "audio/engine/internal/iprocesstiming.h"
#include "audio/engine/internal/latencycompensation.h"
#include "audio/engine/internal/nodes/audiosourcenode.h"
#include "audio/engine/internal/nodes/fxchain.h"

#include "mocks/rpcchannelmock.h"
#include "wavtestutils.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;

namespace {
constexpr sample_rate_t RATE = 48000;
constexpr samples_t BLOCK = 64;
constexpr samples_t LATENCY = 99;       // 1.5 blocks and 3 frames
constexpr samples_t AUX_LATENCY = 70;   // 1 block and 6 frames
constexpr samples_t IMPULSE_AT = 130;   // not on a block boundary
constexpr float TOLERANCE = 1e-6f;
constexpr int64_t TIMING_BASE_NS = 5000000000;

const secs_t EXPORT_DURATION = 0.1;
constexpr samples_t DATA_FRAMES = 4800;           // EXPORT_DURATION at 48 kHz
constexpr samples_t DATA_FRAMES_96K = 9600;       // and at 96 kHz

// ---------------------------------------------------------------------------------------------
// The fake effect
// ---------------------------------------------------------------------------------------------

//! What the test sets on an effect (shared by the instances the factory makes of it)
struct LatentSettings {
    //! The latency the effect asks for. With `perMille` it is a factor: the latency is rate / 1000 * requested
    std::atomic<samples_t> requested { 0 };
    bool perMille = false;
    std::atomic<bool> processDuringSilence { false };

    samples_t latencyAt(sample_rate_t rate) const
    {
        const samples_t r = requested.load();
        return perMille ? rate / 1000 * r : r;
    }
};
using LatentSettingsPtr = std::shared_ptr<LatentSettings>;

//! Delays its input by `latency` frames, in a buffer of its own that is allocated when the output spec is
//! set. A new latency set by the test takes effect only when restartForLatencyChange() runs (the VST3
//! kLatencyChanged sequence); until then latencyRestartRequested() is true. It sets its latency from the
//! spec when the spec is set, like a plug-in does in setupProcessing (so it is 2x at 96 kHz with perMille).
class LatentFx : public IFxProcessor
{
public:
    LatentFx(const AudioFxParams& params, LatentSettingsPtr settings, const OutputSpec& spec)
        : m_params(params), m_settings(settings)
    {
        setOutputSpec(spec);
    }

    AudioFxType type() const override { return AudioFxType::MuseFx; }
    std::string name() const override { return "LatentFx"; }
    const AudioFxParams& params() const override { return m_params; }
    async::Channel<AudioFxParams> paramsChanged() const override { return m_paramsChanged; }

    void setOutputSpec(const OutputSpec& spec) override
    {
        m_spec = spec;
        m_appliedRequest = m_settings->requested.load();
        allocate();
    }

    bool active() const override { return m_params.active; }
    void setActive(bool active) override { m_params.active = active; }
    void setMode(const ProcessMode) override {}
    bool shouldProcessDuringSilence() const override { return m_settings->processDuringSilence.load(); }

    void process(float* buffer, samples_t frames, samples_t) override
    {
        if (m_latency == 0 || m_channels == 0) {
            return;
        }

        for (samples_t f = 0; f < frames; ++f) {
            for (size_t ch = 0; ch < m_channels; ++ch) {
                float& slot = m_buffer[m_pos * m_channels + ch];
                float& io = buffer[f * m_channels + ch];
                const float in = io;
                io = slot;
                slot = in;
            }
            m_pos = (m_pos + 1) % m_latency;
        }
    }

    void resetState() override { std::fill(m_buffer.begin(), m_buffer.end(), 0.f); m_pos = 0; }

    samples_t latencySamples() const override { return m_latency; }
    bool latencyRestartRequested() const override { return m_settings->requested.load() != m_appliedRequest; }

    void restartForLatencyChange() override
    {
        m_appliedRequest = m_settings->requested.load();
        allocate();
    }

    //! The test: the params of a bypass toggle (the factory keeps the instance, as the real one does)
    void setParams(const AudioFxParams& params) { m_params = params; }

    //! The test: makes the track's chain tell the context that it should be processed while idle
    void setProcessDuringSilence(bool on)
    {
        m_settings->processDuringSilence = on;
        m_paramsChanged.send(m_params);
    }

private:
    void allocate()
    {
        m_channels = m_spec.audioChannelCount;
        m_latency = m_settings->latencyAt(m_spec.sampleRate);
        m_buffer.assign(static_cast<size_t>(m_latency) * m_channels, 0.f);
        m_pos = 0;
    }

    AudioFxParams m_params;
    LatentSettingsPtr m_settings;
    OutputSpec m_spec;
    async::Channel<AudioFxParams> m_paramsChanged;

    samples_t m_appliedRequest = 0;
    samples_t m_latency = 0;
    size_t m_channels = 0;
    std::vector<float> m_buffer;
    samples_t m_pos = 0;
};
using LatentFxPtr = std::shared_ptr<LatentFx>;

//! A fake instrument: one spike (1.0) at frame `impulseAt` of the score, delayed by its own latency, like a
//! VST instrument that reports a latency. (Test 12)
class LatentSource : public AudioSourceNode
{
public:
    LatentSource(LatentSettingsPtr settings, samples_t impulseAt)
        : m_settings(settings), m_impulseAt(impulseAt) {}

    void seek(const TimePosition& position, const bool = true) override { m_position = position.samples(); }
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

    samples_t latencySamples() const override { return m_settings->latencyAt(m_outputSpec.sampleRate); }

protected:
    void doSelfProcess(float* buffer, samples_t frames) override
    {
        if (m_mode != ProcessMode::Playing && m_mode != ProcessMode::PlayingOffline) {
            return;
        }

        const samples_t channels = m_outputSpec.audioChannelCount;
        const samples_t at = m_impulseAt + latencySamples();
        if (at >= m_position && at < m_position + frames) {
            for (samples_t ch = 0; ch < channels; ++ch) {
                buffer[(at - m_position) * channels + ch] += 1.f;
            }
        }

        m_position += frames;
    }

private:
    LatentSettingsPtr m_settings;
    samples_t m_impulseAt = 0;
    samples_t m_position = 0;
    AudioInputParams m_params;
    async::Channel<AudioInputParams> m_paramsChanged;
    async::Notification m_readyChanged;
};

// ---------------------------------------------------------------------------------------------
// The fake factory, configuration, executor, timing and scheduler
// ---------------------------------------------------------------------------------------------

//! Gives a chain the LatentFx the test configured for each effect id (AudioFxParams::resourceMeta.id).
//! The processors of a track are kept between calls, as the real resolver does: a bypass toggle makes a
//! new chain around the same processors. Aux copies (multi-file export) are new instances each time.
//! Like the real one, it hands the processors the engine's spec when it makes them.
class FakeAudioFactory : public IAudioFactory
{
public:
    explicit FakeAudioFactory(const OutputSpec& creationSpec)
        : m_creationSpec(creationSpec) {}

    LatentSettingsPtr latent(const std::string& fxId, samples_t requested, bool perMille = false)
    {
        auto settings = std::make_shared<LatentSettings>();
        settings->requested = requested;
        settings->perMille = perMille;
        m_settings[fxId] = settings;
        return settings;
    }

    //! The instance made first for a track or the master (not an export copy)
    LatentFxPtr fx(const std::string& fxId) const
    {
        auto it = m_primary.find(fxId);
        return it != m_primary.end() ? it->second.lock() : nullptr;
    }

    void setLatentSource(LatentSettingsPtr settings, samples_t impulseAt)
    {
        m_sourceSettings = settings;
        m_sourceImpulseAt = impulseAt;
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

    RetVal<AudioSourceNodePtr> makeEventSource(const TrackId, const mpe::PlaybackData&, const AudioInputParams&,
                                               const std::function<void()>) const override
    {
        if (!m_sourceSettings) {
            return RetVal<AudioSourceNodePtr>::make_ret(Ret::Code::NotSupported);
        }

        AudioSourceNodePtr source = std::make_shared<LatentSource>(m_sourceSettings, m_sourceImpulseAt);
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

            LatentFxPtr fx;
            if (!isCopy) {
                auto kept = m_instances.find(key);
                if (kept != m_instances.end() && kept->second->params().resourceMeta == params.resourceMeta) {
                    fx = kept->second;
                    fx->setParams(params);
                }
            }

            if (!fx) {
                fx = std::make_shared<LatentFx>(params, settings->second, m_creationSpec);
                if (!isCopy) {
                    m_instances[key] = fx;
                    if (m_primary[params.resourceMeta.id].expired()) {
                        m_primary[params.resourceMeta.id] = fx;
                    }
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
    std::map<std::string, LatentSettingsPtr> m_settings;
    LatentSettingsPtr m_sourceSettings;
    samples_t m_sourceImpulseAt = 0;

    mutable std::map<std::pair<TrackId, AudioFxChainOrder>, LatentFxPtr> m_instances;
    mutable std::map<std::string, std::weak_ptr<LatentFx> > m_primary;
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
        //! NOTE The type is not stored, so the previous one is restored as Quick (see SetUp)
        AudioSanitizer::setOperationType(type);
        func();
        AudioSanitizer::setOperationType(OperationType::QuickOperation);
    }
};

//! The time at which every block is heard: a fixed value, so that the anchors are exact (test 8)
class FixedProcessTiming : public IProcessTiming
{
public:
    int64_t blockPresentationTimeNs() const override { return TIMING_BASE_NS; }
};

//! The mixer's task scheduler, on the calling thread (the mixer's multi-track path still runs through it)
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
// Signals and checks
// ---------------------------------------------------------------------------------------------

//! A clip: `base` in every frame, except the `spikes` (frame, value). Stereo, 32-bit float
struct Clip {
    float base = 0.f;
    std::vector<std::pair<samples_t, float> > spikes;
    sample_rate_t rate = RATE;
};

//! What a clip plays, `frames` long, times `scale`
std::vector<float> clipSignal(const Clip& clip, samples_t frames, float scale = 1.f)
{
    std::vector<float> out(frames, clip.base);
    for (const auto& [frame, value] : clip.spikes) {
        if (frame < frames) {
            out[frame] = value;
        }
    }
    for (float& v : out) {
        v *= scale;
    }
    return out;
}

//! `signal` later by `frames`, same length, silence at the start
std::vector<float> delayed(const std::vector<float>& signal, samples_t frames)
{
    std::vector<float> out(signal.size(), 0.f);
    for (samples_t i = frames; i < signal.size(); ++i) {
        out[i] = signal[i - frames];
    }
    return out;
}

std::vector<float> sum(const std::vector<float>& a, const std::vector<float>& b)
{
    std::vector<float> out(std::min(a.size(), b.size()));
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = a[i] + b[i];
    }
    return out;
}

void expectSame(const std::vector<float>& got, const std::vector<float>& want, float tolerance, const std::string& what)
{
    ASSERT_EQ(got.size(), want.size()) << what;
    for (size_t i = 0; i < got.size(); ++i) {
        ASSERT_NEAR(got[i], want[i], tolerance) << what << ": frame " << i;
    }
}

//! Exactly the same floats (test 9)
void expectBitIdentical(const std::vector<float>& got, const std::vector<float>& want, const std::string& what)
{
    ASSERT_EQ(got.size(), want.size()) << what;
    for (size_t i = 0; i < got.size(); ++i) {
        ASSERT_EQ(got[i], want[i]) << what << ": frame " << i;
    }
}

//! Silence, except one spike of `height` at frame `at`
void expectSingleSpike(const std::vector<float>& out, samples_t at, float height, const std::string& what = "")
{
    ASSERT_GT(out.size(), at) << what;
    for (samples_t i = 0; i < out.size(); ++i) {
        ASSERT_NEAR(out[i], i == at ? height : 0.f, TOLERANCE) << what << ": frame " << i;
    }
}

void expectSilence(const std::vector<float>& out, const std::string& what = "")
{
    for (samples_t i = 0; i < out.size(); ++i) {
        ASSERT_NEAR(out[i], 0.f, TOLERANCE) << what << ": frame " << i;
    }
}

samples_t delayOf(const std::map<TrackId, samples_t>& delays, TrackId trackId)
{
    auto it = delays.find(trackId);
    return it != delays.end() ? it->second : 0;
}

AudioFxChain fxChainOf(const std::string& fxId, bool active = true)
{
    AudioFxParams fx;
    fx.resourceMeta.id = fxId;
    fx.resourceMeta.type = resourceTypeName(AudioResourceType::NativeEffect);
    fx.chainOrder = 0;
    fx.active = active;
    return { { 0, fx } };
}

TrackParams withFx(const std::string& fxId, bool active = true)
{
    TrackParams params;
    params.fxChain = fxChainOf(fxId, active);
    return params;
}

//! The track sends all of its signal to the first aux channel
TrackParams withSend(TrackParams params)
{
    params.auxSends = { AuxSendParams { 1.f, true } };
    return params;
}

SoundTrackFormat floatWav(sample_rate_t rate = RATE)
{
    SoundTrackFormat format;
    format.type = SoundTrackType::WAV;
    format.outputSpec.sampleRate = rate;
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
    sample_rate_t rate = 0;
    float peak = -1.f; //! the peak the export reported
};

Exported decodeFile(io::Buffer& file, const RetVal<SoundTrackResult>& result, size_t fileIndex = 0)
{
    Exported e;
    e.ret = result.ret;
    EXPECT_TRUE(result.ret) << result.ret.toString();
    e.peak = result.val.peaks.size() > fileIndex ? result.val.peaks.at(fileIndex) : -1.f;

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
    e.rate = audio.val.sampleRate;
    e.left.reserve(e.frames);
    for (samples_t i = 0; i < e.frames; ++i) {
        e.left.push_back(audio.val.samples[i * audio.val.channels]);
    }
    return e;
}
}

class Audio_DelayCompensation : public ::testing::Test, public async::Asyncable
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
    }

    void TearDown() override
    {
        EXPECT_FALSE(m_channelsDiffer) << "the left and the right channel of the output differ";

        async_disconnectAll();
        m_context->deinit();
        m_context.reset();
        AudioSanitizer::setOperationType(OperationType::Undefined);

        modularity::globalIoc()->unregister<IAudioTaskScheduler>("utests");
        modularity::globalIoc()->unregister<IAudioEngineConfiguration>("utests");
        modularity::globalIoc()->unregister<IAudioFactory>("utests");
        modularity::globalIoc()->unregister<rpc::IRpcChannel>("utests");
    }

    //! Test 10: the mixer's real thread pool instead of the sequential scheduler. Before the first block
    void useRealScheduler()
    {
#ifdef MUSE_THREADS_SUPPORT
        modularity::globalIoc()->unregister<IAudioTaskScheduler>("utests");
        m_scheduler = std::make_shared<AudioTaskScheduler>();
        modularity::globalIoc()->registerExport<IAudioTaskScheduler>("utests", m_scheduler);
#endif
    }

    // Tracks

    TrackId addClip(const Clip& clip, const TrackParams& params = TrackParams())
    {
        const samples_t frames = clip.rate / 4;
        std::vector<double> samples(frames * 2, clip.base);
        for (const auto& [frame, value] : clip.spikes) {
            if (frame < frames) {
                samples[frame * 2] = value;
                samples[frame * 2 + 1] = value;
            }
        }

        const std::vector<uint8_t> wav = tests::makeWav(static_cast<uint32_t>(clip.rate), 2, 32, true, samples);
        io::Buffer wavDevice(wav.data(), wav.size());
        EXPECT_TRUE(wavDevice.open(io::IODevice::ReadOnly));

        auto added = m_context->addTrack("clip", &wavDevice, params);
        EXPECT_TRUE(added.ret) << added.ret.toString();
        return added.ret ? added.val1 : INVALID_TRACK_ID;
    }

    TrackId addAux(const TrackParams& params)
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

    // Real-time output

    //! Long enough for everything the tests render (the default duration is the export's)
    void play()
    {
        //! A plan's delays are set with a crossfade of 10 ms from the previous ones (from 0 for a new line). A
        //! seek ends it and empties the lines, so that the first block already has the final delays (the real
        //! engine has idle blocks between loading a project and the first play)
        m_context->seek(0.0);
        m_context->setDuration(10.0);
        m_context->play();
    }

    //! The left channel of `frames` frames of the context's output; `frames` is a multiple of the block
    std::vector<float> render(samples_t frames)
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
                if (block[f * 2] != block[f * 2 + 1]) {
                    m_channelsDiffer = true;
                }
            }
        }
        return left;
    }

    static std::vector<float> join(std::vector<float> a, const std::vector<float>& b)
    {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    }

    // Export

    Exported exportSingle(const SoundTrackFormat& format)
    {
        io::Buffer file;
        EXPECT_TRUE(file.open(io::IODevice::ReadWrite));

        RetVal<SoundTrackResult> result;
        result.ret = make_ret(Ret::Code::UnknownError);
        m_context->saveSoundTrack(file, format).onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
            result = r;
        });
        async::processMessages();

        return decodeFile(file, result);
    }

    //! One file per entry of `files`, each with the tracks listed
    std::vector<Exported> exportFiles(const std::vector<TrackIdList>& files, const SoundTrackFormat& format)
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
        m_context->saveSoundTracks(targets, format, SoundTracksExportOptions {})
        .onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
            result = r;
        });
        async::processMessages();

        std::vector<Exported> exported;
        for (size_t i = 0; i < buffers.size(); ++i) {
            exported.push_back(decodeFile(*buffers[i], result, i));
        }
        return exported;
    }

    CompensationPlan plan() const { return m_context->compensationPlan(); }

    //! Test 3 with another latency
    void runAlignedAt(samples_t latency)
    {
        m_factory->latent("fx", latency);

        const Clip clip { 0.f, { { IMPULSE_AT, 1.f } } };
        addClip(clip, withFx("fx"));
        addClip(clip);
        EXPECT_EQ(plan().total, latency);

        play();
        expectSingleSpike(render(512), IMPULSE_AT + latency, 2.f);
    }

    //! Test 10: four tracks, three different latencies, all with the same spike
    void runFourTracks()
    {
        m_factory->latent("fx1", LATENCY);
        m_factory->latent("fx2", 50);

        const Clip clip { 0.f, { { IMPULSE_AT, 1.f } } };
        const TrackId t1 = addClip(clip, withFx("fx1"));
        const TrackId t2 = addClip(clip, withFx("fx2"));
        const TrackId t3 = addClip(clip);
        const TrackId t4 = addClip(clip);

        const CompensationPlan p = plan();
        EXPECT_EQ(p.trackMax, LATENCY);
        EXPECT_EQ(delayOf(p.trackDelays, t1), 0u);
        EXPECT_EQ(delayOf(p.trackDelays, t2), LATENCY - 50);
        EXPECT_EQ(delayOf(p.trackDelays, t3), LATENCY);
        EXPECT_EQ(delayOf(p.trackDelays, t4), LATENCY);

        play();
        expectSingleSpike(render(512), IMPULSE_AT + LATENCY, 4.f);
    }

    std::shared_ptr<rpc::RpcChannelMock> m_rpcChannel;
    std::shared_ptr<FakeAudioFactory> m_factory;
    std::shared_ptr<IAudioTaskScheduler> m_scheduler;
    ImmediateExecOperation m_execOperation;
    FixedProcessTiming m_timing;
    std::shared_ptr<AudioContext> m_context;
    std::vector<PlaybackPositionAnchor> m_anchors;
    bool m_channelsDiffer = false;
};

// ---------------------------------------------------------------------------------------------
// 3: two tracks at the mixer
// ---------------------------------------------------------------------------------------------

//! The same spike on both tracks, one with a latent effect: one spike of double height, at F + N.
//! The delay is 1.5 blocks and 3 frames, the spike is not on a block boundary (test 17)
TEST_F(Audio_DelayCompensation, LatentTrackIsAlignedWithAPlainTrack)
{
    m_factory->latent("fx", LATENCY);

    const Clip clip { 0.f, { { IMPULSE_AT, 1.f } } };
    const TrackId latent = addClip(clip, withFx("fx"));
    const TrackId plain = addClip(clip);

    const CompensationPlan p = plan();
    EXPECT_EQ(p.trackMax, LATENCY);
    EXPECT_EQ(p.mixerLatency, LATENCY);
    EXPECT_EQ(p.total, LATENCY);
    EXPECT_FALSE(p.capped);
    EXPECT_EQ(delayOf(p.trackDelays, latent), 0u);
    EXPECT_EQ(delayOf(p.trackDelays, plain), LATENCY);

    play();
    expectSingleSpike(render(512), IMPULSE_AT + LATENCY, 2.f);
}


//! Delays on both sides of the block size and of one frame: the line must not depend on where the block ends
TEST_F(Audio_DelayCompensation, DelayOfOneFrameIsAligned)
{
    runAlignedAt(1);
}

TEST_F(Audio_DelayCompensation, DelayOfExactlyOneBlockIsAligned)
{
    runAlignedAt(BLOCK);
}

TEST_F(Audio_DelayCompensation, DelayOfOneBlockAndOneFrameIsAligned)
{
    runAlignedAt(BLOCK + 1);
}

TEST_F(Audio_DelayCompensation, DelayOfSeveralBlocksIsAligned)
{
    runAlignedAt(3 * BLOCK + 17);
}

// ---------------------------------------------------------------------------------------------
// 4: aux sends
// ---------------------------------------------------------------------------------------------

//! Both tracks (one with a latent effect, N) send everything to an aux with its own latent effect (M). The
//! dry sum and the wet signal both come out at N + M: the output is 4 times the clip, N + M frames later.
//! The constant under the spike keeps the aux fed all the time (the silent aux is test 4b).
TEST_F(Audio_DelayCompensation, AuxSendsMeetAtTrackPlusAuxLatency)
{
    m_factory->latent("fx", LATENCY);
    m_factory->latent("auxfx", AUX_LATENCY);

    addAux(withFx("auxfx"));
    const Clip clip { 0.125f, { { IMPULSE_AT, 1.f } } };
    addClip(clip, withSend(withFx("fx")));
    addClip(clip, withSend(TrackParams()));

    const CompensationPlan p = plan();
    EXPECT_EQ(p.trackMax, LATENCY);
    EXPECT_EQ(p.auxMax, AUX_LATENCY);
    EXPECT_EQ(p.dryDelay, AUX_LATENCY);
    EXPECT_EQ(p.mixerLatency, LATENCY + AUX_LATENCY);
    EXPECT_EQ(p.total, LATENCY + AUX_LATENCY);

    play();
    const samples_t frames = 640;
    expectSame(render(frames), delayed(clipSignal(clip, frames, 4.f), LATENCY + AUX_LATENCY), TOLERANCE, "aux");
}

//! 4b: the same with spikes only, so the signal into the aux stops after the spike while its effect still
//! holds the wet spike. The aux must go on running until the effect's own delay has come out.
//! (Mixer::processAuxChannels skips an aux that received nothing and whose output was silent; if that
//! ignores the effect's internal latency, the wet spike stays inside and this test fails.)
TEST_F(Audio_DelayCompensation, AuxWithLatentFxDrainsAfterItsInputStops)
{
    m_factory->latent("fx", LATENCY);
    m_factory->latent("auxfx", AUX_LATENCY);

    addAux(withFx("auxfx"));
    const Clip clip { 0.f, { { IMPULSE_AT, 1.f } } };
    addClip(clip, withSend(withFx("fx")));
    addClip(clip, withSend(TrackParams()));

    play();
    // dry 2 + wet 2
    expectSingleSpike(render(640), IMPULSE_AT + LATENCY + AUX_LATENCY, 4.f);
}

// ---------------------------------------------------------------------------------------------
// 5: a latency that changes while playing
// ---------------------------------------------------------------------------------------------

//! The effect asks for a restart (kLatencyChanged) with a longer latency; the context's poll restarts it and
//! plans again. Afterwards a new spike comes out aligned at F' + N2, and the other track never drops out
//! (a constant under the spikes shows any gap).
TEST_F(Audio_DelayCompensation, LatencyChangeWhilePlayingRealignsWithoutAGap)
{
    constexpr samples_t NEW_LATENCY = 150;
    constexpr samples_t FIRST = 100;
    constexpr samples_t SECOND = 2000;
    constexpr samples_t CHANGE_AT = 640;
    constexpr samples_t TOTAL = 3072;
    constexpr samples_t SETTLED = 1200; // the change, the effect's new delay and the 10 ms crossfade are over

    LatentSettingsPtr settings = m_factory->latent("fx", LATENCY);
    const Clip clip { 0.25f, { { FIRST, 1.f }, { SECOND, 1.f } } };
    addClip(clip, withFx("fx"));
    addClip(clip);

    play();
    std::vector<float> out = render(CHANGE_AT);

    LatentFxPtr fx = m_factory->fx("fx");
    ASSERT_TRUE(fx != nullptr);
    EXPECT_FALSE(fx->latencyRestartRequested());

    settings->requested = NEW_LATENCY;
    EXPECT_TRUE(fx->latencyRestartRequested());
    EXPECT_EQ(fx->latencySamples(), LATENCY); // not before the restart

    m_context->pollLatencyChanges();

    EXPECT_FALSE(fx->latencyRestartRequested());
    EXPECT_EQ(fx->latencySamples(), NEW_LATENCY);
    EXPECT_EQ(plan().trackMax, NEW_LATENCY);
    EXPECT_EQ(plan().total, NEW_LATENCY);

    out = join(out, render(TOTAL - CHANGE_AT));
    ASSERT_EQ(out.size(), TOTAL);

    // Before the change: aligned at the old delay
    expectSame(std::vector<float>(out.begin(), out.begin() + CHANGE_AT),
               delayed(clipSignal(clip, CHANGE_AT, 2.f), LATENCY), TOLERANCE, "before the change");

    // During the change: the effect restarts empty, so its track is missing for a while, but the other
    // track goes on without a gap, and nothing is louder than the sum
    for (samples_t i = CHANGE_AT; i < SETTLED; ++i) {
        ASSERT_GE(out[i], 0.25f - 1e-5f) << "dropout at frame " << i;
        ASSERT_LE(out[i], 0.5f + 1e-5f) << "jump at frame " << i;
    }
    for (samples_t block = CHANGE_AT; block + BLOCK <= TOTAL; block += BLOCK) {
        const float peak = *std::max_element(out.begin() + block, out.begin() + block + BLOCK);
        ASSERT_GT(peak, 0.f) << "a block of silence at frame " << block;
    }

    // After it: the new spike at F' + N2 and the constant of both tracks
    const std::vector<float> want = delayed(clipSignal(clip, TOTAL, 2.f), NEW_LATENCY);
    expectSame(std::vector<float>(out.begin() + SETTLED, out.end()),
               std::vector<float>(want.begin() + SETTLED, want.end()), 1e-5f, "after the change");
    EXPECT_NEAR(out[SECOND + NEW_LATENCY], 2.f, 1e-5f);
}

// ---------------------------------------------------------------------------------------------
// 6: bypass
// ---------------------------------------------------------------------------------------------

//! A bypassed effect keeps its latency: the plan does not change, and the dry signal of the track is
//! delayed by N, so the spike still comes out at F + N, with the other track
TEST_F(Audio_DelayCompensation, BypassedLatentFxKeepsItsTrackAligned)
{
    m_factory->latent("fx", LATENCY);

    const Clip clip { 0.f, { { IMPULSE_AT, 1.f } } };
    const TrackId latent = addClip(clip, withFx("fx"));
    addClip(clip);
    const CompensationPlan before = plan();

    m_context->setFxChainParams(latent, fxChainOf("fx", false));

    EXPECT_TRUE(plan() == before);
    EXPECT_EQ(plan().total, LATENCY);

    play();
    expectSingleSpike(render(512), IMPULSE_AT + LATENCY, 2.f);
}

//! Toggled while playing: bypassed at frame 128 and active again at 320, with the spike (frame 300)
//! inside the effect and inside the bypass line at that moment. The line is fed all the time, so the
//! spike comes out once, at F + N, whichever of the two outputs carries it.
TEST_F(Audio_DelayCompensation, BypassToggledWhilePlayingMovesNothing)
{
    m_factory->latent("fx", LATENCY);

    const samples_t spikeAt = 300;
    const Clip clip { 0.f, { { spikeAt, 1.f } } };
    const TrackId latent = addClip(clip, withFx("fx"));
    addClip(clip);
    const CompensationPlan before = plan();

    play();
    std::vector<float> out = render(128);
    //! Bypassed before the spike: the bypass line delays it exactly as the plugin would
    m_context->setFxChainParams(latent, fxChainOf("fx", false));
    out = join(out, render(320));
    //! Back on only after the spike has left the line (frame 399). A bypassed plugin is not processed,
    //! so switching it back on while audio is still in the line would drop that audio of this track
    //! (as before delay compensation); see the design, "Bypass, mute and solo"
    m_context->setFxChainParams(latent, fxChainOf("fx", true));
    out = join(out, render(192));

    expectSingleSpike(out, spikeAt + LATENCY, 2.f);
    EXPECT_TRUE(plan() == before);
}

// ---------------------------------------------------------------------------------------------
// 7: export
// ---------------------------------------------------------------------------------------------

//! Single file: a spike at score time 0 is at file frame 0, a spike one frame before the end is still
//! there, the length is unchanged, and the playback plan is the same afterwards.
TEST_F(Audio_DelayCompensation, SingleFileExportStartsAtZeroAndKeepsTheEnd)
{
    m_factory->latent("fx", LATENCY);

    const Clip clip { 0.25f, { { 0, 1.f }, { DATA_FRAMES - 1, 1.f } } };
    addClip(clip, withFx("fx"));
    addClip(clip);
    const CompensationPlan before = plan();
    ASSERT_EQ(before.total, LATENCY);

    const Exported e = exportSingle(floatWav());
    ASSERT_TRUE(e.ret);
    EXPECT_EQ(e.frames, DATA_FRAMES);
    expectSame(e.left, clipSignal(clip, DATA_FRAMES, 2.f), TOLERANCE, "single file");
    EXPECT_NEAR(e.peak, 2.f, TOLERANCE);

    EXPECT_TRUE(plan() == before);
}

//! The same with spikes only (no constant): exactly one spike at frame 0 and one at the last frame
TEST_F(Audio_DelayCompensation, SingleFileExportOfSpikesIsSilentBetween)
{
    m_factory->latent("fx", LATENCY);

    const Clip clip { 0.f, { { 0, 1.f }, { DATA_FRAMES - 1, 1.f } } };
    addClip(clip, withFx("fx"));
    addClip(clip);

    const Exported e = exportSingle(floatWav());
    ASSERT_TRUE(e.ret);
    ASSERT_EQ(e.frames, DATA_FRAMES);
    for (samples_t i = 0; i < e.frames; ++i) {
        const float want = (i == 0 || i == DATA_FRAMES - 1) ? 2.f : 0.f;
        ASSERT_NEAR(e.left[i], want, TOLERANCE) << "frame " << i;
    }
}

//! Several files: each track in a file of its own (render jobs) and both in a third (a combined file).
//! Every file starts at 0, and the two stems add up to the single file.
TEST_F(Audio_DelayCompensation, MultiFileExportStartsAtZeroAndSumsToTheSingleFile)
{
    m_factory->latent("fx", LATENCY);

    const Clip clip { 0.25f, { { 0, 1.f }, { DATA_FRAMES - 1, 1.f } } };
    const TrackId latent = addClip(clip, withFx("fx"));
    const TrackId plain = addClip(clip);
    const CompensationPlan before = plan();

    const Exported single = exportSingle(floatWav());
    ASSERT_TRUE(single.ret);

    const std::vector<Exported> files = exportFiles({ { latent }, { plain }, { latent, plain } }, floatWav());
    ASSERT_EQ(files.size(), 3u);
    for (const Exported& e : files) {
        ASSERT_TRUE(e.ret);
        ASSERT_EQ(e.frames, DATA_FRAMES);
    }

    expectSame(files[0].left, clipSignal(clip, DATA_FRAMES), TOLERANCE, "stem of the latent track");
    expectSame(files[1].left, clipSignal(clip, DATA_FRAMES), TOLERANCE, "stem of the plain track");
    expectSame(files[2].left, clipSignal(clip, DATA_FRAMES, 2.f), TOLERANCE, "combined file");
    expectSame(sum(files[0].left, files[1].left), single.left, TOLERANCE, "the stems against the single file");
    expectSame(files[2].left, single.left, TOLERANCE, "combined file against the single file");

    EXPECT_TRUE(plan() == before);
}

//! Multi-file with an aux (its effect has latency M): the stems and the combined file start at 0
TEST_F(Audio_DelayCompensation, MultiFileExportWithAuxSendsStartsAtZero)
{
    m_factory->latent("fx", LATENCY);
    m_factory->latent("auxfx", AUX_LATENCY);

    addAux(withFx("auxfx"));
    const Clip clip { 0.125f, { { 0, 1.f }, { DATA_FRAMES - 1, 1.f } } };
    const TrackId latent = addClip(clip, withSend(withFx("fx")));
    const TrackId plain = addClip(clip, withSend(TrackParams()));
    const CompensationPlan before = plan();
    ASSERT_EQ(before.total, LATENCY + AUX_LATENCY);

    const Exported single = exportSingle(floatWav());
    ASSERT_TRUE(single.ret);
    expectSame(single.left, clipSignal(clip, DATA_FRAMES, 4.f), TOLERANCE, "single file");

    const std::vector<Exported> files = exportFiles({ { latent, plain }, { latent }, { plain } }, floatWav());
    ASSERT_EQ(files.size(), 3u);
    for (const Exported& e : files) {
        ASSERT_TRUE(e.ret);
        ASSERT_EQ(e.frames, DATA_FRAMES);
    }

    // dry and wet of each track meet, so a stem is twice the clip and the combined file four times
    expectSame(files[0].left, clipSignal(clip, DATA_FRAMES, 4.f), TOLERANCE, "combined file");
    expectSame(files[1].left, clipSignal(clip, DATA_FRAMES, 2.f), TOLERANCE, "stem of the latent track");
    expectSame(files[2].left, clipSignal(clip, DATA_FRAMES, 2.f), TOLERANCE, "stem of the plain track");

    EXPECT_TRUE(plan() == before);
}

//! An export at 96 kHz from a 48 kHz session, with an effect whose latency is 2x at 96 kHz: the plan
//! must be made at the export's rate (M1). The clips are 96 kHz files, so the export plays them as they are.
TEST_F(Audio_DelayCompensation, SingleFileExportAtAnotherSampleRateStartsAtZero)
{
    m_factory->latent("fx", 2, true); // rate / 1000 * 2: 96 frames at 48 kHz, 192 at 96 kHz

    const Clip clip { 0.25f, { { 0, 1.f }, { DATA_FRAMES_96K - 1, 1.f } }, 96000 };
    addClip(clip, withFx("fx"));
    addClip(clip);
    const CompensationPlan before = plan();
    ASSERT_EQ(before.total, 96u);

    const Exported e = exportSingle(floatWav(96000));
    ASSERT_TRUE(e.ret);
    EXPECT_EQ(e.rate, 96000u);
    EXPECT_EQ(e.frames, DATA_FRAMES_96K);
    expectSame(e.left, clipSignal(clip, DATA_FRAMES_96K, 2.f), TOLERANCE, "96 kHz export");

    EXPECT_TRUE(plan() == before) << "the playback plan is the session's again";
}

TEST_F(Audio_DelayCompensation, MultiFileExportAtAnotherSampleRateStartsAtZero)
{
    m_factory->latent("fx", 2, true);

    const Clip clip { 0.25f, { { 0, 1.f }, { DATA_FRAMES_96K - 1, 1.f } }, 96000 };
    const TrackId latent = addClip(clip, withFx("fx"));
    const TrackId plain = addClip(clip);
    const CompensationPlan before = plan();

    const Exported single = exportSingle(floatWav(96000));
    ASSERT_TRUE(single.ret);

    const std::vector<Exported> files = exportFiles({ { latent }, { plain }, { latent, plain } }, floatWav(96000));
    ASSERT_EQ(files.size(), 3u);
    for (const Exported& e : files) {
        ASSERT_TRUE(e.ret);
        ASSERT_EQ(e.frames, DATA_FRAMES_96K);
    }

    expectSame(files[0].left, clipSignal(clip, DATA_FRAMES_96K), TOLERANCE, "stem of the latent track");
    expectSame(files[1].left, clipSignal(clip, DATA_FRAMES_96K), TOLERANCE, "stem of the plain track");
    expectSame(files[2].left, single.left, TOLERANCE, "combined file against the single file");
    expectSame(sum(files[0].left, files[1].left), single.left, TOLERANCE, "the stems against the single file");

    EXPECT_TRUE(plan() == before) << "the playback plan is the session's again";
}

// ---------------------------------------------------------------------------------------------
// S3 of the Fable check: an aborted export puts the plan and the spec back
// ---------------------------------------------------------------------------------------------

//! Aborts at the first progress report of the writing stage, i.e. while the export is running. Then the
//! playback plan is the session's again and the tracks (which the mixer set to the export's spec) are
//! back at the context's spec
TEST_F(Audio_DelayCompensation, AbortedSingleFileExportRestoresThePlanAndTheSpec)
{
    m_factory->latent("fx", 2, true);

    const Clip clip { 0.25f, { { 0, 1.f } }, 96000 };
    const TrackId latent = addClip(clip, withFx("fx"));
    addClip(clip);
    m_context->setDuration(5.0); // long enough: many blocks are left when the abort lands
    const CompensationPlan before = plan();
    ASSERT_EQ(before.total, 96u);

    AudioSourceNodePtr source = static_cast<IGetTrackSource&>(*m_context).trackSource(latent);
    ASSERT_TRUE(source != nullptr);

    int reports = 0;
    unsigned rateDuringExport = 0;
    m_context->saveSoundTrackProgressChanged().onReceive(this, [&](int64_t, int64_t, SaveSoundTrackStage stage) {
        if (stage != SaveSoundTrackStage::WritingSoundTrack || ++reports > 1) {
            return;
        }
        rateDuringExport = source->outputSpec().sampleRate;
        m_context->abortSavingAllSoundTracks();
    });

    io::Buffer file;
    ASSERT_TRUE(file.open(io::IODevice::ReadWrite));
    RetVal<SoundTrackResult> result;
    result.ret = make_ret(Ret::Code::UnknownError);
    m_context->saveSoundTrack(file, floatWav(96000)).onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
        result = r;
    });
    async::processMessages();

    EXPECT_EQ(rateDuringExport, 96000u) << "the abort landed while the export ran, at the export's spec";
    EXPECT_EQ(result.ret.code(), static_cast<int>(Ret::Code::Cancel)) << result.ret.toString();
    EXPECT_TRUE(plan() == before) << "the playback plan is the session's again";
    EXPECT_EQ(source->outputSpec().sampleRate, RATE);
    EXPECT_EQ(source->outputSpec().samplesPerChannel, BLOCK);
}

TEST_F(Audio_DelayCompensation, AbortedMultiFileExportRestoresThePlanAndTheSpec)
{
    m_factory->latent("fx", 2, true);

    const Clip clip { 0.25f, { { 0, 1.f } }, 96000 };
    const TrackId latent = addClip(clip, withFx("fx"));
    const TrackId plain = addClip(clip);
    m_context->setDuration(5.0);
    const CompensationPlan before = plan();
    ASSERT_EQ(before.total, 96u);

    AudioSourceNodePtr source = static_cast<IGetTrackSource&>(*m_context).trackSource(latent);
    ASSERT_TRUE(source != nullptr);

    int reports = 0;
    unsigned rateDuringExport = 0;
    m_context->saveSoundTrackProgressChanged().onReceive(this, [&](int64_t, int64_t, SaveSoundTrackStage stage) {
        if ((stage != SaveSoundTrackStage::WritingSoundTrack && stage != SaveSoundTrackStage::WritingSoundTrackFile) || ++reports > 1) {
            return;
        }
        rateDuringExport = source->outputSpec().sampleRate;
        m_context->abortSavingAllSoundTracks();
    });

    std::vector<std::unique_ptr<io::Buffer> > buffers;
    SoundTrackTargetList targets;
    for (const TrackIdList& ids : std::vector<TrackIdList> { { latent }, { plain }, { latent, plain } }) {
        buffers.push_back(std::make_unique<io::Buffer>());
        ASSERT_TRUE(buffers.back()->open(io::IODevice::ReadWrite));

        SoundTrackTarget target;
        target.trackIds = ids;
        target.dstDevice = buffers.back().get();
        targets.push_back(target);
    }

    RetVal<SoundTrackResult> result;
    result.ret = make_ret(Ret::Code::UnknownError);
    m_context->saveSoundTracks(targets, floatWav(96000), SoundTracksExportOptions {})
    .onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
        result = r;
    });
    async::processMessages();

    EXPECT_EQ(rateDuringExport, 96000u) << "the abort landed while the export ran, at the export's spec";
    EXPECT_EQ(result.ret.code(), static_cast<int>(Ret::Code::Cancel)) << result.ret.toString();
    EXPECT_TRUE(plan() == before) << "the playback plan is the session's again";
    EXPECT_EQ(source->outputSpec().sampleRate, RATE);
    EXPECT_EQ(source->outputSpec().samplesPerChannel, BLOCK);
}

// ---------------------------------------------------------------------------------------------
// 8: the playhead
// ---------------------------------------------------------------------------------------------

//! With a fixed time at which every block is heard, each anchor's presentation time is that time without
//! a latent effect, and that time plus total / rate once the plan has a latency. (ContextPlayer's own
//! timing is the fake one above, so the anchors are exact.)
TEST_F(Audio_DelayCompensation, PlayheadAnchorsIncludeTheTotalLatency)
{
    m_factory->latent("fx", LATENCY);

    m_context->playbackPositionAnchorChanged().onReceive(this, [this](const PlaybackPositionAnchor& anchor) {
        if (anchor.duration.raw() > 0.0) { // the blocks; a seek sends an immediate one
            m_anchors.push_back(anchor);
        }
    });

    const Clip clip { 0.25f, {} };
    const TrackId first = addClip(clip);
    addClip(clip);

    play();
    render(256);
    ASSERT_EQ(m_anchors.size(), 4u);
    for (const PlaybackPositionAnchor& anchor : m_anchors) {
        EXPECT_EQ(anchor.presentationTimeNs, TIMING_BASE_NS);
    }

    // A latent effect arrives on the first track while playing
    m_anchors.clear();
    m_context->setFxChainParams(first, fxChainOf("fx"));
    ASSERT_EQ(plan().total, LATENCY);

    render(256);
    ASSERT_EQ(m_anchors.size(), 4u);
    const int64_t expected = TIMING_BASE_NS + static_cast<int64_t>(static_cast<double>(LATENCY) * 1e9 / static_cast<double>(RATE));
    for (const PlaybackPositionAnchor& anchor : m_anchors) {
        EXPECT_EQ(anchor.presentationTimeNs, expected);
    }
}

// ---------------------------------------------------------------------------------------------
// 9: the zero path
// ---------------------------------------------------------------------------------------------

//! Without a latent effect the output is a plain sum of the tracks, bit for bit
TEST_F(Audio_DelayCompensation, ZeroPathPlaybackIsAPlainSum)
{
    const Clip a { 0.25f, { { 100, 1.f } } };
    const Clip b { 0.125f, { { 200, 0.5f } } };
    addClip(a);
    addClip(b);
    EXPECT_EQ(plan().total, 0u);
    EXPECT_EQ(plan().mixerLatency, 0u);

    play();
    expectBitIdentical(render(512), sum(clipSignal(a, 512), clipSignal(b, 512)), "playback");
}

TEST_F(Audio_DelayCompensation, ZeroPathExportIsAPlainSum)
{
    const Clip a { 0.25f, { { 0, 1.f }, { DATA_FRAMES - 1, 1.f } } };
    const Clip b { 0.125f, { { 10, 0.5f } } };
    const TrackId first = addClip(a);
    const TrackId second = addClip(b);

    const Exported single = exportSingle(floatWav());
    ASSERT_TRUE(single.ret);
    ASSERT_EQ(single.frames, DATA_FRAMES);
    expectBitIdentical(single.left, sum(clipSignal(a, DATA_FRAMES), clipSignal(b, DATA_FRAMES)), "single file");

    const std::vector<Exported> files = exportFiles({ { first }, { second } }, floatWav());
    ASSERT_EQ(files.size(), 2u);
    ASSERT_TRUE(files[0].ret);
    expectBitIdentical(files[0].left, clipSignal(a, DATA_FRAMES), "stem 1");
    expectBitIdentical(files[1].left, clipSignal(b, DATA_FRAMES), "stem 2");
}

// ---------------------------------------------------------------------------------------------
// 10: more tracks than MIN_TRACK_COUNT_FOR_MULTITHREADING
// ---------------------------------------------------------------------------------------------

//! Four unmuted tracks, three different latencies: the mixer takes its multi-track path, here with a
//! scheduler that runs the tasks one after the other on this thread
TEST_F(Audio_DelayCompensation, ManyTracksAreAlignedOnTheMultiTrackPath)
{
    runFourTracks();
}

//! The same on the mixer's real thread pool. (Without MUSE_THREADS_SUPPORT this is the same test again.)
//! Run it under TSan too (the design requires a TSan run of the PDC tests)
TEST_F(Audio_DelayCompensation, ManyTracksAreAlignedOnTheRealThreadPool)
{
    useRealScheduler();
    runFourTracks();
}

// ---------------------------------------------------------------------------------------------
// 11: a latent master effect
// ---------------------------------------------------------------------------------------------

//! The master's effect counts in the total, but the mixer delays nothing for it
TEST_F(Audio_DelayCompensation, LatentMasterFxIsInTheTotalButNoLine)
{
    constexpr samples_t MASTER_LATENCY = 70;
    m_factory->latent("masterfx", MASTER_LATENCY);

    const Clip clip { 0.25f, { { 0, 1.f } } };
    const TrackId a = addClip(clip);
    const TrackId b = addClip(clip);
    m_context->setFxChainParams(MASTER_TRACK_ID, fxChainOf("masterfx"));

    const CompensationPlan p = plan();
    EXPECT_EQ(p.total, MASTER_LATENCY);
    EXPECT_EQ(p.mixerLatency, 0u);
    EXPECT_EQ(p.trackMax, 0u);
    EXPECT_EQ(p.auxMax, 0u);
    EXPECT_EQ(p.dryDelay, 0u);
    EXPECT_EQ(delayOf(p.trackDelays, a), 0u);
    EXPECT_EQ(delayOf(p.trackDelays, b), 0u);

    // The whole mix is late by the master's effect and by nothing else
    play();
    expectSame(render(512), delayed(clipSignal(clip, 512, 2.f), MASTER_LATENCY), TOLERANCE, "master fx");
}

//! A single-file export still starts at 0 and keeps its end (the trim is the total)
TEST_F(Audio_DelayCompensation, LatentMasterFxExportStartsAtZero)
{
    constexpr samples_t MASTER_LATENCY = 70;
    m_factory->latent("masterfx", MASTER_LATENCY);

    const Clip clip { 0.25f, { { 0, 1.f }, { DATA_FRAMES - 1, 1.f } } };
    addClip(clip);
    addClip(clip);
    m_context->setFxChainParams(MASTER_TRACK_ID, fxChainOf("masterfx"));
    const CompensationPlan before = plan();

    const Exported e = exportSingle(floatWav());
    ASSERT_TRUE(e.ret);
    EXPECT_EQ(e.frames, DATA_FRAMES);
    expectSame(e.left, clipSignal(clip, DATA_FRAMES, 2.f), TOLERANCE, "master fx export");
    EXPECT_TRUE(plan() == before);
}

// ---------------------------------------------------------------------------------------------
// 12: a latent instrument
// ---------------------------------------------------------------------------------------------

//! An event track whose instrument reports a latency, next to a plain clip track
TEST_F(Audio_DelayCompensation, LatentInstrumentIsAlignedLikeALatentFx)
{
    LatentSettingsPtr settings = m_factory->latent("instrument", LATENCY);
    m_factory->setLatentSource(settings, IMPULSE_AT);

    mpe::PlaybackData data;
    data.setupData = mpe::PlaybackSetupData(mpe::SoundId::Accordion, mpe::SoundCategory::Keyboards);
    auto added = m_context->addTrack("synth", data, TrackParams());
    ASSERT_TRUE(added.ret) << added.ret.toString();
    const TrackId synth = added.val1;

    const TrackId plain = addClip(Clip { 0.f, { { IMPULSE_AT, 1.f } } });

    const CompensationPlan p = plan();
    EXPECT_EQ(p.trackMax, LATENCY);
    EXPECT_EQ(delayOf(p.trackDelays, synth), 0u);
    EXPECT_EQ(delayOf(p.trackDelays, plain), LATENCY);

    play();
    expectSingleSpike(render(512), IMPULSE_AT + LATENCY, 2.f);
}

// ---------------------------------------------------------------------------------------------
// 13: mute
// ---------------------------------------------------------------------------------------------

//! A muted latent track keeps trackMax: the plan does not change when it is muted or unmuted, so the
//! other track stays where it was
TEST_F(Audio_DelayCompensation, MutedLatentTrackKeepsTheMax)
{
    m_factory->latent("fx", LATENCY);

    const Clip clip { 0.f, { { IMPULSE_AT, 1.f } } };
    const TrackId latent = addClip(clip, withFx("fx"));
    const TrackId plain = addClip(clip);
    const CompensationPlan before = plan();

    setMuted(latent, true);
    EXPECT_TRUE(plan() == before);
    EXPECT_EQ(plan().trackMax, LATENCY);
    EXPECT_EQ(delayOf(plan().trackDelays, plain), LATENCY);

    play();
    // Only the plain track is heard, still late by N
    expectSingleSpike(render(512), IMPULSE_AT + LATENCY, 1.f, "muted");

    m_context->pause();
    setMuted(latent, false);
    EXPECT_TRUE(plan() == before);
}

// ---------------------------------------------------------------------------------------------
// 14: seek, pause, resume
// ---------------------------------------------------------------------------------------------

//! Pause: the lines drain, the last N frames before the pause come out after it. Spike at 300; the pause is
//! at 320, with the spike in the effect and in the other track's line
TEST_F(Audio_DelayCompensation, PauseKeepsTheTail)
{
    m_factory->latent("fx", LATENCY);

    const samples_t spikeAt = 300;
    const Clip clip { 0.f, { { spikeAt, 1.f } } };
    addClip(clip, withFx("fx"));
    addClip(clip);

    play();
    std::vector<float> out = render(320);
    m_context->pause();
    out = join(out, render(320));

    expectSingleSpike(out, spikeAt + LATENCY, 2.f);
}

//! Resume does not clear either: pause and resume at once, the spike still comes out once at F + N
TEST_F(Audio_DelayCompensation, ResumeKeepsTheTail)
{
    m_factory->latent("fx", LATENCY);

    const samples_t spikeAt = 300;
    const Clip clip { 0.f, { { spikeAt, 1.f } } };
    addClip(clip, withFx("fx"));
    addClip(clip);

    play();
    std::vector<float> out = render(320);
    m_context->pause();
    m_context->resume();
    out = join(out, render(320));

    expectSingleSpike(out, spikeAt + LATENCY, 2.f);
}

//! Seek clears the lines: what was in the plain track's line when the position jumped does not play. The
//! latent track has no signal, so only its line-delayed partner has frames in flight. (The effect's own
//! frames are not the context's to clear, so the test keeps them out.)
TEST_F(Audio_DelayCompensation, SeekClearsTheLines)
{
    m_factory->latent("fx", LATENCY);

    addClip(Clip(), withFx("fx")); // silent, but it sets the max
    addClip(Clip { 0.f, { { 300, 1.f } } });

    play();
    const std::vector<float> before = render(320); // the spike is in the plain track's line now
    m_context->seek(1.0);
    const std::vector<float> after = render(320);

    expectSilence(before, "before the seek"); // nothing has come out yet
    expectSilence(after, "after the seek");   // and nothing does
}

//! The same set-up with a pause instead of a seek: the spike does come out (the control for the test above)
TEST_F(Audio_DelayCompensation, PauseInsteadOfSeekPlaysTheLine)
{
    m_factory->latent("fx", LATENCY);

    addClip(Clip(), withFx("fx"));
    addClip(Clip { 0.f, { { 300, 1.f } } });

    play();
    std::vector<float> out = render(320);
    m_context->pause();
    out = join(out, render(320));

    expectSingleSpike(out, 300 + LATENCY, 1.f);
}

// ---------------------------------------------------------------------------------------------
// 15: idle preview
// ---------------------------------------------------------------------------------------------

//! The effect's track asks to be processed while idle (like a note preview does), so the idle filter holds
//! only that track. The other track is left out of the filter, but its line must still drain
TEST_F(Audio_DelayCompensation, IdleFilterStillDrainsTheLineOfALeftOutTrack)
{
    m_factory->latent("fx", LATENCY);

    addClip(Clip(), withFx("fx"));
    addClip(Clip { 0.f, { { 300, 1.f } } });

    // The chain tells the context; the context sets the mixer's idle filter to this track
    LatentFxPtr fx = m_factory->fx("fx");
    ASSERT_TRUE(fx != nullptr);
    fx->setProcessDuringSilence(true);

    play();
    std::vector<float> out = render(320);
    m_context->pause(); // idle: only the first track is processed
    out = join(out, render(320));

    expectSingleSpike(out, 300 + LATENCY, 1.f);
}

// ---------------------------------------------------------------------------------------------
// S1 of the Fable check: a line that stops being processed starts clean when its delay is raised
// ---------------------------------------------------------------------------------------------

namespace {
//! A clip of spikes every 50 frames: whatever a line holds is easy to tell from silence
Clip spikeTrain()
{
    Clip clip;
    for (samples_t f = 10; f < RATE / 4; f += 50) {
        clip.spikes.emplace_back(f, 1.f);
    }
    return clip;
}

constexpr samples_t RAISED_LATENCY = 300;
}

//! The zero path: the latent effect is removed (every plan delay goes to 0), the other track's line stops
//! being processed, and a latent effect with a larger latency is added again. The new delay of the line
//! must not bring back the spikes that were in it before: its first RAISED_LATENCY frames are silent
TEST_F(Audio_DelayCompensation, ZeroPathThenARaisedDelayDoesNotReplayOldAudio)
{
    m_factory->latent("fx", LATENCY);
    m_factory->latent("fx2", RAISED_LATENCY);

    const TrackId latent = addClip(Clip(), withFx("fx"));
    addClip(spikeTrain());
    EXPECT_EQ(plan().total, LATENCY);

    play();
    const std::vector<float> before = render(1024); // the spikes pass through the other track's line
    EXPECT_GT(*std::max_element(before.begin(), before.end()), 0.5f);

    m_context->setFxChainParams(latent, AudioFxChain());
    EXPECT_EQ(plan().total, 0u);
    const std::vector<float> plain = render(2048); // the crossfade ends, the line drains: the zero path
    EXPECT_GT(*std::max_element(plain.begin() + 1024, plain.end()), 0.5f);

    m_context->setFxChainParams(latent, fxChainOf("fx2"));
    EXPECT_EQ(plan().trackMax, RAISED_LATENCY);

    const std::vector<float> out = render(1024);
    expectSilence(std::vector<float>(out.begin(), out.begin() + RAISED_LATENCY), "the new delay's first frames");
    EXPECT_GT(*std::max_element(out.begin() + RAISED_LATENCY, out.end()), 0.5f); // then the spikes arrive
}

//! The idle filter: the other track is left out while paused (its line drains, then it is skipped), the
//! latency is raised while paused, and playing resumes: the line starts clean
TEST_F(Audio_DelayCompensation, IdleFilterThenARaisedDelayDoesNotReplayOldAudio)
{
    LatentSettingsPtr settings = m_factory->latent("fx", LATENCY);

    addClip(Clip(), withFx("fx"));
    addClip(spikeTrain());

    LatentFxPtr fx = m_factory->fx("fx");
    ASSERT_TRUE(fx != nullptr);
    fx->setProcessDuringSilence(true); // idle: only the first track is processed

    play();
    const std::vector<float> before = render(1024);
    EXPECT_GT(*std::max_element(before.begin(), before.end()), 0.5f);

    m_context->pause();
    //! The spikes still in the line (LATENCY frames) come out; after that the track is left out and silent
    const std::vector<float> paused = render(1024);
    expectSilence(std::vector<float>(paused.begin() + 2 * BLOCK, paused.end()), "paused: the track is left out");

    settings->requested = RAISED_LATENCY;
    m_context->pollLatencyChanges();
    EXPECT_EQ(plan().trackMax, RAISED_LATENCY);

    m_context->resume();
    const std::vector<float> out = render(1024);
    expectSilence(std::vector<float>(out.begin(), out.begin() + RAISED_LATENCY), "the new delay's first frames");
    EXPECT_GT(*std::max_element(out.begin() + RAISED_LATENCY, out.end()), 0.5f);
}

//! A bypass line whose effect has no latency any more (it is not fed), the effect is bypassed, and then
//! its latency is raised: the line, now delaying the bypassed signal, starts clean
TEST_F(Audio_DelayCompensation, BypassLineThenARaisedLatencyDoesNotReplayOldAudio)
{
    LatentSettingsPtr settings = m_factory->latent("fx", LATENCY);

    const TrackId latent = addClip(spikeTrain(), withFx("fx"));
    addClip(Clip());

    play();
    const std::vector<float> before = render(1024); // the bypass line is fed with the spikes
    EXPECT_GT(*std::max_element(before.begin(), before.end()), 0.5f);

    settings->requested = 0;
    m_context->pollLatencyChanges();
    EXPECT_EQ(plan().total, 0u);
    const std::vector<float> plain = render(2048); // the line drains and is not fed any more
    EXPECT_GT(*std::max_element(plain.begin() + 1024, plain.end()), 0.5f);

    m_context->setFxChainParams(latent, fxChainOf("fx", false));
    settings->requested = RAISED_LATENCY;
    m_context->pollLatencyChanges();
    EXPECT_EQ(plan().total, RAISED_LATENCY);

    const std::vector<float> out = render(1024);
    expectSilence(std::vector<float>(out.begin(), out.begin() + RAISED_LATENCY), "the new delay's first frames");
    EXPECT_GT(*std::max_element(out.begin() + RAISED_LATENCY, out.end()), 0.5f);
}

// ---------------------------------------------------------------------------------------------
// 16: the cap
// ---------------------------------------------------------------------------------------------

//! A latency above one second at the session's rate is compensated up to the cap and flagged
TEST_F(Audio_DelayCompensation, LatencyAboveOneSecondIsCapped)
{
    m_factory->latent("fx", RATE + 1000);

    addClip(Clip { 0.f, { { IMPULSE_AT, 1.f } } }, withFx("fx"));
    addClip(Clip { 0.f, { { IMPULSE_AT, 1.f } } });

    const CompensationPlan p = plan();
    EXPECT_TRUE(p.capped);
    EXPECT_EQ(p.trackMax, RATE);
}

//! Just under the cap is not flagged
TEST_F(Audio_DelayCompensation, LatencyUnderOneSecondIsNotCapped)
{
    m_factory->latent("fx", RATE - 1);

    addClip(Clip { 0.f, { { IMPULSE_AT, 1.f } } }, withFx("fx"));
    addClip(Clip { 0.f, { { IMPULSE_AT, 1.f } } });

    EXPECT_FALSE(plan().capped);
    EXPECT_EQ(plan().trackMax, RATE - 1);
}
