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

// TODO(FontDaw FD-232 PDC) Skeleton of the compensation plan (feature #72, FD-232). Declarations only:
// nothing includes this file yet. Design: app repository, docs/fontdaw/design/delay-compensation/.

#include <map>

#include "audio/common/audiotypes.h"

namespace muse::audio::engine {
//! The largest compensation per stage, in seconds: trackMax and auxMax are each capped (so `total`
//! can exceed it). A path above it is compensated only up to it (and stays late by the rest), and a
//! warning is logged once per plan that is capped.
static constexpr double MAX_COMPENSATION_SECS = 1.0;

//! The latency of every path that meets at the context's mixer, in frames, as the chains report it.
struct PathLatencies {
    std::map<TrackId, samples_t> tracks; // instrument and audio tracks, muted ones included
    std::map<TrackId, samples_t> auxes;  // aux channels (their own fx chain only)
    samples_t master = 0;                // the master FX CHAIN only, never the master TrackChain, whose
                                         // source is the mixer (that would report mixerLatency back)
};

//! What the mixer, the player and the export do with those latencies. A pure value, computed on the
//! engine thread and then applied as a whole inside exec(QuickOperation); equal plans mean nothing
//! to change. It is derived, never saved and never part of undo.
//!
//!   track t:  delayed by trackDelays[t] = trackMax - L(t), so every track leaves the mixer's track
//!             stage at trackMax; aux sends are taken after this delay, so they are aligned too
//!   aux a:    its output delayed by auxDelays[a] = auxMax - A(a)
//!   dry sum:  the sum of the tracks (not sent through an aux) delayed by auxMax
//!   mixer:    so everything leaves the mixer at mixerLatency = trackMax + auxMax
//!   total:    mixerLatency + master: what the playhead adds to the output latency, and what an
//!             export renders in addition and trims from the start
struct CompensationPlan {
    std::map<TrackId, samples_t> trackDelays;
    std::map<TrackId, samples_t> auxDelays;
    samples_t trackMax = 0;
    samples_t auxMax = 0;
    samples_t dryDelay = 0;
    samples_t mixerLatency = 0;
    samples_t total = 0;
    bool capped = false; // some path was above the cap

    bool operator==(const CompensationPlan& other) const = default;
};

//! Computes the plan; `capFrames` is MAX_COMPENSATION_SECS at the current sample rate.
CompensationPlan makeCompensationPlan(const PathLatencies& latencies, samples_t capFrames);
}
