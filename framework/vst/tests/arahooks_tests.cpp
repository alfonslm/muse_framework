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

// The hooks between VstPluginInstance and the ARA layer (A3, M1, N1), against Celemony's ARATestPlugIn
// (Linux only), and canRunInAraMode (S11).

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <functional>
#include <memory>
#include <thread>

#include "async/processevents.h"
#include "audio/common/iaudiothreadsecurer.h"
#include "audioplugins/iknownaudiopluginsregister.h"
#include "audioplugins/tests/mocks/knownaudiopluginsregistermock.h"
#include "modularity/ioc.h"

#include "vst/ara/arapluginattrs.h"
#include "vst/ara/araplugincapability.h"
#include "vst/internal/vsthostcontext.h"
#include "vst/internal/vstplugininstance.h"
#include "vst/ivstmodulesrepository.h"

using namespace muse;
using namespace muse::vst;
using namespace muse::vst::ara;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;

namespace {
constexpr const char* TEST_MODULE = "utests";
const audio::AudioResourceId PLUGIN_ID = "ARATestPlugIn";

//! The thread that runs the test is both the main thread and the audio engine thread
class TestThreadSecurer : public audio::IAudioThreadSecurer
{
public:
    bool isMainThread() const override { return std::this_thread::get_id() == m_id; }
    std::thread::id mainThreadId() const override { return m_id; }
    bool isAudioEngineThread() const override { return std::this_thread::get_id() == m_id; }
    std::thread::id audioEngineThreadId() const override { return m_id; }

private:
    std::thread::id m_id = std::this_thread::get_id();
};

//! Gives out the ARATestPlugIn bundle, as the real repository does for a known plug-in
class TestModulesRepository : public IVstModulesRepository
{
public:
    bool exists(const audio::AudioResourceId&) const override { return true; }

    PluginModulePtr pluginModule(const audio::AudioResourceId&) const override { return m_module; }

    void addPluginModule(const audio::AudioResourceId&) override
    {
        if (!m_module) {
            m_module = createModule(MUSE_ARA_TEST_PLUGIN_PATH);
        }
    }

    void removePluginModule(const audio::AudioResourceId&) override { m_module.reset(); }

    audio::AudioResourceMetaList instrumentModulesMeta() const override { return {}; }
    audio::AudioResourceMetaList fxModulesMeta() const override { return {}; }
    void refresh() override {}

private:
    PluginModulePtr m_module;
};

AraBindContext araContext(bool araMode = true, bool isCopy = false)
{
    AraBindContext context;
    context.resourceId = PLUGIN_ID;
    context.trackId = 7;
    context.chainOrder = 0;
    context.araMode = araMode;
    context.isCopy = isCopy;
    return context;
}
}

class Vst_AraHooksTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        //! NOTE: the main-thread async queue is the one of this thread: processMessages() runs what
        //! load() posted with Async::call
        m_securer = std::make_shared<TestThreadSecurer>();
        m_repo = std::make_shared<TestModulesRepository>();
        modularity::globalIoc()->registerExport<audio::IAudioThreadSecurer>(TEST_MODULE, m_securer);
        modularity::globalIoc()->registerExport<IVstModulesRepository>("vst", m_repo);

        PluginContextFactory::instance().setPluginContext(&m_hostContext);
    }

    void TearDown() override
    {
        m_instance.reset();
        async::processMessages();
        VstPluginInstance::releaseDeferredResources();
        async::processMessages();

        VstPluginInstance::setAraHooks({}, {});

        PluginContextFactory::instance().setPluginContext(nullptr);
        modularity::globalIoc()->unregister<IVstModulesRepository>("vst");
        modularity::globalIoc()->unregister<audio::IAudioThreadSecurer>(TEST_MODULE);
    }

    //! The bind hook of the tests: counts, remembers what it saw and keeps `done` when asked
    void setHooks(const std::function<void(const AraBindDone&)>& onBind = {})
    {
        VstPluginInstance::setAraHooks(
            [this, onBind](const AraBindContext&, const PluginComponentPtr& component, const AraBindDone& done) {
            ++m_bindCalls;
            m_bindSawComponent = component != nullptr;
            if (onBind) {
                onBind(done);
            }
        },
            [this](const PluginComponentPtr& component) {
            ++m_releaseCalls;
            m_releaseSawComponent = component != nullptr;
        });
    }

    void makeInstance(const std::optional<AraBindContext>& context)
    {
        m_instance = std::make_shared<VstPluginInstance>(PLUGIN_ID);
        if (context) {
            m_instance->setAraBindContext(*context);
        }
        m_instance->load();
    }

    std::shared_ptr<TestThreadSecurer> m_securer;
    std::shared_ptr<TestModulesRepository> m_repo;
    VstHostContext m_hostContext;

    std::shared_ptr<VstPluginInstance> m_instance;

    int m_bindCalls = 0;
    bool m_bindSawComponent = false;
    int m_releaseCalls = 0;
    bool m_releaseSawComponent = false;
};

TEST_F(Vst_AraHooksTests, WithoutHooksTheInstanceLoadsAndIsNotBound)
{
    makeInstance(araContext());
    async::processMessages();

    EXPECT_TRUE(m_instance->isLoaded());
    EXPECT_EQ(m_instance->araBound(), std::nullopt);
}

TEST_F(Vst_AraHooksTests, ContextWithoutAraModeNeverCallsTheHook)
{
    setHooks();

    makeInstance(araContext(false));
    async::processMessages();

    EXPECT_EQ(m_bindCalls, 0);
    EXPECT_TRUE(m_instance->isLoaded());
    EXPECT_EQ(m_instance->araBound(), std::nullopt);
}

TEST_F(Vst_AraHooksTests, CopyAndNoContextNeverCallTheHook)
{
    setHooks();

    makeInstance(araContext(true, true));
    async::processMessages();

    EXPECT_EQ(m_bindCalls, 0);
    EXPECT_TRUE(m_instance->isLoaded());
    EXPECT_EQ(m_instance->araBound(), std::nullopt);

    m_instance.reset();
    async::processMessages();
    VstPluginInstance::releaseDeferredResources();

    makeInstance(std::nullopt);
    async::processMessages();

    EXPECT_EQ(m_bindCalls, 0);
    EXPECT_TRUE(m_instance->isLoaded());
}

TEST_F(Vst_AraHooksTests, HookAnsweringAtOnceLoadsBound)
{
    setHooks([](const AraBindDone& done) {
        done(true);
    });

    makeInstance(araContext());
    async::processMessages();

    EXPECT_EQ(m_bindCalls, 1);
    EXPECT_TRUE(m_bindSawComponent);
    EXPECT_TRUE(m_instance->isLoaded());
    EXPECT_EQ(m_instance->araBound(), std::optional<bool>(true));
}

TEST_F(Vst_AraHooksTests, HookAnsweringLaterLoadsThenAndKeepsThePlainOutcome)
{
    AraBindDone kept;
    setHooks([&kept](const AraBindDone& done) {
        kept = done;
    });

    makeInstance(araContext());
    async::processMessages();

    EXPECT_EQ(m_bindCalls, 1);
    EXPECT_FALSE(m_instance->isLoaded());
    EXPECT_EQ(m_instance->araBound(), std::nullopt);

    ASSERT_TRUE(kept);
    kept(false);

    EXPECT_TRUE(m_instance->isLoaded());
    EXPECT_EQ(m_instance->araBound(), std::optional<bool>(false));
}

//! N1: the instance is destroyed on another thread while the bind waits; `done` must not touch it
TEST_F(Vst_AraHooksTests, DoneAfterTheInstanceWasDestroyedElsewhereDoesNothing)
{
    AraBindDone kept;
    setHooks([&kept](const AraBindDone& done) {
        kept = done;
    });

    makeInstance(araContext());
    async::processMessages();
    ASSERT_TRUE(kept);
    ASSERT_FALSE(m_instance->isLoaded());

    std::shared_ptr<VstPluginInstance> last = std::move(m_instance);
    m_instance.reset();
    std::thread([&last]() {
        last.reset();
    }).join();

    //! the instance is gone, its plug-in waits in the deferred list: no crash, nothing happens
    kept(true);
    EXPECT_EQ(m_releaseCalls, 0);

    VstPluginInstance::releaseDeferredResources();

    EXPECT_EQ(m_releaseCalls, 1);
    EXPECT_TRUE(m_releaseSawComponent);
}

TEST_F(Vst_AraHooksTests, ReleaseHookIsCalledOnUnload)
{
    setHooks();

    makeInstance(std::nullopt);
    async::processMessages();
    ASSERT_TRUE(m_instance->isLoaded());
    EXPECT_EQ(m_releaseCalls, 0);

    m_instance->unload();

    EXPECT_EQ(m_releaseCalls, 1);
    EXPECT_TRUE(m_releaseSawComponent);
}

TEST_F(Vst_AraHooksTests, EmptyHooksClearBoth)
{
    setHooks();
    VstPluginInstance::setAraHooks({}, {});

    makeInstance(araContext());
    async::processMessages();

    EXPECT_EQ(m_bindCalls, 0);
    EXPECT_TRUE(m_instance->isLoaded());

    m_instance->unload();

    EXPECT_EQ(m_releaseCalls, 0);
}

class Vst_AraCanRunInAraModeTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_register = std::make_shared<NiceMock<audioplugins::KnownAudioPluginsRegisterMock> >();
        ON_CALL(*m_register, pluginInfoList(_)).WillByDefault(Invoke([this](audioplugins::IKnownAudioPluginsRegister::PluginInfoAccepted accepted) {
            audioplugins::AudioPluginInfoList result;
            for (const audioplugins::AudioPluginInfo& info : m_list) {
                if (!accepted || accepted(info)) {
                    result.push_back(info);
                }
            }
            return result;
        }));
        modularity::globalIoc()->registerExport<audioplugins::IKnownAudioPluginsRegister>(TEST_MODULE, m_register);
    }

    void TearDown() override
    {
        modularity::globalIoc()->unregister<audioplugins::IKnownAudioPluginsRegister>(TEST_MODULE);
    }

    void add(const std::string& id, const std::optional<String>& ara, const std::optional<String>& generations)
    {
        audioplugins::AudioPluginInfo info;
        info.meta.id = id;
        if (ara) {
            info.meta.attributes[ARA_ATTRIBUTE] = *ara;
        }
        if (generations) {
            info.meta.attributes[ARA_API_GENERATIONS_ATTRIBUTE] = *generations;
        }
        m_list.push_back(info);
    }

    std::shared_ptr<NiceMock<audioplugins::KnownAudioPluginsRegisterMock> > m_register;
    audioplugins::AudioPluginInfoList m_list;
};

TEST_F(Vst_AraCanRunInAraModeTests, AraPlugInWithOverlappingGenerationsCan)
{
    add("a", String(u"true"), String(u"3-6"));
    add("b", String(u"true"), String(u"6-7"));
    add("c", String(u"true"), String(u"1-4"));

    EXPECT_TRUE(canRunInAraMode("a"));
    EXPECT_TRUE(canRunInAraMode("b"));
    EXPECT_TRUE(canRunInAraMode("c"));
}

TEST_F(Vst_AraCanRunInAraModeTests, GenerationsOutsideTheHostRangeCannot)
{
    add("old", String(u"true"), String(u"1-2"));
    add("new", String(u"true"), String(u"7-9"));

    EXPECT_FALSE(canRunInAraMode("old"));
    EXPECT_FALSE(canRunInAraMode("new"));
}

TEST_F(Vst_AraCanRunInAraModeTests, PlugInWithoutAraCannot)
{
    add("plain", std::nullopt, String(u"3-6"));
    add("no", String(u"false"), String(u"3-6"));

    EXPECT_FALSE(canRunInAraMode("plain"));
    EXPECT_FALSE(canRunInAraMode("no"));
}

TEST_F(Vst_AraCanRunInAraModeTests, MalformedGenerationsCannot)
{
    add("none", String(u"true"), std::nullopt);
    add("empty", String(u"true"), String(u""));
    add("word", String(u"true"), String(u"abc"));
    add("one", String(u"true"), String(u"5"));
    add("three", String(u"true"), String(u"3-4-5"));
    add("half", String(u"true"), String(u"3-"));
    add("reversed", String(u"true"), String(u"6-3"));

    for (const char* id : { "none", "empty", "word", "one", "three", "half", "reversed" }) {
        EXPECT_FALSE(canRunInAraMode(id)) << id;
    }
}

TEST_F(Vst_AraCanRunInAraModeTests, UnknownIdCannot)
{
    add("a", String(u"true"), String(u"3-6"));

    EXPECT_FALSE(canRunInAraMode("other"));
}
