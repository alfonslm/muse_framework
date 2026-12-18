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

#include "vstpluginstate.h"

namespace muse::vst {
audio::AudioUnitConfig withPluginState(const audio::AudioUnitConfig& current, const audio::AudioUnitConfig& state)
{
    audio::AudioUnitConfig result = current;

    for (const std::string_view key : { COMPONENT_STATE_KEY, CONTROLLER_STATE_KEY }) {
        const std::string k(key);
        auto it = state.find(k);
        if (it != state.end()) {
            result[k] = it->second;
        } else {
            result.erase(k);
        }
    }

    return result;
}
}
