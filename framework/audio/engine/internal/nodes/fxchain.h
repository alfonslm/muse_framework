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

#include "chainnode.h"
#include "audio/engine/ifxprocessor.h"
#include "audio/engine/iplayhead.h"

#include "async/asyncable.h"
#include "async/channel.h"

namespace muse::audio {
struct FxChainTag
{
    static constexpr const char* name = "FxChain";
};
}

namespace muse::audio::engine {
class FxChain : public ChainNode<FxChainTag>, public async::Asyncable
{
public:
    void setFxList(const std::vector<IFxProcessorPtr>& fxList);

    //! NOTE Must be set after adding all nodes to the chain
    void setFxChainSpec(const AudioFxChain& fxChainSpec);
    const AudioFxChain& fxChainSpec() const;
    async::Channel<AudioFxChain> fxChainSpecChanged() const;
    //! FontDaw (FD-345 fx-dropped): an effect's plugin was not found (setFxChainSpec)
    bool hasEntryWithoutProcessor() const;

    void setPlayheadPosition(PlayheadPositionPtr playheadPosition);

    bool shouldProcessDuringSilence() const;
    async::Channel<bool> shouldProcessDuringSilenceChanged() const;

    //! NOTE See IFxProcessor::isReady() / resetState()
    bool isReady() const;
    void resetState();

    //! FontDaw (FD-232): the bypass lines of the chain's nodes (see FxNode)
    void prepareBypassLines(const OutputSpec& spec, samples_t maxBlockFrames);
    void applyBypassLines(const OutputSpec& spec);
    void collectGarbage();
    void clearBypassLines();
    void markBypassLinesStale(); //! FontDaw (FD-282)
    //! The nodes of this (new) chain take over the bypass lines of `old`'s nodes with the same processor
    void takeBypassLinesFrom(const FxChain& old);

private:
    void rebuild() override;
    void doSelfProcess(float* buffer, samples_t samplesPerChannel) override;

    void updateShouldProcessDuringSilence();

    AudioFxChain m_fxChainSpec;
    async::Channel<AudioFxChain> m_fxChainSpecChanged;

    bool m_shouldProcessDuringSilence = false;
    async::Channel<bool> m_shouldProcessDuringSilenceChanged;

    //! FontDaw (FD-232): the chain's nodes are not its input (rebuild() links them among themselves), so the
    //! spec is passed on here: each effect then runs its setup again (e.g. at an export's sample rate)
    void onOutputSpecChanged(const OutputSpec& spec) override;
};

using FxChainPtr = std::shared_ptr<FxChain>;
}
