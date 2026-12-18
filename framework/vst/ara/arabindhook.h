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

#include <functional>

#include "audio/common/audiotypes.h"

#include "vsttypes.h"

//! The hook that VstPluginInstance::load() calls between initialize and the first call that binding
//! must precede (A3; design "Binding"). Compiled in every configuration: with ARA off nothing sets
//! it, and load() behaves as before for every plug-in. No SDK includes here.
namespace muse::vst::ara {
//! Where an effect instance sits (M7). Instruments are not bound in step 4.
struct AraBindContext {
    muse::audio::AudioResourceId resourceId;
    muse::audio::TrackId trackId = -1;
    muse::audio::AudioFxChainOrder chainOrder = 0;
    //! Master effects and export copies (createFxListCopy) run as plain effects in step 4 (S-B):
    //! the hook decides "plain" at once and never waits.
    bool isMasterFx = false;
    bool isCopy = false;
};

//! Called with true when the instance is bound, false when it runs as a plain effect. load() goes on
//! from there (an asynchronous continuation on main, never a blocking wait).
using AraBindDone = std::function<void (bool bound)>;

//! Binds the instance whose component and controller `provider` has just initialised, or decides
//! that it stays plain; calls `done` exactly once, on the main thread. Set once by the ARA host.
using AraBindHook = std::function<void (const AraBindContext& context, const PluginModulePtr& module,
                                         const PluginComponentPtr& component, const AraBindDone& done)>;
}
