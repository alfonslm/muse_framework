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

#include <vector>

#include "audio/common/musicaltimemap.h"

//! Conversion of FontDaw's musical map to ARA's musical context content (M9, M10; design "The
//! musical map"). Pure functions, no SDK includes, so they are tested without a plug-in.
namespace muse::vst::ara {
//! One ARAContentTempoEntry: the music is at `quarterPosition` at `timePosition` seconds
struct AraTempoEntry {
    double timePosition = 0.0;
    double quarterPosition = 0.0;
};

//! One ARAContentBarSignature: from `position` (quarters) on, bars of numerator/denominator
struct AraBarSignature {
    int numerator = 4;
    int denominator = 4;
    double position = 0.0;
};

//! SDK: at least two entries, one at quarter 0; the tempo after the last entry is the one between the
//! last two. So one entry per tempo point, and always one more, one quarter after the last point at
//! that point's bps (M3: the map moves on at the last point's bps, which may differ from the section
//! before it). Two points at one quarter position (a stop, a section of tempo 0) stay as they are
//! unless `nudgeStops` is set, which moves the second by 1/1024 of a quarter; a further point at the
//! same position goes 1/1024 after the one before. Two points at the same time are nudged the same way
//! (1/1024 s). The host always sets `nudgeStops` (the content reader): the SDK validator
//! (ARAContentValidator.h) requires both timePosition and quarterPosition to be strictly increasing,
//! so a stop in its un-nudged form is rejected. The un-nudged form stays for the tests. A
//! first point that is not at quarter 0 gets an entry at quarter 0 that continues the first point's
//! tempo backwards (time = secs - quarters / bps), or time 0 if that would be negative (logged). Tested against
//! MusicalTimeMap::positionAt(), including a tempo change at the last point.
//! The input is sanitised on a copy first (MusicalTimeMap::sanitize(); points with bps <= 0 skipped),
//! so a careless map cannot produce entries the SDK rejects.
std::vector<AraTempoEntry> araTempoEntries(const muse::audio::MusicalTimeMap& map, bool nudgeStops = false);

//! SDK: the first signature is bar 1; two signatures lie a whole number of the earlier bar's length
//! apart. Each bar of length L quarters gets the signature n/d that has that length: its own when L is
//! regular, otherwise n = L·d/4 with d doubled (up to 64) until n is whole; at 64 the nearest n
//! (logged, and checked in the round trip: it can break the whole-multiple rule for the next
//! signature). A signature is written only where it differs from the previous one. A pickup becomes
//! bar 1 with its own short signature (ARA has no bar 0).
std::vector<AraBarSignature> araBarSignatures(const muse::audio::MusicalTimeMap& map);
}
