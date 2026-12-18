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

#include "muse_framework_config.h"

#include "vst/ara/arabindcontext.h"
#include "vst/ara/arapluginattrs.h"
#include "vst/ara/araplugincapability.h"

using namespace muse;
using namespace muse::vst::ara;

namespace {
audio::AudioFxParams fxParams(const audio::AudioUnitConfig& configuration, audio::AudioFxChainOrder order = 0)
{
    audio::AudioFxParams params;
    params.configuration = configuration;
    params.chainOrder = order;
    return params;
}
}

TEST(Vst_AraBindContextTests, AraModeIsReadFromTheConfiguration)
{
    const audio::AudioUnitConfig on { { ARA_MODE_CONFIG_KEY, "true" } };
    const audio::AudioUnitConfig off { { ARA_MODE_CONFIG_KEY, "false" } };

    EXPECT_TRUE(makeAraBindContext("plug", 1, fxParams(on), false).araMode);
    EXPECT_FALSE(makeAraBindContext("plug", 1, fxParams(off), false).araMode);
    EXPECT_FALSE(makeAraBindContext("plug", 1, fxParams({}), false).araMode);
    EXPECT_FALSE(makeAraBindContext("plug", 1, fxParams({ { "other", "true" } }), false).araMode);
}

TEST(Vst_AraBindContextTests, IsCopyIsPassedThrough)
{
    const audio::AudioUnitConfig on { { ARA_MODE_CONFIG_KEY, "true" } };

    EXPECT_TRUE(makeAraBindContext("plug", 1, fxParams(on), true).isCopy);
    EXPECT_FALSE(makeAraBindContext("plug", 1, fxParams(on), false).isCopy);
}

TEST(Vst_AraBindContextTests, TrackAndChainOrderAreFilled)
{
    const AraBindContext context = makeAraBindContext("MyPlug", 42, fxParams({}, 3), false);

    EXPECT_EQ(context.resourceId, "MyPlug");
    EXPECT_EQ(context.trackId, 42);
    EXPECT_EQ(context.chainOrder, 3);
}

#ifndef MUSE_MODULE_VST_ARA
TEST(Vst_AraBindContextTests, WithAraOffNoPlugInCanRunInAraMode)
{
    EXPECT_FALSE(canRunInAraMode("ARATestPlugIn"));
    EXPECT_FALSE(canRunInAraMode(""));
}
#endif
