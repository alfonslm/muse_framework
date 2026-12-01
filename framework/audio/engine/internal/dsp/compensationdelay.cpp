/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * FontDaw
 * The notation-first DAW
 *
 * Copyright (C) 2026 FontDaw contributors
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
#include "compensationdelay.h"

#include <algorithm>
#include <cmath>

#include "log.h"

using namespace muse::audio;
using namespace muse::audio::dsp;

CompensationDelay::RingPtr CompensationDelay::makeRing(size_t channels, samples_t maxDelayFrames, samples_t maxBlockFrames)
{
    const samples_t needed = maxDelayFrames + maxBlockFrames + 1;
    samples_t capacity = 1;
    while (capacity < needed) {
        capacity <<= 1;
    }

    RingPtr ring = std::make_unique<Ring>();
    ring->channels = channels;
    ring->capacityFrames = capacity;
    ring->data.assign(static_cast<size_t>(capacity) * channels, 0.f);
    return ring;
}

CompensationDelay::RingPtr CompensationDelay::adoptRing(RingPtr ring)
{
    if (!ring) {
        // Only a line that is a plain pass-through can do without a ring
        IF_ASSERT_FAILED(m_delay == 0 && m_crossfadeLeft == 0) {
            return nullptr;
        }
        RingPtr old = std::move(m_ring);
        m_ring.reset();
        m_framesInFlight = 0;
        return old;
    }

    IF_ASSERT_FAILED(maxDelayInUse() < ring->capacityFrames) {
        return ring;
    }

    if (m_ring && m_ring->channels == ring->channels) {
        const samples_t oldMask = m_ring->capacityFrames - 1;
        const samples_t newMask = ring->capacityFrames - 1;
        const samples_t count = std::min(m_ring->capacityFrames, ring->capacityFrames);
        const size_t channels = ring->channels;

        for (samples_t k = 1; k <= count; ++k) {
            const samples_t pos = m_writePos - k; // wraps, which the masks take care of
            const float* src = &m_ring->data[static_cast<size_t>(pos & oldMask) * channels];
            float* dst = &ring->data[static_cast<size_t>(pos & newMask) * channels];
            std::copy(src, src + channels, dst);
        }
    } else if (m_ring) {
        // Channel count changed: no usable history
        m_framesInFlight = 0;
    }

    RingPtr old = std::move(m_ring);
    m_ring = std::move(ring);
    return old;
}

void CompensationDelay::setSampleRate(unsigned sampleRate)
{
    const double frames = std::round(static_cast<double>(sampleRate) * CROSSFADE_SECS);
    m_crossfadeFrames = std::max<samples_t>(1, static_cast<samples_t>(frames));
}

samples_t CompensationDelay::crossfadeFrames() const
{
    return m_crossfadeFrames;
}

samples_t CompensationDelay::delay() const
{
    return m_delay;
}

bool CompensationDelay::fits(samples_t delayFrames, samples_t maxBlockFrames, size_t channels) const
{
    if (!m_ring) {
        return delayFrames == 0;
    }

    return m_ring->capacityFrames >= delayFrames + maxBlockFrames + 1 && (channels == 0 || m_ring->channels == channels);
}

void CompensationDelay::setDelay(samples_t frames)
{
    if (frames == m_delay) {
        return;
    }

    if (m_ring) {
        IF_ASSERT_FAILED(frames < m_ring->capacityFrames) {
            frames = m_ring->capacityFrames - 1;
            if (frames == m_delay) {
                return;
            }
        }
    } else {
        // No ring: only delay 0 is possible, and that is where the line already is
        IF_ASSERT_FAILED(frames == 0) {
            return;
        }
    }

    const float fadeFrames = static_cast<float>(m_crossfadeFrames);

    // Reuse the tap of the new delay if it is still in use (a change back during a crossfade)
    size_t newTap = m_tapCount;
    for (size_t i = 0; i < m_tapCount; ++i) {
        if (m_taps[i].delay == frames) {
            newTap = i;
            break;
        }
    }

    if (newTap == m_tapCount) {
        if (m_tapCount == MAX_TAPS) {
            // Merge the lightest tap into the heaviest one
            size_t lightest = 0;
            size_t heaviest = 0;
            for (size_t i = 1; i < m_tapCount; ++i) {
                if (m_taps[i].weight < m_taps[lightest].weight) {
                    lightest = i;
                }
                if (m_taps[i].weight > m_taps[heaviest].weight) {
                    heaviest = i;
                }
            }
            if (lightest == heaviest) {
                lightest = (heaviest + 1) % m_tapCount;
            }
            m_taps[heaviest].weight += m_taps[lightest].weight;
            m_taps[lightest] = m_taps[m_tapCount - 1];
            --m_tapCount;
        }

        newTap = m_tapCount;
        m_taps[newTap] = Tap { frames, 0.f, 0.f };
        ++m_tapCount;
    }

    for (size_t i = 0; i < m_tapCount; ++i) {
        Tap& tap = m_taps[i];
        const float target = (i == newTap) ? 1.f : 0.f;
        tap.step = (target - tap.weight) / fadeFrames;
    }

    m_delay = frames;
    m_crossfadeLeft = m_crossfadeFrames;
}

void CompensationDelay::clear()
{
    if (m_ring) {
        std::fill(m_ring->data.begin(), m_ring->data.end(), 0.f);
    }

    finishCrossfade();
    m_framesInFlight = 0;
}

void CompensationDelay::finishCrossfade()
{
    m_taps[0] = Tap { m_delay, 1.f, 0.f };
    m_tapCount = 1;
    m_crossfadeLeft = 0;
}

samples_t CompensationDelay::maxDelayInUse() const
{
    samples_t result = m_delay;
    for (size_t i = 0; i < m_tapCount; ++i) {
        result = std::max(result, m_taps[i].delay);
    }
    return result;
}

bool CompensationDelay::hasOutput() const
{
    return m_framesInFlight > 0;
}

void CompensationDelay::process(float* buffer, samples_t frames)
{
    if (!m_ring) {
        // Delay 0 with nothing in flight: a pass-through that touches nothing
        m_stale = false;
        return;
    }

    if (m_stale) {
        // Skipped for at least one block: what the ring holds is not the signal's recent past
        std::fill(m_ring->data.begin(), m_ring->data.end(), 0.f);
        finishCrossfade();
        m_framesInFlight = 0;
        m_stale = false;
    }

    float* data = m_ring->data.data();
    const size_t channels = m_ring->channels;
    const samples_t mask = m_ring->capacityFrames - 1;
    const samples_t delayBefore = maxDelayInUse();

    bool nonSilent = false;
    samples_t pos = m_writePos;

    for (samples_t f = 0; f < frames; ++f, ++pos) {
        float* io = buffer + static_cast<size_t>(f) * channels;
        float* slot = data + static_cast<size_t>(pos & mask) * channels;

        for (size_t ch = 0; ch < channels; ++ch) {
            nonSilent |= (io[ch] != 0.f);
            slot[ch] = io[ch];
        }

        if (m_crossfadeLeft == 0) {
            if (m_delay != 0) {
                const float* src = data + static_cast<size_t>((pos - m_delay) & mask) * channels;
                std::copy(src, src + channels, io);
            }
            continue;
        }

        for (size_t ch = 0; ch < channels; ++ch) {
            float sum = 0.f;
            for (size_t t = 0; t < m_tapCount; ++t) {
                const Tap& tap = m_taps[t];
                sum += tap.weight * data[static_cast<size_t>((pos - tap.delay) & mask) * channels + ch];
            }
            io[ch] = sum;
        }

        for (size_t t = 0; t < m_tapCount; ++t) {
            m_taps[t].weight += m_taps[t].step;
        }

        if (--m_crossfadeLeft == 0) {
            finishCrossfade();
        }
    }

    m_writePos = pos;

    if (nonSilent) {
        m_framesInFlight = delayBefore;
    } else {
        m_framesInFlight = m_framesInFlight > frames ? m_framesInFlight - frames : 0;
    }
    m_framesInFlight = std::min(m_framesInFlight, maxDelayInUse());
}
