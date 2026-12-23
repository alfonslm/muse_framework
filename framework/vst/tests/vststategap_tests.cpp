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

// FontDaw (FD-344 vst-state-gap): between "loaded" and the restore of its stored state, a plug-in holds
// its default state. That state must not be reported: the report replaces the stored state in the project,
// and the next save writes it.

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <thread>

#include "async/processevents.h"
#include "audio/common/iaudiothreadsecurer.h"
#include "modularity/ioc.h"

#include "vst/internal/fx/vstfxprocessor.h"
#include "vst/internal/synth/vstsynthesiser.h"
#include "vst/internal/vsthostcontext.h"
#include "vst/internal/vstinstancesregister.h"
#include "vst/internal/vstplugininstance.h"
#include "vst/internal/vstpluginstate.h"
#include "vst/ivstmodulesrepository.h"

#include "fakevstplugin.h"

using namespace muse;
using namespace muse::vst;
using namespace muse::vst::tests;

namespace {
constexpr const char* TEST_MODULE = "utests";
const audio::AudioResourceId PLUGIN_ID = "FakePlugin";
const std::string STATE_KEY(COMPONENT_STATE_KEY);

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

class TestModulesRepository : public IVstModulesRepository
{
public:
    explicit TestModulesRepository(FakePluginDataPtr data)
        : m_module(std::make_shared<FakeModule>(std::move(data))) {}

    bool exists(const audio::AudioResourceId&) const override { return true; }
    PluginModulePtr pluginModule(const audio::AudioResourceId&) const override { return m_module; }
    void addPluginModule(const audio::AudioResourceId&) override {}
    void removePluginModule(const audio::AudioResourceId&) override {}
    audio::AudioResourceMetaList instrumentModulesMeta() const override { return {}; }
    audio::AudioResourceMetaList fxModulesMeta() const override { return {}; }
    void refresh() override {}

private:
    PluginModulePtr m_module;
};
}

class Vst_StateGapTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_plugin = std::make_shared<FakePluginData>();
        modularity::globalIoc()->registerExport<audio::IAudioThreadSecurer>(TEST_MODULE, std::make_shared<TestThreadSecurer>());
        modularity::globalIoc()->registerExport<IVstModulesRepository>("vst", std::make_shared<TestModulesRepository>(m_plugin));
        PluginContextFactory::instance().setPluginContext(&m_hostContext);
    }

    void TearDown() override
    {
        m_fx.reset();
        m_instance.reset();
        async::processMessages();
        VstPluginInstance::releaseDeferredResources();
        async::processMessages();

        PluginContextFactory::instance().setPluginContext(nullptr);
        modularity::globalIoc()->unregister<IVstModulesRepository>("vst");
        modularity::globalIoc()->unregister<audio::IAudioThreadSecurer>(TEST_MODULE);
    }

    //! An effect with the state stored in a project (none: a newly added effect), as the engine makes it
    void addEffect(const std::optional<std::string>& storedState)
    {
        audio::AudioFxParams params;
        params.resourceMeta.id = PLUGIN_ID;
        params.active = true;
        if (storedState) {
            params.configuration[STATE_KEY] = *storedState;
            params.configuration[std::string(CONTROLLER_STATE_KEY)] = "stored controller";
        }

        m_instance = std::make_shared<VstPluginInstance>(PLUGIN_ID);
        m_instance->load();

        m_fx = std::make_shared<VstFxProcessor>(m_instance, params);
        m_fx->init(audio::OutputSpec { 48000, 512, 2 });

        //! What the project's audio settings receive, and the next save writes
        m_fx->paramsChanged().onReceive(&m_receiver, [this](const audio::AudioFxParams& p) {
            m_reported.push_back(p.configuration);
        });
    }

    void processAll()
    {
        for (int i = 0; i < 5; ++i) {
            async::processMessages();
        }
    }

    std::string projectState() const
    {
        const auto it = m_fx->params().configuration.find(STATE_KEY);
        return it != m_fx->params().configuration.end() ? it->second : std::string();
    }

    FakePluginDataPtr m_plugin;
    VstHostContext m_hostContext;
    std::shared_ptr<VstPluginInstance> m_instance;
    std::shared_ptr<VstFxProcessor> m_fx;
    async::Asyncable m_receiver;
    std::vector<audio::AudioUnitConfig> m_reported;
};

TEST_F(Vst_StateGapTests, AChangeReportedWhileLoadingDoesNotReplaceTheStoredState)
{
    m_plugin->reportsChangeWhileLoading = true;

    addEffect("stored");
    processAll();

    ASSERT_TRUE(m_instance->isLoaded());
    EXPECT_EQ(m_plugin->state, "stored");
    EXPECT_EQ(projectState(), "stored");
    EXPECT_TRUE(m_reported.empty());
}

//! An editor that is closed before the stored state is restored asks for the state too
TEST_F(Vst_StateGapTests, ARefreshBeforeTheRestoreDoesNotReplaceTheStoredState)
{
    addEffect("stored");
    async::processMessages(); // loaded; the restore is queued
    ASSERT_TRUE(m_instance->isLoaded());
    ASSERT_EQ(m_plugin->state, "default");

    m_instance->refreshConfig();
    processAll();

    EXPECT_EQ(m_plugin->state, "stored");
    EXPECT_EQ(projectState(), "stored");
    EXPECT_TRUE(m_reported.empty());
}

TEST_F(Vst_StateGapTests, AChangeAfterTheRestoreIsReported)
{
    addEffect("stored");
    processAll();

    m_plugin->state = "edited";
    m_plugin->reportChange();
    processAll();

    EXPECT_EQ(projectState(), "edited");
    EXPECT_EQ(m_reported.size(), 1u);
}

//! Without a stored state nothing can be lost: what the plug-in reported while loading still arrives
TEST_F(Vst_StateGapTests, AChangeReportedWhileLoadingArrivesWhenNothingIsStored)
{
    m_plugin->reportsChangeWhileLoading = true;

    addEffect(std::nullopt);
    processAll();

    EXPECT_EQ(projectState(), "default");
}

//! The plug-in refuses its stored state and holds its default one: opening and closing its editor changes nothing
TEST_F(Vst_StateGapTests, ClosingTheEditorAfterARefusedStateKeepsTheStoredOne)
{
    m_plugin->refusesState = true;
    addEffect("stored");
    processAll();
    ASSERT_EQ(m_plugin->state, "default");

    m_instance->refreshConfig();
    processAll();

    EXPECT_EQ(projectState(), "stored");
    EXPECT_TRUE(m_reported.empty());
}

//! The same when only the controller refuses its part
TEST_F(Vst_StateGapTests, ClosingTheEditorAfterTheControllerRefusedKeepsWhatIsStored)
{
    m_plugin->controllerRefusesState = true;
    addEffect("stored");
    processAll();
    const audio::AudioUnitConfig stored = m_fx->params().configuration;

    m_instance->refreshConfig();
    processAll();

    EXPECT_EQ(m_fx->params().configuration, stored);
    EXPECT_TRUE(m_reported.empty());
}

//! The user changes the plug-in in its editor, and the plug-in does not say so: the state differs when the editor closes
TEST_F(Vst_StateGapTests, AnEditAfterARefusedStateIsTakenOverWhenTheEditorCloses)
{
    m_plugin->refusesState = true;
    addEffect("stored");
    processAll();

    m_plugin->state = "edited";
    m_instance->refreshConfig();
    processAll();

    EXPECT_EQ(projectState(), "edited");
}

TEST_F(Vst_StateGapTests, AChangeReportedAfterARefusedStateIsTakenOver)
{
    m_plugin->refusesState = true;
    addEffect("stored");
    processAll();

    m_plugin->state = "edited";
    m_plugin->reportChange();
    processAll();

    EXPECT_EQ(projectState(), "edited");
}

//! The plug-in refuses the state and reports a change by itself, while it still holds its default state
TEST_F(Vst_StateGapTests, AReportWithoutAChangeAfterARefusedStateKeepsTheStoredOne)
{
    m_plugin->refusesState = true;
    addEffect("stored");
    processAll();

    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(projectState(), "stored");
    EXPECT_TRUE(m_reported.empty());

    //! What the user changes afterwards is taken over
    m_plugin->state = "edited";
    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(projectState(), "edited");
}

//! The report is already on its way when the state is refused
TEST_F(Vst_StateGapTests, AReportQueuedBeforeTheRefusalKeepsTheStoredState)
{
    m_plugin->refusesState = true;
    m_plugin->reportsChangeWhileLoading = true;
    addEffect("stored");
    processAll();

    EXPECT_EQ(projectState(), "stored");
    EXPECT_TRUE(m_reported.empty());
}

//! A plug-in that throws while its state is restored, and again when it is asked for its state
TEST_F(Vst_StateGapTests, APluginThatThrowsKeepsTheStoredState)
{
    m_plugin->throwsInSetState = true;
    m_plugin->throwsInGetState = false;
    addEffect("stored");
    async::processMessages(); // loaded; the restore is queued
    m_plugin->throwsInGetState = true;
    processAll();
    EXPECT_EQ(projectState(), "stored");

    //! It works again. What it holds is not known to be an edit, so the stored state stays, until it changes
    m_plugin->throwsInGetState = false;
    m_instance->refreshConfig();
    processAll();
    EXPECT_EQ(projectState(), "stored");
    EXPECT_TRUE(m_reported.empty());

    m_plugin->state = "edited";
    m_instance->refreshConfig();
    processAll();
    EXPECT_EQ(projectState(), "edited");
}

//! An instrument keeps its stored state in the same way: it has the same kind of instance, with an owner of its own
class Vst_InstrumentStateGapTests : public Vst_StateGapTests
{
protected:
    void SetUp() override
    {
        Vst_StateGapTests::SetUp();
        m_register = std::make_shared<VstInstancesRegister>();
        modularity::globalIoc()->registerExport<IVstInstancesRegister>("vst", m_register);
    }

    void TearDown() override
    {
        m_synth.reset();
        m_register->unregisterAllInstrPlugin();
        modularity::globalIoc()->unregister<IVstInstancesRegister>("vst");
        Vst_StateGapTests::TearDown();
    }

    void addInstrument()
    {
        audio::AudioInputParams params;
        params.resourceMeta.id = PLUGIN_ID;
        params.resourceMeta.type = audio::resourceTypeName(audio::AudioResourceType::VstPlugin);
        params.configuration[STATE_KEY] = "stored";
        m_synth = std::make_shared<VstSynthesiser>(1, params);
        m_synth->init(audio::OutputSpec { 48000, 512, 2 });
        processAll();
    }

    std::string storedState() const { return m_synth->params().configuration.at(STATE_KEY); }

    std::shared_ptr<VstInstancesRegister> m_register;
    std::shared_ptr<VstSynthesiser> m_synth;
};

TEST_F(Vst_InstrumentStateGapTests, AChangeReportedWhileLoadingDoesNotReplaceTheStoredState)
{
    m_plugin->reportsChangeWhileLoading = true;
    addInstrument();

    EXPECT_EQ(m_plugin->state, "stored");
    EXPECT_EQ(storedState(), "stored");

    m_plugin->state = "edited";
    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(storedState(), "edited");
}

TEST_F(Vst_InstrumentStateGapTests, ARefusedStateStaysUntilTheInstrumentIsChanged)
{
    m_plugin->refusesState = true;
    addInstrument();
    ASSERT_EQ(m_plugin->state, "default");

    m_plugin->reportChange();
    m_register->instrumentPlugin(PLUGIN_ID, 1)->refreshConfig(); // its editor closes
    processAll();
    EXPECT_EQ(storedState(), "stored");

    m_plugin->state = "edited";
    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(storedState(), "edited");
}
