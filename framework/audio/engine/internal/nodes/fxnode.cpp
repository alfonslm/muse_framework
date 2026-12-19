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

    //! FontDaw (FD-232)
    m_bypassLine = std::make_unique<dsp::CompensationDelay>();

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

//! FontDaw (FD-232): the processor's latency for the plugin delay compensation
samples_t FxNode::latencySamples() const
{
    return m_fxProcessor->latencySamples();
}

bool FxNode::latencyRestartRequested() const
{
    return m_fxProcessor->latencyRestartRequested();
}

void FxNode::restartForLatencyChange()
{
    m_fxProcessor->restartForLatencyChange();
}

void FxNode::onOutputSpecChanged(const OutputSpec& spec)
{
    m_fxProcessor->setOutputSpec(spec);
}

//! FontDaw (FD-232): the spec is the mixer's, given by the caller (the node's own may not be set yet)
void FxNode::prepareBypassLine(const OutputSpec& spec, samples_t maxBlockFrames)
{
    m_retiredBypassRing.reset();

    //! The same cap as the mixer's compensation (MAX_COMPENSATION_SECS, 1 s)
    const samples_t cap = static_cast<samples_t>(spec.sampleRate);
    m_pendingBypassDelay = std::min(latencySamples(), cap);
    m_pendingBypassBlock = maxBlockFrames;

    if (m_pendingBypassDelay > 0 && !m_bypassLine->fits(m_pendingBypassDelay, maxBlockFrames, spec.audioChannelCount)) {
        m_pendingBypassRing = dsp::CompensationDelay::makeRing(spec.audioChannelCount, m_pendingBypassDelay, maxBlockFrames);
    }
}

//! Inside an engine operation: nothing processes, so the scratch buffer may be sized here
void FxNode::applyBypassLine(const OutputSpec& spec)
{
    const size_t scratchSize = static_cast<size_t>(std::max<samples_t>(spec.samplesPerChannel, m_pendingBypassBlock))
                               * spec.audioChannelCount;
    if (m_pendingBypassDelay > 0 && m_bypassScratch.size() < scratchSize) {
        m_bypassScratch.assign(scratchSize, 0.f);
    }

    m_bypassLine->setSampleRate(spec.sampleRate);

    if (m_pendingBypassRing) {
        m_retiredBypassRing = m_bypassLine->adoptRing(std::move(m_pendingBypassRing));
    }

    if (m_pendingBypassDelay == 0 || m_bypassLine->fits(m_pendingBypassDelay, 0)) {
        m_bypassLine->setDelay(m_pendingBypassDelay);
    }
}

void FxNode::collectGarbage()
{
    m_retiredBypassRing.reset();
}

void FxNode::clearBypassLine()
{
    m_bypassLine->clear();
}

//! FontDaw (FD-282): the chain is bypassed as a whole, so the line is not fed any more; it restarts empty
void FxNode::markBypassLineStale()
{
    if (m_bypassLine) {
        m_bypassLine->markStale();
    }
}

void FxNode::takeBypassLineFrom(FxNode& other)
{
    if (&other == this || !other.m_bypassLine) {
        return;
    }

    std::swap(m_bypassLine, other.m_bypassLine);
}

//! FontDaw (FD-232): AudioNode::process() with the bypass line (a bypassed node keeps its processor's latency)
void FxNode::process(float* buffer, samples_t samplesPerChannel)
{
    if (!m_enabled) {
        return;
    }

    if (m_input) {
        m_input->process(buffer, samplesPerChannel);
    }

    //! FontDaw (FD-232): a processor without latency (most) takes the path of AudioNode::process()
    const bool latent = m_bypassLine->delay() > 0 || m_bypassLine->hasOutput();
    if (!latent) {
        m_bypassLine->markStale(); //! FontDaw (FD-232, S1): a flag, the line is not processed
        if (!m_bypassed) {
            doSelfProcess(buffer, samplesPerChannel);
        }
        return;
    }

    if (m_bypassed) {
        m_bypassLine->process(buffer, samplesPerChannel);
        return;
    }

    //! Active: the line is fed with the input and its output discarded, so a bypass toggle finds it full
    const size_t size = static_cast<size_t>(samplesPerChannel) * m_bypassLine->channels();
    if (size > 0 && m_bypassScratch.size() >= size) {
        std::copy(buffer, buffer + size, m_bypassScratch.begin());
        m_bypassLine->process(m_bypassScratch.data(), samplesPerChannel);
    }

    doSelfProcess(buffer, samplesPerChannel);
}

void FxNode::doSelfProcess(float* buffer, samples_t samplesPerChannel)
{
    samples_t pos = m_playheadPosition ? m_playheadPosition->currentPosition().samples() : 0;
    m_fxProcessor->process(buffer, samplesPerChannel, pos);
}
