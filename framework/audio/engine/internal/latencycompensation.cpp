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
#include "latencycompensation.h"

#include <algorithm>

namespace muse::audio::engine {
CompensationPlan makeCompensationPlan(const PathLatencies& latencies, samples_t capFrames)
{
    CompensationPlan plan;

    samples_t trackMax = 0;
    for (const auto& [id, latency] : latencies.tracks) {
        trackMax = std::max(trackMax, latency);
        if (latency > capFrames) {
            plan.capped = true;
        }
    }
    trackMax = std::min(trackMax, capFrames);

    samples_t auxMax = 0;
    for (const auto& [id, latency] : latencies.auxes) {
        auxMax = std::max(auxMax, latency);
        if (latency > capFrames) {
            plan.capped = true;
        }
    }
    auxMax = std::min(auxMax, capFrames);

    for (const auto& [id, latency] : latencies.tracks) {
        plan.trackDelays[id] = trackMax - std::min(latency, trackMax);
    }

    for (const auto& [id, latency] : latencies.auxes) {
        plan.auxDelays[id] = auxMax - std::min(latency, auxMax);
    }

    plan.trackMax = trackMax;
    plan.auxMax = auxMax;
    plan.dryDelay = auxMax;
    plan.mixerLatency = trackMax + auxMax;
    plan.total = plan.mixerLatency + latencies.master; // the master is not capped

    return plan;
}
}
