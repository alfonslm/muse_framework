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

#include "audio/common/audiotypes.h"

//! The one place for the rule "can this plug-in run in ARA mode" (S11). Used by the app's mixer
//! (whether the "ARA mode" item is shown) and by the ARA host's hook. No SDK includes, so the app can
//! call it; with ARA off it is still compiled and answers false.
namespace muse::vst::ara {
//! The ARA API generations this host supports, as the SDK's ARAAPIGeneration values (the .cpp checks
//! them against the SDK enum): kARAAPIGeneration_2_0_Final and kARAAPIGeneration_2_3_Final. Plain
//! ints, so this header needs no SDK.
inline constexpr int HOST_LOWEST_ARA_API_GENERATION = 4;
inline constexpr int HOST_HIGHEST_ARA_API_GENERATION = 6;

//! True when the known-plug-ins register's entry for this id says ARA (attribute "ara") and its API
//! generation range (araApiGenerations) includes one this host supports (#604). Never read from an
//! insert's saved meta: a saved meta never gains the attributes (re-picking compares id, vendor and
//! type only, since #590). At bind the host also checks the live factory's range (S7).
bool canRunInAraMode(const muse::audio::AudioResourceId& resourceId);
}
