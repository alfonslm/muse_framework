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

// The ARA host (bind, wait, release, lifetimes, deinit) against Celemony's ARATestPlugIn (Linux only),
// with a fake document model.

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <QCoreApplication>
#include <QElapsedTimer>

#include <map>
#include <memory>
#include <thread>
#include <vector>

#include "async/processevents.h"
#include "audio/common/iaudiothreadsecurer.h"
#include "audio/common/musicaltimemap.h"
#include "audioplugins/iknownaudiopluginsregister.h"
#include "audioplugins/tests/mocks/knownaudiopluginsregistermock.h"
#include "modularity/ioc.h"

#include "vst/ara/arahost.h"
#include "vst/ara/arahostinterfaces.h"
#include "vst/ara/arapluginattrs.h"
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

void ensureApp()
{
    if (!QCoreApplication::instance()) {
        static int argc = 1;
        static char arg0[] = "muse_vst_tests";
        static char* argv[] = { arg0, nullptr };
        static QCoreApplication app(argc, argv);
    }
}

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

std::shared_ptr<const audio::MusicalTimeMap> twoPointMap()
{
    auto map = std::make_shared<audio::MusicalTimeMap>();
    map->tempo = { { 0.0, 0.0, 2.0 }, { 4.0, 8.0, 3.0 } };
    map->bars.push_back({ 0.0, 4, 4, 0.0 });
    return map;
}

//! Answers from a map of tracks to documents; the tests send on its channels
class FakeModel : public IAraDocumentModel
{
public:
    std::optional<AraDocumentId> documentFor(audio::TrackId trackId) const override
    {
        auto it = documents.find(trackId);
        if (it == documents.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    async::Channel<audio::TrackId> trackAnnounced() const override { return announced; }
    bool isAuxTrack(audio::TrackId) const override { return false; }

    std::shared_ptr<const audio::MusicalTimeMap> musicalTimeMap(const AraDocumentId&) const override { return map; }
    async::Channel<AraDocumentId> musicalTimeMapChanged() const override { return mapChanged; }

    std::vector<AraTrackInfo> araTracks(const AraDocumentId&) const override
    {
        AraTrackInfo info;
        info.trackId = 7;
        info.name = "Track 7";
        return { info };
    }

    async::Channel<AraDocumentId> araTracksChanged() const override { return tracksChanged; }

    void requestStartPlayback(const AraDocumentId&) override {}
    void requestStopPlayback(const AraDocumentId&) override {}
    void requestSetPlaybackPosition(const AraDocumentId&, double) override {}
    void requestSetCycleRange(const AraDocumentId&, double, double) override {}
    void requestEnableCycle(const AraDocumentId&, bool) override {}

    async::Channel<AraDocumentId> documentClosed() const override { return closed; }

    std::map<audio::TrackId, AraDocumentId> documents;
    std::shared_ptr<const audio::MusicalTimeMap> map = twoPointMap();
    async::Channel<audio::TrackId> announced;
    async::Channel<AraDocumentId> mapChanged;
    async::Channel<AraDocumentId> tracksChanged;
    async::Channel<AraDocumentId> closed;
};

AraBindContext araContext(audio::TrackId trackId, bool araMode = true)
{
    AraBindContext context;
    context.resourceId = PLUGIN_ID;
    context.trackId = trackId;
    context.chainOrder = 0;
    context.araMode = araMode;
    return context;
}
}

class Vst_AraHostTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();

        //! NOTE: the main-thread async queue is the one of this thread: processMessages() runs what
        //! load() posted with Async::call
        m_securer = std::make_shared<TestThreadSecurer>();
        m_repo = std::make_shared<TestModulesRepository>();
        m_model = std::make_shared<FakeModel>();
        modularity::globalIoc()->registerExport<audio::IAudioThreadSecurer>(TEST_MODULE, m_securer);
        modularity::globalIoc()->registerExport<IVstModulesRepository>("vst", m_repo);

        PluginContextFactory::instance().setPluginContext(&m_hostContext);

        registerKnownPlugin(true);
    }

    void TearDown() override
    {
        m_instances.clear();
        async::processMessages();
        VstPluginInstance::releaseDeferredResources();
        async::processMessages();

        VstPluginInstance::setAraHooks({}, {});

        modularity::globalIoc()->unregister<audioplugins::IKnownAudioPluginsRegister>(TEST_MODULE);
        if (m_modelRegistered) {
            modularity::globalIoc()->unregister<IAraDocumentModel>(TEST_MODULE);
        }

        PluginContextFactory::instance().setPluginContext(nullptr);
        modularity::globalIoc()->unregister<IVstModulesRepository>("vst");
        modularity::globalIoc()->unregister<audio::IAudioThreadSecurer>(TEST_MODULE);
    }

    //! The known-plug-ins register says whether ARATestPlugIn can run in ARA mode
    void registerKnownPlugin(bool ara)
    {
        m_register = std::make_shared<NiceMock<audioplugins::KnownAudioPluginsRegisterMock> >();
        audioplugins::AudioPluginInfo info;
        info.meta.id = PLUGIN_ID;
        if (ara) {
            info.meta.attributes[ARA_ATTRIBUTE] = String(u"true");
            info.meta.attributes[ARA_API_GENERATIONS_ATTRIBUTE] = String(u"3-6");
        }
        audioplugins::AudioPluginInfoList list { info };
        ON_CALL(*m_register, pluginInfoList(_)).WillByDefault(
            Invoke([list](audioplugins::IKnownAudioPluginsRegister::PluginInfoAccepted accepted) {
            audioplugins::AudioPluginInfoList result;
            for (const audioplugins::AudioPluginInfo& i : list) {
                if (!accepted || accepted(i)) {
                    result.push_back(i);
                }
            }
            return result;
        }));
        modularity::globalIoc()->unregister<audioplugins::IKnownAudioPluginsRegister>(TEST_MODULE);
        modularity::globalIoc()->registerExport<audioplugins::IKnownAudioPluginsRegister>(TEST_MODULE, m_register);
    }

    void registerModel()
    {
        modularity::globalIoc()->registerExport<IAraDocumentModel>(TEST_MODULE, m_model);
        m_modelRegistered = true;
    }

    std::shared_ptr<VstPluginInstance> makeInstance(audio::TrackId trackId, bool araMode = true)
    {
        auto instance = std::make_shared<VstPluginInstance>(PLUGIN_ID);
        instance->setAraBindContext(araContext(trackId, araMode));
        instance->load();
        m_instances.push_back(instance);
        return instance;
    }

    //! Runs the main loop (timers, queued calls) for about `ms`
    static void pump(int ms)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            async::processMessages();
        }
    }

    //! Instances released first, then the host, as the module does on shutdown
    void shutdown(AraHost& host)
    {
        for (auto& instance : m_instances) {
            instance->unload();
        }
        m_instances.clear();
        async::processMessages();
        VstPluginInstance::releaseDeferredResources();
        async::processMessages();

        host.deinit();
    }

    std::shared_ptr<TestThreadSecurer> m_securer;
    std::shared_ptr<TestModulesRepository> m_repo;
    std::shared_ptr<FakeModel> m_model;
    std::shared_ptr<NiceMock<audioplugins::KnownAudioPluginsRegisterMock> > m_register;
    VstHostContext m_hostContext;
    bool m_modelRegistered = false;

    std::vector<std::shared_ptr<VstPluginInstance> > m_instances;
};

TEST_F(Vst_AraHostTests, NoModelRegisteredIsPlainAtOnce)
{
    AraHost host;
    host.init();

    auto instance = makeInstance(7);
    async::processMessages();

    EXPECT_TRUE(instance->isLoaded());
    EXPECT_EQ(instance->araBound(), std::optional<bool>(false));
    EXPECT_EQ(host.controllerCount(), 0u);
    EXPECT_EQ(host.pendingBindCount(), 0u);

    shutdown(host);
}

TEST_F(Vst_AraHostTests, KnownTrackIsBound)
{
    registerModel();
    m_model->documents[7] = "doc1";

    AraHost host;
    host.init();
    const size_t asserts = araAssertCount();

    auto instance = makeInstance(7);
    async::processMessages();

    EXPECT_TRUE(instance->isLoaded());
    EXPECT_EQ(instance->araBound(), std::optional<bool>(true));
    EXPECT_EQ(host.controllerCount(), 1u);
    EXPECT_EQ(host.pendingBindCount(), 0u);
    EXPECT_EQ(araAssertCount(), asserts);

    shutdown(host);
    EXPECT_EQ(host.controllerCount(), 0u);
    EXPECT_EQ(araAssertCount(), asserts);
}

TEST_F(Vst_AraHostTests, TwoTracksOfOneDocumentShareOneController)
{
    registerModel();
    m_model->documents[7] = "doc1";
    m_model->documents[8] = "doc1";

    AraHost host;
    host.init();

    auto first = makeInstance(7);
    async::processMessages();
    auto second = makeInstance(8);
    async::processMessages();

    EXPECT_EQ(first->araBound(), std::optional<bool>(true));
    EXPECT_EQ(second->araBound(), std::optional<bool>(true));
    EXPECT_EQ(host.controllerCount(), 1u);

    shutdown(host);
}

TEST_F(Vst_AraHostTests, TrackAnnouncedLaterIsBoundAfterwards)
{
    registerModel();

    AraHost host;
    host.init();
    host.setBindTimeout(std::chrono::milliseconds(2000));

    auto instance = makeInstance(7);
    async::processMessages();

    EXPECT_FALSE(instance->isLoaded());
    EXPECT_EQ(host.pendingBindCount(), 1u);

    pump(100);
    EXPECT_EQ(instance->araBound(), std::nullopt);

    m_model->documents[7] = "doc1";
    m_model->announced.send(7);
    async::processMessages();

    EXPECT_TRUE(instance->isLoaded());
    EXPECT_EQ(instance->araBound(), std::optional<bool>(true));
    EXPECT_EQ(host.pendingBindCount(), 0u);
    EXPECT_EQ(host.controllerCount(), 1u);

    shutdown(host);
}

TEST_F(Vst_AraHostTests, TrackNeverAnnouncedIsPlainAfterTheTimeout)
{
    registerModel();

    AraHost host;
    host.init();
    host.setBindTimeout(std::chrono::milliseconds(100));

    auto instance = makeInstance(7);
    async::processMessages();
    EXPECT_EQ(host.pendingBindCount(), 1u);

    pump(400);

    EXPECT_TRUE(instance->isLoaded());
    EXPECT_EQ(instance->araBound(), std::optional<bool>(false));
    EXPECT_EQ(host.pendingBindCount(), 0u);
    EXPECT_EQ(host.controllerCount(), 0u);

    shutdown(host);
}

TEST_F(Vst_AraHostTests, ReleaseWhileWaitingCancelsTheBind)
{
    registerModel();

    AraHost host;
    host.init();

    auto instance = makeInstance(7);
    async::processMessages();
    ASSERT_EQ(host.pendingBindCount(), 1u);

    instance->unload();
    EXPECT_EQ(host.pendingBindCount(), 0u);

    m_model->documents[7] = "doc1";
    m_model->announced.send(7);
    async::processMessages();

    EXPECT_EQ(host.pendingBindCount(), 0u);
    EXPECT_EQ(host.controllerCount(), 0u);
    EXPECT_EQ(instance->araBound(), std::nullopt);

    shutdown(host);
}

TEST_F(Vst_AraHostTests, ClosedDocumentKeepsItsControllerUntilTheLastInstanceGoes)
{
    registerModel();
    m_model->documents[7] = "doc1";

    AraHost host;
    host.init();

    auto instance = makeInstance(7);
    async::processMessages();
    ASSERT_EQ(instance->araBound(), std::optional<bool>(true));
    ASSERT_EQ(host.controllerCount(), 1u);

    m_model->closed.send("doc1");
    EXPECT_EQ(host.controllerCount(), 1u);

    instance->unload();
    EXPECT_EQ(host.controllerCount(), 0u);

    shutdown(host);
}

TEST_F(Vst_AraHostTests, ReleasedInstanceOfAnOpenDocumentKeepsTheController)
{
    registerModel();
    m_model->documents[7] = "doc1";

    AraHost host;
    host.init();

    auto instance = makeInstance(7);
    async::processMessages();
    ASSERT_EQ(host.controllerCount(), 1u);

    instance->unload();
    EXPECT_EQ(host.controllerCount(), 1u);

    shutdown(host);
    EXPECT_EQ(host.controllerCount(), 0u);
}

TEST_F(Vst_AraHostTests, PlugInThatCannotRunInAraModeIsPlainAtOnce)
{
    registerKnownPlugin(false);
    registerModel();
    m_model->documents[7] = "doc1";

    AraHost host;
    host.init();

    auto instance = makeInstance(7);
    async::processMessages();

    EXPECT_TRUE(instance->isLoaded());
    EXPECT_EQ(instance->araBound(), std::optional<bool>(false));
    EXPECT_EQ(host.controllerCount(), 0u);
    EXPECT_EQ(host.pendingBindCount(), 0u);

    shutdown(host);
}

TEST_F(Vst_AraHostTests, DeinitWithAPendingBindClearsTheHooks)
{
    registerModel();

    AraHost host;
    host.init();

    auto waiting = makeInstance(7);
    async::processMessages();
    ASSERT_EQ(host.pendingBindCount(), 1u);

    host.deinit();
    EXPECT_EQ(host.pendingBindCount(), 0u);
    EXPECT_EQ(host.controllerCount(), 0u);

    // the hooks are gone: an instance with araMode loads plain at once, with no hook involved
    auto later = makeInstance(8);
    async::processMessages();

    EXPECT_TRUE(later->isLoaded());
    EXPECT_EQ(later->araBound(), std::nullopt);
    EXPECT_FALSE(waiting->isLoaded());

    shutdown(host);
}

TEST(Vst_AraFactoryIdTests, NullOrEmptyFactoryIdIsNotUsable)
{
    ARA::ARAFactory factory {};

    factory.factoryID = nullptr;
    EXPECT_FALSE(araFactoryIdUsable(&factory));

    factory.factoryID = "";
    EXPECT_FALSE(araFactoryIdUsable(&factory));

    factory.factoryID = "x";
    EXPECT_TRUE(araFactoryIdUsable(&factory));

    EXPECT_FALSE(araFactoryIdUsable(nullptr));
}
