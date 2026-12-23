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

// FontDaw (FD-303 open-stall, open-5 "plugins-after-window", piece T): the order in which the host calls a VST plug-in from its
// creation to its first block, pinned before the load is split into steps. A plug-in may rely on this order, so a change
// here is a decision, not a side effect. One thread is both the main thread and the audio engine's: the tests pin the
// order of the messages, not a race.

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "async/processevents.h"
#include "audio/common/iaudiothreadsecurer.h"
#include "modularity/ioc.h"

#include "vst/internal/fx/vstfxprocessor.h"
#include "vst/internal/synth/vstsynthesiser.h"
#include "vst/internal/vstconfiguration.h"
#include "vst/internal/vsthostcontext.h"
#include "vst/internal/vstinstancesregister.h"
#include "vst/internal/vstplugininstance.h"
#include "vst/internal/vstpluginstate.h"
#include "vst/internal/vsttrace.h"
#include "vst/ivstmodulesrepository.h"

#include "fakevstplugin.h"

using namespace muse;
using namespace muse::vst;
using namespace muse::vst::tests;

using Calls = std::vector<std::string>;

namespace {
constexpr const char* TEST_MODULE = "utests";
const std::string STATE_KEY(COMPONENT_STATE_KEY);
constexpr audio::samples_t BLOCK = 64;

class OneThreadSecurer : public audio::IAudioThreadSecurer
{
public:
    bool isMainThread() const override { return std::this_thread::get_id() == m_id; }
    std::thread::id mainThreadId() const override { return m_id; }
    bool isAudioEngineThread() const override { return std::this_thread::get_id() == m_id; }
    std::thread::id audioEngineThreadId() const override { return m_id; }

private:
    std::thread::id m_id = std::this_thread::get_id();
};

//! One module, asked for by every id
class OneModuleRepository : public IVstModulesRepository
{
public:
    explicit OneModuleRepository(FakePluginDataPtr data)
        : m_data(data), m_module(std::make_shared<FakeModule>(data)) {}

    bool exists(const audio::AudioResourceId&) const override { return true; }
    PluginModulePtr pluginModule(const audio::AudioResourceId&) const override
    {
        m_data->call("module");
        return m_module;
    }

    void addPluginModule(const audio::AudioResourceId&) override {}
    void removePluginModule(const audio::AudioResourceId&) override {}
    audio::AudioResourceMetaList instrumentModulesMeta() const override { return {}; }
    audio::AudioResourceMetaList fxModulesMeta() const override { return {}; }
    void refresh() override {}

private:
    FakePluginDataPtr m_data;
    PluginModulePtr m_module;
};

class TestPlayhead : public audio::engine::IPlayheadPosition
{
public:
    audio::TimePosition position;

    const audio::TimePosition& currentPosition() const override { return position; }
    audio::MusicalPosition musicalPosition(const audio::TimePosition&) const override { return {}; }
};

//! What load() does, in one turn of the main thread's event loop
const Calls LOAD = {
    "module",
    "component.create", "component.initialize",
    "controller.create", "controller.initialize",
    "component.connect", "controller.connect",
    "controller.setComponentHandler",
    "component.getState", "controller.setComponentState", // the controller is given the component's default state
};

//! What the engine does when it hears that the plug-in is loaded
const Calls SET_UP = {
    "processor.setupProcessing", "component.activateBus", "component.activateBus",
    "component.setActive(true)", "processor.setProcessing(true)",
};

//! What the main thread does in a later turn, because the engine asks for it. The plug-in is active by then: with a real
//! engine thread, process() can run at the same time
const Calls RESTORE = { "component.setState", "controller.setComponentState" };

Calls operator+(Calls a, const Calls& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
}

class Vst_LoadOrderTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_plugin = std::make_shared<FakePluginData>();
        m_register = std::make_shared<VstInstancesRegister>();
        modularity::globalIoc()->registerExport<audio::IAudioThreadSecurer>(TEST_MODULE, std::make_shared<OneThreadSecurer>());
        modularity::globalIoc()->registerExport<IVstModulesRepository>("vst", std::make_shared<OneModuleRepository>(m_plugin));
        modularity::globalIoc()->registerExport<IVstInstancesRegister>("vst", m_register);
        modularity::globalIoc()->registerExport<IVstConfiguration>("vst", m_configuration);
        PluginContextFactory::instance().setPluginContext(&m_hostContext);
    }

    void TearDown() override
    {
        m_plugin->on.clear();
        m_synths.clear();
        m_fx.reset();
        m_instance.reset();
        m_register->unregisterAllInstrPlugin();
        m_register->unregisterAllFx();
        async::processMessages();
        VstPluginInstance::releaseDeferredResources();
        async::processMessages();

        PluginContextFactory::instance().setPluginContext(nullptr);
        modularity::globalIoc()->unregister<IVstConfiguration>("vst");
        modularity::globalIoc()->unregister<IVstInstancesRegister>("vst");
        modularity::globalIoc()->unregister<IVstModulesRepository>("vst");
        modularity::globalIoc()->unregister<audio::IAudioThreadSecurer>(TEST_MODULE);
    }

    void addEffect()
    {
        audio::AudioFxParams params;
        params.resourceMeta.id = "FakeEffect";
        params.active = true;
        params.configuration[STATE_KEY] = "stored";

        m_instance = m_register->makeAndRegisterFxPlugin(params.resourceMeta.id, 1, 0, std::nullopt, params.configuration);
        m_fx = std::make_shared<VstFxProcessor>(m_instance, params);
        m_fx->init(audio::OutputSpec { 48000, BLOCK, 2 });
    }

    VstSynthesiser& addInstrument(audio::TrackId trackId)
    {
        audio::AudioInputParams params;
        params.resourceMeta.id = "FakeInstrument";
        params.resourceMeta.type = audio::resourceTypeName(audio::AudioResourceType::VstPlugin);
        params.configuration[STATE_KEY] = "stored";

        m_synths.push_back(std::make_shared<VstSynthesiser>(trackId, params));
        m_synths.back()->init(audio::OutputSpec { 48000, BLOCK, 2 });
        return *m_synths.back();
    }

    //! Turns of the event loop until nothing new happens
    void processAll()
    {
        for (int i = 0; i < 5; ++i) {
            async::processMessages();
        }
    }

    //! A note heard while editing
    static void preview(mpe::PlaybackData& data, int octave, bool flush)
    {
        mpe::NoteEvent note(0, 1000000, 0, 0, mpe::pitchLevel(mpe::PitchClass::C, octave),
                            mpe::dynamicLevelFromType(mpe::DynamicType::Natural), {}, 2.0);
        data.offStream.send({ { 0, { note } } }, flush);
    }

    float processBlock(VstSynthesiser& synth)
    {
        std::vector<float> buffer(BLOCK * 2, 0.f);
        synth.process(buffer.data(), BLOCK);
        return buffer.front();
    }

    FakePluginDataPtr m_plugin;
    std::shared_ptr<VstInstancesRegister> m_register;
    std::shared_ptr<VstConfiguration> m_configuration = std::make_shared<VstConfiguration>();
    VstHostContext m_hostContext;
    IVstPluginInstancePtr m_instance;
    std::shared_ptr<VstFxProcessor> m_fx;
    std::vector<std::shared_ptr<VstSynthesiser> > m_synths;
};

TEST_F(Vst_LoadOrderTests, AnEffectIsLoadedThenSetUpThenGivenItsState)
{
    addEffect();
    EXPECT_TRUE(m_plugin->calls.empty()) << "nothing happens in the turn that asks for it";

    async::processMessages();
    EXPECT_EQ(m_plugin->calls, LOAD + SET_UP);
    EXPECT_TRUE(m_fx->isReady()) << "ready before the stored state is in";
    EXPECT_EQ(m_plugin->state, "default");

    processAll();
    EXPECT_EQ(m_plugin->calls, LOAD + SET_UP + RESTORE);
    EXPECT_EQ(m_plugin->state, "stored");
}

TEST_F(Vst_LoadOrderTests, AnInstrumentIsLoadedThenSetUpThenGivenItsState)
{
    addInstrument(1);
    processAll();

    EXPECT_EQ(m_plugin->calls, LOAD + SET_UP + RESTORE);
    EXPECT_EQ(m_plugin->state, "stored");
}

//! All plug-ins are loaded in one turn; their states follow in the next one. This is the open's long freeze (FD-303)
TEST_F(Vst_LoadOrderTests, SeveralInstrumentsLoadInOneTurnAndGetTheirStatesInTheNext)
{
    addInstrument(1);
    addInstrument(2);

    async::processMessages();
    EXPECT_EQ(m_plugin->calls, LOAD + SET_UP + LOAD + SET_UP);

    processAll();
    EXPECT_EQ(m_plugin->calls, LOAD + SET_UP + LOAD + SET_UP + RESTORE + RESTORE);
}

//! A plug-in that refuses to start stays unloaded, and the next one loads
TEST_F(Vst_LoadOrderTests, APluginThatRefusesToInitializeIsLeftOut)
{
    int count = 0;
    m_plugin->on["component.initialize"] = [&count]() {
        return ++count == 1 ? Steinberg::kResultFalse : Steinberg::kResultOk;
    };

    VstSynthesiser& refused = addInstrument(1);
    VstSynthesiser& next = addInstrument(2);
    processAll();

    EXPECT_FALSE(refused.isValid());
    EXPECT_TRUE(m_register->instrumentPlugin("FakeInstrument", 1)->hasFailed());
    EXPECT_TRUE(next.isValid());
    EXPECT_FALSE(m_register->instrumentPlugin("FakeInstrument", 2)->hasFailed());
    EXPECT_EQ(refused.params().configuration.at(STATE_KEY), "stored");
    EXPECT_EQ(processBlock(refused), 0.f);
    EXPECT_NE(processBlock(next), 0.f);
}

//! Notes heard while editing, before the instrument is there, are dropped: kept, they would all sound in its first block. Those
//! that come once it is there sound
TEST_F(Vst_LoadOrderTests, NotesBeforeTheLoadAreDropped)
{
    for (bool flush : { false, true }) {
        VstSynthesiser& synth = addInstrument(flush ? 2 : 1);
        mpe::PlaybackData data;
        synth.setup(data);

        for (int octave : { 4, 5 }) {
            preview(data, octave, flush);
            EXPECT_EQ(processBlock(synth), 0.f);
        }

        processAll();
        EXPECT_NE(processBlock(synth), 0.f);
        EXPECT_TRUE(m_plugin->notes.empty());

        preview(data, 6, flush);
        processBlock(synth);
        EXPECT_EQ(m_plugin->notes.size(), 1u);
        m_plugin->notes.clear();
    }
}

//! The instrument is loaded, and the engine has not set it up yet: a block and a change of the mode must not start it
TEST_F(Vst_LoadOrderTests, NothingStartsTheInstrumentBeforeItsSetUp)
{
    VstSynthesiser& synth = addInstrument(1);
    mpe::PlaybackData data;
    synth.setup(data);
    synth.setPlaybackPosition(audio::TimePosition::fromSamples(0, 48000));

    //! In the last call of the load: what the audio thread could do between the load and the set-up
    Calls before;
    m_plugin->on["processor.setupProcessing"] = [&]() {
        preview(data, 4, false);
        synth.setMode(audio::ProcessMode::Playing);
        processBlock(synth);
        before = m_plugin->calls;
        return Steinberg::kResultOk;
    };
    processAll();

    EXPECT_EQ(before, LOAD + Calls { "processor.setupProcessing" });
    EXPECT_EQ(m_plugin->calls, LOAD + SET_UP + RESTORE);
}

//! The instrument is ready in the middle of playing: it goes on where the music is
TEST_F(Vst_LoadOrderTests, AnInstrumentReadyWhilePlayingStartsAtThePlayhead)
{
    auto playhead = std::make_shared<TestPlayhead>();
    VstSynthesiser& synth = addInstrument(1);
    synth.setPlayheadPosition(playhead);
    synth.setMode(audio::ProcessMode::Playing);
    synth.setPlaybackPosition(audio::TimePosition::fromSamples(0, 48000));

    for (int block = 0; block < 10; ++block) {
        playhead->position = audio::TimePosition::fromSamples(block * BLOCK, 48000);
        if (block == 4) {
            processAll(); // loaded and set up
        }
        processBlock(synth);
        if (block >= 4) {
            EXPECT_EQ(synth.playbackPosition().samples(), (block + 1) * BLOCK) << "block " << block;
        }
    }
}

//! FontDaw (FD-348 editor-after-change): a change of the track's sound settings makes the new instrument before the old one goes.
//! The old one's end must leave the new one's entry, which its editor is opened through
TEST_F(Vst_LoadOrderTests, TheReplacedInstrumentLeavesTheNewOnesEntry)
{
    addInstrument(1);
    const VstPluginInstanceId oldId = m_register->instrumentPlugin("FakeInstrument", 1)->id();
    addInstrument(1);
    processAll();

    m_synths.erase(m_synths.begin());

    const IVstPluginInstancePtr instance = m_register->instrumentPlugin("FakeInstrument", 1);
    ASSERT_TRUE(instance);
    EXPECT_NE(instance->id(), oldId);

    m_synths.clear();
    EXPECT_FALSE(m_register->instrumentPlugin("FakeInstrument", 1));
}

//! A plug-in that cannot be loaded says so once, and "loaded" never comes
TEST_F(Vst_LoadOrderTests, AFailedLoadIsNotified)
{
    m_plugin->on["controller.initialize"] = []() { return Steinberg::kResultFalse; };
    addInstrument(1);

    const IVstPluginInstancePtr instance = m_register->instrumentPlugin("FakeInstrument", 1);
    async::Asyncable receiver;
    int failed = 0;
    int loaded = 0;
    instance->loadingFailed().onNotify(&receiver, [&failed]() { ++failed; });
    instance->loadingCompleted().onNotify(&receiver, [&loaded]() { ++loaded; });
    processAll();

    EXPECT_EQ(failed, 1);
    EXPECT_EQ(loaded, 0);
    EXPECT_FALSE(instance->isLoaded());

    //! Nothing it reports or an editor asks for reaches the project
    instance->refreshConfig();
    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(m_synths.front()->params().configuration.at(STATE_KEY), "stored");
}

//! With the option on, the stored state is the last step of the load, and the engine sets the plug-in up after it
TEST_F(Vst_LoadOrderTests, WithTheOptionTheStateIsPartOfTheLoad)
{
    m_configuration->setLoadPluginsOneByOne(true);

    addInstrument(1);
    addEffect();

    //! Loaded, and the state is in: nothing sees the plug-in with its default state
    async::Asyncable receiver;
    std::vector<std::string> stateWhenLoaded;
    m_instance->loadingCompleted().onNotify(&receiver, [&]() { stateWhenLoaded.push_back(m_plugin->state); });

    async::processMessages();
    EXPECT_EQ(m_plugin->calls, LOAD + RESTORE + SET_UP + LOAD + RESTORE + SET_UP);
    EXPECT_EQ(stateWhenLoaded, std::vector<std::string> { "stored" });

    processAll();
    EXPECT_EQ(m_plugin->calls, LOAD + RESTORE + SET_UP + LOAD + RESTORE + SET_UP) << "the state is not written twice";
}

TEST_F(Vst_LoadOrderTests, WithTheOptionReportsGoOutAfterTheLoad)
{
    m_configuration->setLoadPluginsOneByOne(true);
    m_plugin->reportsChangeWhileLoading = true;

    VstSynthesiser& synth = addInstrument(1);
    processAll();
    EXPECT_EQ(synth.params().configuration.at(STATE_KEY), "stored");

    m_plugin->state = "edited";
    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(synth.params().configuration.at(STATE_KEY), "edited");
}

TEST_F(Vst_LoadOrderTests, WithTheOptionARefusedStateIsKept)
{
    m_configuration->setLoadPluginsOneByOne(true);
    m_plugin->refusesState = true;
    m_plugin->reportsChangeWhileLoading = true;

    VstSynthesiser& synth = addInstrument(1);
    processAll();
    m_register->instrumentPlugin("FakeInstrument", 1)->refreshConfig();
    processAll();

    EXPECT_TRUE(synth.isValid());
    EXPECT_EQ(synth.params().configuration.at(STATE_KEY), "stored");
}

//! What the Mac run reads (M1): one line per step
TEST_F(Vst_LoadOrderTests, TheTraceTimesEachStep)
{
    trace::initQueue();
    trace::setEnabled(true);
    addInstrument(1);
    processAll();
    trace::setEnabled(false);

    std::vector<std::string> lines;
    trace::drainTo([](const char* line, void* ctx) { static_cast<std::vector<std::string>*>(ctx)->push_back(line); }, &lines);
    for (const char* step : { "module", "create", "finish" }) {
        const std::string text = std::string("FakeInstrument: load step ") + step + " done in";
        EXPECT_EQ(std::count_if(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; }), 1) << step;
    }
}

//! FontDaw (FD-344 vst-state-gap): an instrument that refuses its stored state keeps it in the project, as an effect does
//! (Vst_StateGapTests), until it holds something else
TEST_F(Vst_LoadOrderTests, AnInstrumentThatRefusesItsStateKeepsTheStoredOne)
{
    m_plugin->refusesState = true;
    VstSynthesiser& synth = addInstrument(1);
    processAll();
    ASSERT_EQ(m_plugin->state, "default");

    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(synth.params().configuration.at(STATE_KEY), "stored");

    m_plugin->state = "edited";
    m_plugin->reportChange();
    processAll();
    EXPECT_EQ(synth.params().configuration.at(STATE_KEY), "edited");
}
