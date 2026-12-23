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

// FontDaw (FD-351 missing-vsti): an instrument whose plug-in is not found is played by the default synthesizer,
// but what the node reports as the track's parameters, which the app saves, stays the stored plug-in and its state.

#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "async/asyncable.h"
#include "modularity/ioc.h"

#include "audio/engine/internal/nodes/eventaudionode.h"

#include "testsynthfactory.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;
using namespace muse::audio::tests;

class Audio_EventAudioNodeTests : public ::testing::Test, public async::Asyncable
{
protected:
    void SetUp() override
    {
        m_factory = std::make_shared<TestFactory>();
        modularity::globalIoc()->registerExport<IAudioFactory>("utests", m_factory);

        m_node = std::make_shared<EventAudioNode>(1, mpe::PlaybackData(), nullptr);
        m_node->setOutputSpec(OutputSpec { 48000, 64, 2 });
        m_node->inputParamsChanged().onReceive(this, [this](const AudioInputParams& params) { m_reported.push_back(params); });
    }

    void TearDown() override
    {
        m_node.reset();
        modularity::globalIoc()->unregister<IAudioFactory>("utests");
    }

    std::shared_ptr<TestFactory> m_factory;
    std::shared_ptr<EventAudioNode> m_node;
    std::vector<AudioInputParams> m_reported;
};

TEST_F(Audio_EventAudioNodeTests, AMissingPluginInstrumentKeepsItsStoredParams)
{
    const AudioInputParams stored = inputParams("Missing", AudioResourceType::VstPlugin, "stored state");
    m_node->applyInputParams(stored);

    EXPECT_EQ(m_node->inputParams(), stored);
    ASSERT_FALSE(m_reported.empty());
    EXPECT_EQ(m_reported.back(), stored);

    //! The stand-in plays
    std::vector<float> buffer(128, 0.f);
    m_node->process(buffer.data(), 64);
    EXPECT_FLOAT_EQ(buffer.front(), 0.5f);
}

//! What the stand-in reports about itself is not the track's sound
TEST_F(Audio_EventAudioNodeTests, AChangeOfTheStandInIsNotReported)
{
    const AudioInputParams stored = inputParams("Missing", AudioResourceType::VstPlugin, "stored state");
    m_node->applyInputParams(stored);
    m_reported.clear();

    m_factory->last->reportChange();

    EXPECT_TRUE(m_reported.empty());
    EXPECT_EQ(m_node->inputParams(), stored);
}

//! The user chooses another sound for the track: that one is reported again
TEST_F(Audio_EventAudioNodeTests, AFoundSoundAfterAMissingOneIsReported)
{
    m_node->applyInputParams(inputParams("Missing", AudioResourceType::VstPlugin, "stored state"));

    const AudioInputParams chosen = inputParams("Found", AudioResourceType::VstPlugin, "a");
    m_node->applyInputParams(chosen);
    EXPECT_EQ(m_node->inputParams(), chosen);

    m_reported.clear();
    m_factory->last->reportChange();
    ASSERT_EQ(m_reported.size(), 1u);
    EXPECT_EQ(m_reported.back().resourceMeta.id, "Found");
}

//! No stand-in can be made either: the track is silent, and still keeps its stored params
TEST_F(Audio_EventAudioNodeTests, AMissingInstrumentWithoutADefaultSynthKeepsItsStoredParams)
{
    m_factory->hasDefaultSynth = false;

    const AudioInputParams stored = inputParams("Missing", AudioResourceType::VstPlugin, "stored state");
    m_node->applyInputParams(stored);

    EXPECT_EQ(m_node->inputParams(), stored);
}

//! Not changed by FD-351: a missing SoundFont is still replaced (FD-175, FD-352)
TEST_F(Audio_EventAudioNodeTests, AMissingSoundFontIsReplacedAsBefore)
{
    m_node->applyInputParams(inputParams("Missing", AudioResourceType::FluidSoundfont));

    EXPECT_EQ(m_node->inputParams().resourceMeta.id, "Default");
}
