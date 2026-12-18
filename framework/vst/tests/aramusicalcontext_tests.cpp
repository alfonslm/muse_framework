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

#include "vst/ara/aramusicalcontext.h"

using namespace muse::audio;
using namespace muse::vst::ara;

namespace {
MusicalTimeMap::TempoPoint tp(double secs, double quarters, double bps)
{
    MusicalTimeMap::TempoPoint p;
    p.secs = secs;
    p.quarters = quarters;
    p.bps = bps;
    return p;
}

MusicalTimeMap::BarPoint bp(double quarters, int n, int d, double length = 0.0)
{
    MusicalTimeMap::BarPoint b;
    b.quarters = quarters;
    b.numerator = n;
    b.denominator = d;
    b.lengthQuarters = length;
    return b;
}

//! What a plug-in does with the entries: interpolate between them, extrapolate from the last two
double quartersAt(const std::vector<AraTempoEntry>& e, double secs)
{
    size_t i = 1;
    while (i + 1 < e.size() && secs > e[i].timePosition) {
        ++i;
    }
    const AraTempoEntry& a = e[i - 1];
    const AraTempoEntry& b = e[i];
    const double ratio = (secs - a.timePosition) / (b.timePosition - a.timePosition);
    return a.quarterPosition + (b.quarterPosition - a.quarterPosition) * ratio;
}
}

class Vst_AraMusicalContextTests : public ::testing::Test
{
};

TEST_F(Vst_AraMusicalContextTests, TempoEntries_ConstantTempo)
{
    MusicalTimeMap map;
    map.tempo = { tp(0.0, 0.0, 2.0) };

    const auto e = araTempoEntries(map);

    ASSERT_EQ(e.size(), 2u);
    EXPECT_DOUBLE_EQ(e[0].timePosition, 0.0);
    EXPECT_DOUBLE_EQ(e[0].quarterPosition, 0.0);
    EXPECT_DOUBLE_EQ(e[1].timePosition, 0.5);
    EXPECT_DOUBLE_EQ(e[1].quarterPosition, 1.0);
}

TEST_F(Vst_AraMusicalContextTests, TempoEntries_EmptyMap)
{
    const auto e = araTempoEntries(MusicalTimeMap());

    ASSERT_EQ(e.size(), 2u);
    EXPECT_DOUBLE_EQ(e[1].timePosition, 0.5);
    EXPECT_DOUBLE_EQ(e[1].quarterPosition, 1.0);
}

TEST_F(Vst_AraMusicalContextTests, TempoEntries_ChangeAtLastPoint)
{
    MusicalTimeMap map;
    map.tempo = { tp(0.0, 0.0, 2.0), tp(10.0, 20.0, 1.0) };

    const auto e = araTempoEntries(map);

    ASSERT_EQ(e.size(), 3u);
    EXPECT_DOUBLE_EQ(e[0].timePosition, 0.0);
    EXPECT_DOUBLE_EQ(e[0].quarterPosition, 0.0);
    EXPECT_DOUBLE_EQ(e[1].timePosition, 10.0);
    EXPECT_DOUBLE_EQ(e[1].quarterPosition, 20.0);
    EXPECT_DOUBLE_EQ(e[2].timePosition, 11.0);
    EXPECT_DOUBLE_EQ(e[2].quarterPosition, 21.0);

    for (double t : { 0.0, 5.0, 10.0, 10.5, 12.0, 30.0 }) {
        EXPECT_NEAR(quartersAt(e, t), map.positionAt(t).quarters, 1e-9) << "at " << t << " s";
    }
}

TEST_F(Vst_AraMusicalContextTests, TempoEntries_NotStartingAtQuarterZero)
{
    MusicalTimeMap map;
    map.tempo = { tp(2.0, 4.0, 2.0), tp(6.0, 12.0, 2.0) };

    const auto e = araTempoEntries(map);

    ASSERT_EQ(e.size(), 4u);
    EXPECT_DOUBLE_EQ(e[0].quarterPosition, 0.0);
    EXPECT_DOUBLE_EQ(e[0].timePosition, 0.0);
    EXPECT_DOUBLE_EQ(e[1].quarterPosition, 4.0);
}

TEST_F(Vst_AraMusicalContextTests, TempoEntries_NotStartingAtQuarterZero_TimeNeverNegative)
{
    MusicalTimeMap map;
    map.tempo = { tp(1.0, 4.0, 2.0) };

    const auto e = araTempoEntries(map);

    ASSERT_EQ(e.size(), 3u);
    EXPECT_DOUBLE_EQ(e[0].timePosition, 0.0);
    EXPECT_DOUBLE_EQ(e[0].quarterPosition, 0.0);
}

TEST_F(Vst_AraMusicalContextTests, TempoEntries_TwoPointsAtOneQuarter)
{
    MusicalTimeMap map;
    map.tempo = { tp(0.0, 0.0, 2.0), tp(4.0, 8.0, 2.0), tp(5.0, 8.0, 2.0) };

    const auto plain = araTempoEntries(map, false);
    ASSERT_EQ(plain.size(), 4u);
    EXPECT_DOUBLE_EQ(plain[1].quarterPosition, plain[2].quarterPosition);

    const auto nudged = araTempoEntries(map, true);
    ASSERT_EQ(nudged.size(), 4u);
    EXPECT_DOUBLE_EQ(nudged[1].quarterPosition, 8.0);
    EXPECT_DOUBLE_EQ(nudged[2].quarterPosition, 8.0 + 1.0 / 1024.0);
}

TEST_F(Vst_AraMusicalContextTests, TempoEntries_TwoPointsAtOneTimeAreNudgedInTime)
{
    MusicalTimeMap map;
    map.tempo = { tp(0.0, 0.0, 2.0), tp(4.0, 8.0, 2.0), tp(4.0, 12.0, 2.0) };

    const auto plain = araTempoEntries(map, false);
    ASSERT_EQ(plain.size(), 4u);
    EXPECT_DOUBLE_EQ(plain[1].timePosition, plain[2].timePosition);

    const auto nudged = araTempoEntries(map, true);
    ASSERT_EQ(nudged.size(), 4u);
    for (size_t i = 1; i < nudged.size(); ++i) {
        EXPECT_GT(nudged[i].timePosition, nudged[i - 1].timePosition);
        EXPECT_GT(nudged[i].quarterPosition, nudged[i - 1].quarterPosition);
    }
}

TEST_F(Vst_AraMusicalContextTests, TempoEntries_CarelessMap)
{
    MusicalTimeMap map;
    map.tempo = { tp(5.0, 10.0, 2.0), tp(2.0, 4.0, 0.0), tp(0.0, 0.0, 2.0), tp(std::nan(""), 1.0, 2.0) };

    const auto e = araTempoEntries(map);

    ASSERT_GE(e.size(), 2u);
    for (const AraTempoEntry& entry : e) {
        EXPECT_TRUE(std::isfinite(entry.timePosition));
        EXPECT_TRUE(std::isfinite(entry.quarterPosition));
    }
    EXPECT_DOUBLE_EQ(e.front().quarterPosition, 0.0);
    for (size_t i = 1; i < e.size(); ++i) {
        EXPECT_GE(e[i].timePosition, e[i - 1].timePosition);
    }
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_Empty)
{
    const auto s = araBarSignatures(MusicalTimeMap());

    ASSERT_EQ(s.size(), 1u);
    EXPECT_EQ(s[0].numerator, 4);
    EXPECT_EQ(s[0].denominator, 4);
    EXPECT_DOUBLE_EQ(s[0].position, 0.0);
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_SameThroughout)
{
    MusicalTimeMap map;
    map.bars = { bp(0.0, 4, 4), bp(16.0, 4, 4) };

    EXPECT_EQ(araBarSignatures(map).size(), 1u);
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_TimeSignatureChange)
{
    MusicalTimeMap map;
    map.bars = { bp(0.0, 4, 4), bp(8.0, 3, 4) };

    const auto s = araBarSignatures(map);

    ASSERT_EQ(s.size(), 2u);
    EXPECT_EQ(s[1].numerator, 3);
    EXPECT_EQ(s[1].denominator, 4);
    EXPECT_DOUBLE_EQ(s[1].position, 8.0);
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_Pickup)
{
    MusicalTimeMap map;
    map.bars = { bp(0.0, 4, 4, 1.0), bp(1.0, 4, 4) };

    const auto s = araBarSignatures(map);

    ASSERT_EQ(s.size(), 2u);
    EXPECT_EQ(s[0].numerator, 1);
    EXPECT_EQ(s[0].denominator, 4);
    EXPECT_DOUBLE_EQ(s[0].position, 0.0);
    EXPECT_EQ(s[1].numerator, 4);
    EXPECT_EQ(s[1].denominator, 4);
    EXPECT_DOUBLE_EQ(s[1].position, 1.0);
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_LengthenedBar)
{
    MusicalTimeMap map;
    map.bars = { bp(0.0, 4, 4), bp(8.0, 4, 4, 5.0), bp(13.0, 4, 4) };

    const auto s = araBarSignatures(map);

    ASSERT_EQ(s.size(), 3u);
    EXPECT_EQ(s[1].numerator, 5);
    EXPECT_EQ(s[1].denominator, 4);
    EXPECT_DOUBLE_EQ(s[1].position, 8.0);
    EXPECT_EQ(s[2].numerator, 4);
    EXPECT_EQ(s[2].denominator, 4);
    EXPECT_DOUBLE_EQ(s[2].position, 13.0);
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_HalfQuarterLength)
{
    MusicalTimeMap map;
    map.bars = { bp(0.0, 4, 4, 2.5) };

    const auto s = araBarSignatures(map);

    ASSERT_EQ(s.size(), 1u);
    EXPECT_EQ(s[0].numerator, 5);
    EXPECT_EQ(s[0].denominator, 8);
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_OddLength)
{
    MusicalTimeMap map;
    map.bars = { bp(0.0, 4, 4, 1.0 / 3.0) };

    const auto s = araBarSignatures(map);

    ASSERT_EQ(s.size(), 1u);
    EXPECT_EQ(s[0].denominator, 64);
    EXPECT_EQ(s[0].numerator, 5);
}

TEST_F(Vst_AraMusicalContextTests, BarSignatures_FirstBarNotAtZero)
{
    MusicalTimeMap map;
    map.bars = { bp(4.0, 3, 4), bp(10.0, 4, 4) };

    const auto s = araBarSignatures(map);

    ASSERT_EQ(s.size(), 2u);
    EXPECT_EQ(s[0].numerator, 3);
    EXPECT_DOUBLE_EQ(s[0].position, 0.0);
    EXPECT_DOUBLE_EQ(s[1].position, 10.0);
}
