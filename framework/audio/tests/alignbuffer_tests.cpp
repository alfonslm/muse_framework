/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2025 MuseScore Limited and others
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

#include "audio/common/alignmentbuffer.h"

using namespace muse::audio;

TEST(Audio_AlignmentBufferTests, Process)
{
    const size_t requiredSamplesTotal = 10 * 2;
    const size_t driverSamplesTotal = 9 * 2;

    AlignmentBuffer abuf(requiredSamplesTotal * 2);

    std::vector<float> drv_buf;
    drv_buf.resize(driverSamplesTotal);

    std::vector<float> proc_buf;
    proc_buf.resize(requiredSamplesTotal);

    // audio loop
    for (int i = 0; i < 40; ++i) {
        if (abuf.availableRead() >= requiredSamplesTotal) {
            abuf.read(&drv_buf[0], driverSamplesTotal);
        } else {
            // process
            for (size_t s = 0; s < requiredSamplesTotal; s += 2) {
                proc_buf[s] = 1.0;
                proc_buf[s + 1] = 2.0;
            }

            abuf.write(&proc_buf[0], requiredSamplesTotal);
            abuf.read(&drv_buf[0], driverSamplesTotal);
        }

        // check
        for (size_t s = 0; s < driverSamplesTotal; s += 2) {
            EXPECT_FLOAT_EQ(drv_buf[s], 1.0);
            EXPECT_FLOAT_EQ(drv_buf[s + 1], 2.0);
        }
    }
}

//! FontDaw (FD-282): clear() drops what was written and keeps the capacity
TEST(Audio_AlignmentBufferTests, Clear_DropsContent_KeepsCapacity)
{
    AlignmentBuffer buf(8);
    const float data[4] = { 1.f, 2.f, 3.f, 4.f };
    EXPECT_TRUE(buf.write(data, 4));
    EXPECT_EQ(buf.availableRead(), 4u);

    buf.clear();
    EXPECT_EQ(buf.availableRead(), 0u);
    EXPECT_EQ(buf.availableWrite(), 8u);
    EXPECT_EQ(buf.capacity(), 8u);

    const float more[2] = { 5.f, 6.f };
    EXPECT_TRUE(buf.write(more, 2));
    float out[2] = { 0.f, 0.f };
    EXPECT_TRUE(buf.read(out, 2));
    EXPECT_EQ(out[0], 5.f);
    EXPECT_EQ(out[1], 6.f);
}
