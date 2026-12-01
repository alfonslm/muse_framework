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

#include "fxnode.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;

FxNode::FxNode(IFxProcessorPtr fxProcessor, PlayheadPositionPtr playheadPosition)
    : m_fxProcessor(fxProcessor), m_playheadPosition(playheadPosition)
{
    assert(m_fxProcessor && "FxNode requires a non-null IFxProcessor");

    setName(std::string("Fx[") + m_fxProcessor->name() + "]");

    m_fxProcessor->setPlayheadPosition(m_playheadPosition);
}

void FxNode::setPlayheadPosition(PlayheadPositionPtr playheadPosition)
{
    m_playheadPosition = playheadPosition;
    m_fxProcessor->setPlayheadPosition(m_playheadPosition);
}

void FxNode::onModeChanged(const ProcessMode mode)
{
    m_fxProcessor->setMode(mode);
}

const AudioFxParams& FxNode::params() const
{
    return m_fxProcessor->params();
}

async::Channel<audio::AudioFxParams> FxNode::paramsChanged() const
{
    return m_fxProcessor->paramsChanged();
}

bool FxNode::shouldProcessDuringSilence() const
{
    return m_fxProcessor->shouldProcessDuringSilence();
}

//! Whether the node's effect has finished loading.
bool FxNode::isReady() const
{
    return m_fxProcessor->isReady();
}

//! Clears the audio state of the node's effect.
void FxNode::resetState()
{
    m_fxProcessor->resetState();
}

void FxNode::onOutputSpecChanged(const OutputSpec& spec)
{
    m_fxProcessor->setOutputSpec(spec);
}

// TODO(FontDaw FD-232 PDC) Bypass keeps the latency (design, "Bypass, mute and solo"): override process() so
// that, when bypassed, the input goes through a dsp::CompensationDelay set to the processor's latency
// instead of passing straight through. The line is fed EVERY block for a latent processor (bypassed
// or not; processed but its output discarded when active), so a toggle never starts from an empty
// line. Its delay is set in the same QuickOperation as the plan. A bypass toggle is already a
// LongOperation (setFxChainParams). latencySamples() returns the processor's value bypassed or not;
// a plugin still loading passes audio through and reports 0.
void FxNode::doSelfProcess(float* buffer, samples_t samplesPerChannel)
{
    samples_t pos = m_playheadPosition ? m_playheadPosition->currentPosition().samples() : 0;
    m_fxProcessor->process(buffer, samplesPerChannel, pos);
}
