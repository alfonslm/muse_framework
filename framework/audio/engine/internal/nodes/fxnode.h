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

#include "audionode.h"

#include <vector> //! FontDaw (FD-232)

#include "../dsp/compensationdelay.h" //! FontDaw (FD-232)
#include "../../ifxprocessor.h"
#include "../../iplayhead.h"

namespace muse::audio {
struct FxTag
{
    static constexpr const char* name = "Fx";
};
}

namespace muse::audio::engine {
class FxNode : public AudioNode<FxTag>
{
public:

    explicit FxNode(IFxProcessorPtr fxProcessor, PlayheadPositionPtr playheadPosition = nullptr);

    void setPlayheadPosition(PlayheadPositionPtr playheadPosition);

    const AudioFxParams& params() const;
    async::Channel<audio::AudioFxParams> paramsChanged() const;

    bool shouldProcessDuringSilence() const;

    //! NOTE See IFxProcessor::isReady() / resetState()
    bool isReady() const;
    void resetState();

    //! FontDaw (FD-232): the processor's latency, bypassed or not (a bypassed node keeps it)
    samples_t latencySamples() const override;
    bool latencyRestartRequested() const override;
    void restartForLatencyChange() override;

    //! FontDaw (FD-232): a bypassed node keeps its processor's latency by delaying its input through this
    //! line, which is fed every block while the processor is latent, so a toggle never starts empty.
    //! prepare: engine thread, outside any operation (allocates); apply: inside an engine operation
    void prepareBypassLine(const OutputSpec& spec, samples_t maxBlockFrames);
    void applyBypassLine(const OutputSpec& spec);
    void collectGarbage();
    void clearBypassLine();
    void markBypassLineStale(); //! FontDaw (FD-282)
    //! A new chain made for the same processor (e.g. on a bypass toggle) takes over the old node's line,
    //! so the delayed signal stays continuous. Engine thread, while nothing is processing
    const IFxProcessorPtr& processor() const { return m_fxProcessor; }
    void takeBypassLineFrom(FxNode& other);

    void process(float* buffer, samples_t samplesPerChannel) override;

protected:

    void onModeChanged(const ProcessMode mode) override;
    void onOutputSpecChanged(const OutputSpec& spec) override;

    void doSelfProcess(float* buffer, samples_t samplesPerChannel) override;

    IFxProcessorPtr m_fxProcessor;

    PlayheadPositionPtr m_playheadPosition;

    //! FontDaw (FD-232)
    std::unique_ptr<dsp::CompensationDelay> m_bypassLine;
    dsp::CompensationDelay::RingPtr m_pendingBypassRing;
    dsp::CompensationDelay::RingPtr m_retiredBypassRing;
    samples_t m_pendingBypassDelay = 0;
    samples_t m_pendingBypassBlock = 0;
    std::vector<float> m_bypassScratch;
};

using FxNodePtr = std::shared_ptr<FxNode>;
}
