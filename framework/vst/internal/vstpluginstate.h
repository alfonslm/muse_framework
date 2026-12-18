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

#include <string_view>

#include "audio/common/audiotypes.h"

namespace muse::vst {
//! The keys of a plug-in insert's configuration (AudioUnitConfig) that hold the plug-in's own state.
//! Every other key belongs to the host (e.g. an instrument's keyswitch map)
inline constexpr std::string_view COMPONENT_STATE_KEY = "componentState";
inline constexpr std::string_view CONTROLLER_STATE_KEY = "controllerState";

//! The configuration after the plug-in reported new state: the state keys come from `state` (and are
//! removed when it has none), every other key of `current` is kept
audio::AudioUnitConfig withPluginState(const audio::AudioUnitConfig& current, const audio::AudioUnitConfig& state);
}
