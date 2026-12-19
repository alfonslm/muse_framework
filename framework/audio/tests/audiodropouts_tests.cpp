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

#include "audio/common/audiodropouts.h"

using namespace muse::audio;

TEST(Audio_AudioDropoutsTests, Counters_Count)
{
    const uint64_t lateBefore = AudioDropouts::lateBlocks();
    const uint64_t underrunsBefore = AudioDropouts::driverUnderruns();
    for (int i = 0; i < 3; ++i) {
        AudioDropouts::countLateBlock();
    }
    for (int i = 0; i < 2; ++i) {
        AudioDropouts::countDriverUnderrun();
    }
    EXPECT_EQ(AudioDropouts::lateBlocks() - lateBefore, 3u);
    EXPECT_EQ(AudioDropouts::driverUnderruns() - underrunsBefore, 2u);

    //! The counters are never reset: a reader takes differences between its own readings
    AudioDropouts::resetWindow();
    EXPECT_EQ(AudioDropouts::lateBlocks() - lateBefore, 3u);
    EXPECT_EQ(AudioDropouts::driverUnderruns() - underrunsBefore, 2u);
}

TEST(Audio_AudioDropoutsTests, MinDelivered_KeepsTheSmallest_AndResetsOnTake)
{
    AudioDropouts::resetWindow();
    AudioDropouts::reportDeliveredSamples(512);
    AudioDropouts::reportDeliveredSamples(256);
    AudioDropouts::reportDeliveredSamples(480);
    EXPECT_EQ(AudioDropouts::takeMinDeliveredSamples(), 256u);
    EXPECT_EQ(AudioDropouts::takeMinDeliveredSamples(), 0u);
}

TEST(Audio_AudioDropoutsTests, MinDelivered_NoCallback_IsNoData)
{
    AudioDropouts::resetWindow();
    EXPECT_EQ(AudioDropouts::takeMinDeliveredSamples(), 0u);
}

TEST(Audio_AudioDropoutsTests, MinDelivered_ZeroIsIgnored)
{
    AudioDropouts::resetWindow();
    AudioDropouts::reportDeliveredSamples(0);
    AudioDropouts::reportDeliveredSamples(256);
    EXPECT_EQ(AudioDropouts::takeMinDeliveredSamples(), 256u);

    AudioDropouts::resetWindow();
    AudioDropouts::reportDeliveredSamples(0);
    EXPECT_EQ(AudioDropouts::takeMinDeliveredSamples(), 0u);
}

TEST(Audio_AudioDropoutsTests, BlockWaited_IsTakenOnce)
{
    AudioDropouts::resetWindow();
    AudioDropouts::markBlockWaited();
    EXPECT_TRUE(AudioDropouts::takeBlockWaited());
    EXPECT_FALSE(AudioDropouts::takeBlockWaited());
}

TEST(Audio_AudioDropoutsTests, IsLateBlock_AgainstTheDriverBlock)
{
    // 128 samples at 48000 Hz: deadline 2.666 ms
    EXPECT_FALSE(AudioDropouts::isLateBlock(2'000'000, 128, 48000));
    EXPECT_TRUE(AudioDropouts::isLateBlock(3'000'000, 128, 48000));
}

TEST(Audio_AudioDropoutsTests, IsLateBlock_WithAlignmentBuffer_UsesTheDriverBlock)
{
    // the engine block (512 samples) is 10.6 ms, the driver block (128) is 2.67 ms: 5 ms is late
    const uint32_t driverBlock = 128;
    const uint32_t engineBlock = 512;
    ASSERT_GT(engineBlock, driverBlock);
    EXPECT_TRUE(AudioDropouts::isLateBlock(5'000'000, driverBlock, 48000));
    EXPECT_FALSE(AudioDropouts::isLateBlock(5'000'000, engineBlock, 48000));
}

TEST(Audio_AudioDropoutsTests, IsLateBlock_ZeroRateOrSize_IsNeverLate)
{
    EXPECT_FALSE(AudioDropouts::isLateBlock(1'000'000'000, 128, 0));
    EXPECT_FALSE(AudioDropouts::isLateBlock(1'000'000'000, 0, 48000));
}
