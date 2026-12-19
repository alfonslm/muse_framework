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

#include <atomic>
#include <cstdint>

namespace muse::audio {
//! FontDaw (FD-284): dropouts and the delivered block size, counted by the audio driver callback and the
//! drivers, read by the app on the main thread. Process wide (one output device), lock-free, as OutputLatency.
//! Everything here is safe to call from the audio thread: only relaxed atomics, no allocation, no locks.
//! The two counters can see the same dropout (a late block can also cause an ALSA underrun), so a reader
//! takes the larger of the two increases since its last reading, not the sum.
class AudioDropouts
{
public:
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);

    //! Audio thread: a callback that took longer than the driver block it filled
    static void countLateBlock()
    {
        lateCount().fetch_add(1, std::memory_order_relaxed);
    }

    //! Driver thread: an underrun the driver itself reported (ALSA -EPIPE)
    static void countDriverUnderrun()
    {
        underrunCount().fetch_add(1, std::memory_order_relaxed);
    }

    static uint64_t lateBlocks()
    {
        return lateCount().load(std::memory_order_relaxed);
    }

    static uint64_t driverUnderruns()
    {
        return underrunCount().load(std::memory_order_relaxed);
    }

    //! Audio thread: the size the driver delivered in this callback (samples per channel); the minimum is kept
    static void reportDeliveredSamples(uint32_t samplesPerChannel)
    {
        if (samplesPerChannel == 0) {
            return; // 0 would read as "no data" and hide the real minimum
        }
        std::atomic<uint32_t>& m = minDelivered();
        uint32_t cur = m.load(std::memory_order_relaxed);
        while (samplesPerChannel < cur
               && !m.compare_exchange_weak(cur, samplesPerChannel, std::memory_order_relaxed)) {
        }
    }

    //! Main thread: the smallest delivered size since the last call, and reset; 0 = no callback ran (no data)
    static uint32_t takeMinDeliveredSamples()
    {
        const uint32_t v = minDelivered().exchange(EMPTY, std::memory_order_relaxed);
        return v == EMPTY ? 0 : v;
    }

    //! Audio thread: the engine marks a block that waited on an operation (or was silenced by one); the
    //! callback takes the mark and does not count such a block as late
    static void markBlockWaited()
    {
        waited().store(true, std::memory_order_relaxed);
    }

    static bool takeBlockWaited()
    {
        return waited().exchange(false, std::memory_order_relaxed);
    }

    //! Pure: is a callback that took elapsedNs late for a driver block of samplesPerChannel at sampleRate?
    //! The deadline is the driver block's own length (with the alignment buffer the engine block is longer).
    //! sampleRate 0 or samplesPerChannel 0 is never late.
    static bool isLateBlock(int64_t elapsedNs, uint32_t driverSamplesPerChannel, uint32_t sampleRate)
    {
        if (sampleRate == 0 || driverSamplesPerChannel == 0) {
            return false;
        }
        const int64_t deadlineNs = static_cast<int64_t>(driverSamplesPerChannel) * 1'000'000'000 / sampleRate;
        return elapsedNs > deadlineNs;
    }

    //! Called when a driver is set. The counters are monotonic for the whole process and never reset: a reader
    //! takes differences between its own readings, and a reset would make the unsigned difference wrap.
    static void resetWindow()
    {
        minDelivered().store(EMPTY, std::memory_order_relaxed);
        waited().store(false, std::memory_order_relaxed);
    }

private:
    static constexpr uint32_t EMPTY = UINT32_MAX;

    static std::atomic<uint64_t>& lateCount()
    {
        static std::atomic<uint64_t> v { 0 };
        return v;
    }

    static std::atomic<uint64_t>& underrunCount()
    {
        static std::atomic<uint64_t> v { 0 };
        return v;
    }

    static std::atomic<uint32_t>& minDelivered()
    {
        static std::atomic<uint32_t> v { EMPTY };
        return v;
    }

    static std::atomic<bool>& waited()
    {
        static std::atomic<bool> v { false };
        return v;
    }
};
}
