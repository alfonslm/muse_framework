/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2025 MuseScore Limited and others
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
#include "startaudiocontroller.h"

#include "global/realfn.h"
#include "global/runtime.h"
#include "global/async/processevents.h"

#include "audio/common/audiosanitizer.h"
#include "audio/common/rpc/rpcpacker.h"
#include "audio/common/workmode.h"
#include "audio/common/alignmentbuffer.h"
#include "audio/common/audioclock.h"
#include "audio/common/outputlatency.h"
#include "audio/common/audiodropouts.h"

#include "audio/engine/platform/general/generalaudioworker.h"

#ifndef Q_OS_WASM
#include "audio/engine/internal/enginecontroller.h"
#endif

#include "audio/devtools/inputlag.h"

#include "log.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::rpc;

static void measureInputLag(const float* buf, const size_t size)
{
    if (INPUT_LAG_TIMER_STARTED) {
        for (size_t i = 0; i < size; ++i) {
            if (!muse::RealIsNull(buf[i])) {
                STOP_INPUT_LAG_TIMER;
                return;
            }
        }
    }
}

StartAudioController::StartAudioController(std::shared_ptr<rpc::IRpcChannel> rpcChannel)
    : m_rpcChannel(rpcChannel)
{
}

#ifndef Q_OS_WASM
void StartAudioController::th_setupEngine()
{
    LOGI() << "begin engine run";
    runtime::setThreadName("audio_engine");
    AudioSanitizer::setupEngineThread();
    ONLY_AUDIO_ENGINE_THREAD;

    m_rpcChannel->setupOnEngine();

    m_engineController = std::make_shared<engine::EngineController>(m_rpcChannel);
    m_engineController->onStartRunning();

    LOGI() << "audio engine running";
}

#endif

void StartAudioController::init()
{
    m_rpcChannel->onNotification(rpc::GLOBAL_CTX_ID, rpc::MsgCode::EngineRunning, [this](const rpc::Msg&) {
        soundFontController()->loadSoundFonts();

        m_isEngineRunning.set(true);
    });

    workmode::load();

#ifndef Q_OS_WASM
    if (workmode::mode() == workmode::HybridMode) {
        m_worker = std::make_shared<engine::GeneralAudioWorker>();
        m_worker->run([this]() {
            static bool once = false;
            if (!once) {
                th_setupEngine();
                m_worker->setInterval(16 /*msec*/);
                once = true;
            }

            static const std::thread::id thisThId = std::this_thread::get_id();

            async::processMessages(thisThId);
            m_rpcChannel->process();

            //! FontDaw (FD-232): plugin latency changes (delay compensation), on this engine tick
            m_engineController->pollLatencyChanges();
        });
    }
#endif // not Q_OS_WASM
}

bool StartAudioController::isAudioStarted() const
{
    return m_isAudioStarted.val;
}

async::Channel<bool> StartAudioController::isAudioStartedChanged() const
{
    return m_isAudioStarted.ch;
}

void StartAudioController::startAudioProcessing(const IApplication::RunMode& mode)
{
    IAudioDriver::Spec requiredSpec;
    requiredSpec.deviceId = configuration()->audioOutputDeviceId();
    requiredSpec.output = configuration()->desiredOutputSpec();

#ifndef Q_OS_WASM

    m_requiredSamplesTotal = requiredSpec.output.samplesPerChannel * requiredSpec.output.audioChannelCount;
    m_outputSampleRate = requiredSpec.output.sampleRate;

    audioDriverController()->activeSpecChanged().onReceive(this, [this](const IAudioDriver::Spec& spec) {
        m_requiredSamplesTotal = spec.output.samplesPerChannel * spec.output.audioChannelCount;
        m_outputSampleRate = spec.output.sampleRate;
        //! FontDaw (FD-282, round 1 should 8): the callback resets the alignment buffer, so that
        //! stale samples from the old spec are not played
        m_alignmentBufferResetPending = true;
    });

    bool shouldMeasureInputLag = configuration()->shouldMeasureInputLag();
    requiredSpec.callback = [this, shouldMeasureInputLag]
                            (uint8_t* stream, int byteCount) {
        const int64_t callbackTimeNs = steadyClockNowNs();

        std::memset(stream, 0, byteCount);
        // driver metrics
        const size_t driverSamplesTotal = byteCount / sizeof(float);
        float* driverDest = reinterpret_cast<float*>(stream);

        const size_t requiredSamplesTotal = m_requiredSamplesTotal;
        const bool useAlignBuffer = driverSamplesTotal < requiredSamplesTotal;

        //! FontDaw (FD-284): the size the driver delivered; like procSamplesPerChannel below,
        //! this assumes 2 channels
        AudioDropouts::reportDeliveredSamples(static_cast<uint32_t>(driverSamplesTotal / 2));

        // process metrics
        size_t procSamplesTotal = 0;
        size_t procSamplesPerChannel = 0;
        float* procDest = 0;

        AlignmentBuffer* alignbuf = nullptr;
        //! FontDaw (FD-282, round 1 should 8): drop stale samples of the old spec; clear() neither frees
        //! nor allocates (a new size still re-creates the buffer below, as before)
        if (m_alignmentBufferResetPending.exchange(false) && m_alignmentBuffer) {
            m_alignmentBuffer->clear();
        }

        if (useAlignBuffer) {
            // setup align buffer if need
            const size_t blocks = 2;
            const size_t capacity = requiredSamplesTotal * blocks;
            if (!m_alignmentBuffer || m_alignmentBuffer->capacity() != capacity) {
                m_alignmentBuffer = std::make_shared<AlignmentBuffer>(capacity);
            }
            alignbuf = m_alignmentBuffer.get();     // minor optimization and easier debugging
            static thread_local std::vector<float> proc_buf;     // temp buffer
            if (proc_buf.size() != requiredSamplesTotal) {
                proc_buf.resize(requiredSamplesTotal);
            }

            // set proc metrics
            procSamplesTotal = requiredSamplesTotal;
            procSamplesPerChannel = procSamplesTotal / 2;
            procDest = &proc_buf[0];
        } else {
            procSamplesTotal = driverSamplesTotal;
            procSamplesPerChannel = procSamplesTotal / 2;
            procDest = driverDest;
        }

        // try fill data
        if (useAlignBuffer) {
            assert(alignbuf);
            if (alignbuf->availableRead() >= driverSamplesTotal) {
                alignbuf->read(driverDest, driverSamplesTotal);
                return;
            }
        }

        //! NOTE When the block we are about to render will be heard.
        //! It goes after what the driver still has to play (the driver measures it, zero if it can't)
        //! and after what is left in the alignment buffer
        int64_t presentationTimeNs = callbackTimeNs + OutputLatency::nsOr(0);
        if (useAlignBuffer) {
            const sample_rate_t sampleRate = m_outputSampleRate;
            if (sampleRate > 0) {
                const size_t backlogSamplesPerChannel = alignbuf->availableRead() / 2;
                presentationTimeNs += static_cast<int64_t>(backlogSamplesPerChannel) * 1000000000 / static_cast<int64_t>(sampleRate);
            }
        }

        // process
        if (workmode::mode() == workmode::HybridMode) {
            m_engineController->process(procDest, (unsigned)procSamplesPerChannel, presentationTimeNs);
        } else if (workmode::mode() == workmode::DriverMode) {
            static bool once = false;
            if (!once) {
                th_setupEngine();
                once = true;
            }

            //! NOTE The engine runs in the driver callback, the async messages
            //! of this thread (promises, notifications) are processed here, as in the hybrid mode worker
            async::processMessages();
            m_rpcChannel->process();
            //! FontDaw (FD-232): driver mode (a developer option) polls here, where its requests run too
            m_engineController->pollLatencyChanges();
            m_engineController->process(procDest, (unsigned)procSamplesPerChannel, presentationTimeNs);
        } else {
            UNREACHABLE;
        }

        // write temp and fill driver dest
        if (useAlignBuffer) {
            assert(alignbuf);
            alignbuf->write(procDest, procSamplesTotal);
            alignbuf->read(driverDest, driverSamplesTotal);
        }

        if (shouldMeasureInputLag) {
            measureInputLag(procDest, procSamplesTotal);
        }

        //! FontDaw (FD-284): a late block, measured against the driver block's own length (not the engine's,
        //! which is longer with the alignment buffer); a block that waited on an operation is not counted
        const bool waited = AudioDropouts::takeBlockWaited();
        if (!waited && AudioDropouts::isLateBlock(steadyClockNowNs() - callbackTimeNs,
                                                  static_cast<uint32_t>(driverSamplesTotal / 2), m_outputSampleRate)) {
            AudioDropouts::countLateBlock();
        }
    };

#endif // Q_OS_WASM

    IAudioDriver::Spec activeSpec;
    if (mode == IApplication::RunMode::GuiApp) {
        //! FontDaw (FD-284): the counters start from zero when the driver is opened
        AudioDropouts::reset();
        if (!audioDriverController()->open(requiredSpec, &activeSpec)) {
            return;
        }
        m_outputSampleRate = activeSpec.output.sampleRate;
    } else {
        activeSpec = requiredSpec;
    }

    AudioEngineConfig conf = configuration()->engineConfig();
    auto sendEngineInit = [this, activeSpec, conf]() {
        m_rpcChannel->send(rpc::make_request(rpc::GLOBAL_CTX_ID, MsgCode::EngineInit, RpcPacker::pack(activeSpec.output, conf)),
                           [this](const Msg&) {
            m_isAudioStarted.set(true);
        });
    };

    if (m_isEngineRunning.val) {
        sendEngineInit();
    } else {
        m_isEngineRunning.ch.onReceive(this, [sendEngineInit](bool arg) {
            if (arg) {
                sendEngineInit();
            }
        });
    }
}

void StartAudioController::stopAudioProcessing()
{
#ifndef Q_OS_WASM
    bool isEngineDeinited = false;

    //! NOTE Stop waiting for the engine to start: below we process the RPC channel,
    //! and a still pending EngineRunning would send EngineInit in the middle of the shutdown
    m_isEngineRunning.ch.disconnect(this);

    m_rpcChannel->send(rpc::make_request(rpc::GLOBAL_CTX_ID, MsgCode::EngineDeinit), [this, &isEngineDeinited](const Msg&) {
        isEngineDeinited = true;

        if (m_isAudioStarted.val) {
            m_isAudioStarted.set(false);
        }
    });

    int attemptsLimit = 100;
    int attempt = 0;

    do {
        ++attempt;

        // Ensure that RPC process() is called at least once
        m_rpcChannel->process();

        if (isEngineDeinited) {
            break;
        }

        std::this_thread::yield();
        using namespace std::chrono_literals;
        std::this_thread::sleep_for(10ms);
    } while (!isEngineDeinited && attempt <= attemptsLimit);

    if (attempt >= attemptsLimit) {
        LOGE() << "Engine deinit failed because of number of attempts exceeded";
    }

    audioDriverController()->close();

    if (m_worker && m_worker->isRunning()) {
        m_worker->stop();
    }

#endif
}
