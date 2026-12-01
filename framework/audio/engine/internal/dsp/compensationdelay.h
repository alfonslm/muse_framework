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

#include <atomic>
#include <cstddef>
#include <vector>

#include "audio/common/audiotypes.h"

namespace muse::audio::dsp {
//! A delay of a whole number of frames for an interleaved buffer, for plugin delay compensation.
//!
//! Threads: `prepare()`, `setDelay()`, `requestClear()` and `collectGarbage()` run on the engine
//! thread; `process()` runs on the audio (processing) thread, or on an export worker. They meet only
//! through atomics and two single-slot hand-overs, so `process()` never allocates, locks or waits.
//!
//! - The ring buffer is allocated on the engine thread (`prepare`). When a larger one is needed, the
//!   new buffer is handed over through `m_pending`; `process()` adopts it at the start of its next
//!   block, copies the frames still in flight into it (bounded by the old capacity) and hands the old
//!   buffer back through `m_retired`, which the engine thread frees in `collectGarbage()`.
//! - A change of delay moves the read position. The block in which it changes crossfades from the old
//!   read position to the new one (linear, over the whole block), so a change never gives a gap or a
//!   click; audio is repeated or skipped by the difference, which is what a change of latency means.
//! - `requestClear()` (seek, stop, start of an export) zeroes the ring at the start of the next block.
//! - `hasOutput()` says whether frames that are not silent are still in flight, so a caller that skips
//!   silent tracks keeps draining the line instead of cutting its last frames.
//! - Delay 0 with nothing in flight is a pass-through that touches no memory.
class CompensationDelay
{
public:
    CompensationDelay() = default;
    ~CompensationDelay();

    CompensationDelay(const CompensationDelay&) = delete;
    CompensationDelay& operator=(const CompensationDelay&) = delete;

    //! Engine thread: make sure the ring holds `maxDelayFrames + maxBlockFrames` frames of
    //! `channels` channels. Allocates only when the current ring is too small.
    void prepare(size_t channels, samples_t maxDelayFrames, samples_t maxBlockFrames);

    //! Engine thread: the delay to reach, in frames; must be <= the delay given to `prepare()`.
    void setDelay(samples_t frames);
    samples_t delay() const;

    //! Engine thread: zero the line at the start of the next processed block.
    void requestClear();

    //! Engine thread: free buffers that `process()` has handed back.
    void collectGarbage();

    //! Audio thread: delays `frames` interleaved frames of `buffer` in place.
    void process(float* buffer, samples_t frames);

    //! Audio thread: frames that are not silent are still in the line.
    bool hasOutput() const;

private:
    struct Ring {
        std::vector<float> data;
        size_t channels = 0;
        samples_t capacityFrames = 0;
    };

    Ring* m_ring = nullptr;                       // owned; used by process() only once published
    std::atomic<Ring*> m_pending { nullptr };     // engine -> audio: a larger ring to adopt
    std::atomic<Ring*> m_retired { nullptr };     // audio -> engine: a ring to free
    std::atomic<samples_t> m_targetDelay { 0 };   // engine -> audio
    std::atomic<bool> m_clearRequested { false }; // engine -> audio

    // audio thread only
    samples_t m_currentDelay = 0;
    samples_t m_writePos = 0;
    samples_t m_framesInFlight = 0; // non-silent frames written within the last `m_currentDelay` frames
};
}
