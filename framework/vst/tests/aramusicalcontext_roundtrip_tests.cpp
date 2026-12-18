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

// The musical map's round trip (design "The musical map"): each map is read back through
// AraContentAccessController and checked against the rules of the SDK's content validator, then bound
// through AraHost to ARATestPlugIn (Linux only), which validates the host's calls in its build.

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <QCoreApplication>

#include <cmath>
#include <map>
#include <memory>
#include <string>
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
#include "vst/ara/aramusicalcontext.h"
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
    std::shared_ptr<const audio::MusicalTimeMap> map;
    async::Channel<audio::TrackId> announced;
    async::Channel<AraDocumentId> mapChanged;
    async::Channel<AraDocumentId> tracksChanged;
    async::Channel<AraDocumentId> closed;
};

AraBindContext araContext(audio::TrackId trackId)
{
    AraBindContext context;
    context.resourceId = PLUGIN_ID;
    context.trackId = trackId;
    context.chainOrder = 0;
    context.araMode = true;
    return context;
}

//! ARAContentValidator.h is not included: it needs ARA_VALIDATE_API_CALLS and the SDK's
//! ARAValidationFailure(), and the SDK library of the tests is built without validation. The rules are
//! written out here, from ARA_Library/Debug/ARAContentValidator.h:
//!   tempo entries:  eventCount > 1; for each event after the first
//!                   (prev->timePosition < event->timePosition) && (prev->quarterPosition < event->quarterPosition)
//!   bar signatures: eventCount > 0; numerator > 0 and denominator > 0 of every event; for each event after
//!                   the first: prev->position < event->position, and with
//!                   barLength = prev->numerator / prev->denominator,
//!                   signatureDuration = event->position - prev->position, roundingWindow = 1/32:
//!                   (fmod(signatureDuration, barLength) < roundingWindow)
//!                   || (fmod(signatureDuration, barLength) > barLength - roundingWindow)
//! Returns "" when every rule holds, otherwise the first one that fails.
std::string tempoViolation(const std::vector<ARA::ARAContentTempoEntry>& events)
{
    if (!(events.size() > 1)) {
        return "tempo: eventCount > 1";
    }
    for (size_t i = 1; i < events.size(); ++i) {
        const auto& prev = events[i - 1];
        const auto& event = events[i];
        if (!((prev.timePosition < event.timePosition) && (prev.quarterPosition < event.quarterPosition))) {
            return "tempo: entry " + std::to_string(i) + " is not strictly after entry " + std::to_string(i - 1)
                   + " in time and in quarters";
        }
    }
    return {};
}

std::string barViolation(const std::vector<ARA::ARAContentBarSignature>& events)
{
    if (!(events.size() > 0)) {
        return "bars: eventCount > 0";
    }
    for (size_t i = 0; i < events.size(); ++i) {
        if (!(events[i].numerator > 0) || !(events[i].denominator > 0)) {
            return "bars: signature " + std::to_string(i) + " has no positive numerator and denominator";
        }
        if (i == 0) {
            continue;
        }
        const auto& prev = events[i - 1];
        const auto& event = events[i];
        if (!(prev.position < event.position)) {
            return "bars: signature " + std::to_string(i) + " is not after signature " + std::to_string(i - 1);
        }
        const double barLength = static_cast<double>(prev.numerator) / static_cast<double>(prev.denominator);
        const double signatureDuration = event.position - prev.position;
        constexpr double roundingWindow = 1.0 / 32.0;
        const double rest = std::fmod(signatureDuration, barLength);
        if (!((rest < roundingWindow) || (rest > barLength - roundingWindow))) {
            return "bars: signature " + std::to_string(i) + " is not a whole number of bars (within 1/32) after signature "
                   + std::to_string(i - 1);
        }
    }
    return {};
}

ARA::ARAMusicalContextHostRef contextRef()
{
    static int dummy = 0;
    return reinterpret_cast<ARA::ARAMusicalContextHostRef>(&dummy);
}

std::shared_ptr<const audio::MusicalTimeMap> makeMap(std::vector<audio::MusicalTimeMap::TempoPoint> tempo,
                                                     std::vector<audio::MusicalTimeMap::BarPoint> bars)
{
    auto map = std::make_shared<audio::MusicalTimeMap>();
    map->tempo = std::move(tempo);
    map->bars = std::move(bars);
    return map;
}
}

class Vst_AraMusicalMapRoundTripTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();

        m_securer = std::make_shared<TestThreadSecurer>();
        m_repo = std::make_shared<TestModulesRepository>();
        m_model = std::make_shared<FakeModel>();
        modularity::globalIoc()->registerExport<audio::IAudioThreadSecurer>(TEST_MODULE, m_securer);
        modularity::globalIoc()->registerExport<IVstModulesRepository>("vst", m_repo);

        PluginContextFactory::instance().setPluginContext(&m_hostContext);

        m_register = std::make_shared<NiceMock<audioplugins::KnownAudioPluginsRegisterMock> >();
        audioplugins::AudioPluginInfo info;
        info.meta.id = PLUGIN_ID;
        info.meta.attributes[ARA_ATTRIBUTE] = String(u"true");
        info.meta.attributes[ARA_API_GENERATIONS_ATTRIBUTE] = String(u"3-6");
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
        modularity::globalIoc()->registerExport<audioplugins::IKnownAudioPluginsRegister>(TEST_MODULE, m_register);
        modularity::globalIoc()->registerExport<IAraDocumentModel>(TEST_MODULE, m_model);
    }

    void TearDown() override
    {
        m_instances.clear();
        async::processMessages();
        VstPluginInstance::releaseDeferredResources();
        async::processMessages();

        VstPluginInstance::setAraHooks({}, {});

        modularity::globalIoc()->unregister<IAraDocumentModel>(TEST_MODULE);
        modularity::globalIoc()->unregister<audioplugins::IKnownAudioPluginsRegister>(TEST_MODULE);

        PluginContextFactory::instance().setPluginContext(nullptr);
        modularity::globalIoc()->unregister<IVstModulesRepository>("vst");
        modularity::globalIoc()->unregister<audio::IAudioThreadSecurer>(TEST_MODULE);
    }

    //! The events the host gives the plug-in for `map`, read through the content access controller
    static void readEvents(const std::shared_ptr<const audio::MusicalTimeMap>& map,
                           std::vector<ARA::ARAContentTempoEntry>& tempo,
                           std::vector<ARA::ARAContentBarSignature>& bars)
    {
        AraContentAccessController access;
        access.setMusicalContextHostRef(contextRef());
        access.setMusicalTimeMap(map);

        ARA::ARAContentReaderHostRef tempoReader
            = access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeTempoEntries, nullptr);
        ASSERT_NE(tempoReader, nullptr);
        const ARA::ARAInt32 tempoCount = access.getContentReaderEventCount(tempoReader);
        for (ARA::ARAInt32 i = 0; i < tempoCount; ++i) {
            tempo.push_back(*static_cast<const ARA::ARAContentTempoEntry*>(access.getContentReaderDataForEvent(tempoReader, i)));
        }
        access.destroyContentReader(tempoReader);

        ARA::ARAContentReaderHostRef barReader
            = access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeBarSignatures, nullptr);
        ASSERT_NE(barReader, nullptr);
        const ARA::ARAInt32 barCount = access.getContentReaderEventCount(barReader);
        for (ARA::ARAInt32 i = 0; i < barCount; ++i) {
            bars.push_back(*static_cast<const ARA::ARAContentBarSignature*>(access.getContentReaderDataForEvent(barReader, i)));
        }
        access.destroyContentReader(barReader);
    }

    //! Both halves: the readers' events keep the validator's rules, and ARATestPlugIn takes the map
    //! without raising an assert
    void checkRoundTrip(const std::shared_ptr<const audio::MusicalTimeMap>& map)
    {
        std::vector<ARA::ARAContentTempoEntry> tempo;
        std::vector<ARA::ARAContentBarSignature> bars;
        readEvents(map, tempo, bars);
        EXPECT_EQ(tempoViolation(tempo), "");
        EXPECT_EQ(barViolation(bars), "");

        // Bind with a plain map first, then send the case's map as a change: ARATestPlugIn reads (and,
        // built with ARA_VALIDATE_API_CALLS, validates) the musical context content when it is told
        // that the content changed (doUpdateMusicalContextContent), not necessarily at creation
        auto plain = std::make_shared<audio::MusicalTimeMap>();
        plain->tempo.push_back({ 0.0, 0.0, 2.0 });
        plain->bars.push_back({ 0.0, 4, 4, 0.0 });
        m_model->map = plain;
        m_model->documents[7] = "doc1";

        AraHost host;
        host.init();
        const size_t asserts = araAssertCount();

        auto instance = std::make_shared<VstPluginInstance>(PLUGIN_ID);
        instance->setAraBindContext(araContext(7));
        instance->load();
        m_instances.push_back(instance);
        async::processMessages();

        EXPECT_TRUE(instance->isLoaded());
        EXPECT_EQ(instance->araBound(), std::optional<bool>(true));
        EXPECT_EQ(host.controllerCount(), 1u);

        m_model->map = map;
        m_model->mapChanged.send(AraDocumentId("doc1"));
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::processEvents();
            async::processMessages();
        }

        for (auto& i : m_instances) {
            i->unload();
        }
        m_instances.clear();
        async::processMessages();
        VstPluginInstance::releaseDeferredResources();
        async::processMessages();
        host.deinit();

        EXPECT_EQ(araAssertCount(), asserts);
    }

    std::shared_ptr<TestThreadSecurer> m_securer;
    std::shared_ptr<TestModulesRepository> m_repo;
    std::shared_ptr<FakeModel> m_model;
    std::shared_ptr<NiceMock<audioplugins::KnownAudioPluginsRegisterMock> > m_register;
    VstHostContext m_hostContext;
    std::vector<std::shared_ptr<VstPluginInstance> > m_instances;
};

TEST_F(Vst_AraMusicalMapRoundTripTests, ConstantTempoWithASinglePoint)
{
    checkRoundTrip(makeMap({ { 0.0, 0.0, 2.0 } }, { { 0.0, 4, 4, 0.0 } }));
}

//! One quarter in 4/4: the pickup is bar 1 with the signature 1/4
TEST_F(Vst_AraMusicalMapRoundTripTests, Pickup)
{
    checkRoundTrip(makeMap({ { 0.0, 0.0, 2.0 }, { 8.0, 16.0, 2.0 } },
                           { { 0.0, 4, 4, 1.0 }, { 1.0, 4, 4, 0.0 } }));
}

//! A bar of 5 quarters in 4/4 (hidden beats): 5/4 for that bar, then 4/4 again
TEST_F(Vst_AraMusicalMapRoundTripTests, BarLengthenedByHiddenBeats)
{
    checkRoundTrip(makeMap({ { 0.0, 0.0, 2.0 }, { 8.0, 16.0, 2.0 } },
                           { { 0.0, 4, 4, 0.0 }, { 4.0, 4, 4, 5.0 }, { 9.0, 4, 4, 0.0 } }));
}

TEST_F(Vst_AraMusicalMapRoundTripTests, TimeSignatureChange)
{
    checkRoundTrip(makeMap({ { 0.0, 0.0, 2.0 }, { 8.0, 16.0, 2.0 } },
                           { { 0.0, 4, 4, 0.0 }, { 8.0, 3, 4, 0.0 } }));
}

//! A stop: two points at quarter 8, the music stands still from 4 s to 6 s. The host nudges it (the
//! validator wants strictly increasing quarters); the plain conversion does not pass the rules.
TEST_F(Vst_AraMusicalMapRoundTripTests, StopTwoPointsAtOneQuarterPosition)
{
    const auto map = makeMap({ { 0.0, 0.0, 2.0 }, { 4.0, 8.0, 2.0 }, { 6.0, 8.0, 2.0 }, { 8.0, 12.0, 2.0 } },
                             { { 0.0, 4, 4, 0.0 } });

    std::vector<ARA::ARAContentTempoEntry> plain;
    for (const AraTempoEntry& e : araTempoEntries(*map, false)) {
        ARA::ARAContentTempoEntry entry {};
        entry.timePosition = e.timePosition;
        entry.quarterPosition = e.quarterPosition;
        plain.push_back(entry);
    }
    EXPECT_NE(tempoViolation(plain), "");

    checkRoundTrip(map);
}

//! Two points at one time (a jump in position) are nudged in time, as the stop is in quarters
TEST_F(Vst_AraMusicalMapRoundTripTests, TwoPointsAtOneTime)
{
    checkRoundTrip(makeMap({ { 0.0, 0.0, 2.0 }, { 4.0, 8.0, 2.0 }, { 4.0, 12.0, 2.0 } },
                           { { 0.0, 4, 4, 0.0 } }));
}

TEST_F(Vst_AraMusicalMapRoundTripTests, TempoChangeAtTheLastPoint)
{
    checkRoundTrip(makeMap({ { 0.0, 0.0, 2.0 }, { 4.0, 8.0, 3.0 } },
                           { { 0.0, 4, 4, 0.0 } }));
}

//! Fallback: the first point is not at quarter 0, and the entry at 0 continues its tempo backwards
TEST_F(Vst_AraMusicalMapRoundTripTests, FirstPointNotAtQuarterZero)
{
    checkRoundTrip(makeMap({ { 1.0, 2.0, 2.0 }, { 3.0, 6.0, 2.0 } },
                           { { 2.0, 4, 4, 0.0 } }));
}

//! The same, where continuing backwards would give a negative time: the entry is put at time 0
TEST_F(Vst_AraMusicalMapRoundTripTests, FirstPointNotAtQuarterZeroNegativeBackwardTime)
{
    checkRoundTrip(makeMap({ { 0.25, 2.0, 2.0 }, { 3.0, 7.5, 2.0 } },
                           { { 0.0, 4, 4, 0.0 } }));
}

//! Fallback: a bar of 1/3 quarter has no exact signature up to 64, so the nearest one is used (5/64); the
//! following 4/4 then lies 1/3 quarter after it, which is within the validator's 1/32 window
TEST_F(Vst_AraMusicalMapRoundTripTests, BarLengthNotWholeAt64)
{
    checkRoundTrip(makeMap({ { 0.0, 0.0, 2.0 }, { 8.0, 16.0, 2.0 } },
                           { { 0.0, 4, 4, 1.0 / 3.0 }, { 1.0 / 3.0, 4, 4, 0.0 } }));
}

//! bps 0, unsorted points, a bar with no time signature: sanitised before the conversion
TEST_F(Vst_AraMusicalMapRoundTripTests, CarelessMap)
{
    checkRoundTrip(makeMap({ { 4.0, 8.0, 2.0 }, { 1.0, 1.0, 0.0 }, { 0.0, 0.0, 2.0 } },
                           { { 4.0, 3, 4, 0.0 }, { 0.0, 4, 4, 0.0 }, { 2.0, 0, 4, 0.0 } }));
}

//! Nothing usable at all: the fallbacks give 120 bpm in 4/4
TEST_F(Vst_AraMusicalMapRoundTripTests, EmptyMap)
{
    checkRoundTrip(makeMap({}, {}));
}
