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

#include "vst/ara/arapluginattrs.h"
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

//! ARA mode never changes in place (note B of #58): a state report keeps the host's araMode key, as
//! it keeps every other host key; the mode changes only when the insert is removed and added again
TEST(Vst_PluginStateTests, AraModeTrueSurvivesAStateReport)
{
    const audio::AudioUnitConfig current {
        { "componentState", "old component" },
        { "controllerState", "old controller" },
        { ara::ARA_MODE_CONFIG_KEY, "true" },
    };
    const audio::AudioUnitConfig state {
        { "componentState", "new component" },
        { "controllerState", "new controller" },
    };

    const audio::AudioUnitConfig result = withPluginState(current, state);

    EXPECT_EQ(result.at(ara::ARA_MODE_CONFIG_KEY), "true");
    EXPECT_EQ(result.at("componentState"), "new component");
    EXPECT_EQ(result.at("controllerState"), "new controller");
}

TEST(Vst_PluginStateTests, AraModeFalseSurvivesAStateReport)
{
    const audio::AudioUnitConfig current {
        { "componentState", "old component" },
        { ara::ARA_MODE_CONFIG_KEY, "false" },
    };
    const audio::AudioUnitConfig state {
        { "componentState", "new component" },
        { "controllerState", "new controller" },
    };

    const audio::AudioUnitConfig result = withPluginState(current, state);

    EXPECT_EQ(result.at(ara::ARA_MODE_CONFIG_KEY), "false");
}

//! A report brings only the two state keys: an araMode key in it does not change the host's value
TEST(Vst_PluginStateTests, AraModeInAStateReportDoesNotChangeTheHostsValue)
{
    const audio::AudioUnitConfig current {
        { "componentState", "old component" },
        { ara::ARA_MODE_CONFIG_KEY, "true" },
    };
    const audio::AudioUnitConfig state {
        { "componentState", "new component" },
        { ara::ARA_MODE_CONFIG_KEY, "false" },
    };

    EXPECT_EQ(withPluginState(current, state).at(ara::ARA_MODE_CONFIG_KEY), "true");

    const audio::AudioUnitConfig currentFalse {
        { "componentState", "old component" },
        { ara::ARA_MODE_CONFIG_KEY, "false" },
    };
    const audio::AudioUnitConfig stateTrue {
        { "componentState", "new component" },
        { ara::ARA_MODE_CONFIG_KEY, "true" },
    };

    EXPECT_EQ(withPluginState(currentFalse, stateTrue).at(ara::ARA_MODE_CONFIG_KEY), "false");
}
