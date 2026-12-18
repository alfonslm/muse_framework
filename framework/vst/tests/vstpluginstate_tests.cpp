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

#include <gtest/gtest.h>

#include "vst/internal/vstpluginstate.h"

using namespace muse;
using namespace muse::vst;

//! A plug-in reports only its own state; the host's keys of the insert stay (FD-163: the keyswitch
//! map was lost whenever an instrument reported new state)
TEST(Vst_PluginStateTests, HostKeysSurviveAStateUpdate)
{
    const audio::AudioUnitConfig current {
        { "componentState", "old component" },
        { "controllerState", "old controller" },
        { "keyswitchMapId", "spitfire-strings" },
    };
    const audio::AudioUnitConfig state {
        { "componentState", "new component" },
        { "controllerState", "new controller" },
    };

    const audio::AudioUnitConfig result = withPluginState(current, state);

    EXPECT_EQ(result.at("componentState"), "new component");
    EXPECT_EQ(result.at("controllerState"), "new controller");
    EXPECT_EQ(result.at("keyswitchMapId"), "spitfire-strings");
    EXPECT_EQ(result.size(), 3u);
}

//! A state key the plug-in no longer reports is removed; the host's keys are not
TEST(Vst_PluginStateTests, StateKeyMissingFromTheUpdateIsRemoved)
{
    const audio::AudioUnitConfig current {
        { "componentState", "old component" },
        { "controllerState", "old controller" },
        { "keyswitchMapId", "map" },
    };
    const audio::AudioUnitConfig state {
        { "componentState", "new component" },
    };

    const audio::AudioUnitConfig result = withPluginState(current, state);

    EXPECT_EQ(result.at("componentState"), "new component");
    EXPECT_EQ(result.count("controllerState"), 0u);
    EXPECT_EQ(result.at("keyswitchMapId"), "map");
}

//! An unchanged state gives an unchanged configuration (no change is sent on)
TEST(Vst_PluginStateTests, SameStateGivesSameConfiguration)
{
    const audio::AudioUnitConfig current {
        { "componentState", "c" },
        { "keyswitchMapId", "map" },
    };
    const audio::AudioUnitConfig state { { "componentState", "c" } };

    EXPECT_EQ(withPluginState(current, state), current);
}
