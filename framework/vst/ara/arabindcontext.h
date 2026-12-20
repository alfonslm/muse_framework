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

#include "arabindhook.h"

namespace muse::vst::ara {
//! The bind context of a track effect, built from the engine's own AudioFxParams (S1): araMode is
//! true when the insert's configuration holds ARA_MODE_CONFIG_KEY with the value "true". No SDK
//! calls: compiled in every configuration.
AraBindContext makeAraBindContext(const muse::audio::AudioResourceId& resourceId, muse::audio::TrackId trackId,
                                  const muse::audio::AudioFxParams& params, bool isCopy);
}
