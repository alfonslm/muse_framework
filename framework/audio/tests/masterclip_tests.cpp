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

#include <cmath>
#include <limits>

#include "audio/engine/internal/dsp/audiomathutils.h"

using namespace muse::audio;

//! FontDaw (FD-216)
TEST(Audio_MasterClipTests, ClampToFullScale)
{
    const float inf = std::numeric_limits<float>::infinity();
    float buf[] = { 0.5f, -0.5f, 1.5f, -2.f, 1.f, -1.f, std::nanf(""), inf, -inf, 7.f };

    dsp::clampToFullScale(buf, 9);

    EXPECT_EQ(buf[0], 0.5f);
    EXPECT_EQ(buf[1], -0.5f);
    EXPECT_EQ(buf[2], 1.f);
    EXPECT_EQ(buf[3], -1.f);
    EXPECT_EQ(buf[4], 1.f);
    EXPECT_EQ(buf[5], -1.f);
    EXPECT_EQ(buf[6], 0.f);
    EXPECT_EQ(buf[7], 1.f);
    EXPECT_EQ(buf[8], -1.f);
    EXPECT_EQ(buf[9], 7.f); // after count: untouched
}
