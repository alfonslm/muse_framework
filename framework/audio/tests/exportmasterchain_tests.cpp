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

//! FontDaw (FD-218): does the audio export go through the master's effects and fader?
//!
//! A real AudioContext with one audio clip track (a constant 0.5 in both channels) is exported to
//! a 32-bit float WAV, through the single-file path (saveSoundTrack) and the multi-file path
//! (saveSoundTracks). The file is decoded and the level it settles at is compared with the level
//! the master fader or effect should give.
//!
//! The single-file export renders through the master chain (FD-218, for 0.1.2). The multi-file
//! export does not yet: its tests are named DISABLED_*, so the suite stays green until it does
//! (decided for main after 0.1.2, with an export option "Through the master", see FD-218). Run them
//! with --gtest_also_run_disabled_tests to see the failure; that work removes the prefix.

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "global/async/processevents.h"
#include "global/io/buffer.h"

#include "audio/common/audiosanitizer.h"
#include "audio/common/audiotypes.h"
#include "audio/engine/iaudioengineconfiguration.h"
#include "audio/engine/ifxprocessor.h"
#include "audio/engine/internal/audiocontext.h"
#include "audio/engine/internal/iaudiofactory.h"
#include "audio/engine/internal/iexecoperation.h"
#include "audio/engine/internal/codecs/audiodecoder.h"
#include "audio/engine/internal/nodes/eventaudionode.h"
#include "audio/engine/internal/nodes/fxchain.h"

#include "mocks/rpcchannelmock.h"
#include "wavtestutils.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;

namespace {
constexpr sample_rate_t SAMPLE_RATE = 48000;
constexpr float SOURCE_LEVEL = 0.5f;
constexpr float MASTER_FX_GAIN = 0.5f; // what the test master effect does: -6 dB
const secs_t DURATION = 0.1;

//! A master effect with a known result: it multiplies by MASTER_FX_GAIN
class HalfGainFx : public IFxProcessor
{
public:
    explicit HalfGainFx(const AudioFxParams& params)
        : m_params(params) {}

    AudioFxType type() const override { return AudioFxType::MuseFx; }
    std::string name() const override { return "HalfGainFx"; }
    const AudioFxParams& params() const override { return m_params; }
    async::Channel<AudioFxParams> paramsChanged() const override { return m_paramsChanged; }
    void setOutputSpec(const OutputSpec&) override {}
    bool active() const override { return m_params.active; }
    void setActive(bool active) override { m_params.active = active; }
    void setMode(const ProcessMode) override {}
    bool shouldProcessDuringSilence() const override { return false; }

    void process(float* buffer, samples_t sampleCount, samples_t) override
    {
        // sampleCount is per channel; the test runs in stereo
        for (samples_t i = 0; i < sampleCount * 2; ++i) {
            buffer[i] *= MASTER_FX_GAIN;
        }
    }

private:
    AudioFxParams m_params;
    async::Channel<AudioFxParams> m_paramsChanged;
};

//! Whether the export copies of SlowLoadingFx are loaded (a VST copy loads on the main thread, later)
bool s_slowCopiesReady = true;

//! An aux effect whose export copy is not ready until the test says so; it does nothing to the audio
class SlowLoadingFx : public IFxProcessor
{
public:
    SlowLoadingFx(const AudioFxParams& params, bool isExportCopy)
        : m_params(params), m_isExportCopy(isExportCopy) {}

    AudioFxType type() const override { return AudioFxType::MuseFx; }
    std::string name() const override { return "SlowLoadingFx"; }
    const AudioFxParams& params() const override { return m_params; }
    async::Channel<AudioFxParams> paramsChanged() const override { return m_paramsChanged; }
    void setOutputSpec(const OutputSpec&) override {}
    bool active() const override { return m_params.active; }
    void setActive(bool active) override { m_params.active = active; }
    void setMode(const ProcessMode) override {}
    bool shouldProcessDuringSilence() const override { return false; }
    bool isReady() const override { return !m_isExportCopy || s_slowCopiesReady; }
    void process(float*, samples_t, samples_t) override {}

private:
    AudioFxParams m_params;
    async::Channel<AudioFxParams> m_paramsChanged;
    bool m_isExportCopy = false;
};

//! What PositionFx was told for each block it processed, by every instance of it (the multi-file export
//! renders on worker threads)
struct SeenPosition {
    const void* instance = nullptr;
    std::thread::id thread;
    double playheadSecs = -1.0; // the playhead given with setPlayheadPosition()
    samples_t blockPosition = 0; // the position given to process()
    MusicalPosition music;
};
std::mutex s_seenPositionsMutex;
std::vector<SeenPosition> s_seenPositions;
samples_t s_positionFxLatency = 0; // reported, not done: the test looks at positions only
std::chrono::microseconds s_positionFxTime { 0 }; // how long it takes for a block

void addSeenPosition(const void* instance, const PlayheadPositionPtr& playhead, samples_t blockPosition)
{
    SeenPosition seen;
    seen.instance = instance;
    seen.thread = std::this_thread::get_id();
    seen.playheadSecs = playhead ? playhead->currentPosition().time().raw() : -1.0;
    seen.blockPosition = blockPosition;
    if (playhead) {
        seen.music = playhead->musicalPosition(playhead->currentPosition()); // as VstFxProcessor asks
    }
    std::lock_guard lock(s_seenPositionsMutex);
    s_seenPositions.push_back(seen);
}

//! FontDaw (FD-221): writes down where it is told to be; it does nothing to the audio
class PositionFx : public IFxProcessor
{
public:
    explicit PositionFx(const AudioFxParams& params)
        : m_params(params) {}

    AudioFxType type() const override { return AudioFxType::MuseFx; }
    std::string name() const override { return "PositionFx"; }
    const AudioFxParams& params() const override { return m_params; }
    async::Channel<AudioFxParams> paramsChanged() const override { return m_paramsChanged; }
    void setOutputSpec(const OutputSpec&) override {}
    bool active() const override { return m_params.active; }
    void setActive(bool active) override { m_params.active = active; }
    void setMode(const ProcessMode) override {}
    bool shouldProcessDuringSilence() const override { return false; }
    void setPlayheadPosition(PlayheadPositionPtr playhead) override { m_playhead = playhead; }
    samples_t latencySamples() const override { return s_positionFxLatency; }

    void process(float*, samples_t, samples_t playbackPosition) override
    {
        addSeenPosition(this, m_playhead, playbackPosition);
        std::this_thread::sleep_for(s_positionFxTime);
    }

private:
    AudioFxParams m_params;
    async::Channel<AudioFxParams> m_paramsChanged;
    PlayheadPositionPtr m_playhead;
};

//! FontDaw (FD-221): an instrument that sounds at SOURCE_LEVEL all the time and writes down where it is told to be
class PositionSynth : public synth::ISynthesizer
{
public:
    explicit PositionSynth(const AudioInputParams& params)
        : m_params(params) {}

    std::string name() const override { return "PositionSynth"; }
    AudioSourceType type() const override { return AudioSourceType::Vsti; }
    bool isValid() const override { return true; }
    void setMode(const ProcessMode mode) override { m_mode = mode; }
    ProcessMode mode() const override { return m_mode; }
    void setOutputSpec(const OutputSpec&) override {}
    void setup(const mpe::PlaybackData& playbackData) override { m_playbackData = playbackData; }
    const mpe::PlaybackData& playbackData() const override { return m_playbackData; }
    const AudioInputParams& params() const override { return m_params; }
    async::Channel<AudioInputParams> paramsChanged() const override { return m_paramsChanged; }
    TimePosition playbackPosition() const override { return m_position; }
    void setPlaybackPosition(const TimePosition& position) override { m_position = position; }
    void setPlayheadPosition(PlayheadPositionPtr playhead) override { m_playhead = playhead; }
    void prepareToPlay() override {}
    bool readyToPlay() const override { return true; }
    async::Notification readyToPlayChanged() const override { return m_readyToPlayChanged; }
    void flushSound() override {}
    bool hasPendingChunks() const override { return false; }
    void processInput() override {}
    InputProcessingProgress inputProcessingProgress() const override { return {}; }
    void clearCache() override {}

    samples_t process(float* buffer, samples_t samplesPerChannel) override
    {
        addSeenPosition(this, m_playhead, 0);
        std::fill(buffer, buffer + samplesPerChannel * 2, SOURCE_LEVEL);
        return samplesPerChannel;
    }

private:
    AudioInputParams m_params;
    async::Channel<AudioInputParams> m_paramsChanged;
    async::Notification m_readyToPlayChanged;
    mpe::PlaybackData m_playbackData;
    ProcessMode m_mode = ProcessMode::Undefined;
    TimePosition m_position;
    PlayheadPositionPtr m_playhead;
};

//! Only what AudioContext needs for clip tracks, one instrument and effects; the master's effect is HalfGainFx
class FakeAudioFactory : public IAudioFactory
{
public:
    AudioResourceMetaList availableInputResources() const override { return {}; }
    SoundPresetList availableSoundPresets(const AudioResourceMeta&) const override { return {}; }
    AudioResourceMetaList availableOutputResources() const override { return {}; }

    RetVal<synth::ISynthesizerPtr> makeSynth(const TrackId, const AudioInputParams& params, const PlaybackSetupData&) const override
    {
        return RetVal<synth::ISynthesizerPtr>::make_ok(std::make_shared<PositionSynth>(params));
    }

    RetVal<synth::ISynthesizerPtr> makeDefaultSynth(const TrackId) const override
    {
        return RetVal<synth::ISynthesizerPtr>::make_ret(Ret::Code::NotSupported);
    }

    void clearSynthSources() override {}

    RetVal<AudioSourceNodePtr> makeEventSource(const TrackId trackId, const mpe::PlaybackData& data, const AudioInputParams& params,
                                               const std::function<void()> onOffStreamReceived) const override
    {
        auto source = std::make_shared<EventAudioNode>(trackId, data, onOffStreamReceived);
        source->setOutputSpec(OutputSpec { SAMPLE_RATE, 512, 2 });
        source->applyInputParams(params);
        return RetVal<AudioSourceNodePtr>::make_ok(source);
    }

    FxChainPtr makeMasterFxChain(const AudioFxChain& fxChain) const override
    {
        return makeTrackFxChain(MASTER_TRACK_ID, fxChain);
    }

    FxChainPtr makeTrackFxChain(const TrackId trackId, const AudioFxChain& fxChain) const override
    {
        std::vector<IFxProcessorPtr> fxList;
        for (const auto& fx : fxChain) {
            if (fx.second.resourceMeta.id == "SlowLoadingFx") {
                fxList.push_back(std::make_shared<SlowLoadingFx>(fx.second, false));
            } else if (fx.second.resourceMeta.id == "PositionFx") {
                fxList.push_back(std::make_shared<PositionFx>(fx.second));
            } else if (trackId <= MASTER_TRACK_ID) { // FontDaw (FD-349 shared-master-fx): masterFxTrackId()
                fxList.push_back(std::make_shared<HalfGainFx>(fx.second));
            }
        }

        FxChainPtr chain = std::make_shared<FxChain>();
        chain->setFxList(fxList);
        chain->setFxChainSpec(fxChain);
        return chain;
    }

    FxChainPtr makeFxChainCopy(const TrackId copyId, const AudioFxChain& fxChain) const override
    {
        //! NOTE The copies of SlowLoadingFx's chain (an aux's, in the multi-file export) load late
        std::vector<IFxProcessorPtr> fxList;
        for (const auto& fx : fxChain) {
            if (fx.second.resourceMeta.id == "SlowLoadingFx") {
                fxList.push_back(std::make_shared<SlowLoadingFx>(fx.second, true));
            }
        }
        if (fxList.empty()) {
            return makeTrackFxChain(copyId, fxChain);
        }

        FxChainPtr chain = std::make_shared<FxChain>();
        chain->setFxList(fxList);
        chain->setFxChainSpec(fxChain);
        return chain;
    }

    void releaseFxChainCopy(const TrackId, const AudioFxChain&) const override {}
    void clearAllFx() override {}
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

AudioFxChain masterFxChain()
{
    AudioFxParams fx;
    fx.resourceMeta.id = "HalfGainFx";
    fx.resourceMeta.type = resourceTypeName(AudioResourceType::NativeEffect);
    fx.chainOrder = 0;
    fx.active = true;
    return { { 0, fx } };
}

SoundTrackFormat floatWav()
{
    SoundTrackFormat format;
    format.type = SoundTrackType::WAV;
    format.outputSpec.sampleRate = SAMPLE_RATE;
    format.outputSpec.audioChannelCount = 2;
    format.outputSpec.samplesPerChannel = 512;
    format.sampleFormat = AudioSampleFormat::Float32;
    return format;
}

//! What an export wrote, read back from the file, and the peak the export reported
struct Exported {
    //! The level the file settles at: the last sample. Faders move smoothly to a new value
    //! (AutomationControlNode), so the first samples after a change still have the old gain
    float level = -1.f;
    //! The largest absolute sample in the file
    float peak = -1.f;
    //! The peak the export reported for the clip warning (#438)
    float reported = -1.f;
};

Exported readBack(io::Buffer& file, const RetVal<SoundTrackResult>& result)
{
    Exported e;
    EXPECT_TRUE(result.ret) << result.ret.toString();
    e.reported = result.val.peaks.empty() ? -1.f : result.val.peaks.front();

    const ByteArray& data = file.data();
    RetVal<codec::IAudioDecoderPtr> decoder = codec::makeDecoder(data.constData(), data.size());
    EXPECT_TRUE(decoder.ret) << decoder.ret.toString();
    if (!decoder.ret) {
        return e;
    }

    RetVal<codec::PcmAudio> audio = codec::decodeAll(*decoder.val);
    EXPECT_TRUE(audio.ret) << audio.ret.toString();
    EXPECT_FALSE(audio.val.samples.empty());
    if (audio.val.samples.empty()) {
        return e;
    }

    e.level = std::abs(audio.val.samples.back());
    e.peak = 0.f;
    for (float s : audio.val.samples) {
        e.peak = std::max(e.peak, std::abs(s));
    }
    return e;
}

float dbToGain(float db)
{
    return std::pow(10.f, db / 20.f);
}
}

class Audio_ExportMasterChainTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_rpcChannel = std::make_shared<::testing::NiceMock<rpc::RpcChannelMock> >();
        modularity::globalIoc()->registerExport<rpc::IRpcChannel>("utests", m_rpcChannel);
        modularity::globalIoc()->registerExport<IAudioFactory>("utests", std::make_shared<FakeAudioFactory>());
        modularity::globalIoc()->registerExport<IAudioEngineConfiguration>("utests", std::make_shared<FakeEngineConfiguration>());

        s_slowCopiesReady = true;

        //! NOTE The engine runs every command it receives as an operation; the test's calls are such commands
        AudioSanitizer::setOperationType(OperationType::QuickOperation);

        m_context = std::make_shared<AudioContext>(0, &m_execOperation);
        ASSERT_TRUE(m_context->init());
        m_context->setOutputSpec(OutputSpec { SAMPLE_RATE, 512, 2 });

        // One second of a constant SOURCE_LEVEL in both channels; the export renders DURATION of it
        const std::vector<double> samples(SAMPLE_RATE * 2, SOURCE_LEVEL);
        const std::vector<uint8_t> wav = tests::makeWav(SAMPLE_RATE, 2, 32, true, samples);
        io::Buffer wavDevice(wav.data(), wav.size());
        ASSERT_TRUE(wavDevice.open(io::IODevice::ReadOnly));

        auto added = m_context->addTrack("clip", &wavDevice, TrackParams {});
        ASSERT_TRUE(added.ret) << added.ret.toString();
        m_trackId = added.val1;

        m_context->setDuration(DURATION);
    }

    void TearDown() override
    {
        m_context->deinit();
        m_context.reset();
        AudioSanitizer::setOperationType(OperationType::Undefined);

        modularity::globalIoc()->unregister<IAudioEngineConfiguration>("utests");
        modularity::globalIoc()->unregister<IAudioFactory>("utests");
        modularity::globalIoc()->unregister<rpc::IRpcChannel>("utests");
    }

    void setVolume(TrackId trackId, float db)
    {
        ControlParams control = m_context->params(trackId).val.control;
        control.volume = volume_db_t::make(db);
        m_context->setControlParams(trackId, control);
    }

    //! The file the single-file export writes
    Exported exportSingleFile()
    {
        io::Buffer file;
        EXPECT_TRUE(file.open(io::IODevice::ReadWrite));

        RetVal<SoundTrackResult> result;
        result.ret = make_ret(Ret::Code::UnknownError);
        m_context->saveSoundTrack(file, floatWav()).onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
            result = r;
        });
        async::processMessages();

        return readBack(file, result);
    }

    //! The same for the multi-file export, with one file holding the one track
    Exported exportMultiFile()
    {
        io::Buffer file;
        EXPECT_TRUE(file.open(io::IODevice::ReadWrite));

        SoundTrackTarget target;
        target.trackIds = { m_trackId };
        target.dstDevice = &file;

        RetVal<SoundTrackResult> result;
        result.ret = make_ret(Ret::Code::UnknownError);
        m_context->saveSoundTracks({ target }, floatWav(), SoundTracksExportOptions {})
        .onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) {
            result = r;
        });
        async::processMessages();

        return readBack(file, result);
    }

    std::shared_ptr<rpc::RpcChannelMock> m_rpcChannel;
    ImmediateExecOperation m_execOperation;
    std::shared_ptr<AudioContext> m_context;
    TrackId m_trackId = INVALID_TRACK_ID;
};

//! The harness itself: a track's fader is in both exports, and the reported peak is the file's
TEST_F(Audio_ExportMasterChainTests, TrackFaderIsInTheExport)
{
    const Exported single = exportSingleFile();
    const Exported multi = exportMultiFile();
    EXPECT_NEAR(single.level, SOURCE_LEVEL, 1e-4f);
    EXPECT_NEAR(multi.level, SOURCE_LEVEL, 1e-4f);
    EXPECT_NEAR(single.reported, single.peak, 1e-6f);
    EXPECT_NEAR(multi.reported, multi.peak, 1e-6f);

    setVolume(m_trackId, -12.f);

    EXPECT_NEAR(exportSingleFile().level, SOURCE_LEVEL * dbToGain(-12.f), 1e-4f);
    EXPECT_NEAR(exportMultiFile().level, SOURCE_LEVEL * dbToGain(-12.f), 1e-4f);
}

//! The master fader at -12 dB lowers the export by 12 dB
TEST_F(Audio_ExportMasterChainTests, SingleFileExportAppliesTheMasterFader)
{
    setVolume(MASTER_TRACK_ID, -12.f);
    EXPECT_NEAR(exportSingleFile().level, SOURCE_LEVEL * dbToGain(-12.f), 1e-4f);
}

//! FD-218: not yet, the multi-file export has no master stage (main, after 0.1.2)
TEST_F(Audio_ExportMasterChainTests, DISABLED_MultiFileExportAppliesTheMasterFader)
{
    setVolume(MASTER_TRACK_ID, -12.f);
    EXPECT_NEAR(exportMultiFile().level, SOURCE_LEVEL * dbToGain(-12.f), 1e-4f);
}

//! A master effect is in the export, and the clip warning's peak is measured after it.
//! (The test effect is an instant gain, so the file's peak is a clean check of the reported one.)
TEST_F(Audio_ExportMasterChainTests, SingleFileExportAppliesTheMasterEffects)
{
    m_context->setFxChainParams(MASTER_TRACK_ID, masterFxChain());

    const Exported e = exportSingleFile();
    EXPECT_NEAR(e.level, SOURCE_LEVEL * MASTER_FX_GAIN, 1e-4f);
    EXPECT_NEAR(e.peak, SOURCE_LEVEL * MASTER_FX_GAIN, 1e-4f);
    EXPECT_NEAR(e.reported, e.peak, 1e-6f);
}

//! FD-218: not yet, the multi-file export has no master stage (main, after 0.1.2)
TEST_F(Audio_ExportMasterChainTests, DISABLED_MultiFileExportAppliesTheMasterEffects)
{
    m_context->setFxChainParams(MASTER_TRACK_ID, masterFxChain());

    const Exported e = exportMultiFile();
    EXPECT_NEAR(e.level, SOURCE_LEVEL * MASTER_FX_GAIN, 1e-4f);
    EXPECT_NEAR(e.peak, SOURCE_LEVEL * MASTER_FX_GAIN, 1e-4f);
    EXPECT_NEAR(e.reported, e.peak, 1e-6f);
}

//! Mastering mode's 0 dBFS clamp stays out of the export (FD-216): float headroom is kept, and the
//! clip warning sees it. Passes today and must keep passing after the fix.
TEST_F(Audio_ExportMasterChainTests, MasteringClampIsNotInTheExport)
{
    setVolume(m_trackId, 12.f); // 0.5 at +12 dB is about 2.0: above full scale

    ControlParams master = m_context->params(MASTER_TRACK_ID).val.control;
    master.clipAtFullScale = true;
    m_context->setControlParams(MASTER_TRACK_ID, master);

    const Exported single = exportSingleFile();
    const Exported multi = exportMultiFile();
    EXPECT_NEAR(single.level, SOURCE_LEVEL * dbToGain(12.f), 1e-3f);
    EXPECT_NEAR(multi.level, SOURCE_LEVEL * dbToGain(12.f), 1e-3f);
    EXPECT_GT(single.reported, 1.f);
    EXPECT_GT(multi.reported, 1.f);
}

//! FontDaw: the multi-file export waits on the engine thread until the copies of the aux effects are
//! loaded (AudioContext::prepareExportAuxCopies, polled with async::Async::call since upstream's Timer
//! runs on the main thread only). Not covered here: the 60 s timeout, which is not injectable.
class Audio_ExportAuxCopiesWaitTests : public Audio_ExportMasterChainTests
{
protected:
    //! An aux with SlowLoadingFx, and the track sending to it
    void addSlowAux()
    {
        AudioFxParams fx;
        fx.resourceMeta.id = "SlowLoadingFx";
        fx.resourceMeta.type = resourceTypeName(AudioResourceType::NativeEffect);
        fx.chainOrder = 0;
        fx.active = true;

        TrackParams params;
        params.fxChain = { { 0, fx } };
        auto added = m_context->addAuxTrack("aux", params);
        ASSERT_TRUE(added.ret) << added.ret.toString();

        AuxSendParams send;
        send.active = true;
        send.signalAmount = 0.5f;
        m_context->setAuxSendsParams(m_trackId, { send });
    }

    void startMultiFileExport()
    {
        ASSERT_TRUE(m_file.open(io::IODevice::ReadWrite));

        SoundTrackTarget target;
        target.trackIds = { m_trackId };
        target.dstDevice = &m_file;

        m_result.ret = make_ret(Ret::Code::UnknownError);
        m_context->saveSoundTracks({ target }, floatWav(), SoundTracksExportOptions {})
        .onResolve(nullptr, [this](const RetVal<SoundTrackResult>& r) {
            m_result = r;
            m_done = true;
        });
    }

    //! Runs this thread's queued calls `times` times (each run of the poll queues the next one)
    void process(int times)
    {
        for (int i = 0; i < times && !m_done; ++i) {
            async::processMessages();
        }
    }

    io::Buffer m_file;
    RetVal<SoundTrackResult> m_result;
    bool m_done = false;
};

TEST_F(Audio_ExportAuxCopiesWaitTests, WaitsUntilTheCopiesAreLoaded)
{
    addSlowAux();
    s_slowCopiesReady = false;

    startMultiFileExport();
    process(20);
    EXPECT_FALSE(m_done) << "the export started before the aux copies were loaded: " << m_result.ret.toString();

    s_slowCopiesReady = true;
    process(20);
    ASSERT_TRUE(m_done);
    EXPECT_TRUE(m_result.ret) << m_result.ret.toString();
    EXPECT_GT(m_file.data().size(), 0u);
}

TEST_F(Audio_ExportAuxCopiesWaitTests, CancelWhileWaiting)
{
    addSlowAux();
    s_slowCopiesReady = false;

    startMultiFileExport();
    process(5);
    ASSERT_FALSE(m_done);

    m_context->abortSavingAllSoundTracks();
    process(5);
    ASSERT_TRUE(m_done);
    EXPECT_EQ(m_result.ret.code(), static_cast<int>(Ret::Code::Cancel));

    //! The wait stopped: later runs complete nothing again
    s_slowCopiesReady = true;
    m_done = false;
    process(5);
    EXPECT_FALSE(m_done);
}

TEST_F(Audio_ExportAuxCopiesWaitTests, ReadyAtOnceNeedsNoWait)
{
    addSlowAux();

    startMultiFileExport();
    process(2);
    ASSERT_TRUE(m_done);
    EXPECT_TRUE(m_result.ret) << m_result.ret.toString();
}

//! FontDaw (FD-221): what reads the playhead during an export: fader and pan automation, and effects.
//! The track plays a constant level for one second, so the level in the file is the automation's.
class Audio_ExportAutomationTests : public Audio_ExportMasterChainTests
{
protected:
    static constexpr double LENGTH = 1.0;
    static constexpr double POINTS[] = { 0.1, 0.3, 0.5, 0.7, 0.9 };
    //! A fader follows its automation with a delay of up to 1024 frames and one block
    static constexpr double LAG = (1024 + 512) / double(SAMPLE_RATE);
    static constexpr float DB_PER_SEC = 60.f;

    struct Stereo {
        std::vector<float> samples;

        float db(double secs, size_t channel) const
        {
            const size_t index = static_cast<size_t>(secs * SAMPLE_RATE) * 2 + channel;
            return index < samples.size() ? 20.f * std::log10(std::max(std::abs(samples[index]) / SOURCE_LEVEL, 1e-6f)) : NAN;
        }
    };

    void SetUp() override
    {
        Audio_ExportMasterChainTests::SetUp();
        m_context->setDuration(LENGTH);
        s_seenPositions.clear();
        s_positionFxLatency = 0;
        s_positionFxTime = {};
    }

    void TearDown() override
    {
        s_positionFxLatency = 0;
        s_positionFxTime = {};
        Audio_ExportMasterChainTests::TearDown();
    }

    //! Another track like the first one
    TrackId addTone()
    {
        const std::vector<double> samples(SAMPLE_RATE * 2, SOURCE_LEVEL);
        const std::vector<uint8_t> wav = tests::makeWav(SAMPLE_RATE, 2, 32, true, samples);
        io::Buffer wavDevice(wav.data(), wav.size());
        EXPECT_TRUE(wavDevice.open(io::IODevice::ReadOnly));
        auto added = m_context->addTrack("clip", &wavDevice, TrackParams {});
        EXPECT_TRUE(added.ret) << added.ret.toString();
        return added.val1;
    }

    //! A track with PositionSynth and one note; the synth sounds from the first block on that it is asked for
    TrackId addInstrument(double noteSecs)
    {
        const mpe::timestamp_t start = static_cast<mpe::timestamp_t>(std::llround(noteSecs * 1e6));
        mpe::ArrangementContext arrangement;
        arrangement.nominalTimestamp = arrangement.actualTimestamp = start;
        arrangement.nominalDuration = arrangement.actualDuration = 100000;

        mpe::PlaybackData data;
        data.setupData = mpe::PlaybackSetupData(mpe::SoundId::Piano, mpe::SoundCategory::Keyboards);
        data.originEvents[start].emplace_back(mpe::NoteEvent(std::move(arrangement), mpe::PitchContext(), mpe::ExpressionContext()));

        TrackParams params;
        params.source.resourceMeta.id = "PositionSynth";
        params.source.resourceMeta.type = resourceTypeName(AudioResourceType::NativeEffect);
        auto added = m_context->addTrack("instrument", data, params);
        EXPECT_TRUE(added.ret) << added.ret.toString();
        return added.val1;
    }

    static AudioFxChain positionFxChain()
    {
        AudioFxParams fx;
        fx.resourceMeta.id = "PositionFx";
        fx.resourceMeta.type = resourceTypeName(AudioResourceType::NativeEffect);
        fx.chainOrder = 0;
        fx.active = true;
        return { { 0, fx } };
    }

    std::vector<Stereo> exportFiles(const std::vector<std::vector<TrackId> >& tracksOfFiles)
    {
        std::vector<std::unique_ptr<io::Buffer> > files;
        SoundTrackTargetList targets;
        for (const std::vector<TrackId>& trackIds : tracksOfFiles) {
            files.push_back(std::make_unique<io::Buffer>());
            EXPECT_TRUE(files.back()->open(io::IODevice::ReadWrite));
            SoundTrackTarget target;
            target.trackIds.assign(trackIds.begin(), trackIds.end());
            target.dstDevice = files.back().get();
            targets.push_back(target);
        }

        RetVal<SoundTrackResult> result;
        result.ret = make_ret(Ret::Code::UnknownError);
        m_context->saveSoundTracks(targets, floatWav(), SoundTracksExportOptions {})
        .onResolve(nullptr, [&result](const RetVal<SoundTrackResult>& r) { result = r; });
        async::processMessages();

        std::vector<Stereo> read;
        for (const auto& file : files) {
            read.push_back(this->read(*file, result));
        }
        return read;
    }

    static AutomationEnvelope line(float from, float to)
    {
        mpe::AutomationPoint first;
        first.outValue = from;
        mpe::AutomationPoint last;
        last.inValue = mpe::AutomationPoint::ExplicitArrival { to, {} };
        last.outValue = to;

        AutomationEnvelope envelope;
        envelope.insert({ secs_t(0.0), first });
        envelope.insert({ secs_t(LENGTH), last });
        return envelope;
    }

    //! From 0 dB down to -60 dB, evenly in dB
    void fadeOut(TrackId trackId)
    {
        ControlParams control = m_context->params(trackId).val.control;
        control.volume = line(60.f / 72.f, 0.f); // of the range from -60 to +12 dB
        m_context->setControlParams(trackId, control);
    }

    //! From the left to the right
    void panAcross(TrackId trackId)
    {
        ControlParams control = m_context->params(trackId).val.control;
        control.balance = line(0.f, 1.f);
        m_context->setControlParams(trackId, control);
    }

    static Stereo read(io::Buffer& file, const RetVal<SoundTrackResult>& result)
    {
        EXPECT_TRUE(result.ret) << result.ret.toString();
        const ByteArray& data = file.data();
        RetVal<codec::IAudioDecoderPtr> decoder = codec::makeDecoder(data.constData(), data.size());
        EXPECT_TRUE(decoder.ret) << decoder.ret.toString();
        return decoder.ret ? Stereo { codec::decodeAll(*decoder.val).val.samples } : Stereo {};
    }

    Stereo exportFile(bool multi)
    {
        io::Buffer file;
        EXPECT_TRUE(file.open(io::IODevice::ReadWrite));

        RetVal<SoundTrackResult> result;
        result.ret = make_ret(Ret::Code::UnknownError);
        auto done = [&result](const RetVal<SoundTrackResult>& r) { result = r; };
        if (multi) {
            SoundTrackTarget target;
            target.trackIds = { m_trackId };
            target.dstDevice = &file;
            m_context->saveSoundTracks({ target }, floatWav(), SoundTracksExportOptions {}).onResolve(nullptr, done);
        } else {
            m_context->saveSoundTrack(file, floatWav()).onResolve(nullptr, done);
        }
        async::processMessages();
        return read(file, result);
    }

    //! The same second as the driver would hear it
    Stereo playLive()
    {
        m_execOperation.execOperation(OperationType::QuickOperation, [this]() { m_context->play(); });
        async::processMessages();

        constexpr samples_t BLOCK = 512;
        Stereo result;
        std::vector<float> block(BLOCK * 2);
        while (result.samples.size() < static_cast<size_t>(LENGTH * SAMPLE_RATE) * 2) {
            std::fill(block.begin(), block.end(), 0.f);
            m_context->process(block.data(), BLOCK);
            result.samples.insert(result.samples.end(), block.begin(), block.end());
        }
        m_execOperation.execOperation(OperationType::QuickOperation, [this]() { m_context->stop(); });
        return result;
    }

    static void expectFadeOut(const Stereo& audio)
    {
        for (double t : POINTS) {
            const float expected = -DB_PER_SEC * static_cast<float>(t);
            const float level = audio.db(t, 0);
            RecordProperty("at_" + std::to_string(static_cast<int>(t * 1000)) + "ms", std::to_string(level));
            EXPECT_LE(level, expected + DB_PER_SEC * LAG) << "at " << t << " s";
            EXPECT_GE(level, expected - 0.5f) << "at " << t << " s";
        }
    }

    static void expectPanAcross(const Stereo& audio)
    {
        for (double t : POINTS) {
            // balanceGain(): left 1 - b, right 1 + b, with b from -1 to 1
            const float left = dbToGain(audio.db(t, 0));
            const float right = dbToGain(audio.db(t, 1));
            EXPECT_NEAR(left, 2.f * (1.f - t), 2.f * LAG + 0.01f) << "left at " << t << " s";
            EXPECT_NEAR(right, 2.f * t, 2.f * LAG + 0.01f) << "right at " << t << " s";
        }
    }

    void addPositionFx(TrackId trackId)
    {
        m_context->setFxChainParams(trackId, positionFxChain());
    }

    //! The effect is told a position that moves with the blocks, from 0 to the end
    static void expectMovingPosition()
    {
        ASSERT_GT(s_seenPositions.size(), 10u);
        for (size_t i = 0; i < s_seenPositions.size(); ++i) {
            const double expected = static_cast<double>(i * 512) / SAMPLE_RATE;
            ASSERT_NEAR(s_seenPositions[i].playheadSecs, expected, 1e-4)
                << "playhead in block " << i << " of " << s_seenPositions.size()
                << "; the position given to process() is " << s_seenPositions[i].blockPosition;
        }
    }
};

//! The control: what the exports are compared with is what live playback does
TEST_F(Audio_ExportAutomationTests, Live_VolumeAutomation)
{
    fadeOut(m_trackId);
    expectFadeOut(playLive());
}

TEST_F(Audio_ExportAutomationTests, Live_PanAutomation)
{
    panAcross(m_trackId);
    expectPanAcross(playLive());
}

TEST_F(Audio_ExportAutomationTests, Live_EffectPosition)
{
    addPositionFx(m_trackId);
    playLive();
    expectMovingPosition();
}

TEST_F(Audio_ExportAutomationTests, SingleFile_VolumeAutomation)
{
    fadeOut(m_trackId);
    expectFadeOut(exportFile(false));
}

TEST_F(Audio_ExportAutomationTests, SingleFile_PanAutomation)
{
    panAcross(m_trackId);
    expectPanAcross(exportFile(false));
}

TEST_F(Audio_ExportAutomationTests, SingleFile_MasterVolumeAutomation)
{
    fadeOut(MASTER_TRACK_ID);
    expectFadeOut(exportFile(false));
}

TEST_F(Audio_ExportAutomationTests, SingleFile_EffectPosition)
{
    addPositionFx(m_trackId);
    exportFile(false);
    expectMovingPosition();
}

TEST_F(Audio_ExportAutomationTests, MultiFile_VolumeAutomation)
{
    fadeOut(m_trackId);
    expectFadeOut(exportFile(true));
}

TEST_F(Audio_ExportAutomationTests, MultiFile_PanAutomation)
{
    panAcross(m_trackId);
    expectPanAcross(exportFile(true));
}

TEST_F(Audio_ExportAutomationTests, MultiFile_EffectPosition)
{
    addPositionFx(m_trackId);
    exportFile(true);
    expectMovingPosition();
}

//! Many files at once: every track is at its own place, whichever worker renders it
TEST_F(Audio_ExportAutomationTests, MultiFile_EachTrackHasItsOwnPosition)
{
    std::vector<TrackId> trackIds = { m_trackId };
    for (int i = 0; i < 23; ++i) {
        trackIds.push_back(addTone());
    }

    std::vector<std::vector<TrackId> > files;
    for (const TrackId trackId : trackIds) {
        fadeOut(trackId);
        addPositionFx(trackId);
        files.push_back({ trackId });
    }
    files.push_back(trackIds); // the full score, mixed from what the others rendered

    const std::vector<Stereo> exported = exportFiles(files);
    ASSERT_EQ(exported.size(), 25u);
    for (size_t i = 0; i < trackIds.size(); ++i) {
        expectFadeOut(exported[i]);
    }

    Stereo score = exported.back();
    for (float& sample : score.samples) {
        sample /= static_cast<float>(trackIds.size());
    }
    expectFadeOut(score);

    std::map<const void*, size_t> blocks;
    std::set<std::thread::id> threads;
    for (const SeenPosition& seen : s_seenPositions) {
        const size_t block = blocks[seen.instance]++;
        ASSERT_NEAR(seen.playheadSecs, static_cast<double>(block * 512) / SAMPLE_RATE, 1e-4) << "block " << block;
        threads.insert(seen.thread);
    }
    EXPECT_EQ(blocks.size(), trackIds.size());
    if (std::thread::hardware_concurrency() > 1) {
        EXPECT_GT(threads.size(), 1u) << "the test needs several workers";
    }
}

//! The aux copies of a worker start at 0 again for each file, and their fader at its value there
TEST_F(Audio_ExportAutomationTests, MultiFile_AuxFollowsItsAutomationInEveryFile)
{
    TrackParams params;
    params.fxChain = positionFxChain();
    auto aux = m_context->addAuxTrack("aux", params);
    ASSERT_TRUE(aux.ret) << aux.ret.toString();
    fadeOut(aux.val1);

    AuxSendParams send;
    send.active = true;
    send.signalAmount = 1.f;

    std::vector<std::vector<TrackId> > files;
    for (int i = 0; i < 24; ++i) {
        const TrackId trackId = i == 0 ? m_trackId : addTone();
        m_context->setAuxSendsParams(trackId, { send });
        files.push_back({ trackId });
    }

    for (Stereo& file : exportFiles(files)) {
        EXPECT_NEAR(file.samples.at(0), 2.f * SOURCE_LEVEL, 0.01f) << "the aux glides from the end of the file before";
        for (float& sample : file.samples) {
            sample -= SOURCE_LEVEL; // the dry track is not faded
        }
        for (double t : { 0.1, 0.3, 0.5 }) { // below that the subtraction is too coarse
            EXPECT_NEAR(file.db(t, 0), -DB_PER_SEC * t, DB_PER_SEC * LAG + 0.5f) << "at " << t << " s";
        }
    }
}

//! FD-232: with a latent effect the render runs longer than the score, and the position with it. The file does
//! not get longer, and the player is not told that the playback ended
TEST_F(Audio_ExportAutomationTests, PositionRunsOnThroughTheDelayCompensation)
{
    s_positionFxLatency = 5000;
    addPositionFx(m_trackId);

    for (bool multi : { false, true }) {
        s_seenPositions.clear();
        const Stereo file = exportFile(multi);
        EXPECT_EQ(file.samples.size(), static_cast<size_t>(LENGTH * SAMPLE_RATE) * 2);

        expectMovingPosition();
        const double end = LENGTH + 5000.0 / SAMPLE_RATE;
        EXPECT_NEAR(s_seenPositions.back().playheadSecs, end, 512.0 / SAMPLE_RATE) << (multi ? "several files" : "one file");
        EXPECT_EQ(m_context->playbackStatus(), PlaybackStatus::Stopped);
    }
}

//! The player's position is back afterwards
TEST_F(Audio_ExportAutomationTests, LivePlaybackAfterAnExport)
{
    fadeOut(m_trackId);
    addPositionFx(m_trackId);

    for (bool multi : { false, true }) {
        exportFile(multi);
        s_seenPositions.clear();
        expectFadeOut(playLive());
        expectMovingPosition();
        async::processMessages();
    }
}

//! Also when the export was aborted on the way
TEST_F(Audio_ExportAutomationTests, LivePlaybackAfterAnAbortedExport)
{
    fadeOut(m_trackId);
    addPositionFx(m_trackId);

    m_context->saveSoundTrackProgressChanged().onReceive(nullptr, [this](int64_t current, int64_t, SaveSoundTrackStage) {
        if (current >= 30) {
            m_context->abortSavingAllSoundTracks();
        }
    });

    io::Buffer file;
    ASSERT_TRUE(file.open(io::IODevice::ReadWrite));
    Ret ret;
    m_context->saveSoundTrack(file, floatWav()).onResolve(nullptr, [&ret](const RetVal<SoundTrackResult>& r) { ret = r.ret; });
    async::processMessages();
    EXPECT_FALSE(ret);
    EXPECT_LT(s_seenPositions.size(), 60u) << "the export was not aborted";

    s_seenPositions.clear();
    expectFadeOut(playLive());
    expectMovingPosition();
}

//! The same for several files, with workers that are in the middle of a block when the abort comes
TEST_F(Audio_ExportAutomationTests, LivePlaybackAfterAnAbortedMultiFileExport)
{
    fadeOut(m_trackId);
    addPositionFx(m_trackId);

    m_context->setDuration(LENGTH * 60);
    s_positionFxTime = std::chrono::milliseconds(1); // the whole export would take more than 5 s
    m_context->saveSoundTrackProgressChanged().onReceive(nullptr, [this](int64_t current, int64_t, SaveSoundTrackStage stage) {
        if (stage == SaveSoundTrackStage::WritingSoundTrack && current >= 1) {
            m_context->abortSavingAllSoundTracks();
        }
    });

    io::Buffer file;
    ASSERT_TRUE(file.open(io::IODevice::ReadWrite));
    SoundTrackTarget target;
    target.trackIds = { m_trackId };
    target.dstDevice = &file;
    Ret ret;
    m_context->saveSoundTracks({ target }, floatWav(), SoundTracksExportOptions {})
    .onResolve(nullptr, [&ret](const RetVal<SoundTrackResult>& r) { ret = r.ret; });
    async::processMessages();
    EXPECT_EQ(ret.code(), static_cast<int>(Ret::Code::Cancel));
    ASSERT_GT(s_seenPositions.size(), 10u);
    EXPECT_LT(s_seenPositions.size(), 5000u) << "the export was not aborted";
    expectMovingPosition();

    m_context->setDuration(LENGTH);
    s_positionFxTime = {};
    s_seenPositions.clear();
    expectFadeOut(playLive());
    expectMovingPosition();
}

//! An instrument (EventAudioNode and its synth) is given the export's position, and the player's afterwards
TEST_F(Audio_ExportAutomationTests, InstrumentsAreToldThePosition)
{
    m_context->removeTrack(m_trackId);
    m_trackId = addInstrument(0.0);
    fadeOut(m_trackId);

    for (bool multi : { false, true }) {
        s_seenPositions.clear();
        expectFadeOut(exportFile(multi));
        EXPECT_EQ(s_seenPositions.size(), 94u);
        expectMovingPosition();

        s_seenPositions.clear();
        expectFadeOut(playLive());
        EXPECT_EQ(s_seenPositions.size(), 94u);
        expectMovingPosition();
        async::processMessages();
    }
}

//! A track that idles until its first note starts at its place, not at 0, and its fader at its value there
TEST_F(Audio_ExportAutomationTests, MultiFile_LateTrackStartsAtItsPlace)
{
    m_context->removeTrack(m_trackId);
    m_trackId = addInstrument(0.5);
    fadeOut(m_trackId);

    const Stereo file = exportFile(true);

    // 0.1 s before the note, down to the block: 19200 / 512 = 37.5
    constexpr size_t FIRST = 37;
    ASSERT_EQ(s_seenPositions.size(), 94u - FIRST);
    for (size_t i = 0; i < s_seenPositions.size(); ++i) {
        ASSERT_NEAR(s_seenPositions[i].playheadSecs, static_cast<double>((FIRST + i) * 512) / SAMPLE_RATE, 1e-4) << "block " << i;
    }

    const double start = static_cast<double>(FIRST * 512) / SAMPLE_RATE;
    EXPECT_EQ(file.samples.at(FIRST * 512 * 2 - 1), 0.f);
    EXPECT_NEAR(file.db(start, 0), -DB_PER_SEC * start, 0.1f) << "the fader glides at the start";
    for (double t : { 0.5, 0.7, 0.9 }) {
        EXPECT_NEAR(file.db(t, 0), -DB_PER_SEC * t, DB_PER_SEC * LAG + 0.5f) << "at " << t << " s";
    }
}

//! An aux has a chain of its own in the mixer: the single-file export renders through that one
TEST_F(Audio_ExportAutomationTests, SingleFile_AuxFollowsItsAutomation)
{
    TrackParams params;
    params.fxChain = positionFxChain();
    auto aux = m_context->addAuxTrack("aux", params);
    ASSERT_TRUE(aux.ret) << aux.ret.toString();
    fadeOut(aux.val1);

    AuxSendParams send;
    send.active = true;
    send.signalAmount = 1.f;
    m_context->setAuxSendsParams(m_trackId, { send });

    Stereo file = exportFile(false);
    expectMovingPosition();
    for (float& sample : file.samples) {
        sample -= SOURCE_LEVEL; // the dry track is not faded
    }
    for (double t : { 0.1, 0.3, 0.5 }) { // below that the subtraction is too coarse
        EXPECT_NEAR(file.db(t, 0), -DB_PER_SEC * t, DB_PER_SEC * LAG + 0.5f) << "at " << t << " s";
    }
}

//! A fader moved right before the export is there from the first sample on; live it would glide. The gain is worked
//! out anew when the export's spec differs from the driver's, here in the block size as with the app's default
TEST_F(Audio_ExportAutomationTests, FaderMovedBeforeTheExportDoesNotGlide)
{
    m_context->setOutputSpec(OutputSpec { SAMPLE_RATE, 1024, 2 });

    for (bool multi : { false, true }) {
        setVolume(m_trackId, 0.f);
        playLive(); // the fader has arrived
        async::processMessages();

        setVolume(m_trackId, -12.f);
        const Stereo file = exportFile(multi);
        EXPECT_NEAR(file.samples.at(0), SOURCE_LEVEL * dbToGain(-12.f), 1e-5f) << (multi ? "several files" : "one file");
    }
}

//! Without automation an export is what it was: the fader's value from the first sample to the last
TEST_F(Audio_ExportAutomationTests, FixedFaderIsTheSameFromTheFirstSampleOn)
{
    setVolume(m_trackId, -12.f);
    playLive(); // the fader has arrived
    async::processMessages();

    for (bool multi : { false, true }) {
        const Stereo file = exportFile(multi);
        ASSERT_EQ(file.samples.size(), static_cast<size_t>(LENGTH * SAMPLE_RATE) * 2);
        for (size_t i = 0; i < file.samples.size(); ++i) {
            ASSERT_NEAR(file.samples[i], SOURCE_LEVEL * dbToGain(-12.f), 1e-5f) << "frame " << i / 2;
        }
    }
}

//! What a tempo-synced plug-in needs: the tempo and the beat, also after a tempo change
TEST_F(Audio_ExportAutomationTests, EffectsAreToldTheTempoAfterAChange)
{
    MusicalTimeMap map;
    map.tempo = { { 0.0, 0.0, 2.0 }, { 0.5, 1.0, 1.0 } }; // 120 bpm for one quarter, then 60 bpm
    map.bars = { { 0.0, 4, 4 } };
    m_context->setMusicalTimeMap(map);
    addPositionFx(m_trackId);

    for (bool multi : { false, true }) {
        s_seenPositions.clear();
        exportFile(multi);
        ASSERT_EQ(s_seenPositions.size(), 94u);
        EXPECT_NEAR(s_seenPositions.at(10).music.bpm, 120.0, 1e-9);
        EXPECT_NEAR(s_seenPositions.at(10).music.quarters, 10 * 512.0 / SAMPLE_RATE * 2.0, 1e-6);
        EXPECT_NEAR(s_seenPositions.at(90).music.bpm, 60.0, 1e-9);
        EXPECT_NEAR(s_seenPositions.at(90).music.quarters, 1.0 + (90 * 512.0 / SAMPLE_RATE - 0.5), 1e-6);
    }
}
