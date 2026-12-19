/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2021 MuseScore Limited and others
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

#include <memory>

#include "common/iaudiotaskscheduler.h"
#include "global/modularity/ioc.h"
#include "global/async/asyncable.h"

#include "iaudiofactory.h"

#include "nodes/trackchain.h"
#include "dsp/compensationdelay.h" //! FontDaw (FD-232)
#include "latencycompensation.h" //! FontDaw (FD-232)

#include "muse_framework_config.h"
namespace muse {
class TaskScheduler;
}

namespace muse::audio {
struct ContextMixerTag
{
    static constexpr const char* name = "ContextMixer";
};
}

namespace muse::audio::engine {
class Mixer : public AudioNode<ContextMixerTag>, public async::Asyncable
{
    GlobalInject<IAudioFactory> audioFactory;
#ifdef MUSE_THREADS_SUPPORT
    GlobalInject<IAudioTaskScheduler> audioTaskScheduler;
#endif

public:
    ~Mixer() override;

    void init();

    Ret addTrack(TrackChainPtr trackChain, const AuxSendsParams& auxSends);
    Ret addAuxTrack(TrackChainPtr trackChain);
    Ret removeTrack(const TrackId trackId);

    void setAuxSends(const TrackId trackId, const AuxSendsParams& auxSends);

    void setTracksToProcessWhenIdle(const std::unordered_set<TrackId>& trackIds);
    void setNonMutedTrackCount(size_t count);

    //! FontDaw (FD-282): live notes play dry (design: docs/fontdaw/design/fd-282-realtime-playback).
    //! All of these run on the engine thread, inside an operation; `process` only reads `dry`
    void setLiveNotesSkipFx(bool skip);
    void setTrackCanGoDry(const TrackId trackId, bool canGoDry);
    //! A preview reached the track: it goes dry when the flag is on, the mode is Idle and the track can
    void setTrackDry(const TrackId trackId);
    //! The track's fx chain was rebuilt: the new chain is bypassed too when the track is dry
    void reapplyTrackDry(const TrackId trackId);

    void process(float* buffer, samples_t samplesPerChannel) override;

    std::string dump() const override;

    //! FontDaw (FD-232): plugin delay compensation (design: docs/fontdaw/design/delay-compensation).
    //! The rings a plan needs that the lines do not have yet; allocated on the engine thread, outside any operation
    struct PreparedCompensation {
        CompensationPlan plan;
        std::map<TrackId, dsp::CompensationDelay::RingPtr> rings; // tracks and auxes
        dsp::CompensationDelay::RingPtr dryRing;
    };
    PreparedCompensation prepareCompensation(const CompensationPlan& plan);

    //! Sets every line's delay at once. Call only while nothing is processing (inside an engine operation).
    //! The replaced rings are kept and freed by the next prepareCompensation() or collectGarbage()
    void applyCompensation(PreparedCompensation&& prepared);

    //! Zeroes every line (seek, the user's stop, an export). Call only while nothing is processing
    void clearCompensation();

    //! Frees replaced rings (engine thread, outside any operation)
    void collectGarbage();

    const CompensationPlan& compensationPlan() const;

    //! The applied plan's mixerLatency: the mixer delays everything by this much
    samples_t latencySamples() const override;

private:

    void onOutputSpecChanged(const OutputSpec& spec) override;
    void onModeChanged(const ProcessMode mode) override;

    void doSelfProcess(float*, samples_t) override {}

    void processTrackChannels(size_t outBufferSize, size_t samplesPerChannel, bool compensate);
    void mixOutputFromChannel(float* outBuffer, const float* inBuffer, size_t bufferSize) const;
    void prepareAuxBuffers(size_t outBufferSize);
    void writeTrackToAuxBuffers(const float* trackBuffer, size_t outBufferSize, const AuxSendsParams& auxSends);
    void processAuxChannels(float* buffer, samples_t samplesPerChannel, bool compensate);

    bool useMultithreading() const;

    struct TrackData {
        TrackId trackId;
        TrackChainPtr chain;
        std::vector<float> buffer;
        bool processed = false;

        //! FontDaw (FD-232): this track's compensation delay, and whether it had frames in flight
        //! at the start of this block (so its output is mixed even when the chain was silent)
        std::unique_ptr<dsp::CompensationDelay> compensation;
        bool compensationBusy = false;

        //! FontDaw (FD-282): written on the engine thread only, read by process()
        bool canGoDry = false;
        bool dry = false;
    };

    //! FontDaw (FD-282)
    TrackData* findTrack(const TrackId trackId);
    bool hasGeneratorInsert(const TrackData& track) const;
    void unsetDry(TrackData& track);
    void clearAllDry();

    //! FontDaw (FD-232): helpers of the plugin delay compensation (makeTrackData() makes the entries that
    //! add_track used to build inline)
    TrackData makeTrackData(TrackChainPtr trackChain) const;
    bool isCompensationActive() const;
    void markAllLinesStale();
    samples_t delayOf(const std::map<TrackId, samples_t>& delays, TrackId trackId) const;
    void prepareLine(const dsp::CompensationDelay& line, samples_t delay, TrackId trackId,
                     std::map<TrackId, dsp::CompensationDelay::RingPtr>& rings) const;
    void applyLine(dsp::CompensationDelay& line, samples_t delay, dsp::CompensationDelay::RingPtr ring);

    std::vector<TrackData> m_tracks;
    std::vector<TrackData> m_auxTracks;
    std::map<TrackId, AuxSendsParams> m_auxSends;

    std::vector<IAudioTaskScheduler::Task> m_trackTasks;

    size_t m_nonMutedTrackCount = 0;
    std::unordered_set<TrackId> m_tracksToProcessWhenIdle;

    //! FontDaw (FD-232)
    CompensationPlan m_compensationPlan;
    bool m_planHasDelays = false;
    bool m_wasCompensating = false;
    dsp::CompensationDelay m_dryCompensation;
    std::vector<float> m_dryBuffer;
    std::vector<dsp::CompensationDelay::RingPtr> m_retiredRings;

    //! FontDaw (FD-282)
    bool m_liveNotesSkipFx = false;
};

using MixerPtr = std::shared_ptr<Mixer>;
}
