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

#include "fakevstplugin.h"

// The SDK's macros define functions that are not inline: once, here
namespace muse::vst::tests {
IMPLEMENT_REFCOUNT(FakeComponent)
IMPLEMENT_REFCOUNT(FakeController)
IMPLEMENT_FUNKNOWN_METHODS(FakeFactory, Steinberg::IPluginFactory, Steinberg::IPluginFactory::iid)
}
