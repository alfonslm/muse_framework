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
#include "mixer.h"

#include <algorithm>
#include <sstream>

#include "audio/common/audiosanitizer.h"
#include "audio/common/audioerrors.h"

#include "nodes/signalnode.h"

#include "log.h"

using namespace muse;
using namespace muse::async;
using namespace muse::audio;
using namespace muse::audio::engine;

constexpr size_t MIN_TRACK_COUNT_FOR_MULTITHREADING = 2;

//! FontDaw (FD-282): for a track without an entry in m_auxSends (a lookup, never an insertion, in process())
static const AuxSendsParams NO_AUX_SENDS;

static bool isChainSilent(const TrackChainPtr& chain)
{
    if (auto signal = chain->signal()) {
        return signal->isSilent();
    }
    return false;
}

Mixer::~Mixer()
{
    ONLY_AUDIO_MAIN_OR_ENGINE_THREAD;
}

void Mixer::init()
{
    ONLY_AUDIO_ENGINE_THREAD;
}

Ret Mixer::addTrack(TrackChainPtr trackChain, const AuxSendsParams& auxSends)
{
    //! FontDaw (FD-232): the entry is made by makeTrackData() (the same lines as before, plus the compensation line)
    TrackData trackData = makeTrackData(trackChain);
    const TrackId trackId = trackData.trackId;

    m_tracks.emplace_back(std::move(trackData));
    m_trackTasks.reserve(m_tracks.size());

    setAuxSends(trackId, auxSends);

    return make_ok();
}

Ret Mixer::addAuxTrack(TrackChainPtr trackChain)
{
    ONLY_AUDIO_ENGINE_THREAD;

    m_auxTracks.emplace_back(makeTrackData(trackChain)); //! FontDaw (FD-232): see addTrack()

    return make_ok();
}

Ret Mixer::removeTrack(const TrackId trackId)
{
    ONLY_AUDIO_ENGINE_THREAD;

    bool removed = muse::remove_if(m_tracks, [trackId](const TrackData& track) {
        return track.trackId == trackId;
    });

    if (removed) {
        m_auxSends.erase(trackId);
    }

    if (!removed) {
        removed = muse::remove_if(m_auxTracks, [trackId](const TrackData& track) {
            return track.trackId == trackId;
        });
    }

    return removed ? make_ret(Ret::Code::Ok) : make_ret(Err::InvalidTrackId);
}

void Mixer::setAuxSends(const TrackId trackId, const AuxSendsParams& auxSends)
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_auxSends[trackId] = auxSends;
}

//! FontDaw (FD-232): refactored out of addTrack() and addAuxTrack(), which built the same entry inline
//! (trackId, chain, a buffer of the output size); the line is new
Mixer::TrackData Mixer::makeTrackData(TrackChainPtr trackChain) const
{
    const size_t outBufferSize = m_outputSpec.samplesPerChannel * m_outputSpec.audioChannelCount;

    TrackData trackData;
    trackData.trackId = trackChain->trackId();
    trackData.chain = trackChain;
    trackData.buffer.resize(outBufferSize);
    //! FontDaw (FD-232): a line without a ring is a pass-through; the plan gives it a ring when it needs one
    trackData.compensation = std::make_unique<dsp::CompensationDelay>();
    trackData.compensation->setSampleRate(m_outputSpec.sampleRate);

    return trackData;
}

void Mixer::onOutputSpecChanged(const OutputSpec& spec)
{
    ONLY_AUDIO_ENGINE_THREAD;

    //! FontDaw (FD-232): the dry line's scratch buffer never grows on the audio thread
    m_dryBuffer.assign(spec.samplesPerChannel * spec.audioChannelCount, 0.f);
    m_dryCompensation.setSampleRate(spec.sampleRate);
    for (auto& t : m_tracks) {
        t.chain->setOutputSpec(spec);
        t.compensation->setSampleRate(spec.sampleRate);
    }

    for (auto& t : m_auxTracks) {
        t.chain->setOutputSpec(spec);
        t.compensation->setSampleRate(spec.sampleRate);
    }
}

void Mixer::onModeChanged(const ProcessMode mode)
{
    ONLY_AUDIO_ENGINE_THREAD;
    ONLY_ON_OPERATION_EXEC;

    //! FontDaw (FD-282): every mode change (Play, Stop, an export) ends the latch, before anything renders
    clearAllDry();

    for (auto& t : m_tracks) {
        t.chain->setMode(mode);
    }

    for (auto& t : m_auxTracks) {
        t.chain->setMode(mode);
    }
}

void Mixer::process(float* outBuffer, samples_t samplesPerChannel)
{
    ONLY_AUDIO_PROC_THREAD;

    if (!m_enabled) {
        return;
    }

    const size_t outBufferSize = samplesPerChannel * m_outputSpec.audioChannelCount;

    //! FontDaw (FD-232): decided per block. Without delays and with nothing in flight, this is the
    //! path as it was before delay compensation, bit for bit
    const bool compensate = isCompensationActive();

    //! FontDaw (FD-232, S1): when compensation stops, no line is processed any more: mark them all once
    if (!compensate && m_wasCompensating) {
        markAllLinesStale();
    }
    m_wasCompensating = compensate;

    processTrackChannels(outBufferSize, samplesPerChannel, compensate);

    prepareAuxBuffers(outBufferSize);

    //! FontDaw (FD-232): the tracks' sum goes through the dry line when it delays or still has frames in flight
    const bool useDryLine = compensate && (m_dryCompensation.delay() > 0 || m_dryCompensation.hasOutput())
                            && m_dryBuffer.size() >= outBufferSize;
    float* dryBuffer = outBuffer;
    if (useDryLine) {
        dryBuffer = m_dryBuffer.data();
        std::fill(m_dryBuffer.begin(), m_dryBuffer.begin() + outBufferSize, 0.f);
    } else if (compensate) {
        m_dryCompensation.markStale(); //! FontDaw (FD-232, S1)
    }

    for (auto& t : m_tracks) {
        if (!t.processed) {
            continue;
        }

        //! NOTE If the signal is silent, do not write to the output buffer
        //! or the aux buffers
        //! FontDaw (FD-232): unless the track's line still had frames in flight
        if (isChainSilent(t.chain) && !t.compensationBusy) {
            continue;
        }

        //! FontDaw (FD-282): a dry track goes straight to the output (not through the sum's dry line) and sends
        //! nothing to the auxes
        if (t.dry) {
            mixOutputFromChannel(outBuffer, t.buffer.data(), outBufferSize);
            continue;
        }

        mixOutputFromChannel(dryBuffer, t.buffer.data(), outBufferSize);

        //! FontDaw (FD-282): a lookup, never an insertion, on the processing thread
        const auto sendsIt = m_auxSends.find(t.trackId);
        writeTrackToAuxBuffers(t.buffer.data(), outBufferSize, sendsIt != m_auxSends.end() ? sendsIt->second : NO_AUX_SENDS);
    }

    if (useDryLine) {
        m_dryCompensation.process(dryBuffer, samplesPerChannel);
        mixOutputFromChannel(outBuffer, dryBuffer, outBufferSize);
    }

    processAuxChannels(outBuffer, samplesPerChannel, compensate);
}

void Mixer::processTrackChannels(size_t outBufferSize,
                                 size_t samplesPerChannel, bool compensate)
{
    //! FontDaw (FD-232): `runChain` is false for a track that is left out this block but whose line still
    //! has frames in flight: its input is silence, so the line drains (pause, the end, the idle filter)
    auto processChannel = [outBufferSize, samplesPerChannel, compensate](TrackData& trackData, bool runChain) {
        IF_ASSERT_FAILED(trackData.chain) {
            return;
        }

        if (trackData.buffer.size() < outBufferSize) {
            trackData.buffer.resize(outBufferSize);
        }

        std::fill(trackData.buffer.begin(), trackData.buffer.begin() + outBufferSize, 0.f);
        if (runChain) {
            trackData.chain->process(trackData.buffer.data(), samplesPerChannel);
        }

        trackData.compensationBusy = false;
        if (trackData.dry) {
            //! FontDaw (FD-282): a dry track is not delayed; its line is skipped (nothing is in flight, see setTrackDry)
            if (trackData.compensation) {
                trackData.compensation->markStale();
            }
        } else if (compensate && trackData.compensation) {
            trackData.compensationBusy = trackData.compensation->hasOutput();
            trackData.compensation->process(trackData.buffer.data(), samplesPerChannel);
        }

        trackData.processed = true;
    };

    bool filterTracks = (m_mode == ProcessMode::Idle) && !m_tracksToProcessWhenIdle.empty();

    //! FontDaw (FD-232): whether a track left out by the idle filter still has to drain its line
    auto drains = [compensate](const TrackData& t) {
        return compensate && t.compensation && t.compensation->hasOutput();
    };

#ifdef MUSE_THREADS_SUPPORT
    if (useMultithreading()) {
        m_trackTasks.clear();
        for (auto& t : m_tracks) {
            t.processed = false;

            bool runChain = true;
            if (filterTracks && !muse::contains(m_tracksToProcessWhenIdle, t.trackId)) {
                if (!drains(t)) {
                    if (t.compensation) {
                        t.compensation->markStale(); //! FontDaw (FD-232, S1)
                    }
                    continue;
                }
                runChain = false;
            }

            m_trackTasks.emplace_back([tPtr = &t, processChannel, runChain] {
                processChannel(*tPtr, runChain);
            });
        }
        audioTaskScheduler()->submitRealtimeTasksAndWait(m_trackTasks);
    } else
#endif
    {
        for (auto& t : m_tracks) {
            t.processed = false;

            bool runChain = true;
            if (filterTracks && !muse::contains(m_tracksToProcessWhenIdle, t.trackId)) {
                if (!drains(t)) {
                    if (t.compensation) {
                        t.compensation->markStale(); //! FontDaw (FD-232, S1)
                    }
                    continue;
                }
                runChain = false;
            }

            processChannel(t, runChain);
        }
    }
}

void Mixer::setNonMutedTrackCount(size_t count)
{
    m_nonMutedTrackCount = count;
}

bool Mixer::useMultithreading() const
{
#ifdef MUSE_THREADS_SUPPORT
    //! NOTE Offline the render runs on the engine thread while it holds its async queue lock,
    //! and a pool worker needs that same lock to register a channel port, which deadlocks.
    if (m_mode == ProcessMode::PlayingOffline) {
        return false;
    }

    if (m_nonMutedTrackCount < MIN_TRACK_COUNT_FOR_MULTITHREADING) {
        return false;
    }

    if (m_mode == ProcessMode::Idle) {
        if (m_tracksToProcessWhenIdle.size() < MIN_TRACK_COUNT_FOR_MULTITHREADING) {
            return false;
        }
    }

    return true;
#else
    return false;
#endif
}

void Mixer::setTracksToProcessWhenIdle(const std::unordered_set<TrackId>& trackIds)
{
    ONLY_AUDIO_ENGINE_THREAD;

    m_tracksToProcessWhenIdle = trackIds;
}

void Mixer::mixOutputFromChannel(float* outBuffer, const float* inBuffer, size_t bufferSize) const
{
    IF_ASSERT_FAILED(outBuffer && inBuffer) {
        return;
    }

    for (size_t i = 0; i < bufferSize; ++i) {
        outBuffer[i] += inBuffer[i];
    }
}

void Mixer::prepareAuxBuffers(size_t outBufferSize)
{
    for (auto& aux : m_auxTracks) {
        aux.processed = false;
        if (!aux.chain->fxChain()) {
            continue;
        }
        aux.buffer.resize(outBufferSize);
        std::fill(aux.buffer.begin(), aux.buffer.begin() + outBufferSize, 0.f);
    }
}

void Mixer::writeTrackToAuxBuffers(const float* trackBuffer, size_t outBufferSize, const AuxSendsParams& auxSends)
{
    for (aux_channel_idx_t auxIdx = 0; auxIdx < auxSends.size(); ++auxIdx) {
        if (auxIdx >= m_auxTracks.size()) {
            break;
        }

        TrackData& aux = m_auxTracks.at(auxIdx);
        if (!aux.chain->fxChain()) {
            continue;
        }

        const AuxSendParams& auxSend = auxSends.at(auxIdx);
        if (!auxSend.active || muse::is_zero(auxSend.signalAmount)) {
            continue;
        }

        float* auxBuffer = aux.buffer.data();
        float signalAmount = auxSend.signalAmount;

        for (size_t i = 0; i < outBufferSize; ++i) {
            auxBuffer[i] += trackBuffer[i] * signalAmount;
        }

        aux.processed = true;
    }
}

void Mixer::processAuxChannels(float* buffer, samples_t samplesPerChannel, bool compensate)
{
    const size_t outBufferSize = samplesPerChannel * m_outputSpec.audioChannelCount;

    for (TrackData& aux : m_auxTracks) {
        //! FontDaw (FD-232): an aux whose line still has frames in flight is processed until it has drained
        aux.compensationBusy = compensate && aux.compensation && aux.compensation->hasOutput();

        //! NOTE Process when the aux received a signal this block (aux.processed) and/or if
        //! it's not yet silent (e.g. reverb is still ringing out)
        if (!aux.processed && isChainSilent(aux.chain) && !aux.compensationBusy) {
            if (aux.compensation) {
                aux.compensation->markStale(); //! FontDaw (FD-232, S1)
            }
            continue;
        }

        float* auxBuffer = aux.buffer.data();
        aux.chain->process(auxBuffer, samplesPerChannel);

        if (compensate && aux.compensation) {
            aux.compensation->process(auxBuffer, samplesPerChannel);
        }

        //! NOTE If the signal is silent, do not write to the output buffer
        if (!isChainSilent(aux.chain) || aux.compensationBusy) {
            mixOutputFromChannel(buffer, auxBuffer, outBufferSize);
        }
    }
}

// FontDaw (FD-282): live notes play dry

Mixer::TrackData* Mixer::findTrack(const TrackId trackId)
{
    for (TrackData& t : m_tracks) {
        if (t.trackId == trackId) {
            return &t;
        }
    }

    return nullptr;
}

void Mixer::setLiveNotesSkipFx(bool skip)
{
    ONLY_AUDIO_ENGINE_THREAD;
    ONLY_ON_OPERATION_EXEC;

    m_liveNotesSkipFx = skip;
    if (!skip) {
        clearAllDry();
    }
}

void Mixer::setTrackCanGoDry(const TrackId trackId, bool canGoDry)
{
    ONLY_AUDIO_ENGINE_THREAD;
    ONLY_ON_OPERATION_EXEC;

    TrackData* track = findTrack(trackId);
    if (!track) {
        return;
    }

    track->canGoDry = canGoDry;
    if (!canGoDry && track->dry) {
        unsetDry(*track);
    }
}

//! A track with a generator insert (an effect that makes sound itself, e.g. a bound ARA insert) never goes dry:
//! bypassing the chain would silence it
bool Mixer::hasGeneratorInsert(const TrackData& track) const
{
    const FxChainPtr fxChain = track.chain ? track.chain->fxChain() : nullptr;
    if (!fxChain) {
        return false;
    }

    if (fxChain->shouldProcessDuringSilence()) {
        return true;
    }

    for (const auto& pair : fxChain->fxChainSpec()) {
        if (muse::contains(pair.second.categories, AudioFxCategory::FxGenerator)) {
            return true;
        }
    }

    return false;
}

void Mixer::setTrackDry(const TrackId trackId)
{
    ONLY_AUDIO_ENGINE_THREAD;
    ONLY_ON_OPERATION_EXEC;

    if (!m_liveNotesSkipFx || mode() != ProcessMode::Idle) {
        return;
    }

    TrackData* track = findTrack(trackId);
    if (!track || !track->canGoDry || track->dry || hasGeneratorInsert(*track)) {
        return;
    }

    track->dry = true;

    if (FxChainPtr fxChain = track->chain->fxChain()) {
        fxChain->setBypassed(true);
        //! The chain is skipped as a whole, so its nodes' bypass lines are not fed: they restart empty
        fxChain->markBypassLinesStale();
    }

    if (track->compensation) {
        track->compensation->clear();
    }
}

void Mixer::reapplyTrackDry(const TrackId trackId)
{
    ONLY_AUDIO_ENGINE_THREAD;
    ONLY_ON_OPERATION_EXEC;

    TrackData* track = findTrack(trackId);
    if (!track || !track->dry) {
        return;
    }

    if (hasGeneratorInsert(*track)) {
        unsetDry(*track);
        return;
    }

    //! The chain is a new one after a rebuild
    if (FxChainPtr fxChain = track->chain->fxChain()) {
        fxChain->setBypassed(true);
        fxChain->markBypassLinesStale();
    }
}

void Mixer::unsetDry(TrackData& track)
{
    track.dry = false;

    if (FxChainPtr fxChain = track.chain->fxChain()) {
        fxChain->setBypassed(false);
        //! While dry the effects did not run, so they still hold the audio from before the latch (a reverb
        //! tail, a latent effect's look-ahead): clear it, so none of it comes out after Play or Resume.
        //! This runs inside the operation that ends the latch (a mode change, the flag off, canGoDry off, a
        //! generator insert): a plugin's reset (VST: deactivate and reactivate) makes that operation's block
        //! wait, as a latency restart does (pollLatencyChanges). Here it lands at Play, not on a live note.
        fxChain->resetState();
    }
}

void Mixer::clearAllDry()
{
    for (TrackData& t : m_tracks) {
        if (t.dry) {
            unsetDry(t);
        }
    }
}

// FontDaw (FD-232): plugin delay compensation

bool Mixer::isCompensationActive() const
{
    if (m_planHasDelays || m_dryCompensation.hasOutput()) {
        return true;
    }

    for (const TrackData& t : m_tracks) {
        if (t.compensation && t.compensation->hasOutput()) {
            return true;
        }
    }

    for (const TrackData& aux : m_auxTracks) {
        if (aux.compensation && aux.compensation->hasOutput()) {
            return true;
        }
    }

    return false;
}

samples_t Mixer::delayOf(const std::map<TrackId, samples_t>& delays, TrackId trackId) const
{
    auto it = delays.find(trackId);
    return it != delays.end() ? it->second : 0;
}

//! The largest block a line must take at once. Generous, since a block can be larger than the spec says
//! (an export renders in its own block size)
static samples_t maxBlockFrames(const OutputSpec& spec)
{
    constexpr samples_t MIN_BLOCK = 8192;
    return std::max<samples_t>(spec.samplesPerChannel, MIN_BLOCK);
}

void Mixer::prepareLine(const dsp::CompensationDelay& line, samples_t delay, TrackId trackId,
                        std::map<TrackId, dsp::CompensationDelay::RingPtr>& rings) const
{
    if (delay == 0 || line.fits(delay, maxBlockFrames(m_outputSpec), m_outputSpec.audioChannelCount)) {
        return;
    }

    rings[trackId] = dsp::CompensationDelay::makeRing(m_outputSpec.audioChannelCount, delay, maxBlockFrames(m_outputSpec));
}

Mixer::PreparedCompensation Mixer::prepareCompensation(const CompensationPlan& plan)
{
    ONLY_AUDIO_ENGINE_THREAD;

    collectGarbage();

    PreparedCompensation prepared;
    prepared.plan = plan;

    for (const TrackData& t : m_tracks) {
        prepareLine(*t.compensation, delayOf(plan.trackDelays, t.trackId), t.trackId, prepared.rings);
    }

    for (const TrackData& aux : m_auxTracks) {
        prepareLine(*aux.compensation, delayOf(plan.auxDelays, aux.trackId), aux.trackId, prepared.rings);
    }

    if (plan.dryDelay > 0 && !m_dryCompensation.fits(plan.dryDelay, maxBlockFrames(m_outputSpec), m_outputSpec.audioChannelCount)) {
        prepared.dryRing = dsp::CompensationDelay::makeRing(m_outputSpec.audioChannelCount, plan.dryDelay,
                                                            maxBlockFrames(m_outputSpec));
    }

    return prepared;
}

void Mixer::applyLine(dsp::CompensationDelay& line, samples_t delay, dsp::CompensationDelay::RingPtr ring)
{
    if (ring) {
        if (auto old = line.adoptRing(std::move(ring))) {
            m_retiredRings.push_back(std::move(old));
        }
    }

    line.setDelay(delay);
}

void Mixer::applyCompensation(PreparedCompensation&& prepared)
{
    auto takeRing = [&prepared](TrackId trackId) {
        auto it = prepared.rings.find(trackId);
        return it != prepared.rings.end() ? std::move(it->second) : dsp::CompensationDelay::RingPtr();
    };

    for (TrackData& t : m_tracks) {
        applyLine(*t.compensation, delayOf(prepared.plan.trackDelays, t.trackId), takeRing(t.trackId));
    }

    for (TrackData& aux : m_auxTracks) {
        applyLine(*aux.compensation, delayOf(prepared.plan.auxDelays, aux.trackId), takeRing(aux.trackId));
    }

    applyLine(m_dryCompensation, prepared.plan.dryDelay, std::move(prepared.dryRing));

    //! FontDaw (FD-232, S4): inside the operation, so the audio thread never sees the buffer change
    const size_t bufferSize = m_outputSpec.samplesPerChannel * m_outputSpec.audioChannelCount;
    if (m_dryBuffer.size() < bufferSize) {
        m_dryBuffer.assign(bufferSize, 0.f);
    }

    m_compensationPlan = std::move(prepared.plan);
    m_planHasDelays = m_compensationPlan.mixerLatency > 0;
}

void Mixer::clearCompensation()
{
    for (TrackData& t : m_tracks) {
        if (t.compensation) {
            t.compensation->clear();
        }
    }

    for (TrackData& aux : m_auxTracks) {
        if (aux.compensation) {
            aux.compensation->clear();
        }
    }

    m_dryCompensation.clear();
}

void Mixer::collectGarbage()
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_retiredRings.clear();
}

//! FontDaw (FD-232, S1)
void Mixer::markAllLinesStale()
{
    for (TrackData& t : m_tracks) {
        if (t.compensation) {
            t.compensation->markStale();
        }
    }

    for (TrackData& aux : m_auxTracks) {
        if (aux.compensation) {
            aux.compensation->markStale();
        }
    }

    m_dryCompensation.markStale();
}

const CompensationPlan& Mixer::compensationPlan() const
{
    return m_compensationPlan;
}

samples_t Mixer::latencySamples() const
{
    return m_compensationPlan.mixerLatency;
}

std::string Mixer::dump() const
{
    std::stringstream ss;
    ss << "\n";
    ss << name() << ":";

    int indent = 2;

    ss << "\n";
    ss << std::string(indent, ' ') << "tracks: " << m_tracks.size();
    for (const auto& track : m_tracks) {
        ss << "\n";
        ss << std::string(indent, ' ') << "<--[" << track.trackId << "] " << track.chain->dump();
    }

    ss << "\n";
    ss << std::string(indent, ' ') << "auxs: " << m_auxTracks.size();
    for (const auto& aux : m_auxTracks) {
        ss << "\n";
        ss << std::string(indent, ' ') << "<--[" << aux.trackId << "] " << aux.chain->dump();
    }

    return ss.str();
}
