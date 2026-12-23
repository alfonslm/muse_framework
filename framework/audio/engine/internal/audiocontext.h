/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2026 MuseScore Limited and others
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
#pragma once

#include <atomic>
#include <chrono>

#include "iaudiocontext.h"
#include "nodes/audionode.h"

#include "global/async/asyncable.h"

#include "modularity/ioc.h"
#include "iaudiofactory.h"
#include "../iaudioengineconfiguration.h"

#include "iexecoperation.h"
#include "iprocesstiming.h"
#include "igettracksource.h"
#include "mixer.h"
#include "latencycompensation.h" //! FontDaw (FD-232)
#include "nodes/playheadnode.h"
#include "nodes/trackchain.h"

namespace muse::audio {
struct AudioContextTag
{
    static constexpr const char* name = "AudioContext";
};
}

//! FontDaw (FD-232): the multi-file export's compensation (export/parallelsoundtrackwriter.h)
namespace muse::audio::soundtrack {
struct ExportCompensation;
}

namespace muse::audio::engine {
class ContextPlayer;
class AudioContext : public AudioNode<AudioContextTag>, public IAudioContext, public IGetTrackSource, public async::Asyncable
{
    GlobalInject<IAudioFactory> audioFactory;
    GlobalInject<IAudioEngineConfiguration> configuration;

public:
    AudioContext(const AudioCtxId& ctxId, IExecOperation* execOperation, const IProcessTiming* processTiming = nullptr);

    AudioCtxId id() const override;

    Ret init() override;
    void deinit() override;

    // Resources
    AudioResourceMetaList availableInputResources() const override;
    SoundPresetList availableSoundPresets(const AudioResourceMeta& resourceMeta) const override;
    AudioResourceMetaList availableOutputResources() const override;

    // Tracks
    RetVal2<TrackId, TrackParams> addTrack(const std::string& trackName, io::IODevice* playbackData, const TrackParams& params) override;
    RetVal2<TrackId, TrackParams> addTrack(const std::string& trackName, const AudioClipTrackData& data, const TrackParams& params) override;
    RetVal2<TrackId, TrackParams> addTrack(const std::string& trackName, const mpe::PlaybackData& playbackData,
                                           const TrackParams& params) override;
    RetVal2<TrackId, TrackParams> addAuxTrack(const std::string& trackName, const TrackParams& params) override;

    void removeTrack(const TrackId trackId) override;
    void removeAllTracks() override;

    async::Channel<TrackId> trackAdded() const override;
    async::Channel<TrackId> trackRemoved() const override;

    RetVal<TrackIdList> trackIdList() const override;
    RetVal<TrackName> trackName(const TrackId trackId) const override;

    // Params
    RetVal<TrackParams> params(const TrackId trackId) const override;

    void setSourceParams(const TrackId trackId, const AudioSourceParams& params) override;
    void setControlParams(const TrackId trackId, const ControlParams& params) override;
    void setFxChainParams(const TrackId trackId, const AudioFxChain& params) override;
    void setAuxSendsParams(const TrackId trackId, const AuxSendsParams& params) override;
    void setLiveNotesSkipFx(bool skip) override; //! FontDaw (FD-282)
    void setTrackCanGoDry(const TrackId trackId, bool canGoDry) override; //! FontDaw (FD-282)

    async::Channel<TrackId, AudioSourceParams> sourceParamsChanged() const override;
    async::Channel<TrackId, ControlParams> controlParamsChanged() const override;
    async::Channel<TrackId, AudioFxChain> fxChainParamsChanged() const override;
    async::Channel<TrackId, AuxSendsParams> auxSendsParamsChanged() const override;

    // Input processing
    void processInput(const TrackId trackId) const override;
    RetVal<InputProcessingProgress> inputProcessingProgress(const TrackId trackId) const override;

    // Clear
    void clearCache(const TrackId trackId) const override;
    void clearSources() override;
    void clearMasterOutputParams() override;
    void clearAllFx() override;

    // Signals
    RetVal<AudioSignalChanges> signalChanges(const TrackId trackId) const override;

    // Automation
    RetVal<AutomatedControlParamsChanges> automatedControlParamsChanges(const TrackId trackId) const override;

    // Play
    async::Promise<Ret> prepareToPlay() override;

    void play(const secs_t delay = 0.0) override;
    void seek(const secs_t newPosition, const bool flushSound = true) override;
    void stop() override;
    void pause() override;
    void resume(const secs_t delay = 0.0) override;

    void setDuration(const secs_t duration) override;
    Ret setLoop(const secs_t from, const secs_t to) override;
    void resetLoop() override;
    void setMusicalTimeMap(MusicalTimeMap map) override;

    PlaybackStatus playbackStatus() const override;
    async::Channel<PlaybackStatus> playbackStatusChanged() const override;
    secs_t playbackPosition() const override;
    async::Channel<secs_t> playbackPositionChanged() const override;
    PlaybackPositionAnchor playbackPositionAnchor() const override;
    async::Channel<PlaybackPositionAnchor> playbackPositionAnchorChanged() const override;

    // Export
    async::Promise<RetVal<SoundTrackResult> > saveSoundTrack(io::IODevice& dstDevice, const SoundTrackFormat& format) override;
    //! NOTE See IAudioContext::saveSoundTracks()
    async::Promise<RetVal<SoundTrackResult> > saveSoundTracks(const SoundTrackTargetList& targets, const SoundTrackFormat& format,
                                        const SoundTracksExportOptions& options) override;
    SaveSoundTrackProgress saveSoundTrackProgressChanged() const override;
    void abortSavingAllSoundTracks() override;

    //! FontDaw (FD-232): polled by the engine on its worker tick. Restarts the plugins that asked for it
    //! (kLatencyChanged) and applies a new plan when a latency changed (e.g. a plugin finished loading)
    void pollLatencyChanges();
    //! FontDaw (FD-232): the applied compensation (for tests and display)
    const CompensationPlan& compensationPlan() const;

private:

    enum class TrackType {
        Undefined = -1,
        Master_track,
        Event_track,
        Sound_track,
        Aux_track
    };

    struct Track
    {
        TrackId id = INVALID_TRACK_ID;
        TrackType type = TrackType::Undefined;
        TrackName name;
        TrackParams params;
        TrackChainPtr chain;
    };

    void onOutputSpecChanged(const OutputSpec& spec) override;
    void onModeChanged(const ProcessMode mode) override;
    void onSourceParamsChanged(Track& track, const AudioSourceParams& params);
    void onControlParamsChanged(Track& track, const ControlParams& params);
    void onFxChainParamsChanged(Track& track, const AudioFxChain& params);
    void onAuxSendsParamsChanged(Track& track, const AuxSendsParams& params);

    TrackId newTrackId() const;
    //! The chain of an audio clip track around its source; adds it to the mixer
    RetVal2<TrackId, TrackParams> addClipTrack(const std::string& trackName, AudioSourceNodePtr source, const TrackParams& params);
    void doAddTrack(const Track& track);
    const Track* track(const TrackId id) const;
    Track* track(const TrackId id);

    // Processing
    void doSelfProcess(float* buffer, samples_t samplesPerChannel) override;

    // IGetTrackSource
    AudioSourceNodePtr trackSource(const TrackId trackId) const override;
    std::vector<AudioSourceNodePtr> allTracksSources() const override;
    // -----

    void updateNonMutedTrackCount();

    void listenInputProcessing(std::function<void(const Ret&)> completed);
    bool hasPendingChunks(const TrackId id) const;
    size_t tracksBeingProcessedCount() const;
    RetVal<SoundTrackResult> doSaveSoundTrack(io::IODevice& dstDevice, const SoundTrackFormat& format);
    //! NOTE Runs the parallel export once the aux copies are ready (see saveSoundTracks())
    RetVal<SoundTrackResult> doSaveSoundTracks(const SoundTrackTargetList& targets, const SoundTrackFormat& format, const SoundTracksExportOptions& options);

    // Parallel (multi-file) export
    //! NOTE Every target needs a device and tracks, each listed at most once
    Ret validateSoundTrackTargets(const SoundTrackTargetList& targets) const;
    //! NOTE Hardware threads, capped by the larger of the target and distinct track counts
    size_t exportWorkerCount(const SoundTrackTargetList& targets) const;
    //! NOTE Aux tracks in the order of the mixer's aux channels (the AuxSendsParams indices)
    std::vector<const Track*> auxTracks() const;
    //! NOTE Creates each worker's copies of the used aux channels and calls completed once they're loaded
    void prepareExportAuxCopies(const SoundTrackTargetList& targets, size_t workerCount, std::function<void(const Ret&)> completed);
    //! NOTE Releases the copies made by prepareExportAuxCopies()
    void releaseExportAuxCopies();

    //! FontDaw (FD-232): plugin delay compensation
    //! Where the plan is applied (N1 of the architecture check): a caller already inside an engine
    //! operation applies it by a direct call; any other caller wraps the apply in its own QuickOperation
    enum class ApplyIn {
        RunningOperation,
        OwnQuickOperation,
    };
    PathLatencies collectLatencies() const;
    //! Pulls the latencies and, when they differ from the applied ones (or `force`), plans and applies
    void updateLatencyCompensation(ApplyIn in, bool force = false);
    std::vector<FxChainPtr> allFxChains() const;
    void setPlayheadOfAllTracks(const PlayheadPositionPtr& playheadPosition); // FontDaw (FD-221)
    void clearAllCompensation();
#ifdef MUSE_MODULE_AUDIO_EXPORT
    soundtrack::ExportCompensation makeExportCompensation(const std::map<TrackId, size_t>& trackIndexById,
                                                          const OutputSpec& spec);
#endif

    struct ExportAuxCopy {
        TrackId copyId = INVALID_TRACK_ID;
        AudioFxChain fxChain;
    };
    std::vector<std::vector<TrackChainPtr> > m_exportAuxChannels; // [worker][aux index], null = not needed
    std::vector<ExportAuxCopy> m_exportAuxCopies;
    //! NOTE The wait of prepareExportAuxCopies() for the copies to load: polled on the engine thread's
    //! own event loop (upstream's Timer runs on the main thread only since muse_framework 7466609bd)
    struct ExportAuxCopiesWait {
        std::function<bool()> allReady;
        std::function<void(const Ret&)> completed;
        std::chrono::steady_clock::time_point start;
        bool active = true;
    };
    std::shared_ptr<ExportAuxCopiesWait> m_exportAuxCopiesWait;
    void pollExportAuxCopies(std::weak_ptr<ExportAuxCopiesWait> weakWait);

    AudioCtxId m_ctxId = 0;
    IExecOperation* m_execOperation = nullptr;

    std::shared_ptr<ContextPlayer> m_player;
    PlayheadNodePtr m_playheadNode;
    std::shared_ptr<Mixer> m_mixer;

    Track m_masterTrack;
    //! FontDaw (FD-216): Mastering mode; set on the engine thread, read on the audio thread
    std::atomic<bool> m_masterClipsAtFullScale { false };
    std::vector<Track> m_tracks;
    async::Channel<TrackId> m_trackAdded;
    async::Channel<TrackId> m_trackRemoved;

    async::Channel<TrackId, AudioSourceParams> m_sourceParamsChanged;
    async::Channel<TrackId, ControlParams> m_controlParamsChanged;
    async::Channel<TrackId, AudioFxChain> m_fxChainParamsChanged;
    async::Channel<TrackId, AuxSendsParams> m_auxSendsParamsChanged;

    // -----
    void onShouldProcessDuringSilenceChanged(const TrackId trackId, bool shouldProcess);
    void onOffStreamReceived(const TrackId trackId);
    void updateTracksToProcessWhenIdle();

    //! NOTE The tracks that received off-stream events together (e.g. all the notes of a chord across the instruments),
    //! and the ones that received them just before (which may still be ringing out)
    std::unordered_set<TrackId> m_offStreamTracks;
    std::unordered_set<TrackId> m_prevOffStreamTracks;
    std::chrono::steady_clock::time_point m_lastOffStreamTime;
    std::unordered_set<TrackId> m_tracksToProcessWhenIdle;
    // -----

    struct SaveSoundTrackProgressData {
        SaveSoundTrackProgress progress;
        async::Notification aborted;
    };
    SaveSoundTrackProgressData m_saveSoundTracksProgress;
    bool m_isSavingSoundTracks = false; // an export is running; they share the progress, abort and aux copy state

    //! FontDaw (FD-232): the latencies the applied plan was made from
    PathLatencies m_appliedLatencies;
    bool m_hasAppliedLatencies = false;
};
}
