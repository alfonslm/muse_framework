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


// VstFxResolver marks the effects it creates for an export copy (createFxListCopy) as copies in the
// bind context it gives the instances register, and the ones it creates for a track (resolveFxList) as no copies.
// Compiled in every configuration: the bind context has no SDK dependencies.

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "modularity/ioc.h"

#include "vst/ara/arapluginattrs.h"
#include "vst/internal/fx/vstfxresolver.h"
#include "vst/ivstinstancesregister.h"
#include "vst/ivstmodulesrepository.h"
#include "vst/ivstplugininstance.h"

using namespace muse;
using namespace muse::vst;

namespace {
constexpr const char* TEST_MODULE = "utests";
const audio::AudioResourceId PLUGIN_ID = "FxResolverTestPlugin";

//! A loaded plug-in without a component
class FakeInstance : public IVstPluginInstance
{
public:
    const audio::AudioResourceId& resourceId() const override { return m_id; }
    const std::string& name() const override { return m_name; }
    VstPluginInstanceId id() const override { return 1; }
    bool isLoaded() const override { return true; }
    async::Notification loadingCompleted() const override { return {}; }
    PluginViewPtr createView() const override { return nullptr; }
    PluginControllerPtr controller() const override { return nullptr; }
    PluginComponentPtr component() const override { return nullptr; }
    PluginMidiMappingPtr midiMapping() const override { return nullptr; }
    std::optional<uint32_t> processContextRequirements() const override { return std::nullopt; }
    bool setComponentActive(bool) override { return true; }
    bool setProcessing(bool) override { return true; }
    void registerEditor(const void*, const std::function<void()>&) override {}
    void unregisterEditor(const void*) override {}
    void updatePluginConfig(const audio::AudioUnitConfig&) override {}
    void refreshConfig() override {}
    async::Channel<audio::AudioUnitConfig> pluginSettingsChanged() const override { return {}; }

private:
    audio::AudioResourceId m_id = PLUGIN_ID;
    std::string m_name = "Fake";
};

//! Records what makeAndRegisterFxPlugin gets
class RecordingRegister : public IVstInstancesRegister
{
public:
    struct FxCall {
        audio::TrackId trackId = -1;
        audio::AudioFxChainOrder chainOrder = -1;
        std::optional<ara::AraBindContext> context;
    };

    std::vector<FxCall> fxCalls;

    IVstPluginInstancePtr makeAndRegisterInstrPlugin(const audio::AudioResourceId&, const audio::TrackId,
                                                     const audio::AudioUnitConfig&) override { return nullptr; }

    IVstPluginInstancePtr makeAndRegisterFxPlugin(const audio::AudioResourceId&, const audio::TrackId trackId,
                                                  const audio::AudioFxChainOrder chainOrder,
                                                  const std::optional<ara::AraBindContext>& araContext,
                                                  const audio::AudioUnitConfig&) override
    {
        fxCalls.push_back({ trackId, chainOrder, araContext });
        return std::make_shared<FakeInstance>();
    }

    IVstPluginInstancePtr makeAndRegisterMasterFxPlugin(const audio::AudioResourceId&, const audio::AudioFxChainOrder) override
    {
        return nullptr;
    }

    void registerInstrPlugin(const audio::TrackId, IVstPluginInstancePtr) override {}
    void registerFxPlugin(const audio::TrackId, const audio::AudioFxChainOrder, IVstPluginInstancePtr) override {}
    void registerMasterFxPlugin(const audio::AudioFxChainOrder, IVstPluginInstancePtr) override {}

    IVstPluginInstancePtr instanceById(const VstPluginInstanceId) const override { return nullptr; }
    IVstPluginInstancePtr instrumentPlugin(const audio::AudioResourceId&, const audio::TrackId) const override { return nullptr; }
    IVstPluginInstancePtr fxPlugin(const audio::AudioResourceId&, const audio::TrackId, const audio::AudioFxChainOrder) const override
    {
        return nullptr;
    }

    IVstPluginInstancePtr masterFxPlugin(const audio::AudioResourceId&, const audio::AudioFxChainOrder) const override { return nullptr; }

    void unregisterById(const VstPluginInstanceId) override {}
    void unregisterInstrPlugin(const audio::AudioResourceId&, const audio::TrackId) override {}
    void unregisterFxPlugin(const audio::AudioResourceId&, const audio::TrackId, const audio::AudioFxChainOrder) override {}
    void unregisterMasterFxPlugin(const audio::AudioResourceId&, const audio::AudioFxChainOrder) override {}
    void unregisterAllInstrPlugin() override {}
    void unregisterAllFx() override {}
};

//! Knows every plug-in
class FakeModulesRepository : public IVstModulesRepository
{
public:
    bool exists(const audio::AudioResourceId&) const override { return true; }
    PluginModulePtr pluginModule(const audio::AudioResourceId&) const override { return nullptr; }
    void addPluginModule(const audio::AudioResourceId&) override {}
    void removePluginModule(const audio::AudioResourceId&) override {}
    audio::AudioResourceMetaList instrumentModulesMeta() const override { return {}; }
    audio::AudioResourceMetaList fxModulesMeta() const override { return {}; }
    void refresh() override {}
};

audio::AudioFxChain oneVstFx(bool araMode)
{
    audio::AudioFxParams params;
    params.resourceMeta.id = PLUGIN_ID;
    params.resourceMeta.vendor = "FontDaw";
    params.resourceMeta.type = "VstPlugin";
    params.chainOrder = 0;
    if (araMode) {
        params.configuration[ara::ARA_MODE_CONFIG_KEY] = "true";
    }

    return { { 0, params } };
}

audio::OutputSpec spec()
{
    audio::OutputSpec s;
    s.sampleRate = 48000;
    s.samplesPerChannel = 512;
    s.audioChannelCount = 2;
    return s;
}
}

class Vst_FxResolverTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_register = std::make_shared<RecordingRegister>();
        m_repo = std::make_shared<FakeModulesRepository>();
        modularity::globalIoc()->registerExport<IVstInstancesRegister>(TEST_MODULE, m_register);
        modularity::globalIoc()->registerExport<IVstModulesRepository>(TEST_MODULE, m_repo);
    }

    void TearDown() override
    {
        modularity::globalIoc()->unregister<IVstInstancesRegister>(TEST_MODULE);
        modularity::globalIoc()->unregister<IVstModulesRepository>(TEST_MODULE);
    }

    std::shared_ptr<RecordingRegister> m_register;
    std::shared_ptr<FakeModulesRepository> m_repo;
};

TEST_F(Vst_FxResolverTests, TrackFxIsNoCopy)
{
    VstFxResolver resolver;

    const auto fxList = resolver.resolveFxList(1, oneVstFx(true), spec());
    ASSERT_EQ(fxList.size(), 1u);

    ASSERT_EQ(m_register->fxCalls.size(), 1u);
    const auto& call = m_register->fxCalls.front();
    EXPECT_EQ(call.trackId, 1);
    ASSERT_TRUE(call.context.has_value());
    EXPECT_FALSE(call.context->isCopy);
    EXPECT_TRUE(call.context->araMode);
    EXPECT_EQ(call.context->resourceId, PLUGIN_ID);
    EXPECT_EQ(call.context->trackId, 1);
}

TEST_F(Vst_FxResolverTests, FxListCopyIsMarkedAsCopy)
{
    VstFxResolver resolver;

    const auto fxList = resolver.createFxListCopy(77, oneVstFx(true), spec());
    ASSERT_EQ(fxList.size(), 1u);

    ASSERT_EQ(m_register->fxCalls.size(), 1u);
    const auto& call = m_register->fxCalls.front();
    EXPECT_EQ(call.trackId, 77);
    ASSERT_TRUE(call.context.has_value());
    EXPECT_TRUE(call.context->isCopy);
    EXPECT_TRUE(call.context->araMode);
}

TEST_F(Vst_FxResolverTests, CopyFlagDoesNotLeakIntoLaterTrackFx)
{
    VstFxResolver resolver;

    resolver.createFxListCopy(77, oneVstFx(false), spec());
    resolver.resolveFxList(2, oneVstFx(false), spec());

    ASSERT_EQ(m_register->fxCalls.size(), 2u);
    ASSERT_TRUE(m_register->fxCalls[0].context.has_value());
    ASSERT_TRUE(m_register->fxCalls[1].context.has_value());
    EXPECT_TRUE(m_register->fxCalls[0].context->isCopy);
    EXPECT_FALSE(m_register->fxCalls[1].context->isCopy);
    EXPECT_FALSE(m_register->fxCalls[1].context->araMode);
}
