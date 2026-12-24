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

// FontDaw (FD-345 fx-dropped): an effect whose plug-in is not found has no processor. Its entry, with the
// plug-in's stored state, must stay in the chain's specification: that is what the app saves.

#include <gtest/gtest.h>

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "async/asyncable.h"

#include "audio/common/audioutils.h"
#include "audio/engine/internal/fx/abstractfxresolver.h"
#include "audio/engine/internal/fx/musefxresolver.h"
#include "audio/engine/internal/nodes/fxchain.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;

namespace {
//! Doubles the signal
class TestFx : public IFxProcessor
{
public:
    explicit TestFx(const AudioFxParams& params)
        : m_params(params) {}

    AudioFxType type() const override { return m_params.type(); }
    std::string name() const override { return m_params.resourceMeta.id; }
    const AudioFxParams& params() const override { return m_params; }
    async::Channel<AudioFxParams> paramsChanged() const override { return m_paramsChanged; }
    void setOutputSpec(const OutputSpec&) override {}
    bool active() const override { return m_params.active; }
    void setActive(bool active) override { m_params.active = active; }
    void setMode(const ProcessMode) override {}
    bool shouldProcessDuringSilence() const override { return false; }

    void process(float* buffer, samples_t sampleCount, samples_t) override
    {
        for (samples_t i = 0; i < sampleCount * 2; ++i) {
            buffer[i] *= 2.f;
        }
    }

    void changeState(const std::string& state)
    {
        m_params.configuration["componentState"] = state;
        m_paramsChanged.send(m_params);
    }

private:
    AudioFxParams m_params;
    async::Channel<AudioFxParams> m_paramsChanged;
};

AudioFxParams vstFx(const std::string& id, AudioFxChainOrder order, const std::string& state, bool active = true)
{
    AudioFxParams params;
    params.resourceMeta.id = id;
    params.resourceMeta.vendor = "Acme";
    params.resourceMeta.type = "VstPlugin";
    params.chainOrder = order;
    params.active = active;
    params.configuration["componentState"] = state;
    return params;
}
}

class Audio_FxChainTests : public ::testing::Test, public async::Asyncable
{
protected:
    //! As AudioFactory::makeTrackFxChain does: the processors that could be made, then the whole specification
    void makeChain(const std::vector<std::shared_ptr<TestFx> >& found, const AudioFxChain& spec)
    {
        m_chain = std::make_shared<FxChain>();
        m_chain->setFxList(std::vector<IFxProcessorPtr>(found.begin(), found.end()));
        m_chain->setFxChainSpec(spec);
    }

    FxChainPtr m_chain;
};

TEST_F(Audio_FxChainTests, AMissingEffectKeepsItsEntryAndState)
{
    const AudioFxChain spec { { 0, vstFx("Missing", 0, "stored state") } };
    makeChain({}, spec);

    EXPECT_EQ(m_chain->fxChainSpec(), spec);
}

//! What the app stores after a change of another effect of the chain still holds the missing one
TEST_F(Audio_FxChainTests, AChangeOfAnotherEffectKeepsTheMissingOne)
{
    const AudioFxParams missing = vstFx("Missing", 0, "stored state", false);
    auto found = std::make_shared<TestFx>(vstFx("Found", 1, "a"));
    makeChain({ found }, { { 0, missing }, { 1, found->params() } });

    AudioFxChain reported;
    m_chain->fxChainSpecChanged().onReceive(this, [&reported](const AudioFxChain& chain) { reported = chain; });
    found->changeState("b");

    ASSERT_EQ(reported.size(), 2u);
    EXPECT_EQ(reported.at(0), missing);
    EXPECT_EQ(reported.at(1).configuration.at("componentState"), "b");
}

//! The signal goes through the effects that are there, whatever the missing one's place and bypass state
TEST_F(Audio_FxChainTests, AMissingEffectPassesTheSignalThrough)
{
    auto found = std::make_shared<TestFx>(vstFx("Found", 1, "a"));
    makeChain({ found }, { { 0, vstFx("Missing", 0, "x") }, { 1, found->params() }, { 2, vstFx("Missing 2", 2, "y", false) } });

    std::vector<float> buffer(8, 0.25f);
    m_chain->process(buffer.data(), 4);

    EXPECT_EQ(buffer, std::vector<float>(8, 0.5f));
    EXPECT_TRUE(m_chain->isReady());
}

//! A built-in effect of a later version: the engine's own resolver makes what it knows, the other keeps its entry
TEST_F(Audio_FxChainTests, AnUnknownBuiltInEffectKeepsItsEntryAndPassesTheSignalThrough)
{
    AudioFxParams unknown;
    unknown.resourceMeta.id = "Effect of a later version";
    unknown.resourceMeta.vendor = "Acme";
    unknown.resourceMeta.type = resourceTypeName(AudioResourceType::NativeEffect);
    unknown.configuration["parameters"] = "stored state";
    unknown.active = true;
    ASSERT_FALSE(isBuiltInEffectFound(unknown.resourceMeta.id));

    fx::MuseFxResolver resolver;
    const AudioFxChain spec { { 0, unknown } };
    m_chain = std::make_shared<FxChain>();
    m_chain->setFxList(resolver.resolveFxList(1, spec, OutputSpec { 48000, 64, 2 }));
    m_chain->setFxChainSpec(spec);

    EXPECT_EQ(m_chain->fxChainSpec(), spec);

    std::vector<float> buffer(8, 0.25f);
    m_chain->process(buffer.data(), 4);
    EXPECT_EQ(buffer, std::vector<float>(8, 0.25f));
}

//! Every effect that counts as found can be made
TEST_F(Audio_FxChainTests, EveryListedBuiltInEffectIsMade)
{
    fx::MuseFxResolver resolver;
    for (const AudioResourceMeta& meta : builtInEffects()) {
        AudioFxParams params;
        params.resourceMeta = meta;
        params.active = true;
        EXPECT_TRUE(isBuiltInEffectFound(meta.id));
        EXPECT_EQ(resolver.resolveFxList(1, { { 0, params } }, OutputSpec { 48000, 64, 2 }).size(), 1u) << meta.id;
    }
}

//! Finds the effects of `installed`, and makes them as the real resolvers do: what is there already is kept
class TestResolver : public fx::AbstractFxResolver
{
public:
    std::set<std::string> installed;

    AudioResourceMetaList resolveResources() const override { return {}; }

protected:
    IFxProcessorPtr createMasterFx(const AudioFxParams& params, const OutputSpec&) const override { return make(params); }
    IFxProcessorPtr createTrackFx(const TrackId, const AudioFxParams& params, const OutputSpec&) const override { return make(params); }

private:
    IFxProcessorPtr make(const AudioFxParams& params) const
    {
        return installed.count(params.resourceMeta.id) > 0 ? std::make_shared<TestFx>(params) : nullptr;
    }
};

//! A missing plugin has been installed, and the user changes another effect of the track: the found one is made with its stored
//! state, and the one that runs stays the same
TEST_F(Audio_FxChainTests, AFoundEffectIsMadeWithTheNextChangeOfTheChain)
{
    const OutputSpec outputSpec { 48000, 64, 2 };
    AudioFxChain spec { { 0, vstFx("Missing", 0, "stored state") }, { 1, vstFx("Running", 1, "a") } };
    TestResolver resolver;
    resolver.installed = { "Running" };

    const std::vector<IFxProcessorPtr> before = resolver.resolveFxList(1, spec, outputSpec);
    ASSERT_EQ(before.size(), 1u);

    resolver.installed.insert("Missing");
    spec.at(1).active = false;
    const std::vector<IFxProcessorPtr> after = resolver.resolveFxList(1, spec, outputSpec);

    ASSERT_EQ(after.size(), 2u);
    EXPECT_EQ(after.at(0)->params(), spec.at(0));
    EXPECT_EQ(after.at(1), before.at(0));
}

//! A slot the user has emptied ("No effect") goes, as before
TEST_F(Audio_FxChainTests, AnEmptySlotIsRemoved)
{
    AudioFxParams blank;
    blank.chainOrder = 0;
    makeChain({}, { { 0, blank } });

    EXPECT_TRUE(m_chain->fxChainSpec().empty());
}
