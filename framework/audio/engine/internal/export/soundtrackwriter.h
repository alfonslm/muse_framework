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

#include <vector>

#include "global/async/asyncable.h"

#include "global/modularity/ioc.h"
#include "audio/common/rpc/irpcchannel.h"

#include "audio/common/audiotypes.h"
#include "../nodes/audionode.h"

#include "abstractaudioencoder.h"
#include "exportplayhead.h"

namespace muse::io {
class IODevice;
}

namespace muse::audio::soundtrack {
class SoundTrackWriter : public async::Asyncable
{
    muse::GlobalInject<rpc::IRpcChannel> rpcChannel;

public:
    SoundTrackWriter(io::IODevice& dstDevice, const SoundTrackFormat& format, const secs_t totalDuration, IAudioNodePtr source);

    Ret write();
    void abort();

    Progress progress();

    //! FontDaw: sample peak of the audio data written by the last write() (phase 2 only)
    float peak() const { return m_peak; }

    //! FontDaw (FD-232): the delay compensation's total. The writer renders this many frames more and drops
    //! them from the start, so the file starts at time 0 and its end is kept
    void setLatencyTrim(samples_t frames) { m_latencyTrim = frames; }

    //! FontDaw (FD-221): moved to each block before it is rendered
    void setPlayhead(ExportPlayheadPtr playhead) { m_playhead = playhead; }

private:
    Ret writeStreaming();

    void sendProgress(uint64_t framesWritten, uint64_t totalFrames);

    IAudioNodePtr m_source;

    std::vector<float> m_intermBuffer;
    samples_t m_renderStep = 0;
    samples_t m_leadingSilenceSamples = 0;
    samples_t m_dataSamples = 0;
    samples_t m_totalSamples = 0;

    encode::AbstractAudioEncoderPtr m_encoderPtr;

    float m_peak = 0.f;

    Progress m_progress;
    std::atomic<bool> m_isAborted = false;

    samples_t m_latencyTrim = 0; //!< FontDaw (FD-232)
    ExportPlayheadPtr m_playhead; //!< FontDaw (FD-221)
};
}
