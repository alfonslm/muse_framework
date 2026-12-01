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

#include "audio/common/audiotypes.h"

#include "iplayhead.h"

namespace muse::audio {
class IFxProcessor
{
public:
    virtual ~IFxProcessor() = default;

    virtual AudioFxType type() const = 0;
    virtual std::string name() const = 0;

    virtual const AudioFxParams& params() const = 0;
    virtual async::Channel<audio::AudioFxParams> paramsChanged() const = 0;

    virtual void setOutputSpec(const OutputSpec& spec) = 0;

    virtual bool active() const = 0;
    virtual void setActive(bool active) = 0;

    virtual void setMode(const ProcessMode mode) = 0;

    virtual bool shouldProcessDuringSilence() const = 0;

    //! Optional: lets the processor ask where the music is (tempo, bar, beat) at a given time
    virtual void setPlayheadPosition(engine::PlayheadPositionPtr) {}

    virtual void process(float* buffer, samples_t sampleCount, samples_t playbackPositionSamples = 0) = 0;

    //! NOTE Whether the processor is fully set up and will actually process audio. Plugins that
    //! load asynchronously (e.g. VST) pass audio through untouched until they report ready.
    virtual bool isReady() const { return true; }

    //! NOTE Clears internal audio state (reverb tails, compressor envelopes, delay lines) so the
    //! next processed block starts from silence, e.g. between two files of a multi-file export.
    virtual void resetState() {}

    //! FontDaw (FD-232): plugin delay compensation.
    //! The delay, in frames, that this processor adds to the signal. Read on the engine thread only.
    virtual samples_t latencySamples() const { return 0; }

    //! FontDaw (FD-232): true while the processor asks to be restarted because its latency changed
    //! (VST3 kLatencyChanged). Polled by the engine; never sends anything, so it is safe to set from any thread.
    virtual bool latencyRestartRequested() const { return false; }

    //! FontDaw (FD-232): deactivates and reactivates, then reads the latency again (the VST3 sequence for
    //! kLatencyChanged) and clears the request. Called inside an engine operation, while nothing is processing.
    virtual void restartForLatencyChange() {}
};

using IFxProcessorPtr = std::shared_ptr<IFxProcessor>;
}
