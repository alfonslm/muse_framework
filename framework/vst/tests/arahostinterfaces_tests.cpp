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

#include <cmath>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

#include "vst/ara/arahostinterfaces.h"

using namespace muse::audio;
using namespace muse::vst::ara;

namespace {
std::shared_ptr<const MusicalTimeMap> makeMap(bool withThreeFour = true)
{
    auto map = std::make_shared<MusicalTimeMap>();
    map->tempo = { { 0.0, 0.0, 2.0 }, { 4.0, 8.0, 3.0 } };
    map->bars.push_back({ 0.0, 4, 4, 0.0 });
    if (withThreeFour) {
        map->bars.push_back({ 8.0, 3, 4, 0.0 });
    }
    return map;
}

ARA::ARAMusicalContextHostRef contextRef()
{
    static int dummy = 0;
    return reinterpret_cast<ARA::ARAMusicalContextHostRef>(&dummy);
}

void ensureApp()
{
    if (!QCoreApplication::instance()) {
        static int argc = 1;
        static char arg0[] = "muse_vst_tests";
        static char* argv[] = { arg0, nullptr };
        static QCoreApplication app(argc, argv);
    }
}
}

class Vst_AraHostInterfacesTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        m_access.setMusicalContextHostRef(contextRef());
        m_access.setMusicalTimeMap(makeMap());
    }

    AraContentAccessController m_access;
};

TEST_F(Vst_AraHostInterfacesTests, ContentAvailabilityAndGrade)
{
    EXPECT_TRUE(m_access.isMusicalContextContentAvailable(contextRef(), ARA::kARAContentTypeTempoEntries));
    EXPECT_TRUE(m_access.isMusicalContextContentAvailable(contextRef(), ARA::kARAContentTypeBarSignatures));
    EXPECT_EQ(m_access.getMusicalContextContentGrade(contextRef(), ARA::kARAContentTypeTempoEntries), ARA::kARAContentGradeAdjusted);
    EXPECT_EQ(m_access.getMusicalContextContentGrade(contextRef(), ARA::kARAContentTypeBarSignatures), ARA::kARAContentGradeAdjusted);

    EXPECT_FALSE(m_access.isMusicalContextContentAvailable(contextRef(), ARA::kARAContentTypeNotes));
    EXPECT_EQ(m_access.getMusicalContextContentGrade(contextRef(), ARA::kARAContentTypeNotes), ARA::kARAContentGradeInitial);
    EXPECT_EQ(m_access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeNotes, nullptr), nullptr);
}

TEST_F(Vst_AraHostInterfacesTests, NothingAvailableWithoutMap)
{
    AraContentAccessController access;
    access.setMusicalContextHostRef(contextRef());
    EXPECT_FALSE(access.isMusicalContextContentAvailable(contextRef(), ARA::kARAContentTypeTempoEntries));
    EXPECT_EQ(access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeTempoEntries, nullptr), nullptr);
}

TEST_F(Vst_AraHostInterfacesTests, TempoReaderMatchesConversion)
{
    const std::vector<AraTempoEntry> expected = araTempoEntries(*makeMap());
    ASSERT_GE(expected.size(), 2u);

    ARA::ARAContentReaderHostRef reader = m_access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeTempoEntries, nullptr);
    ASSERT_NE(reader, nullptr);
    ASSERT_EQ(m_access.getContentReaderEventCount(reader), static_cast<ARA::ARAInt32>(expected.size()));
    for (size_t i = 0; i < expected.size(); ++i) {
        const auto* e = static_cast<const ARA::ARAContentTempoEntry*>(m_access.getContentReaderDataForEvent(reader, static_cast<ARA::ARAInt32>(i)));
        ASSERT_NE(e, nullptr);
        EXPECT_EQ(e->timePosition, expected[i].timePosition);
        EXPECT_EQ(e->quarterPosition, expected[i].quarterPosition);
    }
    m_access.destroyContentReader(reader);
}

TEST_F(Vst_AraHostInterfacesTests, BarSignatureReaderMatchesConversion)
{
    const std::vector<AraBarSignature> expected = araBarSignatures(*makeMap());
    ASSERT_GE(expected.size(), 2u);

    ARA::ARAContentReaderHostRef reader = m_access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeBarSignatures, nullptr);
    ASSERT_NE(reader, nullptr);
    ASSERT_EQ(m_access.getContentReaderEventCount(reader), static_cast<ARA::ARAInt32>(expected.size()));
    for (size_t i = 0; i < expected.size(); ++i) {
        const auto* s = static_cast<const ARA::ARAContentBarSignature*>(m_access.getContentReaderDataForEvent(reader, static_cast<ARA::ARAInt32>(i)));
        ASSERT_NE(s, nullptr);
        EXPECT_EQ(s->numerator, expected[i].numerator);
        EXPECT_EQ(s->denominator, expected[i].denominator);
        EXPECT_EQ(s->position, expected[i].position);
    }
    m_access.destroyContentReader(reader);
}

TEST_F(Vst_AraHostInterfacesTests, UnknownContextIsNotAvailable)
{
    static int other = 0;
    auto otherRef = reinterpret_cast<ARA::ARAMusicalContextHostRef>(&other);
    EXPECT_FALSE(m_access.isMusicalContextContentAvailable(otherRef, ARA::kARAContentTypeTempoEntries));
    EXPECT_EQ(m_access.getMusicalContextContentGrade(otherRef, ARA::kARAContentTypeTempoEntries), ARA::kARAContentGradeInitial);
    EXPECT_EQ(m_access.createMusicalContextContentReader(otherRef, ARA::kARAContentTypeTempoEntries, nullptr), nullptr);
}

TEST_F(Vst_AraHostInterfacesTests, ReaderKeepsItsSnapshot)
{
    const std::vector<AraTempoEntry> expected = araTempoEntries(*makeMap());
    ARA::ARAContentReaderHostRef reader = m_access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeTempoEntries, nullptr);
    ASSERT_NE(reader, nullptr);

    auto other = std::make_shared<MusicalTimeMap>();
    other->tempo = { { 0.0, 0.0, 1.0 } };
    other->bars.push_back({ 0.0, 2, 4, 0.0 });
    m_access.setMusicalTimeMap(other);

    ASSERT_EQ(m_access.getContentReaderEventCount(reader), static_cast<ARA::ARAInt32>(expected.size()));
    for (size_t i = 0; i < expected.size(); ++i) {
        const auto* e = static_cast<const ARA::ARAContentTempoEntry*>(m_access.getContentReaderDataForEvent(reader, static_cast<ARA::ARAInt32>(i)));
        ASSERT_NE(e, nullptr);
        EXPECT_EQ(e->timePosition, expected[i].timePosition);
        EXPECT_EQ(e->quarterPosition, expected[i].quarterPosition);
    }
    m_access.destroyContentReader(reader);
}

TEST_F(Vst_AraHostInterfacesTests, OutOfRangeIndexAndDestroy)
{
    ARA::ARAContentReaderHostRef reader = m_access.createMusicalContextContentReader(contextRef(), ARA::kARAContentTypeTempoEntries, nullptr);
    ASSERT_NE(reader, nullptr);
    const ARA::ARAInt32 count = m_access.getContentReaderEventCount(reader);
    EXPECT_EQ(m_access.getContentReaderDataForEvent(reader, -1), nullptr);
    EXPECT_EQ(m_access.getContentReaderDataForEvent(reader, count), nullptr);
    EXPECT_NE(m_access.getContentReaderDataForEvent(reader, count - 1), nullptr);

    m_access.destroyContentReader(reader);
    // A destroyed reader is unknown
    EXPECT_EQ(m_access.getContentReaderEventCount(reader), 0);
    EXPECT_EQ(m_access.getContentReaderDataForEvent(reader, 0), nullptr);
}

TEST_F(Vst_AraHostInterfacesTests, AudioSourceContentUnavailable)
{
    EXPECT_FALSE(m_access.isAudioSourceContentAvailable(nullptr, ARA::kARAContentTypeNotes));
    EXPECT_EQ(m_access.getAudioSourceContentGrade(nullptr, ARA::kARAContentTypeNotes), ARA::kARAContentGradeInitial);
    EXPECT_EQ(m_access.createAudioSourceContentReader(nullptr, ARA::kARAContentTypeNotes, nullptr), nullptr);
}

TEST_F(Vst_AraHostInterfacesTests, PlaybackRequestFromThreadIsDeliveredOnMain)
{
    AraMainThreadPoster poster;
    const std::thread::id mainId = std::this_thread::get_id();

    std::vector<AraPlaybackRequest> delivered;
    bool onMain = true;
    AraPlaybackController controller(poster, [&](const AraPlaybackRequest& r) {
        onMain = onMain && std::this_thread::get_id() == mainId;
        delivered.push_back(r);
    });

    std::thread t([&controller]() {
        controller.requestStartPlayback();
        controller.requestSetPlaybackPosition(12.5);
        controller.requestSetCycleRange(2.0, 3.0);
        controller.requestEnableCycle(true);
        controller.requestStopPlayback();
    });
    t.join();

    EXPECT_TRUE(delivered.empty());
    QCoreApplication::processEvents();

    ASSERT_EQ(delivered.size(), 5u);
    EXPECT_TRUE(onMain);
    EXPECT_EQ(delivered[0].kind, AraPlaybackRequest::Kind::Start);
    EXPECT_EQ(delivered[1].kind, AraPlaybackRequest::Kind::SetPosition);
    EXPECT_EQ(delivered[1].start, 12.5);
    EXPECT_EQ(delivered[2].kind, AraPlaybackRequest::Kind::SetCycleRange);
    EXPECT_EQ(delivered[2].start, 2.0);
    EXPECT_EQ(delivered[2].duration, 3.0);
    EXPECT_EQ(delivered[3].kind, AraPlaybackRequest::Kind::EnableCycle);
    EXPECT_TRUE(delivered[3].enable);
    EXPECT_EQ(delivered[4].kind, AraPlaybackRequest::Kind::Stop);
}

TEST_F(Vst_AraHostInterfacesTests, NonFinitePlaybackValuesAreDropped)
{
    AraMainThreadPoster poster;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    std::vector<AraPlaybackRequest> delivered;
    AraPlaybackController controller(poster, [&](const AraPlaybackRequest& r) {
        delivered.push_back(r);
    });

    controller.requestSetPlaybackPosition(nan);
    controller.requestSetPlaybackPosition(inf);
    controller.requestSetPlaybackPosition(-inf);
    controller.requestSetCycleRange(nan, 1.0);
    controller.requestSetCycleRange(1.0, inf);
    controller.requestSetCycleRange(1.0, -1.0);
    QCoreApplication::processEvents();
    EXPECT_TRUE(delivered.empty());

    controller.requestSetPlaybackPosition(4.5);
    controller.requestSetCycleRange(1.0, 0.0);
    QCoreApplication::processEvents();

    ASSERT_EQ(delivered.size(), 2u);
    EXPECT_EQ(delivered[0].kind, AraPlaybackRequest::Kind::SetPosition);
    EXPECT_EQ(delivered[0].start, 4.5);
    EXPECT_EQ(delivered[1].kind, AraPlaybackRequest::Kind::SetCycleRange);
}

TEST_F(Vst_AraHostInterfacesTests, PlaybackRequestAfterControllerDestroyedIsDropped)
{
    AraMainThreadPoster poster;
    int count = 0;
    {
        AraPlaybackController controller(poster, [&](const AraPlaybackRequest&) {
            ++count;
        });
        controller.requestStartPlayback();
    }
    QCoreApplication::processEvents();
    EXPECT_EQ(count, 0);
}

TEST_F(Vst_AraHostInterfacesTests, ArchivingFailsCleanly)
{
    AraArchivingController archiving;
    ARA::ARAByte buffer[4] = {};
    EXPECT_EQ(archiving.getArchiveSize(nullptr), 0u);
    EXPECT_FALSE(archiving.readBytesFromArchive(nullptr, 0, 4, buffer));
    EXPECT_FALSE(archiving.writeBytesToArchive(nullptr, 0, 4, buffer));
    archiving.notifyDocumentArchivingProgress(0.5f);
    archiving.notifyDocumentUnarchivingProgress(0.5f);
    EXPECT_EQ(archiving.getDocumentArchiveID(nullptr), nullptr);
}

TEST_F(Vst_AraHostInterfacesTests, AudioAccessFailsCleanly)
{
    AraAudioAccessController audio;
    EXPECT_EQ(audio.createAudioReaderForSource(nullptr, false), nullptr);
    float samples[4] = {};
    void* buffers[1] = { samples };
    EXPECT_FALSE(audio.readAudioSamples(nullptr, 0, 4, buffers));
    audio.destroyAudioReader(nullptr);
}

TEST_F(Vst_AraHostInterfacesTests, ModelUpdatesOnlyLog)
{
    AraModelUpdateController updates;
    const ARA::ARAContentTimeRange range { 1.0, 2.0 };
    updates.notifyAudioSourceAnalysisProgress(nullptr, ARA::kARAAnalysisProgressUpdated, 0.5f);
    updates.notifyAudioSourceContentChanged(nullptr, &range, ARA::ContentUpdateScopes::timelineIsAffected());
    updates.notifyAudioModificationContentChanged(nullptr, nullptr, ARA::ContentUpdateScopes::everythingIsAffected());
    updates.notifyPlaybackRegionContentChanged(nullptr, &range, ARA::ContentUpdateScopes::notesAreAffected());
    updates.notifyDocumentDataChanged();
}

TEST_F(Vst_AraHostInterfacesTests, AssertFunctionAddress)
{
    ARA::ARAAssertFunction* address = araAssertFunctionAddress();
    ASSERT_NE(address, nullptr);
    EXPECT_EQ(address, araAssertFunctionAddress());
    ASSERT_NE(*address, nullptr);
    int argument = 0;
    (*address)(ARA::kARAAssertInvalidArgument, &argument, "test diagnosis");
    (*address)(ARA::kARAAssertUnspecified, nullptr, nullptr);
}
