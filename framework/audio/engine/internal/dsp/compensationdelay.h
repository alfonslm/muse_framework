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

// TODO(FontDaw FD-232 PDC) Skeleton of the delay line used by plugin delay compensation (feature #72,
// FD-232). Declarations only: nothing includes this file yet. The design is in the app repository,
// docs/fontdaw/design/delay-compensation/README.md.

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
//!   CROSSFADE_FRAMES (about 10 ms), spread over as many blocks as that takes. Audio is repeated or
//!   skipped by the difference, which is what a change of latency means; there is no gap or click.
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

    //! Engine thread, outside any operation: a ring for `maxDelayFrames` plus a block and the crossfade.
    static RingPtr makeRing(size_t channels, samples_t maxDelayFrames, samples_t maxBlockFrames);

    //! Inside the operation: take `ring` (the frames in flight are copied into it) and return the old
    //! one, to be freed by the caller after the operation. A null ring is allowed for delay 0.
    RingPtr adoptRing(RingPtr ring);

    //! Inside the operation: the delay to reach, in frames; must fit the ring.
    void setDelay(samples_t frames);
    samples_t delay() const;

    //! Ring capacity needed for a delay, so the engine knows whether to call makeRing().
    bool fits(samples_t delayFrames, samples_t maxBlockFrames) const;

    void clear();

    //! Delays `frames` interleaved frames of `buffer` in place.
    void process(float* buffer, samples_t frames);

    //! Frames that are not silent are still in the line.
    bool hasOutput() const;

    static constexpr double CROSSFADE_SECS = 0.010;

private:
    RingPtr m_ring;
    samples_t m_delay = 0;          // target
    samples_t m_previousDelay = 0;  // the read position the crossfade starts from
    samples_t m_crossfadeLeft = 0;  // frames of crossfade still to go
    samples_t m_writePos = 0;
    samples_t m_framesInFlight = 0; // non-silent frames within the last `m_delay` frames written
};
}
