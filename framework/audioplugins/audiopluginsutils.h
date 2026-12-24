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

#include "iknownaudiopluginsregister.h"

namespace muse::audioplugins {
//! FontDaw (FD-345 fx-dropped): whether the plugin can be asked for. IKnownAudioPluginsRegister::exists() is also true for an
//! uninstalled plugin: the scan at startup keeps its entry and marks it Missing. A plugin that failed its validation (Error) or
//! is not validated yet (Discovered) is on the computer and is not reported as missing
inline bool isPluginFound(const IKnownAudioPluginsRegister& knownPlugins, const PluginResourceId& resourceId)
{
    return !knownPlugins.pluginInfoList([&resourceId](const AudioPluginInfo& info) {
        return info.meta.id == resourceId && info.state != AudioPluginState::Missing;
    }).empty();
}
}
