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

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "audio/common/audiotypes.h"

#include "audio/engine/internal/latencycompensation.h"
#include "audio/engine/internal/dsp/compensationdelay.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;
using namespace muse::audio::dsp;

namespace {
constexpr double PI = 3.14159265358979323846;
constexpr samples_t BLOCK = 64;
constexpr size_t CHANNELS = 2;
constexpr unsigned SAMPLE_RATE = 48000;
constexpr samples_t CAP = 48000;

//! Test helper: one line, fed in blocks of BLOCK frames, with everything it outputs collected
struct Line {
    CompensationDelay delay;
    std::vector<float> out; // interleaved

    explicit Line(samples_t maxDelay = 0)
    {
        delay.setSampleRate(SAMPLE_RATE);
        if (maxDelay > 0) {
            delay.adoptRing(CompensationDelay::makeRing(CHANNELS, maxDelay, BLOCK));
        }
    }

    //! `block` is interleaved, BLOCK frames
    void feed(std::vector<float> block)
    {
        delay.process(block.data(), BLOCK);
        out.insert(out.end(), block.begin(), block.end());
    }
};

//! Channel 0 is `x`, channel 1 is a different function of it, so that a channel mix-up shows
float ch1Of(float x)
{
    return 0.5f * x + 1.f;
}

std::vector<float> blockOf(const std::vector<float>& signal, samples_t blockIndex)
{
    std::vector<float> block(BLOCK * CHANNELS);
    for (samples_t f = 0; f < BLOCK; ++f) {
        const float x = signal[blockIndex * BLOCK + f];
        block[f * CHANNELS] = x;
        block[f * CHANNELS + 1] = ch1Of(x);
    }
    return block;
}

std::vector<float> rampSignal(samples_t blocks)
{
    std::vector<float> signal(blocks * BLOCK);
    for (size_t i = 0; i < signal.size(); ++i) {
        signal[i] = static_cast<float>(i + 1);
    }
    return signal;
}

std::vector<float> impulseSignal(samples_t blocks, samples_t at)
{
    std::vector<float> signal(blocks * BLOCK, 0.f);
    signal[at] = 1.f;
    return signal;
}

//! Frame f of the output, channel ch
float outAt(const Line& line, samples_t f, size_t ch)
{
    return line.out[f * CHANNELS + ch];
}

//! The output must be the input delayed by `delay`, from frame `from` on (before: don't care)
void expectDelayed(const Line& line, const std::vector<float>& signal, samples_t delay, samples_t from)
{
    for (samples_t f = from; f < line.out.size() / CHANNELS; ++f) {
        const float expected0 = f >= delay ? signal[f - delay] : 0.f;
        const float expected1 = f >= delay ? ch1Of(signal[f - delay]) : 0.f;
        ASSERT_EQ(outAt(line, f, 0), expected0) << "frame " << f;
        if (f >= delay) {
            ASSERT_EQ(outAt(line, f, 1), expected1) << "frame " << f;
        }
    }
}

//! The largest difference between two consecutive frames of a channel, from frame `from` on
//! (channel 1 has an offset, so its start from silence is a step that is not the line's)
float maxJump(const Line& line, size_t ch, samples_t from = 1)
{
    float result = 0.f;
    for (samples_t f = std::max<samples_t>(from, 1); f < line.out.size() / CHANNELS; ++f) {
        result = std::max(result, std::abs(outAt(line, f, ch) - outAt(line, f - 1, ch)));
    }
    return result;
}

std::vector<float> sineSignal(samples_t blocks)
{
    std::vector<float> signal(blocks * BLOCK);
    for (size_t i = 0; i < signal.size(); ++i) {
        signal[i] = static_cast<float>(0.8 * std::sin(2.0 * PI * static_cast<double>(i) / 128.0));
    }
    return signal;
}

//! The largest step of the sine itself, per sample, for the channels (ch1 is half of it, plus an offset)
constexpr float SINE_STEP = static_cast<float>(0.8 * 2.0 * PI / 128.0);
}

// Plan

TEST(Audio_LatencyCompensation, DelaysPerTrackAuxAndDry)
{
    PathLatencies lat;
    lat.tracks = { { 1, 100 }, { 2, 400 }, { 3, 0 } };
    lat.auxes = { { 10, 50 }, { 11, 200 } };

    const CompensationPlan plan = makeCompensationPlan(lat, CAP);

    EXPECT_EQ(plan.trackMax, 400u);
    EXPECT_EQ(plan.trackDelays.at(1), 300u);
    EXPECT_EQ(plan.trackDelays.at(2), 0u);
    EXPECT_EQ(plan.trackDelays.at(3), 400u);
    EXPECT_EQ(plan.auxMax, 200u);
    EXPECT_EQ(plan.auxDelays.at(10), 150u);
    EXPECT_EQ(plan.auxDelays.at(11), 0u);
    EXPECT_EQ(plan.dryDelay, 200u);
    EXPECT_EQ(plan.mixerLatency, 600u);
    EXPECT_EQ(plan.total, 600u);
    EXPECT_FALSE(plan.capped);
}

TEST(Audio_LatencyCompensation, MutedTrackIsJustATrack)
{
    // A muted track is in the map like any other: its latency counts for trackMax
    PathLatencies lat;
    lat.tracks = { { 1, 0 }, { 2, 700 } }; // track 2 is muted, say
    const CompensationPlan plan = makeCompensationPlan(lat, CAP);

    EXPECT_EQ(plan.trackMax, 700u);
    EXPECT_EQ(plan.trackDelays.at(1), 700u);
    EXPECT_EQ(plan.trackDelays.at(2), 0u);
}

TEST(Audio_LatencyCompensation, MasterOnlyAddsToTotal)
{
    PathLatencies lat;
    lat.tracks = { { 1, 100 } };
    lat.auxes = { { 10, 30 } };
    lat.master = 25;

    const CompensationPlan plan = makeCompensationPlan(lat, CAP);

    EXPECT_EQ(plan.trackMax, 100u);
    EXPECT_EQ(plan.trackDelays.at(1), 0u);
    EXPECT_EQ(plan.auxDelays.at(10), 0u);
    EXPECT_EQ(plan.dryDelay, 30u);
    EXPECT_EQ(plan.mixerLatency, 130u);
    EXPECT_EQ(plan.total, 155u);
}

TEST(Audio_LatencyCompensation, CapPerStageAndFlag)
{
    PathLatencies lat;
    lat.tracks = { { 1, CAP + 500 }, { 2, 1000 } };
    lat.auxes = { { 10, CAP * 2 }, { 11, 10 } };
    lat.master = 7;

    const CompensationPlan plan = makeCompensationPlan(lat, CAP);

    EXPECT_TRUE(plan.capped);
    EXPECT_EQ(plan.trackMax, CAP);
    EXPECT_EQ(plan.trackDelays.at(1), 0u);
    EXPECT_EQ(plan.trackDelays.at(2), CAP - 1000);
    EXPECT_EQ(plan.auxMax, CAP);
    EXPECT_EQ(plan.auxDelays.at(10), 0u);
    EXPECT_EQ(plan.auxDelays.at(11), CAP - 10);
    EXPECT_EQ(plan.dryDelay, CAP);
    EXPECT_EQ(plan.mixerLatency, 2 * CAP);
    EXPECT_EQ(plan.total, 2 * CAP + 7); // total can exceed the cap, and the master is not capped
}

TEST(Audio_LatencyCompensation, ExactlyAtCapIsNotCapped)
{
    PathLatencies lat;
    lat.tracks = { { 1, CAP } };
    EXPECT_FALSE(makeCompensationPlan(lat, CAP).capped);
}

TEST(Audio_LatencyCompensation, NoTracks)
{
    PathLatencies lat;
    lat.master = 12;

    const CompensationPlan plan = makeCompensationPlan(lat, CAP);

    EXPECT_TRUE(plan.trackDelays.empty());
    EXPECT_TRUE(plan.auxDelays.empty());
    EXPECT_EQ(plan.trackMax, 0u);
    EXPECT_EQ(plan.auxMax, 0u);
    EXPECT_EQ(plan.dryDelay, 0u);
    EXPECT_EQ(plan.mixerLatency, 0u);
    EXPECT_EQ(plan.total, 12u);
    EXPECT_FALSE(plan.capped);
}

TEST(Audio_LatencyCompensation, EqualInputGivesEqualPlan)
{
    PathLatencies a;
    a.tracks = { { 1, 10 }, { 2, 20 } };
    a.auxes = { { 5, 3 } };
    a.master = 4;
    PathLatencies b = a;

    EXPECT_EQ(makeCompensationPlan(a, CAP), makeCompensationPlan(b, CAP));

    b.tracks[2] = 21;
    EXPECT_FALSE(makeCompensationPlan(a, CAP) == makeCompensationPlan(b, CAP));
}

// Delay

TEST(Audio_CompensationDelay, ExactDelayOfNFrames)
{
    const samples_t delays[] = { 5, BLOCK, BLOCK + BLOCK / 2 + 3, 1 };
    const samples_t blocks = 12;

    for (samples_t n : delays) {
        for (int kind = 0; kind < 2; ++kind) {
            const std::vector<float> signal = kind == 0 ? impulseSignal(blocks, 10) : rampSignal(blocks);

            Line line(n);
            line.delay.setDelay(n);
            // A delay set on a line that has been running starts a crossfade; a fresh line is
            // already at its delay if we jump over the crossfade with clear()
            line.delay.clear();
            for (samples_t b = 0; b < blocks; ++b) {
                line.feed(blockOf(signal, b));
            }

            expectDelayed(line, signal, n, 0);
        }
    }
}

TEST(Audio_CompensationDelay, DelayZeroWithoutRingIsUntouched)
{
    CompensationDelay delay;
    EXPECT_EQ(delay.delay(), 0u);
    EXPECT_FALSE(delay.hasOutput());

    const std::vector<float> signal = rampSignal(1);
    std::vector<float> buffer = blockOf(signal, 0);
    const std::vector<float> copy = buffer;

    delay.process(buffer.data(), BLOCK);

    EXPECT_EQ(0, std::memcmp(buffer.data(), copy.data(), buffer.size() * sizeof(float)));
    EXPECT_FALSE(delay.hasOutput());
}

TEST(Audio_CompensationDelay, DelayZeroWithRingIsPassThrough)
{
    Line line(100);
    const std::vector<float> signal = rampSignal(4);
    for (samples_t b = 0; b < 4; ++b) {
        line.feed(blockOf(signal, b));
    }

    expectDelayed(line, signal, 0, 0);
    EXPECT_FALSE(line.delay.hasOutput());
}

TEST(Audio_CompensationDelay, FitsAndRingCapacity)
{
    CompensationDelay delay;
    EXPECT_TRUE(delay.fits(0, BLOCK));
    EXPECT_FALSE(delay.fits(1, BLOCK));

    auto ring = CompensationDelay::makeRing(CHANNELS, 100, BLOCK);
    EXPECT_GE(ring->capacityFrames, 100 + BLOCK + 1);
    EXPECT_EQ(ring->capacityFrames & (ring->capacityFrames - 1), 0u); // a power of two
    EXPECT_EQ(ring->data.size(), ring->capacityFrames * CHANNELS);

    delay.adoptRing(std::move(ring));
    EXPECT_TRUE(delay.fits(100, BLOCK));
    EXPECT_TRUE(delay.fits(0, BLOCK));
    EXPECT_FALSE(delay.fits(100000, BLOCK));
}

TEST(Audio_CompensationDelay, ChangeOfDelayIsContinuousAndReachesTheNewDelay)
{
    const samples_t blocks = 40;
    const std::vector<float> signal = sineSignal(blocks);

    Line line(600);
    line.delay.setDelay(100);
    line.delay.clear();

    const samples_t changeBlock = 15;
    for (samples_t b = 0; b < blocks; ++b) {
        if (b == changeBlock) {
            line.delay.setDelay(300);
        }
        line.feed(blockOf(signal, b));
    }

    const float limit = 3.f * SINE_STEP;
    EXPECT_LE(maxJump(line, 0), limit);
    EXPECT_LE(maxJump(line, 1, 200), limit * 0.5f + 1e-6f);

    EXPECT_EQ(line.delay.delay(), 300u);
    const samples_t changeFrame = changeBlock * BLOCK;
    for (samples_t f = 0; f < changeFrame; ++f) { // before the change: the old delay
        ASSERT_EQ(outAt(line, f, 0), f >= 100 ? signal[f - 100] : 0.f) << "frame " << f;
    }
    // after the crossfade the output is the input delayed by the new delay
    const samples_t from = changeFrame + line.delay.crossfadeFrames();
    ASSERT_LT(from, line.out.size() / CHANNELS);
    for (samples_t f = from; f < line.out.size() / CHANNELS; ++f) {
        ASSERT_EQ(outAt(line, f, 0), signal[f - 300]) << "frame " << f;
        ASSERT_EQ(outAt(line, f, 1), ch1Of(signal[f - 300])) << "frame " << f;
    }
}

TEST(Audio_CompensationDelay, SecondChangeDuringCrossfadeIsContinuous)
{
    const samples_t blocks = 60;
    const std::vector<float> signal = sineSignal(blocks);

    Line line(600);
    line.delay.setDelay(100);
    line.delay.clear();

    for (samples_t b = 0; b < blocks; ++b) {
        if (b == 10) {
            line.delay.setDelay(500);
        } else if (b == 12) { // the crossfade (480 frames) is about a quarter through
            line.delay.setDelay(37);
        } else if (b == 14) { // and again, back to a delay that is still part of the blend
            line.delay.setDelay(500);
        }
        line.feed(blockOf(signal, b));
    }

    const float limit = 3.f * SINE_STEP;
    EXPECT_LE(maxJump(line, 0), limit);
    EXPECT_LE(maxJump(line, 1, 200), limit * 0.5f + 1e-6f);

    const samples_t from = 14 * BLOCK + line.delay.crossfadeFrames();
    ASSERT_LT(from, line.out.size() / CHANNELS);
    for (samples_t f = from; f < line.out.size() / CHANNELS; ++f) {
        ASSERT_EQ(outAt(line, f, 0), signal[f - 500]) << "frame " << f;
    }
}

TEST(Audio_CompensationDelay, ManyChangesStillReachTheLastDelay)
{
    // More changes within one crossfade than there are taps. Merging the lightest tap is a small step
    // by design, so only the end state is checked here.
    const samples_t blocks = 40;
    const std::vector<float> signal = sineSignal(blocks);

    Line line(900);
    const samples_t targets[] = { 100, 220, 40, 400, 300, 120 };
    for (samples_t b = 0; b < blocks; ++b) {
        if (b >= 5 && b < 5 + 6) {
            line.delay.setDelay(targets[b - 5]);
        }
        line.feed(blockOf(signal, b));
    }

    const samples_t from = 10 * BLOCK + line.delay.crossfadeFrames();
    for (samples_t f = from; f < line.out.size() / CHANNELS; ++f) {
        ASSERT_EQ(outAt(line, f, 0), signal[f - 120]) << "frame " << f;
    }
}

TEST(Audio_CompensationDelay, AdoptingALargerRingMidStreamChangesNothing)
{
    const samples_t blocks = 20;
    const std::vector<float> signal = rampSignal(blocks);

    Line reference(100);
    reference.delay.setDelay(100);
    reference.delay.clear();

    Line swapped(100);
    swapped.delay.setDelay(100);
    swapped.delay.clear();

    for (samples_t b = 0; b < blocks; ++b) {
        if (b == 7) {
            auto old = swapped.delay.adoptRing(CompensationDelay::makeRing(CHANNELS, 2000, BLOCK));
            ASSERT_TRUE(old != nullptr);
        }
        if (b == 14) { // and to a smaller one that still fits
            auto old = swapped.delay.adoptRing(CompensationDelay::makeRing(CHANNELS, 100, BLOCK));
            ASSERT_TRUE(old != nullptr);
        }
        reference.feed(blockOf(signal, b));
        swapped.feed(blockOf(signal, b));
    }

    ASSERT_EQ(reference.out.size(), swapped.out.size());
    EXPECT_EQ(reference.out, swapped.out);
    expectDelayed(swapped, signal, 100, 0);
}

TEST(Audio_CompensationDelay, AdoptingNullRingAtDelayZeroReturnsTheOldRing)
{
    Line line(100);
    auto old = line.delay.adoptRing(nullptr);
    EXPECT_TRUE(old != nullptr);

    const std::vector<float> signal = rampSignal(2);
    std::vector<float> buffer = blockOf(signal, 0);
    const std::vector<float> copy = buffer;
    line.delay.process(buffer.data(), BLOCK);
    EXPECT_EQ(buffer, copy);
}

TEST(Audio_CompensationDelay, ClearZeroesTheLine)
{
    Line line(150);
    line.delay.setDelay(150);
    line.delay.clear();

    // Fill the line with a loud signal, then clear it and feed true silence
    std::vector<float> loud(BLOCK * CHANNELS, 0.7f);
    for (int i = 0; i < 4; ++i) {
        line.feed(loud);
    }
    line.delay.clear();
    line.out.clear();

    const std::vector<float> silence(BLOCK * CHANNELS, 0.f);
    for (int i = 0; i < 4; ++i) {
        line.feed(silence);
    }

    for (float v : line.out) {
        ASSERT_EQ(v, 0.f);
    }
    EXPECT_FALSE(line.delay.hasOutput());
}

TEST(Audio_CompensationDelay, HasOutputUntilTheDelayHasComeOut)
{
    Line line(100);
    line.delay.setDelay(100);
    line.delay.clear();
    EXPECT_FALSE(line.delay.hasOutput());

    const std::vector<float> impulse = impulseSignal(1, 0);
    line.feed(blockOf(impulse, 0));
    EXPECT_TRUE(line.delay.hasOutput());

    const std::vector<float> silence(BLOCK * CHANNELS, 0.f);
    line.feed(silence); // 64 frames of silence: the impulse is due at frame 100
    EXPECT_TRUE(line.delay.hasOutput());

    line.feed(silence); // 128 frames: it has come out
    EXPECT_FALSE(line.delay.hasOutput());

    // and the impulse did come out at frame 100
    EXPECT_EQ(outAt(line, 100, 0), 1.f);
}

//! FontDaw (FD-232, S1 of the Fable check): a line that was not processed for a while is marked stale;
//! a delay raised afterwards must not read the old audio
TEST(Audio_CompensationDelay, StaleLineStartsCleanWhenTheDelayIsRaised)
{
    const std::vector<float> silence(BLOCK * CHANNELS, 0.f);

    auto run = [&](bool stale) {
        Line line(30);
        line.delay.setDelay(10);
        line.delay.clear();

        const samples_t blocks = 4;
        const std::vector<float> signal = rampSignal(blocks);
        for (samples_t b = 0; b < blocks; ++b) {
            line.feed(blockOf(signal, b));
        }

        if (stale) {
            line.delay.markStale();
        }
        line.delay.setDelay(30);

        line.out.clear();
        line.feed(silence);
        line.feed(silence);
        return line.out;
    };

    // Control: without the mark, the new tap reads the audio that was in the ring
    const std::vector<float> unmarked = run(false);
    EXPECT_TRUE(std::any_of(unmarked.begin(), unmarked.end(), [](float v) { return v != 0.f; }));

    const std::vector<float> out = run(true);
    ASSERT_EQ(out.size(), 2 * BLOCK * CHANNELS);
    for (size_t i = 0; i < out.size(); ++i) {
        ASSERT_EQ(out[i], 0.f) << "sample " << i;
    }
}

//! The same raise without the mark (a line that was processed all along) must not be cleared: the
//! crossfade then reads the history, with no gap of zeros
TEST(Audio_CompensationDelay, LiveLineIsNotClearedWhenTheDelayIsRaised)
{
    Line line(20);
    line.delay.setDelay(0);
    line.delay.clear();

    const samples_t blocks = 6;
    const std::vector<float> signal = rampSignal(blocks);
    for (samples_t b = 0; b < 3; ++b) {
        line.feed(blockOf(signal, b));
    }

    line.delay.setDelay(20); // no markStale()
    for (samples_t b = 3; b < blocks; ++b) {
        line.feed(blockOf(signal, b));
    }

    // The signal is a positive ramp: a gap would show as a zero. The crossfade repeats up to 20 frames
    const samples_t frames = line.out.size() / CHANNELS;
    for (samples_t f = 0; f < frames; ++f) {
        ASSERT_GT(outAt(line, f, 0), 0.f) << "frame " << f;
        ASSERT_GT(outAt(line, f, 1), 0.f) << "frame " << f;
    }
    EXPECT_LE(maxJump(line, 0), 2.f);
    EXPECT_EQ(line.delay.delay(), 20u);
}
