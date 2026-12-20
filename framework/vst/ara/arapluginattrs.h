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

#include "global/types/string.h"

//! Attribute keys of an ARA plug-in's meta in the known-plug-ins register. No SDK includes, so the
//! scan's hook can use them in every configuration.
namespace muse::vst::ara {
//! "true": the plug-in has an ARA main factory
inline const String ARA_ATTRIBUTE(u"ara");

//! "<lowest>-<highest>" supported ARA API generation
inline const String ARA_API_GENERATIONS_ATTRIBUTE(u"araApiGenerations");

//! The supported playback transformation flags, as a decimal number
inline const String ARA_PLAYBACK_TRANSFORMATIONS_ATTRIBUTE(u"araPlaybackTransformations");

//! The analysable content types, decimal values separated by commas
inline const String ARA_CONTENT_TYPES_ATTRIBUTE(u"araContentTypes");

//! documentArchiveID first, then the compatible archive IDs, separated by commas
inline const String ARA_DOCUMENT_ARCHIVE_IDS_ATTRIBUTE(u"araDocumentArchiveIds");

//! "true": this entry was read by a build that looks for ARA (also set when the plug-in has none)
inline const String ARA_CHECKED_ATTRIBUTE(u"araChecked");

//! The key of an insert's configuration map (AudioFxParams::configuration) that marks ARA mode (M6).
//! It changes only through the mixer's "ARA mode" item, which removes the insert and adds it again
//! (S10, note B of framework #58), never in place. The bind hook reads it from the engine's
//! AudioFxParams (AraBindContext::araMode), not from this model (S1 of the 4a check).
inline constexpr const char* ARA_MODE_CONFIG_KEY = "araMode";
}
