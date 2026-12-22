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

#include "audio/engine/internal/iaudiofactory.h"
#include "audio/engine/internal/nodes/eventaudionode.h"
#include "audio/engine/internal/synthesizers/abstractsynthesizer.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;

namespace {
AudioInputParams inputParams(const std::string& id, AudioResourceType type, const std::string& state = {})
{
    AudioInputParams params;
    params.resourceMeta.id = id;
    params.resourceMeta.vendor = "Acme";
    params.resourceMeta.type = resourceTypeName(type);
    if (!state.empty()) {
        params.configuration["componentState"] = state;
    }
    return params;
}

//! Plays a constant, and reports a change of its parameters on request
class TestSynth : public synth::AbstractSynthesizer
{
public:
    using synth::AbstractSynthesizer::AbstractSynthesizer;

    std::string name() const override { return m_params.resourceMeta.id; }
    AudioSourceType type() const override { return m_params.type(); }
    bool isValid() const override { return true; }
    void setOutputSpec(const OutputSpec&) override {}
    const mpe::PlaybackData& playbackData() const override { return m_data; }
    TimePosition playbackPosition() const override { return m_position; }
    void setPlaybackPosition(const TimePosition& position) override { m_position = position; }
    void flushSound() override {}

    samples_t process(float* buffer, samples_t samplesPerChannel) override
    {
        std::fill(buffer, buffer + samplesPerChannel * 2, 0.5f);
        return samplesPerChannel;
    }

    void reportChange()
    {
        m_params.configuration["changed"] = "yes";
        m_paramsChanges.send(m_params);
    }

protected:
    void setupSound(const mpe::PlaybackSetupData&) override {}
    void setupEvents(const mpe::PlaybackData& data) override { m_data = data; }

private:
    mpe::PlaybackData m_data;
    TimePosition m_position;
};

//! Finds every sound but the missing ones
class TestFactory : public IAudioFactory
{
public:
    AudioResourceMetaList availableInputResources() const override { return {}; }
    SoundPresetList availableSoundPresets(const AudioResourceMeta&) const override { return {}; }
    AudioResourceMetaList availableOutputResources() const override { return {}; }

    RetVal<synth::ISynthesizerPtr> makeSynth(const TrackId, const AudioInputParams& params, const PlaybackSetupData&) const override
    {
        if (params.resourceMeta.id == "Missing" && !installed) {
            return RetVal<synth::ISynthesizerPtr>::make_ret(Ret::Code::UnknownError);
        }
        return make(params);
    }

    RetVal<synth::ISynthesizerPtr> makeDefaultSynth(const TrackId) const override
    {
        return make(inputParams("Default", AudioResourceType::FluidSoundfont));
    }

    void clearSynthSources() override {}
    RetVal<AudioSourceNodePtr> makeEventSource(const TrackId, const mpe::PlaybackData&, const AudioInputParams&,
                                               const std::function<void()>) const override { return {}; }
    FxChainPtr makeMasterFxChain(const AudioFxChain&) const override { return nullptr; }
    FxChainPtr makeTrackFxChain(const TrackId, const AudioFxChain&) const override { return nullptr; }
    FxChainPtr makeFxChainCopy(const TrackId, const AudioFxChain&) const override { return nullptr; }
    void releaseFxChainCopy(const TrackId, const AudioFxChain&) const override {}
    void clearAllFx() override {}

    mutable std::shared_ptr<TestSynth> last;
    bool installed = false; //!< "Missing" is installed after all

private:
    RetVal<synth::ISynthesizerPtr> make(const AudioInputParams& params) const
    {
        last = std::make_shared<TestSynth>(params);
        return RetVal<synth::ISynthesizerPtr>::make_ok(last);
    }
};
}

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

//! The plug-in is installed while the project is open: the same params again make it, with its stored state
TEST_F(Audio_EventAudioNodeTests, AMissingInstrumentIsMadeWhenItsParamsAreAppliedAgain)
{
    const AudioInputParams stored = inputParams("Missing", AudioResourceType::VstPlugin, "stored state");
    m_node->applyInputParams(stored);
    EXPECT_TRUE(m_node->playsStandIn());

    m_node->applyInputParams(stored);
    EXPECT_TRUE(m_node->playsStandIn());
    EXPECT_EQ(m_node->inputParams(), stored);

    m_factory->installed = true;
    m_node->applyInputParams(stored);
    EXPECT_FALSE(m_node->playsStandIn());
    EXPECT_EQ(m_factory->last->name(), "Missing");
    EXPECT_EQ(m_node->inputParams(), stored);

    //! Once it plays, the same params change nothing
    const std::shared_ptr<TestSynth> made = m_factory->last;
    m_node->applyInputParams(stored);
    EXPECT_EQ(m_factory->last, made);
}

//! Not changed by FD-351: a missing SoundFont is still replaced (FD-175, FD-352)
TEST_F(Audio_EventAudioNodeTests, AMissingSoundFontIsReplacedAsBefore)
{
    m_node->applyInputParams(inputParams("Missing", AudioResourceType::FluidSoundfont));

    EXPECT_EQ(m_node->inputParams().resourceMeta.id, "Default");
}
