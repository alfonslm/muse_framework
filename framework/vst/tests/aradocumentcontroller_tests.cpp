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

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>

#include <memory>
#include <string>
#include <vector>

#include "vst/ara/aradocumentcontroller.h"

using namespace muse::audio;
using namespace muse::vst::ara;

namespace {
void ensureApp()
{
    if (!QCoreApplication::instance()) {
        static int argc = 1;
        static char arg0[] = "muse_vst_tests";
        static char* argv[] = { arg0, nullptr };
        static QCoreApplication app(argc, argv);
    }
}

std::shared_ptr<const MusicalTimeMap> makeMap(double secondTempo = 3.0)
{
    auto map = std::make_shared<MusicalTimeMap>();
    map->tempo = { { 0.0, 0.0, 2.0 }, { 4.0, 8.0, secondTempo } };
    map->bars.push_back({ 0.0, 4, 4, 0.0 });
    return map;
}

//! Answers from members
class FakeModel : public IAraDocumentModel
{
public:
    std::optional<AraDocumentId> documentFor(TrackId) const override { return std::nullopt; }
    muse::async::Channel<TrackId> trackAnnounced() const override { return {}; }
    bool isAuxTrack(TrackId) const override { return false; }

    std::shared_ptr<const MusicalTimeMap> musicalTimeMap(const AraDocumentId&) const override { return map; }
    muse::async::Channel<AraDocumentId> musicalTimeMapChanged() const override { return {}; }

    std::vector<AraTrackInfo> araTracks(const AraDocumentId&) const override { return tracks; }
    muse::async::Channel<AraDocumentId> araTracksChanged() const override { return {}; }

    void requestStartPlayback(const AraDocumentId&) override { ++startRequests; }
    void requestStopPlayback(const AraDocumentId&) override {}
    void requestSetPlaybackPosition(const AraDocumentId&, double) override {}
    void requestSetCycleRange(const AraDocumentId&, double, double) override {}
    void requestEnableCycle(const AraDocumentId&, bool) override {}

    muse::async::Channel<AraDocumentId> documentClosed() const override { return {}; }

    std::shared_ptr<const MusicalTimeMap> map = makeMap();
    std::vector<AraTrackInfo> tracks;
    int startRequests = 0;
};

AraTrackInfo track(TrackId id, const std::string& name, std::optional<uint32_t> color = std::nullopt)
{
    AraTrackInfo info;
    info.trackId = id;
    info.name = name;
    info.color = color;
    return info;
}

//! A plug-in's document controller as the test sees it: it records every call in order. There is one
//! at a time (the factory function has no user data).
class FakePlugIn
{
public:
    FakePlugIn()
    {
        s_current = this;

        m_interface.structSize = sizeof(ARA::ARADocumentControllerInterface);
        m_interface.destroyDocumentController = &destroyDocumentController;
        m_interface.beginEditing = &beginEditing;
        m_interface.endEditing = &endEditing;
        m_interface.notifyModelUpdates = &notifyModelUpdates;
        m_interface.updateDocumentProperties = &updateDocumentProperties;
        m_interface.createMusicalContext = &createMusicalContext;
        m_interface.updateMusicalContextProperties = &updateMusicalContextProperties;
        m_interface.updateMusicalContextContent = &updateMusicalContextContent;
        m_interface.destroyMusicalContext = &destroyMusicalContext;
        m_interface.createRegionSequence = &createRegionSequence;
        m_interface.updateRegionSequenceProperties = &updateRegionSequenceProperties;
        m_interface.destroyRegionSequence = &destroyRegionSequence;

        m_instance.structSize = sizeof(ARA::ARADocumentControllerInstance);
        m_instance.documentControllerRef = reinterpret_cast<ARA::ARADocumentControllerRef>(this);
        m_instance.documentControllerInterface = &m_interface;

        m_factory.structSize = ARA_IMPLEMENTED_STRUCT_SIZE(ARAFactory, createDocumentControllerWithDocument);
        m_factory.createDocumentControllerWithDocument = &createDocumentControllerWithDocument;
    }

    ~FakePlugIn()
    {
        s_current = nullptr;
    }

    const ARA::ARAFactory* factory() const { return &m_factory; }

    //! The calls in order, as short strings
    std::vector<std::string> log;
    bool failToCreate = false;
    bool editing = false;
    bool notifiedWhileEditing = false;
    int notifyCount = 0;
    int createCalls = 0;

    const ARA::ARADocumentControllerHostInstance* hostInstance = nullptr;
    std::string documentName;
    ARA::ARAMusicalContextHostRef contextHostRef = nullptr;
    //! Whether the map could be read from inside createMusicalContext
    bool mapReadableAtCreate = false;

    //! Counts the entries of `log` that start with `prefix`
    int count(const std::string& prefix) const
    {
        int n = 0;
        for (const std::string& entry : log) {
            if (entry.rfind(prefix, 0) == 0) {
                ++n;
            }
        }
        return n;
    }

    int indexOf(const std::string& entry, int from = 0) const
    {
        for (size_t i = from; i < log.size(); ++i) {
            if (log[i] == entry) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void clearLog() { log.clear(); }

    //! The log without the timer's notifyModelUpdates calls, which come whenever 50 ms have passed
    std::vector<std::string> edits() const
    {
        std::vector<std::string> result;
        for (const std::string& entry : log) {
            if (entry != "notifyModelUpdates") {
                result.push_back(entry);
            }
        }
        return result;
    }

private:
    static FakePlugIn* self(ARA::ARADocumentControllerRef ref) { return reinterpret_cast<FakePlugIn*>(ref); }

    static std::string colorString(const ARA::ARAColor* color)
    {
        if (!color) {
            return "none";
        }
        return std::to_string(static_cast<int>(color->r * 255.0f + 0.5f)) + "," + std::to_string(static_cast<int>(color->g * 255.0f + 0.5f))
               + "," + std::to_string(static_cast<int>(color->b * 255.0f + 0.5f));
    }

    static const ARA::ARADocumentControllerInstance* ARA_CALL createDocumentControllerWithDocument(
        const ARA::ARADocumentControllerHostInstance* hostInstance, const ARA::ARADocumentProperties* properties)
    {
        FakePlugIn* fake = s_current;
        ++fake->createCalls;
        if (fake->failToCreate) {
            return nullptr;
        }
        fake->hostInstance = hostInstance;
        fake->documentName = properties->name ? properties->name : "";
        fake->log.push_back("createDocumentController");
        return &fake->m_instance;
    }

    static void ARA_CALL destroyDocumentController(ARA::ARADocumentControllerRef ref)
    {
        self(ref)->log.push_back("destroyDocumentController");
    }

    static void ARA_CALL beginEditing(ARA::ARADocumentControllerRef ref)
    {
        self(ref)->editing = true;
        self(ref)->log.push_back("begin");
    }

    static void ARA_CALL endEditing(ARA::ARADocumentControllerRef ref)
    {
        self(ref)->editing = false;
        self(ref)->log.push_back("end");
    }

    static void ARA_CALL notifyModelUpdates(ARA::ARADocumentControllerRef ref)
    {
        FakePlugIn* fake = self(ref);
        if (fake->editing) {
            fake->notifiedWhileEditing = true;
        }
        ++fake->notifyCount;
        fake->log.push_back("notifyModelUpdates");
    }

    static void ARA_CALL updateDocumentProperties(ARA::ARADocumentControllerRef ref, const ARA::ARADocumentProperties*)
    {
        self(ref)->log.push_back("updateDocumentProperties");
    }

    static ARA::ARAMusicalContextRef ARA_CALL createMusicalContext(ARA::ARADocumentControllerRef ref, ARA::ARAMusicalContextHostRef hostRef,
                                                                   const ARA::ARAMusicalContextProperties* properties)
    {
        FakePlugIn* fake = self(ref);
        fake->contextHostRef = hostRef;
        const auto* access = fake->hostInstance->contentAccessControllerInterface;
        fake->mapReadableAtCreate = access->isMusicalContextContentAvailable(fake->hostInstance->contentAccessControllerHostRef, hostRef,
                                                                             ARA::kARAContentTypeTempoEntries) != ARA::kARAFalse;
        fake->log.push_back(std::string("createMusicalContext ") + (properties->name ? properties->name : ""));
        return reinterpret_cast<ARA::ARAMusicalContextRef>(&fake->m_contextToken);
    }

    static void ARA_CALL updateMusicalContextProperties(ARA::ARADocumentControllerRef ref, ARA::ARAMusicalContextRef,
                                                        const ARA::ARAMusicalContextProperties*)
    {
        self(ref)->log.push_back("updateMusicalContextProperties");
    }

    static void ARA_CALL updateMusicalContextContent(ARA::ARADocumentControllerRef ref, ARA::ARAMusicalContextRef,
                                                     const ARA::ARAContentTimeRange* range, ARA::ARAContentUpdateFlags flags)
    {
        // the whole timeline, nothing else: only the timing scope is affected
        const bool timelineOnly = range == nullptr && !(flags & ARA::kARAContentUpdateTimingScopeRemainsUnchanged)
                                  && (flags & ARA::kARAContentUpdateSignalScopeRemainsUnchanged)
                                  && (flags & ARA::kARAContentUpdateNoteScopeRemainsUnchanged);
        self(ref)->log.push_back(std::string("updateMusicalContextContent") + (timelineOnly ? " timeline" : " other"));
    }

    static void ARA_CALL destroyMusicalContext(ARA::ARADocumentControllerRef ref, ARA::ARAMusicalContextRef)
    {
        self(ref)->log.push_back("destroyMusicalContext");
    }

    static ARA::ARARegionSequenceRef ARA_CALL createRegionSequence(ARA::ARADocumentControllerRef ref, ARA::ARARegionSequenceHostRef hostRef,
                                                                   const ARA::ARARegionSequenceProperties* properties)
    {
        FakePlugIn* fake = self(ref);
        fake->log.push_back(std::string("createRegionSequence ") + properties->name + " " + colorString(properties->color)
                            + " order " + std::to_string(properties->orderIndex));
        // the plug-in's ref: the host ref's address is as good as any
        return reinterpret_cast<ARA::ARARegionSequenceRef>(hostRef);
    }

    static void ARA_CALL updateRegionSequenceProperties(ARA::ARADocumentControllerRef ref, ARA::ARARegionSequenceRef,
                                                        const ARA::ARARegionSequenceProperties* properties)
    {
        self(ref)->log.push_back(std::string("updateRegionSequenceProperties ") + properties->name + " " + colorString(properties->color));
    }

    static void ARA_CALL destroyRegionSequence(ARA::ARADocumentControllerRef ref, ARA::ARARegionSequenceRef)
    {
        self(ref)->log.push_back("destroyRegionSequence");
    }

    static inline FakePlugIn* s_current = nullptr;

    int m_contextToken = 0;
    ARA::ARADocumentControllerInterface m_interface {};
    ARA::ARADocumentControllerInstance m_instance {};
    ARA::ARAFactory m_factory {};
};
}

class Vst_AraDocumentControllerTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        m_poster = std::make_unique<AraMainThreadPoster>();
        m_model.tracks = { track(1, "Violin", 0xFF8000), track(2, "Cello") };
    }

    void TearDown() override
    {
        m_controller.reset();
        QCoreApplication::processEvents();
    }

    void makeController()
    {
        m_controller = std::make_unique<AraDocumentController>("doc1", nullptr, m_plugIn.factory(), *m_poster);
        ASSERT_TRUE(m_controller->create(m_model));
    }

    //! Lets the main loop run for `ms` milliseconds
    static void spin(int ms)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
    }

    FakeModel m_model;
    std::unique_ptr<AraMainThreadPoster> m_poster;
    FakePlugIn m_plugIn;
    std::unique_ptr<AraDocumentController> m_controller;
};

TEST_F(Vst_AraDocumentControllerTests, CreateBuildsTheGraphInOneEditCycle)
{
    makeController();

    const std::vector<std::string> expected = {
        "createDocumentController",
        "begin",
        "createMusicalContext FontDaw musical map",
        "createRegionSequence Violin 255,128,0 order 0",
        "createRegionSequence Cello none order 1",
        "end",
    };
    EXPECT_EQ(m_plugIn.edits(), expected);
    EXPECT_EQ(m_plugIn.documentName, "FontDaw doc1");
}

TEST_F(Vst_AraDocumentControllerTests, CreateFailsWhenThePlugInReturnsNothing)
{
    m_plugIn.failToCreate = true;
    m_controller = std::make_unique<AraDocumentController>("doc1", nullptr, m_plugIn.factory(), *m_poster);
    EXPECT_FALSE(m_controller->create(m_model));
    EXPECT_EQ(m_plugIn.count("begin"), 0);
    // nothing to destroy, and no timer: no calls into the plug-in
    m_controller.reset();
    spin(120);
    EXPECT_TRUE(m_plugIn.log.empty());
}

TEST_F(Vst_AraDocumentControllerTests, ThePlugInCanReadTheMapAtOnce)
{
    makeController();
    EXPECT_TRUE(m_plugIn.mapReadableAtCreate);

    // through the host instance the plug-in was given
    const ARA::ARADocumentControllerHostInstance* host = m_plugIn.hostInstance;
    ASSERT_NE(host, nullptr);
    const auto* access = host->contentAccessControllerInterface;
    ASSERT_NE(access, nullptr);

    ARA::ARAContentReaderHostRef reader = access->createMusicalContextContentReader(host->contentAccessControllerHostRef,
                                                                                    m_plugIn.contextHostRef,
                                                                                    ARA::kARAContentTypeTempoEntries, nullptr);
    ASSERT_NE(reader, nullptr);
    EXPECT_EQ(access->getContentReaderEventCount(host->contentAccessControllerHostRef, reader),
              static_cast<ARA::ARAInt32>(araTempoEntries(*m_model.map).size()));
    access->destroyContentReader(host->contentAccessControllerHostRef, reader);
}

TEST_F(Vst_AraDocumentControllerTests, TheHostInstanceHasAllFiveInterfaces)
{
    makeController();
    const ARA::ARADocumentControllerHostInstance* host = m_plugIn.hostInstance;
    ASSERT_NE(host, nullptr);
    EXPECT_NE(host->audioAccessControllerInterface, nullptr);
    EXPECT_NE(host->archivingControllerInterface, nullptr);
    EXPECT_NE(host->contentAccessControllerInterface, nullptr);
    EXPECT_NE(host->modelUpdateControllerInterface, nullptr);
    EXPECT_NE(host->playbackControllerInterface, nullptr);
}

TEST_F(Vst_AraDocumentControllerTests, PlaybackRequestsReachTheModelOnMain)
{
    makeController();
    const ARA::ARADocumentControllerHostInstance* host = m_plugIn.hostInstance;
    host->playbackControllerInterface->requestStartPlayback(host->playbackControllerHostRef);
    EXPECT_EQ(m_model.startRequests, 0);
    spin(20);
    EXPECT_EQ(m_model.startRequests, 1);
}

TEST_F(Vst_AraDocumentControllerTests, UpdateCreatesRenamesAndRemovesInOneCycle)
{
    makeController();
    m_plugIn.clearLog();

    // Violin renamed, Cello gone, Viola new
    m_model.tracks = { track(1, "Violin I", 0xFF8000), track(3, "Viola", 0x000080) };
    m_controller->update(m_model);
    EXPECT_TRUE(m_plugIn.edits().empty());   // nothing before the main loop turns
    spin(20);

    const std::vector<std::string> expected = {
        "begin",
        "updateRegionSequenceProperties Violin I 255,128,0",
        "createRegionSequence Viola 0,0,128 order 1",
        "destroyRegionSequence",
        "end",
    };
    EXPECT_EQ(m_plugIn.edits(), expected);
}

TEST_F(Vst_AraDocumentControllerTests, UpdateWithoutChangesTouchesNothingButTheCycle)
{
    makeController();
    m_plugIn.clearLog();

    m_controller->update(m_model);
    spin(20);
    EXPECT_EQ(m_plugIn.edits(), (std::vector<std::string> { "begin", "end" }));
}

TEST_F(Vst_AraDocumentControllerTests, ColourChangeUpdatesTheSequence)
{
    makeController();
    m_plugIn.clearLog();

    m_model.tracks = { track(1, "Violin", 0x00FF00), track(2, "Cello", 0x0000FF) };
    m_controller->update(m_model);
    spin(20);
    EXPECT_EQ(m_plugIn.count("updateRegionSequenceProperties"), 2);
    EXPECT_GE(m_plugIn.indexOf("updateRegionSequenceProperties Violin 0,255,0"), 0);
    EXPECT_GE(m_plugIn.indexOf("updateRegionSequenceProperties Cello 0,0,255"), 0);
}

TEST_F(Vst_AraDocumentControllerTests, TwoUpdatesBeforeTheLoopTurnsGiveOneCycle)
{
    makeController();
    m_plugIn.clearLog();

    m_model.tracks.push_back(track(3, "Viola"));
    m_controller->update(m_model);
    m_model.tracks.push_back(track(4, "Bass"));
    m_controller->update(m_model);
    spin(20);

    EXPECT_EQ(m_plugIn.count("begin"), 1);
    EXPECT_EQ(m_plugIn.count("end"), 1);
    EXPECT_EQ(m_plugIn.count("createRegionSequence"), 2);

    // and a later update is a cycle of its own
    m_plugIn.clearLog();
    m_model.tracks.pop_back();
    m_controller->update(m_model);
    spin(20);
    EXPECT_EQ(m_plugIn.count("begin"), 1);
    EXPECT_EQ(m_plugIn.count("destroyRegionSequence"), 1);
}

TEST_F(Vst_AraDocumentControllerTests, ANewMapUpdatesTheMusicalContextContent)
{
    makeController();
    m_plugIn.clearLog();

    m_model.map = makeMap(4.0);
    m_controller->update(m_model);
    spin(20);

    const int begin = m_plugIn.indexOf("begin");
    const int content = m_plugIn.indexOf("updateMusicalContextContent timeline");
    const int end = m_plugIn.indexOf("end");
    ASSERT_GE(begin, 0);
    ASSERT_GE(content, 0);
    EXPECT_LT(begin, content);
    EXPECT_LT(content, end);

    // and the plug-in reads the new snapshot
    const ARA::ARADocumentControllerHostInstance* host = m_plugIn.hostInstance;
    ARA::ARAContentReaderHostRef reader = host->contentAccessControllerInterface->createMusicalContextContentReader(
        host->contentAccessControllerHostRef, m_plugIn.contextHostRef, ARA::kARAContentTypeTempoEntries, nullptr);
    ASSERT_NE(reader, nullptr);
    const std::vector<AraTempoEntry> expected = araTempoEntries(*m_model.map);
    ASSERT_EQ(host->contentAccessControllerInterface->getContentReaderEventCount(host->contentAccessControllerHostRef, reader),
              static_cast<ARA::ARAInt32>(expected.size()));
    const auto* last = static_cast<const ARA::ARAContentTempoEntry*>(
        host->contentAccessControllerInterface->getContentReaderDataForEvent(host->contentAccessControllerHostRef, reader,
                                                                             static_cast<ARA::ARAInt32>(expected.size() - 1)));
    ASSERT_NE(last, nullptr);
    EXPECT_EQ(last->timePosition, expected.back().timePosition);
    host->contentAccessControllerInterface->destroyContentReader(host->contentAccessControllerHostRef, reader);
}

TEST_F(Vst_AraDocumentControllerTests, TheSameMapIsNoContentUpdate)
{
    makeController();
    m_plugIn.clearLog();

    m_model.tracks.push_back(track(3, "Viola"));
    m_controller->update(m_model);
    spin(20);
    EXPECT_EQ(m_plugIn.count("updateMusicalContextContent"), 0);
}

TEST_F(Vst_AraDocumentControllerTests, TheTimerCallsNotifyModelUpdatesOutsideEditCycles)
{
    makeController();
    EXPECT_EQ(m_plugIn.notifyCount, 0);

    spin(250);
    EXPECT_GE(m_plugIn.notifyCount, 1);

    // updates in between: still never inside a cycle
    for (int i = 0; i < 5; ++i) {
        m_model.tracks.push_back(track(10 + i, "T" + std::to_string(i)));
        m_controller->update(m_model);
        spin(30);
    }
    EXPECT_FALSE(m_plugIn.notifiedWhileEditing);

    // in the log, a notify is never between a begin and its end
    bool inside = false;
    for (const std::string& entry : m_plugIn.log) {
        if (entry == "begin") {
            inside = true;
        } else if (entry == "end") {
            inside = false;
        } else if (entry == "notifyModelUpdates") {
            EXPECT_FALSE(inside);
        }
    }
}

TEST_F(Vst_AraDocumentControllerTests, DestructionRemovesTheGraphBeforeTheController)
{
    makeController();
    m_plugIn.clearLog();

    m_controller.reset();

    const std::vector<std::string> expected = {
        "begin",
        "destroyRegionSequence",
        "destroyRegionSequence",
        "destroyMusicalContext",
        "end",
        "destroyDocumentController",
    };
    EXPECT_EQ(m_plugIn.edits(), expected);

    // the timer is gone with it
    m_plugIn.clearLog();
    spin(120);
    EXPECT_TRUE(m_plugIn.log.empty());
}

TEST_F(Vst_AraDocumentControllerTests, AFlushAfterDestructionDoesNothing)
{
    makeController();
    m_model.tracks.push_back(track(3, "Viola"));
    m_controller->update(m_model);
    m_controller.reset();
    m_plugIn.clearLog();

    spin(30);   // the posted flush runs now, and finds nobody
    EXPECT_TRUE(m_plugIn.log.empty());
}

TEST_F(Vst_AraDocumentControllerTests, ClosedWithoutBoundInstancesCanBeDestroyed)
{
    makeController();
    EXPECT_FALSE(m_controller->hasBoundInstances());
    EXPECT_FALSE(m_controller->canBeDestroyed());

    m_controller->setDocumentClosed();
    EXPECT_TRUE(m_controller->canBeDestroyed());
}

TEST_F(Vst_AraDocumentControllerTests, BindFailsWithoutAComponent)
{
    makeController();
    EXPECT_FALSE(m_controller->bind(nullptr));
    EXPECT_FALSE(m_controller->hasBoundInstances());
}
