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

//! The two hooks between VstPluginInstance and the ARA layer (A3, M1 of the 4a architecture check).
//! Compiled in every configuration, with no SDK includes: with ARA off nothing sets them, and the
//! instance behaves as before. Both are called on the main thread only.
namespace muse::vst::ara {
//! Where a track effect sits. Only VstFxResolver::createTrackFx gives an instance a context (with
//! isCopy from its createFxListCopy override, S3); master effects, instruments and every other path
//! give none, and load() calls the bind hook only when a context is set.
struct AraBindContext {
    muse::audio::AudioResourceId resourceId;
    muse::audio::TrackId trackId = -1;
    muse::audio::AudioFxChainOrder chainOrder = 0;
    //! The insert's configuration says ARA mode (ARA_MODE_CONFIG_KEY), read from the engine's own
    //! AudioFxParams in createTrackFx (S1). Not marked: the hook answers "plain" at once, no wait.
    bool araMode = false;
    //! An export copy of an aux chain (createFxListCopy): plain at once, never waits (S-B, S3)
    bool isCopy = false;
};

//! Called at most once with the outcome, on main. It never captures the bare instance (N1 of the 4a
//! check, round 2): the instance may be destroyed on the engine thread while the bind waits, before
//! its deferred release reaches main. VstPluginInstance builds it around a std::weak_ptr to itself
//! (the instance is made with make_shared; weak_from_this), locks it on main, and does nothing when it
//! has expired; otherwise load() goes on from there. The instance keeps the outcome and reports it
//! (bound or plain), so a timeout is never silent (S2).
using AraBindDone = std::function<void (bool bound)>;

//! Binds the component that `init()` has just initialised, or decides that it stays plain. It may
//! wait (for the track's document, at most 2 seconds from this call, S2) but never blocks. load()
//! calls it only for context.araMode && !context.isCopy (S-b): every other instance keeps the
//! synchronous load() it has today. The hook takes the plug-in module from
//! IVstModulesRepository::pluginModule(resourceId) at the call.
using AraBindHook = std::function<void (const AraBindContext& context, const PluginComponentPtr& component,
                                         const AraBindDone& done)>;

//! The instance's component is about to be terminated (VstPluginInstance::releaseResources(), main,
//! after setActive(false) and before the provider is reset; called only when a component exists). Cancels a pending bind for it, or
//! unbinds a bound one; a no-op for a component the ARA layer never saw (M1).
using AraReleaseHook = std::function<void (const PluginComponentPtr& component)>;
}
