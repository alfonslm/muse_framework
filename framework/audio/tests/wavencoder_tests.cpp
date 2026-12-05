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
#include <cstdint>
#include <cstring>
#include <vector>

#include "global/io/buffer.h"

#include "audio/common/audiotypes.h"
#include "audio/engine/internal/codecs/wavdecoder.h"
#include "audio/engine/internal/dsp/audiomathutils.h"
#include "audio/engine/internal/export/wavencoder.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::codec;
using namespace muse::audio::encode;

namespace {
constexpr int CHANNELS = 2;
constexpr int RATE = 48000;

std::vector<float> testSignal()
{
    std::vector<float> in = { 0.0f, 0.5f, -0.5f, 0.25f, -1.0f, 1.0f, 0.123456f, -0.123456f };
    for (int i = 0; i < 24; ++i) {
        in.push_back(0.8f * std::sin(0.3f * static_cast<float>(i)));
    }
    return in; // 32 values, 16 frames
}

std::vector<uint8_t> encodeWav(AudioSampleFormat fmt, const std::vector<float>& in)
{
    SoundTrackFormat format;
    format.type = SoundTrackType::WAV;
    format.outputSpec.sampleRate = RATE;
    format.outputSpec.audioChannelCount = CHANNELS;
    format.outputSpec.samplesPerChannel = 64;
    format.sampleFormat = fmt;

    io::Buffer buf;
    EXPECT_TRUE(buf.open(io::IODevice::ReadWrite));

    const samples_t frames = static_cast<samples_t>(in.size() / CHANNELS);
    WavEncoder encoder(format, buf);
    EXPECT_TRUE(encoder.begin(frames));
    EXPECT_GT(encoder.encode(frames, in.data()), 0u);
    encoder.end();

    const ByteArray& ba = buf.data();
    return std::vector<uint8_t>(ba.constData(), ba.constData() + ba.size());
}

uint32_t u32at(const std::vector<uint8_t>& b, size_t pos)
{
    uint32_t v = 0;
    std::memcpy(&v, b.data() + pos, 4);
    return v;
}

uint16_t u16at(const std::vector<uint8_t>& b, size_t pos)
{
    uint16_t v = 0;
    std::memcpy(&v, b.data() + pos, 2);
    return v;
}

//! What WavDecoder makes of an integer sample of this width
float decoded(int32_t v, int bits)
{
    switch (bits) {
    case 16: return static_cast<int16_t>(v) / 32768.f;
    case 24: return v / 8388608.f;
    default: return static_cast<float>(v / 2147483648.0);
    }
}
}

TEST(Audio_WavEncoderTests, IntegerRoundTrip)
{
    const std::vector<float> in = testSignal();

    struct Case {
        AudioSampleFormat format;
        int bits;
    };
    const Case cases[] = { { AudioSampleFormat::Int16, 16 }, { AudioSampleFormat::Int24, 24 }, { AudioSampleFormat::Int32, 32 } };

    for (const Case& c : cases) {
        const std::vector<uint8_t> wav = encodeWav(c.format, in);
        RetVal<PcmAudio> audio = WavDecoder::decode(wav.data(), wav.size());

        ASSERT_TRUE(audio.ret) << c.bits << " bits";
        EXPECT_EQ(audio.val.sampleRate, static_cast<sample_rate_t>(RATE));
        EXPECT_EQ(audio.val.channels, CHANNELS);
        ASSERT_EQ(audio.val.samples.size(), in.size()) << c.bits << " bits";
        for (size_t i = 0; i < in.size(); ++i) {
            const int32_t expected = dsp::convertFloatSamples<int32_t>(in[i], c.bits);
            EXPECT_EQ(audio.val.samples[i], decoded(expected, c.bits)) << c.bits << " bits, sample " << i;
        }
    }
}

TEST(Audio_WavEncoderTests, Float32KeepsValuesAboveFullScale)
{
    const std::vector<float> in = { 1.5f, -2.0f, 0.0f, 0.5f, -1.0f, 1.0f, 3.25f, -0.125f };
    const std::vector<uint8_t> wav = encodeWav(AudioSampleFormat::Float32, in);
    RetVal<PcmAudio> audio = WavDecoder::decode(wav.data(), wav.size());

    ASSERT_TRUE(audio.ret);
    ASSERT_EQ(audio.val.samples.size(), in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        EXPECT_EQ(audio.val.samples[i], in[i]) << "sample " << i;
    }
}

TEST(Audio_WavEncoderTests, Int32Header)
{
    const std::vector<float> in = testSignal();
    const size_t frames = in.size() / CHANNELS;
    const std::vector<uint8_t> wav = encodeWav(AudioSampleFormat::Int32, in);

    ASSERT_EQ(wav.size(), 46 + frames * CHANNELS * 4);
    EXPECT_EQ(std::memcmp(wav.data(), "RIFF", 4), 0);
    EXPECT_EQ(u32at(wav, 4), wav.size() - 8);
    EXPECT_EQ(std::memcmp(wav.data() + 8, "WAVE", 4), 0);
    EXPECT_EQ(std::memcmp(wav.data() + 12, "fmt ", 4), 0);
    EXPECT_EQ(u32at(wav, 16), 18u);
    EXPECT_EQ(u16at(wav, 20), 1u); // PCM
    EXPECT_EQ(u16at(wav, 22), 2u);
    EXPECT_EQ(u32at(wav, 24), 48000u);
    EXPECT_EQ(u32at(wav, 28), 48000u * 2 * 4);
    EXPECT_EQ(u16at(wav, 32), 8u);
    EXPECT_EQ(u16at(wav, 34), 32u);
    EXPECT_EQ(std::memcmp(wav.data() + 38, "data", 4), 0);
    EXPECT_EQ(u32at(wav, 42), frames * 2 * 4);
}

TEST(Audio_WavEncoderTests, ConvertFloatSamples)
{
    EXPECT_EQ(dsp::convertFloatSamples<int32_t>(1.0f, 32), 2147483647);
    EXPECT_EQ(dsp::convertFloatSamples<int32_t>(-1.0f, 32), -2147483647);
    EXPECT_EQ(dsp::convertFloatSamples<int32_t>(2.0f, 32), 2147483647);
    EXPECT_EQ(dsp::convertFloatSamples<int32_t>(-3.0f, 32), -2147483647);
    EXPECT_EQ(dsp::convertFloatSamples<int32_t>(0.0f, 32), 0);

    // 16 and 24 bits keep the float formula they always had
    for (int bits : { 16, 24 }) {
        const float maxVal = static_cast<float>((1 << (bits - 1)) - 1);
        for (float v : { 1.0f, -1.0f, 0.5f, -0.5f, 0.123456f, 0.999999f, 2.0f }) {
            const float clamped = std::fmax(-1.0f, std::fmin(1.0f, v));
            EXPECT_EQ(dsp::convertFloatSamples<int32_t>(v, bits), static_cast<int32_t>(std::round(clamped * maxVal)))
                << bits << " bits, value " << v;
        }
    }
    EXPECT_EQ(dsp::convertFloatSamples<int32_t>(1.0f, 24), 8388607);
    EXPECT_EQ(dsp::convertFloatSamples<int32_t>(0.5f, 24), static_cast<int32_t>(std::round(0.5f * 8388607.0f)));
}
