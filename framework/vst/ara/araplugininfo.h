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

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "audioplugins/audiopluginstypes.h"

#include "vsttypes.h"

namespace ARA {
struct ARAFactory;
}

//! Reading what an ARA plug-in declares about itself, for the known-plug-ins register (A2).
//! Built only with MUSE_MODULE_VST_ARA.
namespace muse::vst::ara {
//! Fills the ARA attributes (arapluginattrs.h) from the factory's data. Only the fields that the
//! struct's structSize covers are read; null strings and arrays are skipped. A list whose count is
//! above 256 is not read at all (a garbage count) and its attribute is left out.
void addAraAttributes(const ::ARA::ARAFactory& factory, audioplugins::PluginMeta& meta);

//! Picks the ARA main factory class that belongs to the audio effect class `effectClassName`, from the
//! module's classes as (category, name) pairs: the kARAMainFactoryClass class of the same name (where
//! several plug-ins live in one binary, the SDK gives both classes the same name). If there is none, the
//! first ARA main factory class when the module has exactly one kVstAudioEffectClass class; otherwise none.
//! Returns the index into `classes`.
std::optional<size_t> araMainFactoryClassIndex(const std::vector<std::pair<std::string, std::string> >& classes,
                                               const std::string& effectClassName);

//! Looks for the ARA main factory class of the audio effect class `effectClassName` in the module's
//! factory (araMainFactoryClassIndex). If there is one, creates it, adds the attributes from its
//! ARAFactory and releases it again; the ARAFactory is never kept. Returns whether the plug-in has an
//! ARA main factory.
bool addAraAttributes(const PluginFactory& factory, const std::string& effectClassName, audioplugins::PluginMeta& meta);
}
