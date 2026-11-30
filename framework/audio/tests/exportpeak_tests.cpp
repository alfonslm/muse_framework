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
#include <gmock/gmock.h>

#include <cmath>
#include <limits>
#include <vector>

#include "global/io/buffer.h"

#include "audio/common/audiotypes.h"
#include "audio/engine/internal/dsp/audiomathutils.h"
#include "audio/engine/internal/export/soundtrackwriter.h"
#include "audio/engine/internal/nodes/audionode.h"

#include "mocks/rpcchannelmock.h"

using namespace muse;
using namespace muse::audio;

namespace {
constexpr float INF = std::numeric_limits<float>::infinity();

struct PeakTestTag
{
    static constexpr const char* name = "PeakTest";
};

//! A source with a known signal: -0.25 everywhere, and one chosen sample of the first block
//! set to `special` (a frame of the first block, left channel)
class PeakTestSource : public AudioNode<PeakTestTag>
{
public:
    PeakTestSource(float special, samples_t specialFrame)
        : m_special(special), m_specialFrame(specialFrame) {}

protected:
    void doSelfProcess(float* buffer, samples_t samplesPerChannel) override
    {
        const size_t channels = m_outputSpec.audioChannelCount;
        for (size_t i = 0; i < samplesPerChannel * channels; ++i) {
            buffer[i] = -0.25f;
        }

        if (!m_done) {
            buffer[m_specialFrame * channels] = m_special;
            m_done = true;
        }
    }

private:
    float m_special = 0.f;
    samples_t m_specialFrame = 0;
    bool m_done = false;
};

float exportPeak(float special)
{
    SoundTrackFormat format;
    format.type = SoundTrackType::WAV;
    format.outputSpec.sampleRate = 48000;
    format.outputSpec.audioChannelCount = 2;
    format.outputSpec.samplesPerChannel = 64;
    format.sampleFormat = AudioSampleFormat::Float32;
    format.leadingSilenceDuration = 0.01; // 480 frames, not measured
    format.trailingSilenceDuration = 0.01;

    io::Buffer buf;
    EXPECT_TRUE(buf.open(io::IODevice::ReadWrite));

    auto source = std::make_shared<PeakTestSource>(special, 3);
    soundtrack::SoundTrackWriter writer(buf, format, 0.01, source);
    EXPECT_TRUE(writer.write());
    return writer.peak();
}
}

class Audio_ExportPeakTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_rpcChannel = std::make_shared<::testing::NiceMock<rpc::RpcChannelMock> >();
        modularity::globalIoc()->registerExport<rpc::IRpcChannel>("utests", m_rpcChannel);
    }

    void TearDown() override
    {
        modularity::globalIoc()->unregister<rpc::IRpcChannel>("utests");
    }

    std::shared_ptr<rpc::RpcChannelMock> m_rpcChannel;
};

TEST(Audio_ExportPeakUtilTests, UpdatePeak_KeepsMaxAbsolute)
{
    float peak = 0.f;

    const float a[] = { 0.1f, -0.5f, 0.25f };
    dsp::updatePeak(peak, a, 3);
    EXPECT_FLOAT_EQ(peak, 0.5f);

    const float b[] = { 0.4f, -0.3f };
    dsp::updatePeak(peak, b, 2);
    EXPECT_FLOAT_EQ(peak, 0.5f);

    const float c[] = { 0.f, 1.25f, 9.f };
    dsp::updatePeak(peak, c, 2); // the third value is beyond the count
    EXPECT_FLOAT_EQ(peak, 1.25f);

    dsp::updatePeak(peak, c, 0);
    EXPECT_FLOAT_EQ(peak, 1.25f);
}

TEST(Audio_ExportPeakUtilTests, UpdatePeak_NonFiniteIsInfinity)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float values[][2] = { { 0.1f, nan }, { INF, 0.1f }, { 0.1f, -INF } };

    for (const auto& v : values) {
        float peak = 0.3f;
        dsp::updatePeak(peak, v, 2);
        EXPECT_EQ(peak, INF);

        const float after[] = { 0.5f };
        dsp::updatePeak(peak, after, 1);
        EXPECT_EQ(peak, INF);
    }
}

TEST_F(Audio_ExportPeakTests, WriterMeasuresDataOnly)
{
    EXPECT_FLOAT_EQ(exportPeak(1.5f), 1.5f);
    EXPECT_FLOAT_EQ(exportPeak(-0.75f), 0.75f);
    EXPECT_FLOAT_EQ(exportPeak(0.f), 0.25f);
}

TEST_F(Audio_ExportPeakTests, WriterReportsInfinityForNaN)
{
    EXPECT_EQ(exportPeak(std::numeric_limits<float>::quiet_NaN()), INF);
}
