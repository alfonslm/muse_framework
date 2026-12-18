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

#include <cstring>

#include "pluginterfaces/base/funknown.h"

#include "ARA_API/ARAVST3.h"
#include "ARA_Library/Dispatch/ARAHostDispatch.h"

using namespace Steinberg;

//! The SDK is built and linked (MUSE_MODULE_VST_ARA): the VST3 side of ARA as plug-ins declare it,
//! and the host dispatch helpers the ARA layer builds on
TEST(Vst_AraSdkTests, VstClassCategoryAndInterfaceIdAreTheSdks)
{
    //! The class category that marks an ARA plug-in in a VST3 factory (detection, A2)
    EXPECT_STREQ(kARAMainFactoryClass, "ARA Main Factory Class");

    //! IMainFactory's interface ID, as plug-ins compare it in queryInterface()
    const TUID expected = INLINE_UID(0xDB2A1669, 0xFAFD42A5, 0xA82F864F, 0x7B6872EA);
    EXPECT_TRUE(FUnknownPrivate::iidEqual(ARA::IMainFactory_iid, expected));
}

