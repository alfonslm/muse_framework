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
#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

#include "audio/common/audiotypes.h"

namespace muse::audio::dsp {
//! A delay of a whole number of frames for an interleaved buffer, for plugin delay compensation.
//!
//! A plain single-threaded class (design, "Applying a plan"). The owner calls everything on the
//! thread that processes it, except `makeRing()`, which only allocates and is called on the engine
//! thread before the plan is applied. A new plan is applied inside `exec(QuickOperation)` (processing
//! waits), so `setDelay()` and `adoptRing()` never race `process()`.
//!
//! - Delay 0 with nothing in flight owns no ring and is a pass-through that touches no memory.
//! - A change of delay is a crossfade from the old read position to the new one over
//!   `crossfadeFrames()` (CROSSFADE_SECS at the sample rate), spread over as many blocks as that
//!   takes. Audio is repeated or skipped by the difference, which is what a change of latency means;
//!   there is no gap or click. The output is a weighted sum of up to MAX_TAPS read positions (taps).
//!   A new `setDelay()` during a crossfade restarts it from the current blend: every tap keeps its
//!   current weight and ramps to 0 (or to 1, for the new target) over a full crossfade, so the
//!   output stays continuous. When the taps are full, the one with the smallest weight is merged
//!   into the heaviest (a tiny step; it needs four changes within 10 ms).
//! - The ring is indexed by an absolute frame counter masked with the (power of two) capacity.
//! - `clear()` (seek, user stop, start and end of an export) zeroes the line.
//! - `hasOutput()`: frames that are not silent are still in flight. The mixer keeps processing
//!   (draining) a line while it has output, whether or not its track is processed this block (pause,
//!   natural end, the idle filter, a silent aux).
class CompensationDelay
{
public:
    struct Ring {
        std::vector<float> data;
        size_t channels = 0;
        samples_t capacityFrames = 0;
    };
    using RingPtr = std::unique_ptr<Ring>;

    //! Engine thread, outside any operation: a ring for `maxDelayFrames` plus a block, rounded up to a
    //! power of two so that small changes of delay fit without a new ring.
    static RingPtr makeRing(size_t channels, samples_t maxDelayFrames, samples_t maxBlockFrames);

    //! Inside the operation: take `ring` (the last frames of history are copied into it) and return the
    //! old one, to be freed by the caller after the operation. A null ring is allowed only for delay 0
    //! with no crossfade running. A ring that is too small for the current delays is not adopted and
    //! is returned (with an assertion).
    RingPtr adoptRing(RingPtr ring);

    //! Inside the operation: the delay to reach, in frames; must fit the ring (checked with `fits()`).
    //! A change starts a crossfade.
    void setDelay(samples_t frames);

    //! Before `setDelay()`; sets the crossfade length. Default 48000.
    void setSampleRate(unsigned sampleRate);
    samples_t crossfadeFrames() const;
    samples_t delay() const;
    //! The ring's channel count, 0 without a ring
    size_t channels() const { return m_ring ? m_ring->channels : 0; }

    //! Ring capacity needed for a delay, so the engine knows whether to call makeRing().
    //! FontDaw (FD-232, S5): a ring with another channel count does not fit (0 = any)
    bool fits(samples_t delayFrames, samples_t maxBlockFrames, size_t channels = 0) const;

    //! Zeroes the ring, ends any crossfade (the target delay stays) and forgets what is in flight.
    void clear();

    //! FontDaw (FD-232, S1 of the Fable check): the owner skipped this line for a block, so its ring no
    //! longer follows the signal. The next process() zeroes it and ends any crossfade first, so a later
    //! delay never reads old audio. Cheap (a flag); call it on every skipped block
    void markStale() { m_stale = true; }

    //! Delays `frames` interleaved frames of `buffer` in place.
    void process(float* buffer, samples_t frames);

    //! Non-silent input written within the last max(delay, the old delays of a crossfade) frames has
    //! not all come out yet (an upper bound, counted down by the frames processed).
    bool hasOutput() const;

    static constexpr double CROSSFADE_SECS = 0.010;
    static constexpr size_t MAX_TAPS = 4;

private:
    struct Tap {
        samples_t delay = 0;
        float weight = 0.f;
        float step = 0.f; // weight change per frame while crossfading
    };

    samples_t maxDelayInUse() const;
    void finishCrossfade();

    RingPtr m_ring;
    samples_t m_delay = 0;          // target
    samples_t m_crossfadeFrames = 480;
    samples_t m_crossfadeLeft = 0;  // frames of crossfade still to go
    samples_t m_writePos = 0;       // absolute count of frames written; index = pos & (capacity - 1)
    samples_t m_framesInFlight = 0; // upper bound of the frames still to come out after non-silent input

    std::array<Tap, MAX_TAPS> m_taps { Tap { 0, 1.f, 0.f } }; // the read positions in use; only the first m_tapCount
    size_t m_tapCount = 1;
    bool m_stale = false; // see markStale()            // while not crossfading: one tap, the target, weight 1
};
}
