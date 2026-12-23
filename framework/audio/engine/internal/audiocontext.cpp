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
#include "audiocontext.h"

#include <chrono>
#include <map>
#include <thread>
#include <unordered_set>

#include "global/async/async.h"
#include "audio/common/audiosanitizer.h"
#include "audio/common/audioerrors.h"
#include "audio/common/audioutils.h"

#include "nodes/trackchain.h"
#include "dsp/audiomathutils.h"
#include "nodes/audiosourcenode.h"
#include "nodes/signalnode.h"
#include "nodes/automationcontrolnode.h"
#include "nodes/clipaudionode.h"
#include "codecs/audiodecoder.h"

#include "contextplayer.h"

#include "muse_framework_config.h"
#ifdef MUSE_MODULE_AUDIO_EXPORT
#include "export/soundtrackwriter.h"
#include "export/parallelsoundtrackwriter.h"
#endif

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;

AudioContext::AudioContext(const AudioCtxId& ctxId, IExecOperation* execOperation, const IProcessTiming* processTiming)
    : m_ctxId(ctxId)
    , m_execOperation(execOperation)
{
    m_player = std::make_shared<ContextPlayer>(this, execOperation, processTiming);

    m_playheadNode = std::make_shared<PlayheadNode>(std::static_pointer_cast<IPlayhead>(m_player));
    m_mixer = std::make_shared<Mixer>();

    m_masterTrack.id = MASTER_TRACK_ID;
    m_masterTrack.type = TrackType::Master_track;
    m_masterTrack.name = "Master";
    m_masterTrack.chain = std::make_shared<TrackChain>(MASTER_TRACK_ID, "Master");
}

AudioCtxId AudioContext::id() const
{
    return m_ctxId;
}

Ret AudioContext::init()
{
    m_mixer->init();

    // Make the chain: audiocontext <- playheadnode
    // <- mastertrackchain <- mastersignalnode <- mastercontrolnode <- masterfxchain
    // <- mixer
    AutomationControlNodePtr masterControlNode = std::make_shared<AutomationControlNode>();
    masterControlNode->setPlayheadPosition(std::static_pointer_cast<IPlayheadPosition>(m_player));

    m_masterTrack.chain->setSource(m_mixer);
    m_masterTrack.chain->setFxChain(nullptr); //!< NOTE Master fx chain is not exists yet
    m_masterTrack.chain->setControl(masterControlNode);
    m_masterTrack.chain->setSignal(std::make_shared<SignalNode>());
    m_masterTrack.chain->rebuild();

    m_masterTrack.chain->connect(m_playheadNode);

    LOGD() << "Master track chain: " << m_playheadNode->dump();

    m_player->isActiveChanged().onReceive(this, [this](bool isActive) {
        setMode(isActive ? ProcessMode::Playing : ProcessMode::Idle);
    });

    return make_ret(Ret::Code::Ok);
}

void AudioContext::deinit()
{
    ONLY_AUDIO_ENGINE_THREAD;

    removeAllTracks();

    m_player.reset();

    // Explicitly disconnect and clear all channel members before
    // async_disconnectAll() and before the destructor runs. This ensures
    // subscribers are disconnected while they're still alive, not during IoC
    // teardown when some may already be destroyed.
    m_trackRemoved = async::Channel<TrackId>();
    m_trackAdded = async::Channel<TrackId>();

    m_saveSoundTracksProgress = SaveSoundTrackProgressData();
    m_sourceParamsChanged = async::Channel<TrackId, AudioSourceParams>();
    m_controlParamsChanged = async::Channel<TrackId, ControlParams>();
    m_fxChainParamsChanged = async::Channel<TrackId, AudioFxChain>();
    m_auxSendsParamsChanged = async::Channel<TrackId, AuxSendsParams>();

    async_disconnectAll();
}

// Config
void AudioContext::onModeChanged(const ProcessMode mode)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (mode == ProcessMode::Idle) {
        updateTracksToProcessWhenIdle();
    }

    //! NOTE will be set on all nodes in the chain
    m_playheadNode->setMode(mode);
}

void AudioContext::onOutputSpecChanged(const OutputSpec& outputSpec)
{
    ONLY_AUDIO_ENGINE_THREAD;

    //! NOTE will be set on all nodes in the chain
    m_playheadNode->setOutputSpec(outputSpec);

    TimePosition currentPosition = m_player->currentPosition();
    if (currentPosition.isValid()) {
        m_player->seek(TimePosition::fromTime(currentPosition.time(), outputSpec.sampleRate));
    } else {
        m_player->seek(TimePosition::zero(outputSpec.sampleRate));
    }

    //! FontDaw (FD-232): plugins report their latency per setup; the cap depends on the sample rate.
    //! A spec change runs inside an engine operation
    clearAllCompensation();
    updateLatencyCompensation(ApplyIn::RunningOperation, true);
}

// Setup tracks
TrackId AudioContext::newTrackId() const
{
    static TrackId lastId = MASTER_TRACK_ID;
    ++lastId;
    return lastId;
}

namespace {
//! Reads and decodes a whole device. The device is not used after this returns.
RetVal<codec::PcmAudio> decodeDevice(io::IODevice* device)
{
    if (!device) {
        return RetVal<codec::PcmAudio>::make_ret(Err::InvalidAudioFilePath);
    }

    if (!device->isOpen() && !device->open(io::IODevice::ReadOnly)) {
        return RetVal<codec::PcmAudio>::make_ret(Err::InvalidAudioFilePath);
    }

    if (!device->seek(0)) {
        return RetVal<codec::PcmAudio>::make_ret(Err::InvalidAudioFilePath);
    }

    RetVal<codec::IAudioDecoderPtr> decoder = codec::makeDecoder(device->readData(), device->size());
    if (!decoder.ret) {
        return RetVal<codec::PcmAudio>::make_ret(decoder.ret);
    }

    return codec::decodeAll(*decoder.val);
}
}

RetVal2<TrackId, TrackParams> AudioContext::addTrack(const std::string& trackName,
                                                     io::IODevice* playbackData,
                                                     const TrackParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;

    using RetType = RetVal2<TrackId, TrackParams>;

    //! NOTE One clip: the whole file from time zero.
    //! The device is read here, once, and is not used after this call returns
    RetVal<codec::PcmAudio> audio = decodeDevice(playbackData);
    if (!audio.ret) {
        return RetType::make_ret(audio.ret);
    }

    static const std::string FILE_KEY = "file";

    AudioClip clip;
    clip.sourceKey = FILE_KEY;
    clip.lengthSecs = audio.val.isValid() ? static_cast<double>(audio.val.frames()) / audio.val.sampleRate : 0.0;

    ClipAudioNode::Sources sources;
    sources.emplace(FILE_KEY, std::make_shared<const codec::PcmAudio>(std::move(audio.val)));

    ClipAudioNodePtr source = std::make_shared<ClipAudioNode>(std::move(sources), AudioClipList { clip });
    return addClipTrack(trackName, source, params);
}

RetVal2<TrackId, TrackParams> AudioContext::addTrack(const std::string& trackName,
                                                     const AudioClipTrackData& data,
                                                     const TrackParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;

    using RetType = RetVal2<TrackId, TrackParams>;

    //! NOTE Every device is read here, once, and is not used after this call returns.
    //! A source that cannot be read or decoded is left out (its clips are dropped when the list is
    //! built), so one bad file does not silence the others. Only a track none of whose sources can be
    //! read is refused.
    ClipAudioNode::Sources sources;
    Ret lastError = make_ret(Err::InvalidAudioFilePath);
    for (const AudioClipSource& s : data.sources) {
        if (s.key.empty() || sources.find(s.key) != sources.end()) {
            LOGE() << "audio clip source without a key, or with a key used twice: left out";
            continue;
        }

        RetVal<codec::PcmAudio> audio = decodeDevice(reinterpret_cast<io::IODevice*>(s.device));
        if (!audio.ret) {
            LOGE() << "audio clip source " << s.key << " cannot be decoded, its clips stay silent: " << audio.ret.toString();
            lastError = audio.ret;
            continue;
        }

        sources.emplace(s.key, std::make_shared<const codec::PcmAudio>(std::move(audio.val)));
    }

    if (sources.empty() && !data.sources.empty()) {
        return RetType::make_ret(lastError);
    }

    ClipAudioNodePtr source = std::make_shared<ClipAudioNode>(std::move(sources), data.clips);
    source->listenToClipChanges(data.clipsChanged);

    return addClipTrack(trackName, source, params);
}

RetVal2<TrackId, TrackParams> AudioContext::addClipTrack(const std::string& trackName, AudioSourceNodePtr source,
                                                         const TrackParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;

    using RetType = RetVal2<TrackId, TrackParams>;

    TrackId trackId = newTrackId();

    source->setOutputSpec(outputSpec());
    source->applyInputParams(params.source);

    // The same chain as an event track has: signalnode <- controlnode <- fxnode[] <- source
    AutomationControlNodePtr controlNode = std::make_shared<AutomationControlNode>();
    controlNode->setPlayheadPosition(std::static_pointer_cast<IPlayheadPosition>(m_player));

    TrackChainPtr trackChain = std::make_shared<TrackChain>(trackId, trackName);
    trackChain->setOutputSpec(outputSpec());
    trackChain->setMode(mode());
    trackChain->setSource(source);
    trackChain->setFxChain(nullptr); // will be added later
    trackChain->setControl(controlNode);
    trackChain->setSignal(std::make_shared<SignalNode>());
    trackChain->rebuild();

    Ret ret = m_mixer->addTrack(trackChain, params.auxSends);
    if (!ret) {
        return RetType::make_ret(ret);
    }

    // Make track info
    Track track;
    track.type = TrackType::Sound_track;
    track.id = trackId;
    track.name = trackName;
    track.params = params;
    track.chain = trackChain;

    onFxChainParamsChanged(track, params.fxChain);
    onControlParamsChanged(track, params.control);

    doAddTrack(track);

    return RetType::make_ok(trackId, track.params);
}

RetVal2<TrackId, TrackParams> AudioContext::addTrack(const std::string& trackName,
                                                     const mpe::PlaybackData& playbackData,
                                                     const TrackParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;

    using RetType = RetVal2<TrackId, TrackParams>;

    if (!playbackData.setupData.isValid()) {
        return RetType::make_ret(Err::InvalidSetupData);
    }

    TrackId trackId = newTrackId();

    auto onOffStreamReceived = [this, trackId]() {
        this->onOffStreamReceived(trackId);
    };

    // Make source
    RetVal<AudioSourceNodePtr> source = audioFactory()->makeEventSource(trackId, playbackData, params.source, onOffStreamReceived);
    if (!source.ret) {
        return RetType::make_ret(source.ret);
    }

    source.val->setPlayheadPosition(std::static_pointer_cast<IPlayheadPosition>(m_player));

    AutomationControlNodePtr controlNode = std::make_shared<AutomationControlNode>();
    controlNode->setPlayheadPosition(std::static_pointer_cast<IPlayheadPosition>(m_player));

    TrackChainPtr trackChain = std::make_shared<TrackChain>(trackId, trackName);
    trackChain->setOutputSpec(outputSpec());
    trackChain->setMode(mode());
    trackChain->setSource(source.val);
    trackChain->setFxChain(nullptr); // will be added later
    trackChain->setControl(controlNode);
    trackChain->setSignal(std::make_shared<SignalNode>());
    trackChain->rebuild();

    Ret ret = m_mixer->addTrack(trackChain, params.auxSends);
    if (!ret) {
        return RetType::make_ret(ret);
    }

    // Make track info
    Track track;
    track.type = TrackType::Event_track;
    track.id = trackId;
    track.name = trackName;
    track.params = params;
    track.chain = trackChain;

    track.params.source = source.val->inputParams();

    onFxChainParamsChanged(track, params.fxChain);
    onControlParamsChanged(track, params.control);

    doAddTrack(track);

    return RetType::make_ok(trackId, track.params);
}

RetVal2<TrackId, TrackParams> AudioContext::addAuxTrack(const std::string& trackName,
                                                        const TrackParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;

    using RetType = RetVal2<TrackId, TrackParams>;

    TrackId trackId = newTrackId();

    AutomationControlNodePtr controlNode = std::make_shared<AutomationControlNode>();
    controlNode->setPlayheadPosition(std::static_pointer_cast<IPlayheadPosition>(m_player));

    TrackChainPtr trackChain = std::make_shared<TrackChain>(trackId, trackName);
    trackChain->setOutputSpec(outputSpec());
    trackChain->setMode(mode());
    trackChain->setFxChain(nullptr); // will be added later
    trackChain->setControl(controlNode);
    trackChain->setSignal(std::make_shared<SignalNode>());
    trackChain->rebuild();

    Ret ret = m_mixer->addAuxTrack(trackChain);
    if (!ret) {
        return RetType::make_ret(ret);
    }

    // Make track info
    Track track;
    track.type = TrackType::Aux_track;
    track.id = trackId;
    track.name = trackName;
    track.params = params;
    track.chain = trackChain;

    onFxChainParamsChanged(track, params.fxChain);
    onControlParamsChanged(track, params.control);

    doAddTrack(track);

    return RetType::make_ok(trackId, track.params);
}

void AudioContext::doAddTrack(const Track& track)
{
    ONLY_AUDIO_ENGINE_THREAD;
    const TrackId trackId = track.id;

    if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(track.chain->source())) {
        source->seek(m_player->currentPosition());
        source->inputParamsChanged().onReceive(this, [this, trackId](const AudioInputParams& params) {
            m_sourceParamsChanged.send(trackId, params);
        });
    }

    m_tracks.push_back(track);
    m_trackAdded.send(trackId);

    updateNonMutedTrackCount();

    //! FontDaw (FD-232): adding a track runs inside the request's LongOperation. Forced: new fx nodes need
    //! their bypass lines even when the latencies did not change
    updateLatencyCompensation(ApplyIn::RunningOperation, true);
}

void AudioContext::onSourceParamsChanged(Track& track, const AudioSourceParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(track.chain->source())) {
        source->applyInputParams(params);
    }

    track.params.source = params;
}

void AudioContext::onControlParamsChanged(Track& track, const ControlParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (auto control = track.chain->control()) {
        const bool mutedChanged = control->muted() != params.muted;

        control->setVolume(params.volume);
        control->setPan(params.balance);
        control->setMuted(params.muted);

        //! FontDaw (FD-216): the master's Mastering mode; it is applied after the master chain in doSelfProcess
        if (&track == &m_masterTrack) {
            m_masterClipsAtFullScale.store(params.clipAtFullScale, std::memory_order_relaxed);
        }

        //! NOTE For regular tracks
        if (mutedChanged && !params.muted && track.chain->source()) {
            if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(track.chain->source())) {
                source->seek(m_player->currentPosition());
            }
        }
    }

    track.params.control = params;

    updateNonMutedTrackCount();
}

void AudioContext::updateNonMutedTrackCount()
{
    ONLY_AUDIO_ENGINE_THREAD;
    size_t count = 0;
    for (const Track& t : m_tracks) {
        if (auto control = t.chain->control()) {
            if (!control->muted()) {
                count++;
            }
        }
    }
    m_mixer->setNonMutedTrackCount(count);
}

void AudioContext::onFxChainParamsChanged(Track& track, const AudioFxChain& params)
{
    ONLY_AUDIO_ENGINE_THREAD;

    const TrackId trackId = track.id;
    std::shared_ptr<IPlayheadPosition> playheadPosition = std::static_pointer_cast<IPlayheadPosition>(m_player);

    // Make fx chain
    //! FontDaw (FD-349 shared-master-fx): each window's master has effects of its own
    const TrackId fxTrackId = trackId == MASTER_TRACK_ID ? masterFxTrackId(m_ctxId) : trackId;
    FxChainPtr fxChain = audioFactory()->makeTrackFxChain(fxTrackId, params);
    fxChain->setPlayheadPosition(playheadPosition);
    fxChain->fxChainSpecChanged().onReceive(this, [this, trackId](const AudioFxChain& fxChainSpec) {
        if (Track* t = this->track(trackId)) {
            t->params.fxChain = fxChainSpec;
            m_fxChainParamsChanged.send(trackId, t->params.fxChain);
        }
    });

    fxChain->shouldProcessDuringSilenceChanged().onReceive(this, [this, trackId](bool shouldProcess) {
        onShouldProcessDuringSilenceChanged(trackId, shouldProcess);
    });

    //! FontDaw (FD-232): the effects kept from the old chain keep their bypass lines (a bypass toggle makes a
    //! new chain around the same processors). This runs inside the request's operation
    if (FxChainPtr oldFxChain = track.chain->fxChain()) {
        fxChain->takeBypassLinesFrom(*oldFxChain);
    }

    track.chain->setFxChain(fxChain);
    track.chain->rebuild();

    track.params.fxChain = fxChain->fxChainSpec();

    //! FontDaw (FD-282): a dry track stays dry with its new chain (a new track, whose first chain addTrack sets here, is not dry)
    m_mixer->reapplyTrackDry(trackId);
}

// FontDaw (FD-232): plugin delay compensation (design: docs/fontdaw/design/delay-compensation)

std::vector<FxChainPtr> AudioContext::allFxChains() const
{
    std::vector<FxChainPtr> chains;
    for (const Track& t : m_tracks) {
        if (FxChainPtr fx = t.chain->fxChain()) {
            chains.push_back(fx);
        }
    }

    if (FxChainPtr fx = m_masterTrack.chain->fxChain()) {
        chains.push_back(fx);
    }

    return chains;
}

//! FontDaw (FD-221): all tracks, the aux channels and the master. Inside an engine operation
void AudioContext::setPlayheadOfAllTracks(const PlayheadPositionPtr& playheadPosition)
{
    for (const Track& t : m_tracks) {
        t.chain->setPlayheadPosition(playheadPosition);
    }
    m_masterTrack.chain->setPlayheadPosition(playheadPosition);
}

PathLatencies AudioContext::collectLatencies() const
{
    PathLatencies latencies;
    for (const Track& t : m_tracks) {
        if (t.type == TrackType::Aux_track) {
            latencies.auxes[t.id] = t.chain->latencySamples();
        } else {
            latencies.tracks[t.id] = t.chain->latencySamples();
        }
    }

    //! The master's FX CHAIN only: the master TrackChain's source is the mixer, which reports the
    //! applied mixerLatency, so reading the chain would make the plan feed on itself
    if (FxChainPtr fx = m_masterTrack.chain->fxChain()) {
        latencies.master = fx->latencySamples();
    }

    return latencies;
}

void AudioContext::updateLatencyCompensation(ApplyIn in, bool force)
{
    ONLY_AUDIO_ENGINE_THREAD;

    if (!m_player || !m_mixer) {
        return;
    }

    PathLatencies latencies = collectLatencies();
    if (!force && m_hasAppliedLatencies && latencies == m_appliedLatencies) {
        return;
    }

    //! The mixer's spec, not the context's: during an export it is the export's (M1)
    const OutputSpec spec = m_mixer->outputSpec();
    const samples_t cap = static_cast<samples_t>(MAX_COMPENSATION_SECS * spec.sampleRate);
    CompensationPlan plan = makeCompensationPlan(latencies, cap);
    if (plan.capped) {
        LOGW() << "Plugin delay compensation: a latency is above the cap of " << cap << " frames; compensated up to it";
    }

    //! Allocation, outside the apply
    const samples_t maxBlock = std::max<samples_t>(spec.samplesPerChannel, 8192);
    std::vector<FxChainPtr> fxChains = allFxChains();
    for (const FxChainPtr& fx : fxChains) {
        fx->prepareBypassLines(spec, maxBlock);
    }
    const samples_t total = plan.total;
    auto prepared = std::make_shared<Mixer::PreparedCompensation>(m_mixer->prepareCompensation(plan));

    Operation apply = [this, prepared, fxChains, total, spec]() {
        m_mixer->applyCompensation(std::move(*prepared));
        for (const FxChainPtr& fx : fxChains) {
            fx->applyBypassLines(spec);
        }
        m_player->setCompensationLatency(total);
    };

    if (in == ApplyIn::OwnQuickOperation && m_execOperation) {
        m_execOperation->execOperation(OperationType::QuickOperation, apply);
    } else {
        apply();
    }

    m_appliedLatencies = std::move(latencies);
    m_hasAppliedLatencies = true;

    LOGI() << "Plugin delay compensation: tracks " << plan.trackMax << ", auxes " << plan.auxMax
           << ", master " << m_appliedLatencies.master << ", total " << plan.total << " frames";
}

//! FontDaw (FD-232): zeroes the mixer's lines and every fx node's bypass line (seek, the user's stop, export).
//! Call only while nothing is processing
void AudioContext::clearAllCompensation()
{
    m_mixer->clearCompensation();
    for (const FxChainPtr& fx : allFxChains()) {
        fx->clearBypassLines();
    }
}

#ifdef MUSE_MODULE_AUDIO_EXPORT
//! FontDaw (FD-232): the multi-file export's compensation: the same plan as the mixer's, made from the latencies
//! at the export's spec; the aux latencies are the larger of the live aux and the workers' copies
soundtrack::ExportCompensation AudioContext::makeExportCompensation(const std::map<TrackId, size_t>& trackIndexById,
                                                                                         const OutputSpec& spec)
{
    PathLatencies latencies = collectLatencies();

    const std::vector<const Track*> auxes = auxTracks();
    for (size_t auxIdx = 0; auxIdx < auxes.size(); ++auxIdx) {
        samples_t latency = latencies.auxes[auxes.at(auxIdx)->id];
        for (const auto& auxChannels : m_exportAuxChannels) {
            if (auxIdx < auxChannels.size() && auxChannels.at(auxIdx)) {
                const samples_t copyLatency = auxChannels.at(auxIdx)->latencySamples();
                if (copyLatency != latency) {
                    LOGW() << "Export: an aux copy reports another latency than the aux (" << copyLatency << ", " << latency << ")";
                }
                latency = std::max(latency, copyLatency);
            }
        }
        latencies.auxes[auxes.at(auxIdx)->id] = latency;
    }

    const samples_t cap = static_cast<samples_t>(MAX_COMPENSATION_SECS * spec.sampleRate);
    const CompensationPlan plan = makeCompensationPlan(latencies, cap);

    //! The bypass lines of the borrowed tracks and of the copies, at the export's spec
    const samples_t maxBlock = std::max<samples_t>(spec.samplesPerChannel, 8192);
    std::vector<FxChainPtr> fxChains = allFxChains();
    for (const auto& auxChannels : m_exportAuxChannels) {
        for (const TrackChainPtr& aux : auxChannels) {
            if (aux && aux->fxChain()) {
                fxChains.push_back(aux->fxChain());
            }
        }
    }
    for (const FxChainPtr& fx : fxChains) {
        fx->prepareBypassLines(spec, maxBlock);
        fx->applyBypassLines(spec);
        fx->clearBypassLines();
    }

    soundtrack::ExportCompensation compensation;
    compensation.trackDelays.assign(trackIndexById.size(), 0);
    for (const auto& [trackId, index] : trackIndexById) {
        auto it = plan.trackDelays.find(trackId);
        if (it != plan.trackDelays.end() && index < compensation.trackDelays.size()) {
            compensation.trackDelays[index] = it->second;
        }
    }

    compensation.auxDelays.assign(auxes.size(), 0);
    for (size_t auxIdx = 0; auxIdx < auxes.size(); ++auxIdx) {
        auto it = plan.auxDelays.find(auxes.at(auxIdx)->id);
        if (it != plan.auxDelays.end()) {
            compensation.auxDelays[auxIdx] = it->second;
        }
    }

    compensation.dryDelay = plan.dryDelay;
    //! FontDaw (FD-218 step 2, not built): when the files go through the master, the trim gains plan.total
    compensation.trim = plan.mixerLatency;

    LOGI() << "Export delay compensation: trim " << compensation.trim << " frames";
    return compensation;
}
#endif

void AudioContext::pollLatencyChanges()
{
    ONLY_AUDIO_ENGINE_THREAD;

    //! Replaced rings are freed one step later than the apply (S-d)
    m_mixer->collectGarbage();
    std::vector<FxChainPtr> fxChains = allFxChains();
    for (const FxChainPtr& fx : fxChains) {
        fx->collectGarbage();
    }

    //! kLatencyChanged in two steps (S-a): first the restart, while nothing processes, then the plan,
    //! allocated outside any operation and applied in its own
    bool restart = false;
    for (const Track& t : m_tracks) {
        restart = restart || t.chain->latencyRestartRequested();
    }
    restart = restart || m_masterTrack.chain->latencyRestartRequested();

    if (restart) {
        Operation op = [this]() {
            for (Track& t : m_tracks) {
                if (t.chain->latencyRestartRequested()) {
                    t.chain->restartForLatencyChange();
                }
            }
            if (FxChainPtr fx = m_masterTrack.chain->fxChain()) {
                if (fx->latencyRestartRequested()) {
                    fx->restartForLatencyChange();
                }
            }
        };

        if (m_execOperation) {
            m_execOperation->execOperation(OperationType::QuickOperation, op);
        } else {
            op();
        }
    }

    updateLatencyCompensation(ApplyIn::OwnQuickOperation);
}

const CompensationPlan& AudioContext::compensationPlan() const
{
    return m_mixer->compensationPlan();
}

void AudioContext::onAuxSendsParamsChanged(Track& track, const AuxSendsParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;

    m_mixer->setAuxSends(track.id, params);

    track.params.auxSends = params;
}

void AudioContext::removeTrack(const TrackId trackId)
{
    ONLY_AUDIO_ENGINE_THREAD;

    auto it = std::find_if(m_tracks.begin(), m_tracks.end(), [trackId](const Track& t) {
        return t.id == trackId;
    });

    if (it == m_tracks.end()) {
        return;
    }

    Track track = *it;
    if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(track.chain->source())) {
        source->inputParamsChanged().disconnect(this);
    }

    m_mixer->removeTrack(trackId);
    m_tracks.erase(it);
    muse::remove(m_tracksToProcessWhenIdle, trackId);

    muse::remove(m_offStreamTracks, trackId);
    muse::remove(m_prevOffStreamTracks, trackId);

    m_trackRemoved.send(trackId);

    //! FontDaw (FD-232): removing a track runs inside the request's LongOperation
    updateLatencyCompensation(ApplyIn::RunningOperation);
}

void AudioContext::removeAllTracks()
{
    ONLY_AUDIO_ENGINE_THREAD;

    for (const TrackId& id : trackIdList().val) {
        removeTrack(id);
    }
}

async::Channel<TrackId> AudioContext::trackAdded() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_trackAdded;
}

async::Channel<TrackId> AudioContext::trackRemoved() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_trackRemoved;
}

RetVal<TrackIdList> AudioContext::trackIdList() const
{
    ONLY_AUDIO_ENGINE_THREAD;

    TrackIdList result;
    result.reserve(m_tracks.size());

    for (const auto& t : m_tracks) {
        result.push_back(t.id);
    }

    return RetVal<TrackIdList>::make_ok(result);
}

const AudioContext::Track* AudioContext::track(const TrackId id) const
{
    ONLY_AUDIO_ENGINE_THREAD;

    if (id == MASTER_TRACK_ID) {
        return &m_masterTrack;
    }

    for (const Track& t : m_tracks) {
        if (t.id == id) {
            return &t;
        }
    }
    return nullptr;
}

AudioContext::Track* AudioContext::track(const TrackId id)
{
    ONLY_AUDIO_ENGINE_THREAD;

    if (id == MASTER_TRACK_ID) {
        return &m_masterTrack;
    }

    for (Track& t : m_tracks) {
        if (t.id == id) {
            return &t;
        }
    }
    return nullptr;
}

RetVal<TrackName> AudioContext::trackName(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;

    if (const Track* t = track(trackId)) {
        return RetVal<TrackName>::make_ok(t->name);
    }

    return RetVal<TrackName>::make_ret((int)Err::InvalidTrackId, "no track");
}

AudioSourceNodePtr AudioContext::trackSource(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (const Track* t = track(trackId)) {
        return std::dynamic_pointer_cast<AudioSourceNode>(t->chain->source());
    }
    return nullptr;
}

std::vector<AudioSourceNodePtr> AudioContext::allTracksSources() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    std::vector<AudioSourceNodePtr> result;
    result.reserve(m_tracks.size());
    for (const Track& t : m_tracks) {
        if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(t.chain->source())) {
            result.push_back(source);
        }
    }
    return result;
}

void AudioContext::onOffStreamReceived(const TrackId trackId)
{
    ONLY_AUDIO_ENGINE_THREAD;

    //! NOTE The events sent together (e.g. a chord across several instruments) arrive within a short interval
    static constexpr std::chrono::milliseconds BATCH_INTERVAL(20);

    const auto now = std::chrono::steady_clock::now();
    if (now - m_lastOffStreamTime > BATCH_INTERVAL) {
        m_prevOffStreamTracks = std::move(m_offStreamTracks);
        m_offStreamTracks.clear();
    }

    m_lastOffStreamTime = now;
    m_offStreamTracks.insert(trackId);

    updateTracksToProcessWhenIdle();

    //! FontDaw (FD-282): a preview while idle plays dry (the mixer checks the conditions)
    m_mixer->setTrackDry(trackId);
}

void AudioContext::updateTracksToProcessWhenIdle()
{
    std::unordered_set<TrackId> tracksToProcess = m_tracksToProcessWhenIdle;
    tracksToProcess.insert(m_prevOffStreamTracks.cbegin(), m_prevOffStreamTracks.cend());
    tracksToProcess.insert(m_offStreamTracks.cbegin(), m_offStreamTracks.cend());

    m_mixer->setTracksToProcessWhenIdle(tracksToProcess);
}

void AudioContext::onShouldProcessDuringSilenceChanged(const TrackId trackId, bool shouldProcess)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (shouldProcess) {
        m_tracksToProcessWhenIdle.insert(trackId);
    } else {
        muse::remove(m_tracksToProcessWhenIdle, trackId);
    }

    updateTracksToProcessWhenIdle();
}

// Sources
AudioResourceMetaList AudioContext::availableInputResources() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return audioFactory()->availableInputResources();
}

SoundPresetList AudioContext::availableSoundPresets(const AudioResourceMeta& resourceMeta) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return audioFactory()->availableSoundPresets(resourceMeta);
}

RetVal<TrackParams> AudioContext::params(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (const Track* t = track(trackId)) {
        return RetVal<TrackParams>::make_ok(t->params);
    }

    return RetVal<TrackParams>::make_ret(Err::InvalidTrackId);
}

void AudioContext::setSourceParams(const TrackId trackId, const AudioSourceParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (Track* t = track(trackId)) {
        if (t->params.source != params) {
            onSourceParamsChanged(*t, params);
            m_sourceParamsChanged.send(trackId, t->params.source);
            //! FontDaw (FD-232): a new instrument may have another latency (a LongOperation request)
            updateLatencyCompensation(ApplyIn::RunningOperation, true);
        }
    }
}

void AudioContext::setControlParams(const TrackId trackId, const ControlParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (Track* t = track(trackId)) {
        if (t->params.control != params) {
            onControlParamsChanged(*t, params);
            m_controlParamsChanged.send(trackId, t->params.control);
        }
    }
}

void AudioContext::setFxChainParams(const TrackId trackId, const AudioFxChain& params)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (Track* t = track(trackId)) {
        if (t->params.fxChain != params) {
            onFxChainParamsChanged(*t, params);
            m_fxChainParamsChanged.send(trackId, t->params.fxChain);
            //! FontDaw (FD-232): a new fx chain (a LongOperation request). Forced: its new fx nodes need their
            //! bypass lines even when the chain's latency is the same as before
            updateLatencyCompensation(ApplyIn::RunningOperation, true);
        }
    }
}

//! FontDaw (FD-282)
void AudioContext::setLiveNotesSkipFx(bool skip)
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_mixer->setLiveNotesSkipFx(skip);
}

//! FontDaw (FD-282)
void AudioContext::setTrackCanGoDry(const TrackId trackId, bool canGoDry)
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_mixer->setTrackCanGoDry(trackId, canGoDry);
}

void AudioContext::setAuxSendsParams(const TrackId trackId, const AuxSendsParams& params)
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (Track* t = track(trackId)) {
        if (t->params.auxSends != params) {
            onAuxSendsParamsChanged(*t, params);
            m_auxSendsParamsChanged.send(trackId, t->params.auxSends);
        }
    }
}

async::Channel<TrackId, AudioSourceParams> AudioContext::sourceParamsChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_sourceParamsChanged;
}

async::Channel<TrackId, ControlParams> AudioContext::controlParamsChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_controlParamsChanged;
}

async::Channel<TrackId, AudioFxChain> AudioContext::fxChainParamsChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_fxChainParamsChanged;
}

async::Channel<TrackId, AuxSendsParams> AudioContext::auxSendsParamsChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_auxSendsParamsChanged;
}

void AudioContext::processInput(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (const Track* t = track(trackId)) {
        if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(t->chain->source())) {
            source->processInput();
        }
    }
}

RetVal<InputProcessingProgress> AudioContext::inputProcessingProgress(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (const Track* t = track(trackId)) {
        if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(t->chain->source())) {
            return RetVal<InputProcessingProgress>::make_ok(source->inputProcessingProgress());
        }
    }

    return make_ret(Err::InvalidTrackId);
}

void AudioContext::clearCache(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (const Track* t = track(trackId)) {
        if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(t->chain->source())) {
            source->clearCache();
        }
    }
}

void AudioContext::clearSources()
{
    ONLY_AUDIO_ENGINE_THREAD;
    audioFactory()->clearSynthSources();
}

AudioResourceMetaList AudioContext::availableOutputResources() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return audioFactory()->availableOutputResources();
}

RetVal<AudioSignalChanges> AudioContext::signalChanges(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (const Track* t = track(trackId)) {
        if (auto signal = t->chain->signal()) {
            return RetVal<AudioSignalChanges>::make_ok(signal->audioSignalChanges());
        }
    }

    return RetVal<AudioSignalChanges>::make_ret(Err::InvalidTrackId);
}

RetVal<AutomatedControlParamsChanges> AudioContext::automatedControlParamsChanges(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;
    if (const Track* t = track(trackId)) {
        if (auto control = t->chain->control()) {
            return RetVal<AutomatedControlParamsChanges>::make_ok(control->automatedControlParamsChanges());
        }
    }

    return RetVal<AutomatedControlParamsChanges>::make_ret(Err::InvalidTrackId);
}

void AudioContext::clearMasterOutputParams()
{
    ONLY_AUDIO_ENGINE_THREAD;
    setControlParams(MASTER_TRACK_ID, ControlParams());
    setFxChainParams(MASTER_TRACK_ID, AudioFxChain());
}

void AudioContext::clearAllFx()
{
    ONLY_AUDIO_ENGINE_THREAD;
    audioFactory()->clearAllFx();
}

// Play
async::Promise<Ret> AudioContext::prepareToPlay()
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->prepareToPlay();
}

void AudioContext::play(const secs_t delay)
{
    LOGD() << "\nAudioContext chain: " << m_playheadNode->dump();

    ONLY_AUDIO_ENGINE_THREAD;
    m_player->play(delay);
}

void AudioContext::seek(const secs_t newPosition, const bool flushSound)
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_player->seek(TimePosition::fromTime(newPosition, m_outputSpec.sampleRate), flushSound);
    //! FontDaw (FD-232): old audio must not play after the jump; a seek runs inside an engine operation
    clearAllCompensation();
}

void AudioContext::stop()
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_player->stop();
    //! FontDaw (FD-232): the user's stop clears the lines (pause and the natural end let them drain)
    clearAllCompensation();
}

void AudioContext::pause()
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_player->pause();
}

void AudioContext::resume(const secs_t delay)
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_player->resume(delay);
}

void AudioContext::setDuration(const secs_t duration)
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_player->setDuration(duration);
}

Ret AudioContext::setLoop(const secs_t from, const secs_t to)
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->setLoop(from, to);
}

void AudioContext::resetLoop()
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_player->resetLoop();
}

void AudioContext::setMusicalTimeMap(MusicalTimeMap map)
{
    ONLY_AUDIO_ENGINE_THREAD;
    m_player->setMusicalTimeMap(std::move(map));
}

PlaybackStatus AudioContext::playbackStatus() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->playbackStatus();
}

async::Channel<PlaybackStatus> AudioContext::playbackStatusChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->playbackStatusChanged();
}

secs_t AudioContext::playbackPosition() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->playbackPosition();
}

async::Channel<secs_t> AudioContext::playbackPositionChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->playbackPositionChanged();
}

PlaybackPositionAnchor AudioContext::playbackPositionAnchor() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->playbackPositionAnchor();
}

async::Channel<PlaybackPositionAnchor> AudioContext::playbackPositionAnchorChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_player->playbackPositionAnchorChanged();
}

// Export
async::Promise<RetVal<SoundTrackResult> > AudioContext::saveSoundTrack(io::IODevice& dstDevice, const SoundTrackFormat& format)
{
    return async::make_promise<RetVal<SoundTrackResult> >([this, &dstDevice, format](auto resolve, auto) {
        ONLY_AUDIO_ENGINE_THREAD;

#ifdef MUSE_MODULE_AUDIO_EXPORT
        //! NOTE The engine keeps handling requests while an export waits (e.g. for online sounds),
        //! so a second export could start meanwhile; it would share this one's state
        if (m_isSavingSoundTracks) {
            return resolve(RetVal<SoundTrackResult>::make_ret(make_ret(Err::ExportInProgress, "another export is in progress")));
        }
        m_isSavingSoundTracks = true;

        //! NOTE These engine state changes must run inside execOperation so they are
        // synchronized with the audio driver process (see doSaveSoundTrack).
        Operation prepare = [this]() {
            m_player->stop();
            m_player->seek(TimePosition::zero(m_outputSpec.sampleRate));
        };
        if (m_execOperation) {
            m_execOperation->execOperation(OperationType::LongOperation, prepare);
        } else {
            prepare();
        }

        const bool lazyProcessingWasEnabled = configuration()->isLazyProcessingOfOnlineSoundsEnabled();
        configuration()->setIsLazyProcessingOfOnlineSoundsEnabled(false);

        listenInputProcessing([this, &dstDevice, format, lazyProcessingWasEnabled, resolve](Ret ret) {
            RetVal<SoundTrackResult> result = RetVal<SoundTrackResult>::make_ret(ret);
            if (ret) {
                result = doSaveSoundTrack(dstDevice, format);
            }

            configuration()->setIsLazyProcessingOfOnlineSoundsEnabled(lazyProcessingWasEnabled);
            m_isSavingSoundTracks = false;
            (void)resolve(result);
        });

        return async::Promise<RetVal<SoundTrackResult> >::dummy_result();
#else
        return resolve(RetVal<SoundTrackResult>::make_ret(make_ret(Err::DisabledAudioExport, "audio export is disabled")));
#endif
    });
}

//! Renders several files at the same time (see export/README.md): waits for online sounds,
//! validates the targets, prepares the effect copies, then runs the parallel export.
//! Only one export can run at a time.
async::Promise<RetVal<SoundTrackResult> > AudioContext::saveSoundTracks(const SoundTrackTargetList& targets, const SoundTrackFormat& format,
                                                                          const SoundTracksExportOptions& options)
{
    return async::make_promise<RetVal<SoundTrackResult> >([this, targets, format, options](auto resolve, auto) {
        ONLY_AUDIO_ENGINE_THREAD;

#ifdef MUSE_MODULE_AUDIO_EXPORT
        //! NOTE See saveSoundTrack(): one export at a time
        if (m_isSavingSoundTracks) {
            return resolve(RetVal<SoundTrackResult>::make_ret(make_ret(Err::ExportInProgress, "another export is in progress")));
        }
        m_isSavingSoundTracks = true;

        //! NOTE These engine state changes must run inside execOperation so they are
        // synchronized with the audio driver process (see doSaveSoundTracks).
        Operation prepare = [this]() {
            m_player->stop();
            m_player->seek(TimePosition::zero(m_outputSpec.sampleRate));
        };
        if (m_execOperation) {
            m_execOperation->execOperation(OperationType::LongOperation, prepare);
        } else {
            prepare();
        }

        const bool lazyProcessingWasEnabled = configuration()->isLazyProcessingOfOnlineSoundsEnabled();
        configuration()->setIsLazyProcessingOfOnlineSoundsEnabled(false);

        listenInputProcessing([this, targets, format, options, lazyProcessingWasEnabled, resolve](Ret ret) {
            auto finish = [this, lazyProcessingWasEnabled, resolve](const RetVal<SoundTrackResult>& result) {
                configuration()->setIsLazyProcessingOfOnlineSoundsEnabled(lazyProcessingWasEnabled);
                m_isSavingSoundTracks = false;
                (void)resolve(result);
            };

            if (ret) {
                ret = validateSoundTrackTargets(targets);
            }

            if (!ret) {
                finish(RetVal<SoundTrackResult>::make_ret(ret));
                return;
            }

            //! NOTE Every worker needs its own copy of the aux channels, and VST copies finish
            //! loading asynchronously (on the main thread), so wait for them before rendering
            prepareExportAuxCopies(targets, exportWorkerCount(targets), [this, targets, format, options, finish](Ret ret) {
                RetVal<SoundTrackResult> result = RetVal<SoundTrackResult>::make_ret(ret);
                if (ret) {
                    result = doSaveSoundTracks(targets, format, options);
                }

                releaseExportAuxCopies();
                finish(result);
            });
        });

        return async::Promise<RetVal<SoundTrackResult> >::dummy_result();
#else
        UNUSED(targets);
        UNUSED(format);
        UNUSED(options);
        return resolve(RetVal<SoundTrackResult>::make_ret(make_ret(Err::DisabledAudioExport, "audio export is disabled")));
#endif
    });
}

bool AudioContext::hasPendingChunks(const TrackId trackId) const
{
    ONLY_AUDIO_ENGINE_THREAD;

    if (const Track* t = track(trackId)) {
        if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(t->chain->source())) {
            return source->hasPendingChunks();
        }
    }

    return false;
}

size_t AudioContext::tracksBeingProcessedCount() const
{
    size_t count = 0;

    for (TrackId trackId : trackIdList().val) {
        if (inputProcessingProgress(trackId).val.isStarted || hasPendingChunks(trackId)) {
            count++;
        }
    }

    return count;
}

void AudioContext::listenInputProcessing(std::function<void(const Ret&)> completed)
{
#ifdef MUSE_MODULE_AUDIO_EXPORT

    auto soundsInProgress = std::make_shared<size_t>(0);

    for (TrackId trackId : trackIdList().val) {
        if (!isOnlineAudioResource(params(trackId).val.source.resourceMeta)) {
            continue;
        }

        InputProcessingProgress inputProgress = inputProcessingProgress(trackId).val;
        if (!inputProgress.isStarted && !hasPendingChunks(trackId)) {
            continue;
        }

        (*soundsInProgress)++;

        if (inputProgress.isStarted) {
            m_saveSoundTracksProgress.progress.send(0, 100, SaveSoundTrackStage::ProcessingOnlineSounds);
        }

        using StatusInfo = InputProcessingProgress::StatusInfo;
        using ChunkInfoList = InputProcessingProgress::ChunkInfoList;
        using ProgressInfo = InputProcessingProgress::ProgressInfo;

        auto ch = inputProgress.processedChannel;
        ch.onReceive(this, [this, trackId, soundsInProgress, completed](const StatusInfo& status,
                                                                        const ChunkInfoList&,
                                                                        const ProgressInfo& info) {
            const size_t tracksBeingProcessedCount = this->tracksBeingProcessedCount();

            if (status.status == InputProcessingProgress::Status::Finished) {
                inputProcessingProgress(trackId).val.processedChannel.disconnect(this);
            }

            if (tracksBeingProcessedCount == 0) {
                m_saveSoundTracksProgress.aborted.disconnect(this);
                completed(make_ok());
            } else if (tracksBeingProcessedCount == 1) {
                m_saveSoundTracksProgress.progress.send(info.current, info.total, SaveSoundTrackStage::ProcessingOnlineSounds);
            } else {
                const int64_t percentage = 100 - (100 / *soundsInProgress) * tracksBeingProcessedCount;
                m_saveSoundTracksProgress.progress.send(percentage, 100, SaveSoundTrackStage::ProcessingOnlineSounds);
            }
        });
    }

    if ((*soundsInProgress) == 0) {
        completed(make_ok());
        return;
    }

    m_saveSoundTracksProgress.aborted.onNotify(this, [this, completed]() {
        m_saveSoundTracksProgress.aborted.disconnect(this);

        for (TrackId trackId : trackIdList().val) {
            if (isOnlineAudioResource(params(trackId).val.source.resourceMeta)) {
                inputProcessingProgress(trackId).val.processedChannel.disconnect(this);
            }
        }

        completed(make_ret(Ret::Code::Cancel));
    });
#else
    UNUSED(completed);
#endif
}

RetVal<SoundTrackResult> AudioContext::doSaveSoundTrack(io::IODevice& dstDevice, const SoundTrackFormat& format)
{
#ifdef MUSE_MODULE_AUDIO_EXPORT
    using namespace muse::audio::soundtrack;

    const secs_t totalDuration = m_player->duration();
    //! FontDaw (FD-218): the export renders through the master chain (master fx, master fader),
    //! as it is heard; the writer measures the clip warning's peak after it. Mastering mode's
    //! clamp is not in the chain (see doSelfProcess), so the export keeps float headroom (FD-216)
    auto writer = std::make_shared<SoundTrackWriter>(dstDevice, format, totalDuration, m_masterTrack.chain);

    writer->progress().progressChanged().onReceive(this, [this](int64_t current, int64_t total, std::string /*title*/) {
        m_saveSoundTracksProgress.progress.send(current, total, SaveSoundTrackStage::WritingSoundTrack);
    });

    std::weak_ptr<SoundTrackWriter> weakPtr = writer;
    m_saveSoundTracksProgress.aborted.onNotify(this, [weakPtr]() {
        if (auto writer = weakPtr.lock()) {
            writer->abort();
        }
    });

    //! NOTE The offline render and the source/engine state changes around it must run
    // inside execOperation so the audio driver process is muted for the whole export.
    // Otherwise the real time driver renders the shared graph (mixer, FX) concurrently
    // with the export, which is a data race on shared processors such as the reverb.
    Ret ret;
    Operation func = [this, writer, &ret, &format]() {
        setMode(ProcessMode::PlayingOffline);

        //! FontDaw (FD-221): the player stands still, so what reads a playhead gets one that moves with the export
        auto playhead = std::make_shared<ExportPlayhead>(m_player, format.outputSpec.sampleRate);
        setPlayheadOfAllTracks(playhead);
        writer->setPlayhead(playhead);

        //! FontDaw (FD-232, M1): the export's spec first (each plugin runs its setup again and may report
        //! another latency), then the plan from the latencies pulled now, then the trim. This runs inside
        //! the export's LongOperation, so the plan is applied directly
        m_masterTrack.chain->setOutputSpec(format.outputSpec);
        updateLatencyCompensation(ApplyIn::RunningOperation, true);
        clearAllCompensation();
        writer->setLatencyTrim(m_mixer->compensationPlan().total);

        ret = writer->write();

        //! FontDaw (FD-218): the writer set the export's spec on the whole master chain, mixer included
        m_masterTrack.chain->setOutputSpec(outputSpec());
        setPlayheadOfAllTracks(m_player); // FontDaw (FD-221): also after an abort or an error
        setMode(ProcessMode::Idle);
        m_player->seek(TimePosition::zero(m_outputSpec.sampleRate));

        //! FontDaw (FD-232): back to the session's plan, also after an abort or an error
        updateLatencyCompensation(ApplyIn::RunningOperation, true);
        clearAllCompensation();
    };

    if (m_execOperation) {
        m_execOperation->execOperation(OperationType::LongOperation, func);
    } else {
        func();
    }

    m_saveSoundTracksProgress.aborted.disconnect(this);

    //! FontDaw: the peak is reported only for a successful export
    RetVal<SoundTrackResult> result = RetVal<SoundTrackResult>::make_ret(ret);
    if (ret) {
        result.val.peaks = { writer->peak() };
    }
    return result;
#else
    return RetVal<SoundTrackResult>::make_ret(make_ret(Err::DisabledAudioExport, "audio export is disabled"));
#endif
}

//! Builds the writer's track and file lists from the targets (each track once) and runs it
//! inside execOperation, like the single-file export.
RetVal<SoundTrackResult> AudioContext::doSaveSoundTracks(const SoundTrackTargetList& targets, const SoundTrackFormat& format,
                                                         const SoundTracksExportOptions& options)
{
#ifdef MUSE_MODULE_AUDIO_EXPORT
    using namespace muse::audio::soundtrack;

    //! NOTE Estimated relative rendering cost of a track, so the heaviest work starts first
    auto trackWeight = [](const Track& t) {
        int weight = 1;
        switch (resourceTypeFromString(t.params.source.resourceMeta.type)) {
        // Plugin instruments (e.g. Kontakt) are the slowest to render, then MuseSounds
        case AudioResourceType::VstPlugin: weight = 8;
            break;
        case AudioResourceType::MuseSamplerSoundPack: weight = 4;
            break;
        default: break;
        }

        for (const auto& fx : t.params.fxChain) {
            if (fx.second.active && resourceTypeFromString(fx.second.resourceMeta.type) == AudioResourceType::VstPlugin) {
                // Each plugin effect on the track adds to its cost
                weight += 4;
            }
        }

        return weight;
    };

    std::vector<ParallelSoundTrackWriter::Track> tracks;
    std::map<TrackId, size_t> trackIndexById;
    std::vector<ParallelSoundTrackWriter::File> files;
    files.reserve(targets.size());

    for (const SoundTrackTarget& target : targets) {
        ParallelSoundTrackWriter::File file;
        file.dstDevice = target.dstDevice;

        for (const TrackId trackId : target.trackIds) {
            // A track shared by several targets gets one entry, so it's rendered once
            auto it = trackIndexById.find(trackId);
            if (it == trackIndexById.end()) {
                const Track* t = track(trackId);
                IF_ASSERT_FAILED(t && t->chain) {
                    return RetVal<SoundTrackResult>::make_ret(make_ret(Err::InvalidTrackId));
                }

                ParallelSoundTrackWriter::Track writerTrack;
                writerTrack.chain = t->chain;
                writerTrack.auxSends = t->params.auxSends;
                writerTrack.weight = trackWeight(*t);
                if (auto source = std::dynamic_pointer_cast<AudioSourceNode>(t->chain->source())) {
                    // Read here, on the engine thread, since the workers mustn't touch the source's playback data
                    writerTrack.firstNoteTime = source->firstNoteTime();
                }

                it = trackIndexById.emplace(trackId, tracks.size()).first;
                tracks.push_back(std::move(writerTrack));
            }

            file.tracks.push_back(it->second);
        }

        files.push_back(std::move(file));
    }

    ParallelSoundTrackWriter::Options writerOptions;
    writerOptions.idleUntilFirstNote = options.idleUntilFirstNote;

    const secs_t totalDuration = m_player->duration();
    auto writer = std::make_shared<ParallelSoundTrackWriter>(std::move(tracks), std::move(files), m_exportAuxChannels, format,
                                                             totalDuration, writerOptions);

    writer->progress().progressChanged().onReceive(this, [this](int64_t current, int64_t total, std::string /*title*/) {
        m_saveSoundTracksProgress.progress.send(current, total, SaveSoundTrackStage::WritingSoundTrack);
    });

    writer->fileProgressChanged().onReceive(this, [this](size_t fileIdx, int percent) {
        // This stage reuses the progress arguments: current = percent, total = file index
        m_saveSoundTracksProgress.progress.send(percent, static_cast<int64_t>(fileIdx), SaveSoundTrackStage::WritingSoundTrackFile);
    });

    // Weak, so a late abort after the export can't keep the writer alive
    std::weak_ptr<ParallelSoundTrackWriter> weakPtr = writer;
    m_saveSoundTracksProgress.aborted.onNotify(this, [weakPtr]() {
        if (auto writer = weakPtr.lock()) {
            writer->abort();
        }
    });

    //! NOTE See the equivalent comment in doSaveSoundTrack: the offline render and the
    // source/engine state changes around it must run inside execOperation.
    Ret ret;
    Operation func = [this, writer, &ret, &format, trackIndexById]() {
        setMode(ProcessMode::PlayingOffline);

        //! FontDaw (FD-221): before the spec, as in doSaveSoundTrack: a fader works out its gain when the spec changes
        writer->setPlayer(m_player);

        //! NOTE The writer processes the tracks itself (not through the mixer),
        //! the mixer only passes the export output spec on to them
        m_mixer->setOutputSpec(format.outputSpec);

        //! FontDaw (FD-232, M1): the spec first, on the borrowed tracks (above) and on the workers' aux copies,
        //! which are the instances that render; then the project's one plan from the latencies pulled now
        for (auto& auxChannels : m_exportAuxChannels) {
            for (TrackChainPtr& aux : auxChannels) {
                if (aux) {
                    aux->setOutputSpec(format.outputSpec);
                    aux->setMode(ProcessMode::PlayingOffline);
                }
            }
        }
        writer->setCompensation(makeExportCompensation(trackIndexById, format.outputSpec));

        ret = writer->write();

        m_mixer->setOutputSpec(outputSpec());
        setPlayheadOfAllTracks(m_player); // FontDaw (FD-221): also after an abort or an error
        setMode(ProcessMode::Idle);
        m_player->seek(TimePosition::zero(m_outputSpec.sampleRate));

        //! FontDaw (FD-232): back to the session's plan, also after an abort or an error
        updateLatencyCompensation(ApplyIn::RunningOperation, true);
        clearAllCompensation();
    };

    if (m_execOperation) {
        m_execOperation->execOperation(OperationType::LongOperation, func);
    } else {
        func();
    }

    m_saveSoundTracksProgress.aborted.disconnect(this);

    //! FontDaw: the peaks are reported only for a successful export
    RetVal<SoundTrackResult> result = RetVal<SoundTrackResult>::make_ret(ret);
    if (ret) {
        result.val.peaks = writer->peaks();
    }
    return result;
#else
    UNUSED(targets);
    UNUSED(format);
    UNUSED(options);
    return RetVal<SoundTrackResult>::make_ret(make_ret(Err::DisabledAudioExport, "audio export is disabled"));
#endif
}

//! Every target needs a destination and at least one existing event/sound track, listed once.
//! A track may belong to several targets.
Ret AudioContext::validateSoundTrackTargets(const SoundTrackTargetList& targets) const
{
    if (targets.empty()) {
        return make_ret(Err::NoAudioToExport);
    }

    //! NOTE A track may belong to several targets (e.g. a part and the full score): it's still
    //! rendered only once (see ParallelSoundTrackWriter), but it can't be listed twice in one target
    for (const SoundTrackTarget& target : targets) {
        if (!target.dstDevice) {
            return make_ret(Err::ErrorEncode);
        }

        if (target.trackIds.empty()) {
            return make_ret(Err::InvalidTrackId);
        }

        std::unordered_set<TrackId> seenTrackIds;
        for (const TrackId trackId : target.trackIds) {
            if (!seenTrackIds.insert(trackId).second) {
                return make_ret(Err::InvalidTrackId);
            }

            const Track* t = track(trackId);
            if (!t || !t->chain || (t->type != TrackType::Sound_track && t->type != TrackType::Event_track)) {
                return make_ret(Err::InvalidTrackId);
            }
        }
    }

    return make_ok();
}

//! Hardware threads, capped by the larger of the target count and the number of distinct tracks,
//! since no job covers less than one track.
size_t AudioContext::exportWorkerCount(const SoundTrackTargetList& targets) const
{
    //! NOTE Render jobs are per file or per track, so there's no use for more workers than tracks
    std::unordered_set<TrackId> trackIds;
    for (const SoundTrackTarget& target : targets) {
        trackIds.insert(target.trackIds.cbegin(), target.trackIds.cend());
    }

    // hardware_concurrency() may return 0 when unknown
    const size_t threadCount = std::max<size_t>(1, std::thread::hardware_concurrency());
    return std::max<size_t>(1, std::min(threadCount, std::max(targets.size(), trackIds.size())));
}

//! The aux tracks, in the order of the mixer's aux channels (the indices of AuxSendsParams).
std::vector<const AudioContext::Track*> AudioContext::auxTracks() const
{
    //! NOTE Same order as the mixer's aux channels (both are appended in addAuxTrack),
    //! which is what the indices of AuxSendsParams refer to
    std::vector<const Track*> result;
    for (const Track& t : m_tracks) {
        if (t.type == TrackType::Aux_track) {
            result.push_back(&t);
        }
    }

    return result;
}

//! Creates each worker's copies of the aux channels that the exported tracks send to, and calls
//! `completed` once all of them are loaded, after a timeout, or when the export is cancelled.
void AudioContext::prepareExportAuxCopies(const SoundTrackTargetList& targets, size_t workerCount,
                                          std::function<void(const Ret&)> completed)
{
    ONLY_AUDIO_ENGINE_THREAD;

    releaseExportAuxCopies();

    const std::vector<const Track*> auxes = auxTracks();

    //! NOTE Only aux channels that at least one exported track sends to (active, above 0%)
    std::vector<bool> auxUsed(auxes.size(), false);
    for (const SoundTrackTarget& target : targets) {
        for (const TrackId trackId : target.trackIds) {
            const Track* t = track(trackId);
            if (!t) {
                continue;
            }

            const AuxSendsParams& sends = t->params.auxSends;
            for (size_t auxIdx = 0; auxIdx < sends.size() && auxIdx < auxes.size(); ++auxIdx) {
                // The same rule as the mixer: an active send above 0%
                if (sends.at(auxIdx).active && !muse::is_zero(sends.at(auxIdx).signalAmount)) {
                    auxUsed[auxIdx] = true;
                }
            }
        }
    }

    PlayheadPositionPtr playheadPosition = std::static_pointer_cast<IPlayheadPosition>(m_player);

    m_exportAuxChannels.assign(workerCount, std::vector<TrackChainPtr>(auxes.size()));

    for (size_t worker = 0; worker < workerCount; ++worker) {
        for (size_t auxIdx = 0; auxIdx < auxes.size(); ++auxIdx) {
            const Track& aux = *auxes.at(auxIdx);

            //! NOTE The mixer skips aux channels without an fx chain, so no copy is needed either
            if (!auxUsed[auxIdx] || !aux.chain || !aux.chain->fxChain()) {
                continue;
            }

            //! NOTE Same structure and settings as the live aux channel (see addAuxTrack),
            //! but with its own effect instances
            const TrackId copyId = newTrackId();

            FxChainPtr fxChain = audioFactory()->makeFxChainCopy(copyId, aux.params.fxChain);
            fxChain->setPlayheadPosition(playheadPosition);

            AutomationControlNodePtr controlNode = std::make_shared<AutomationControlNode>();
            controlNode->setPlayheadPosition(playheadPosition);

            TrackChainPtr chain = std::make_shared<TrackChain>(copyId, aux.name + " (export copy)");
            chain->setOutputSpec(outputSpec());
            chain->setMode(mode());
            chain->setFxChain(fxChain);
            chain->setControl(controlNode);
            chain->setSignal(std::make_shared<SignalNode>());
            chain->rebuild();

            controlNode->setVolume(aux.params.control.volume);
            controlNode->setPan(aux.params.control.balance);
            controlNode->setMuted(aux.params.control.muted);

            m_exportAuxChannels[worker][auxIdx] = chain;
            m_exportAuxCopies.push_back({ copyId, aux.params.fxChain });
        }
    }

    auto allReady = [this]() {
        for (const auto& auxChannels : m_exportAuxChannels) {
            for (const TrackChainPtr& chain : auxChannels) {
                if (chain && chain->fxChain() && !chain->fxChain()->isReady()) {
                    return false;
                }
            }
        }
        return true;
    };

    if (allReady()) {
        completed(make_ok());
        return;
    }

    m_saveSoundTracksProgress.progress.send(0, 0, SaveSoundTrackStage::LoadingEffects);

    //! NOTE Not reset here or in releaseExportAuxCopies(): completed() runs the whole export
    //! from inside the poll. The next prepareExportAuxCopies() replaces it
    m_exportAuxCopiesWait = std::make_shared<ExportAuxCopiesWait>();
    m_exportAuxCopiesWait->allReady = allReady;
    m_exportAuxCopiesWait->completed = completed;
    m_exportAuxCopiesWait->start = std::chrono::steady_clock::now();
    std::weak_ptr<ExportAuxCopiesWait> weakWait = m_exportAuxCopiesWait;

    //! NOTE The export can be cancelled while it waits
    m_saveSoundTracksProgress.aborted.onNotify(this, [this, weakWait]() {
        m_saveSoundTracksProgress.aborted.disconnect(this);

        std::shared_ptr<ExportAuxCopiesWait> wait = weakWait.lock();
        if (!wait || !wait->active) {
            return;
        }

        wait->active = false;
        wait->completed(make_ret(Ret::Code::Cancel));
    });

    pollExportAuxCopies(weakWait);
}

//! The check of prepareExportAuxCopies(), queued to this (engine) thread, so it runs on every iteration
//! of its event loop until the copies are loaded, the wait times out or the export is cancelled.
//! As upstream's MuseSamplerWrapper::checkReadyToPlay(); the queued call is dropped if the context is deleted
void AudioContext::pollExportAuxCopies(std::weak_ptr<ExportAuxCopiesWait> weakWait)
{
    async::Async::call(this, [this, weakWait]() {
        ONLY_AUDIO_ENGINE_THREAD;

        std::shared_ptr<ExportAuxCopiesWait> wait = weakWait.lock();
        if (!wait || !wait->active) {
            return;
        }

        if (wait->allReady()) {
            wait->active = false;
            m_saveSoundTracksProgress.aborted.disconnect(this);
            wait->completed(make_ok());
            return;
        }

        constexpr std::chrono::seconds LOADING_TIMEOUT(60);
        if (std::chrono::steady_clock::now() - wait->start > LOADING_TIMEOUT) {
            wait->active = false;
            m_saveSoundTracksProgress.aborted.disconnect(this);
            LOGE() << "Timed out waiting for the export copies of the aux effects to load";
            wait->completed(make_ret(Err::InvalidFxParams));
            return;
        }

        pollExportAuxCopies(weakWait);
    });
}

//! Releases the effect copies made by prepareExportAuxCopies().
void AudioContext::releaseExportAuxCopies()
{
    ONLY_AUDIO_ENGINE_THREAD;

    m_exportAuxChannels.clear();

    for (const ExportAuxCopy& copy : m_exportAuxCopies) {
        audioFactory()->releaseFxChainCopy(copy.copyId, copy.fxChain);
    }

    m_exportAuxCopies.clear();
}

void AudioContext::abortSavingAllSoundTracks()
{
#ifdef MUSE_MODULE_AUDIO_EXPORT
    m_saveSoundTracksProgress.aborted.notify();
#endif
}

SaveSoundTrackProgress AudioContext::saveSoundTrackProgressChanged() const
{
    ONLY_AUDIO_ENGINE_THREAD;
    return m_saveSoundTracksProgress.progress;
}

// Processing
void AudioContext::doSelfProcess(float* buffer, samples_t samplesPerChannel)
{
    ONLY_AUDIO_PROC_THREAD;
    m_playheadNode->process(buffer, samplesPerChannel);

    //! FontDaw (FD-216): Mastering mode clamps the real-time output after the master chain and its
    //! meter (which therefore still measures before the clamp). The offline export does not pass
    //! here (it renders from the master chain, FD-218); the check is a guard.
    if (m_masterClipsAtFullScale.load(std::memory_order_relaxed) && mode() != ProcessMode::PlayingOffline) {
        dsp::clampToFullScale(buffer, static_cast<size_t>(samplesPerChannel) * m_outputSpec.audioChannelCount);
    }
}
