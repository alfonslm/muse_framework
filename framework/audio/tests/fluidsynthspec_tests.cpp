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

#include "engine/internal/synthesizers/fluidsynth/fluidsynth.h"

using namespace muse::audio;
using namespace muse::audio::synth;

//! FontDaw (FD-282)
TEST(Audio_FluidSynthSpecTests, BlockSizeOnly_IsNotARecreate)
{
    OutputSpec from;
    from.sampleRate = 48000;
    from.samplesPerChannel = 512;
    from.audioChannelCount = 2;

    OutputSpec blockSize = from;
    blockSize.samplesPerChannel = 128;
    EXPECT_TRUE(FluidSynth::isBlockSizeOnlyChange(from, blockSize));

    OutputSpec sampleRate = from;
    sampleRate.sampleRate = 44100;
    EXPECT_FALSE(FluidSynth::isBlockSizeOnlyChange(from, sampleRate));

    OutputSpec channels = from;
    channels.audioChannelCount = 1;
    EXPECT_FALSE(FluidSynth::isBlockSizeOnlyChange(from, channels));

    EXPECT_FALSE(FluidSynth::isBlockSizeOnlyChange(from, from));
}
