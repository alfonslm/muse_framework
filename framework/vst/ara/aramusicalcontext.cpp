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
#include "aramusicalcontext.h"

#include <algorithm>
#include <cmath>

#include "log.h"

using namespace muse::audio;

namespace muse::vst::ara {
namespace {
constexpr double NUDGE_QUARTERS = 1.0 / 1024.0;
constexpr double NUDGE_SECONDS = 1.0 / 1024.0;
constexpr double REGULAR_LENGTH_TOLERANCE = 1e-9;
constexpr double WHOLE_TOLERANCE = 1e-6;
constexpr int MAX_DENOMINATOR = 64;
}

std::vector<AraTempoEntry> araTempoEntries(const MusicalTimeMap& map, bool nudgeStops)
{
    MusicalTimeMap clean = map;
    clean.sanitize();

    std::vector<AraTempoEntry> entries;

    if (clean.tempo.empty()) {
        LOGW() << "ARA: the musical map has no usable tempo point, using 120 bpm";
        entries.push_back({ 0.0, 0.0 });
        entries.push_back({ 0.5, 1.0 });
        return entries;
    }

    const MusicalTimeMap::TempoPoint& first = clean.tempo.front();
    if (first.quarters != 0.0) {
        double time = first.secs - first.quarters / first.bps;
        if (time < 0.0) {
            LOGW() << "ARA: the first tempo point is at quarter " << first.quarters
                   << " but time " << first.secs << " s; the entry at quarter 0 is put at time 0";
            time = 0.0;
        } else {
            LOGI() << "ARA: the musical map does not start at quarter 0, adding an entry there";
        }
        entries.push_back({ time, 0.0 });
    }

    for (const MusicalTimeMap::TempoPoint& point : clean.tempo) {
        double quarters = point.quarters;
        double secs = point.secs;
        if (nudgeStops && !entries.empty()) {
            // a stop: each further point at the same position goes 1/1024 after the entry before it
            if (quarters <= entries.back().quarterPosition) {
                quarters = entries.back().quarterPosition + NUDGE_QUARTERS;
            }
            // the same for two points at the same time (a jump in position): the SDK validator wants
            // the time strictly increasing too
            if (secs <= entries.back().timePosition) {
                secs = entries.back().timePosition + NUDGE_SECONDS;
            }
        }
        entries.push_back({ secs, quarters });
    }

    // M3: the SDK takes the tempo after the last entry from the last two
    const MusicalTimeMap::TempoPoint& last = clean.tempo.back();
    entries.push_back({ std::max(last.secs, entries.back().timePosition) + 1.0 / last.bps, entries.back().quarterPosition + 1.0 });

    return entries;
}

std::vector<AraBarSignature> araBarSignatures(const MusicalTimeMap& map)
{
    MusicalTimeMap clean = map;
    clean.sanitize();

    std::vector<AraBarSignature> result;

    if (clean.bars.empty()) {
        result.push_back({ 4, 4, 0.0 });
        return result;
    }

    for (size_t i = 0; i < clean.bars.size(); ++i) {
        const MusicalTimeMap::BarPoint& bar = clean.bars[i];

        const double regularLength = bar.numerator * 4.0 / bar.denominator;
        const double length = bar.lengthQuarters > 0.0 ? bar.lengthQuarters : regularLength;

        int numerator = bar.numerator;
        int denominator = bar.denominator;

        if (std::abs(length - regularLength) >= REGULAR_LENGTH_TOLERANCE) {
            int d = bar.denominator;
            while (true) {
                const double n = length * d / 4.0;
                if (std::abs(n - std::round(n)) < WHOLE_TOLERANCE && std::round(n) >= 1.0) {
                    numerator = static_cast<int>(std::round(n));
                    denominator = d;
                    break;
                }
                if (d >= MAX_DENOMINATOR) {
                    numerator = std::max(1, static_cast<int>(std::lround(n)));
                    denominator = d;
                    LOGW() << "ARA: a bar of " << length << " quarters has no exact time signature, using "
                           << numerator << "/" << denominator;
                    break;
                }
                d *= 2;
            }
        }

        double position = bar.quarters;
        if (i == 0 && position != 0.0) {
            LOGI() << "ARA: the first bar point is at quarter " << position << ", the first signature is put at 0";
            position = 0.0;
        }

        if (result.empty() || result.back().numerator != numerator || result.back().denominator != denominator) {
            result.push_back({ numerator, denominator, position });
        }
    }

    return result;
}
}
