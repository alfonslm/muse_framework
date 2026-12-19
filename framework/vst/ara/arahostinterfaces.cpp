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
#include "arahostinterfaces.h"

#include <atomic>
#include <cmath>

#include <QMetaObject>

#include "log.h"

using namespace muse::vst::ara;

namespace {
std::atomic<size_t> s_assertCount { 0 };

void araAssertToLog(ARA::ARAAssertCategory category, const void* problematicArgument, const char* diagnosis)
{
    s_assertCount.fetch_add(1, std::memory_order_relaxed);
    LOGE() << "ARA assert, category " << static_cast<int>(category) << ", argument at " << problematicArgument
           << ": " << (diagnosis ? diagnosis : "(no diagnosis)");
}

//! The SDK wants the same address for the whole run, valid until uninitializeARA()
ARA::ARAAssertFunction s_assertFunction = &araAssertToLog;
}

ARA::ARAAssertFunction* muse::vst::ara::araAssertFunctionAddress()
{
    return &s_assertFunction;
}

size_t muse::vst::ara::araAssertCount()
{
    return s_assertCount.load(std::memory_order_relaxed);
}

// ---- AraMainThreadPoster ----

AraMainThreadPoster::AraMainThreadPoster()
    : m_context(std::make_unique<QObject>())
{
}

void AraMainThreadPoster::post(std::function<void()> fn)
{
    // A queued call with a context object is safe from any thread: the event goes to the thread the
    // context lives on (main), and is dropped if the context is gone by then.
    QMetaObject::invokeMethod(m_context.get(), std::move(fn), Qt::QueuedConnection);
}

// ---- AraContentAccessController ----

void AraContentAccessController::setMusicalTimeMap(std::shared_ptr<const muse::audio::MusicalTimeMap> map)
{
    m_map = std::move(map);
}

void AraContentAccessController::setMusicalContextHostRef(ARA::ARAMusicalContextHostRef ref)
{
    m_musicalContextHostRef = ref;
}

bool AraContentAccessController::isSupportedType(ARA::ARAContentType type) const
{
    return m_map && (type == ARA::kARAContentTypeTempoEntries || type == ARA::kARAContentTypeBarSignatures);
}

bool AraContentAccessController::isMusicalContextContentAvailable(ARA::ARAMusicalContextHostRef musicalContextHostRef,
                                                                  ARA::ARAContentType type) noexcept
{
    return musicalContextHostRef && musicalContextHostRef == m_musicalContextHostRef && isSupportedType(type);
}

ARA::ARAContentGrade AraContentAccessController::getMusicalContextContentGrade(ARA::ARAMusicalContextHostRef musicalContextHostRef,
                                                                               ARA::ARAContentType type) noexcept
{
    // SDK: "Approved" is data the user has specifically approved as fully correct, "Adjusted" data
    // the user has reviewed or edited, "Detected" automatic detection. The tempo and bar structure is
    // the user's own score, not a guess of the host: entered and edited by the user, which the SDK
    // calls the typical state in the regular studio workflow, so Adjusted. Approved is kept for content
    // a user signed off as fully correct (e.g. for a content library).
    if (isMusicalContextContentAvailable(musicalContextHostRef, type)) {
        return ARA::kARAContentGradeAdjusted;
    }
    return ARA::kARAContentGradeInitial;
}

ARA::ARAContentReaderHostRef AraContentAccessController::createMusicalContextContentReader(
    ARA::ARAMusicalContextHostRef musicalContextHostRef, ARA::ARAContentType type, const ARA::ARAContentTimeRange* range) noexcept
{
    if (!isMusicalContextContentAvailable(musicalContextHostRef, type)) {
        return nullptr;
    }

    // SDK: with a range, "all events that at least partially intersect with the range" are read, and
    // the events returned "may exceed the specified range by any amount". The map is small and a
    // tempo map needs its first entry anyway, so the range is not used: every event is returned.
    UNUSED(range);

    try {
        auto reader = std::make_unique<Reader>();
        reader->type = type;
        if (type == ARA::kARAContentTypeTempoEntries) {
            // always nudged: the SDK validator (ARAContentValidator.h) requires timePosition and
            // quarterPosition of consecutive entries to be strictly increasing, so a stop (two points
            // at one quarter position) must not reach the plug-in as it is
            for (const AraTempoEntry& e : araTempoEntries(*m_map, /*nudgeStops*/ true)) {
                ARA::ARAContentTempoEntry entry {};
                entry.timePosition = e.timePosition;
                entry.quarterPosition = e.quarterPosition;
                reader->tempoEntries.push_back(entry);
            }
        } else {
            for (const AraBarSignature& s : araBarSignatures(*m_map)) {
                ARA::ARAContentBarSignature signature {};
                signature.numerator = s.numerator;
                signature.denominator = s.denominator;
                signature.position = s.position;
                reader->barSignatures.push_back(signature);
            }
        }

        const Reader* key = reader.get();
        m_readers.emplace(key, std::move(reader));
        return reinterpret_cast<ARA::ARAContentReaderHostRef>(const_cast<Reader*>(key));
    } catch (...) {
        LOGE() << "ARA: could not create a content reader";
        return nullptr;
    }
}

bool AraContentAccessController::isAudioSourceContentAvailable(ARA::ARAAudioSourceHostRef, ARA::ARAContentType) noexcept
{
    return false;
}

ARA::ARAContentGrade AraContentAccessController::getAudioSourceContentGrade(ARA::ARAAudioSourceHostRef, ARA::ARAContentType) noexcept
{
    return ARA::kARAContentGradeInitial;
}

ARA::ARAContentReaderHostRef AraContentAccessController::createAudioSourceContentReader(ARA::ARAAudioSourceHostRef, ARA::ARAContentType,
                                                                                         const ARA::ARAContentTimeRange*) noexcept
{
    return nullptr;
}

ARA::ARAInt32 AraContentAccessController::getContentReaderEventCount(ARA::ARAContentReaderHostRef contentReaderHostRef) noexcept
{
    auto it = m_readers.find(reinterpret_cast<const Reader*>(contentReaderHostRef));
    if (it == m_readers.end()) {
        return 0;
    }
    const Reader& r = *it->second;
    return static_cast<ARA::ARAInt32>(r.type == ARA::kARAContentTypeTempoEntries ? r.tempoEntries.size() : r.barSignatures.size());
}

const void* AraContentAccessController::getContentReaderDataForEvent(ARA::ARAContentReaderHostRef contentReaderHostRef,
                                                                     ARA::ARAInt32 eventIndex) noexcept
{
    auto it = m_readers.find(reinterpret_cast<const Reader*>(contentReaderHostRef));
    if (it == m_readers.end() || eventIndex < 0) {
        return nullptr;
    }
    const Reader& r = *it->second;
    const size_t index = static_cast<size_t>(eventIndex);
    if (r.type == ARA::kARAContentTypeTempoEntries) {
        return index < r.tempoEntries.size() ? &r.tempoEntries[index] : nullptr;
    }
    return index < r.barSignatures.size() ? &r.barSignatures[index] : nullptr;
}

void AraContentAccessController::destroyContentReader(ARA::ARAContentReaderHostRef contentReaderHostRef) noexcept
{
    m_readers.erase(reinterpret_cast<const Reader*>(contentReaderHostRef));
}

// ---- AraPlaybackController ----

AraPlaybackController::AraPlaybackController(AraMainThreadPoster& poster, std::function<void(const AraPlaybackRequest&)> deliver)
    : m_poster(poster), m_deliver(std::move(deliver))
{
}

void AraPlaybackController::post(const AraPlaybackRequest& request)
{
    // Called concurrently from plug-in threads, never from render threads (SDK). On main, `deliver`
    // runs only if the controller is still alive.
    std::weak_ptr<int> alive = m_alive;
    try {
        m_poster.post([this, alive, request]() {
            if (alive.lock()) {
                m_deliver(request);
            }
        });
    } catch (...) {
        LOGE() << "ARA: could not post a playback request";
    }
}

void AraPlaybackController::requestStartPlayback() noexcept
{
    AraPlaybackRequest r;
    r.kind = AraPlaybackRequest::Kind::Start;
    post(r);
}

void AraPlaybackController::requestStopPlayback() noexcept
{
    AraPlaybackRequest r;
    r.kind = AraPlaybackRequest::Kind::Stop;
    post(r);
}

void AraPlaybackController::requestSetPlaybackPosition(ARA::ARATimePosition timePosition) noexcept
{
    if (!std::isfinite(timePosition)) {
        LOGW() << "ARA: a non-finite playback position was requested, dropped";
        return;
    }

    AraPlaybackRequest r;
    r.kind = AraPlaybackRequest::Kind::SetPosition;
    r.start = timePosition;
    post(r);
}

void AraPlaybackController::requestSetCycleRange(ARA::ARATimePosition startTime, ARA::ARATimeDuration duration) noexcept
{
    if (!std::isfinite(startTime) || !std::isfinite(duration) || duration < 0.0) {
        LOGW() << "ARA: an invalid cycle range (non-finite or negative duration) was requested, dropped";
        return;
    }

    AraPlaybackRequest r;
    r.kind = AraPlaybackRequest::Kind::SetCycleRange;
    r.start = startTime;
    r.duration = duration;
    post(r);
}

void AraPlaybackController::requestEnableCycle(bool enable) noexcept
{
    AraPlaybackRequest r;
    r.kind = AraPlaybackRequest::Kind::EnableCycle;
    r.enable = enable;
    post(r);
}

// ---- AraModelUpdateController ----

// Only called from inside AraDocumentController's notifyModelUpdates() (main); in 4a the host logs.

void AraModelUpdateController::notifyAudioSourceAnalysisProgress(ARA::ARAAudioSourceHostRef, ARA::ARAAnalysisProgressState state,
                                                                 float value) noexcept
{
    LOGI() << "ARA: audio source analysis progress, state " << static_cast<int>(state) << ", value " << value;
}

void AraModelUpdateController::notifyAudioSourceContentChanged(ARA::ARAAudioSourceHostRef, const ARA::ARAContentTimeRange* range,
                                                               ARA::ContentUpdateScopes scopeFlags) noexcept
{
    LOGI() << "ARA: audio source content changed, range " << (range ? range->start : 0.0) << "+" << (range ? range->duration : 0.0)
           << (range ? "" : " (all)") << ", scope flags " << static_cast<unsigned>(static_cast<ARA::ARAContentUpdateFlags>(scopeFlags));
}

void AraModelUpdateController::notifyAudioModificationContentChanged(ARA::ARAAudioModificationHostRef,
                                                                     const ARA::ARAContentTimeRange* range,
                                                                     ARA::ContentUpdateScopes scopeFlags) noexcept
{
    LOGI() << "ARA: audio modification content changed, range " << (range ? range->start : 0.0) << "+" << (range ? range->duration : 0.0)
           << (range ? "" : " (all)") << ", scope flags " << static_cast<unsigned>(static_cast<ARA::ARAContentUpdateFlags>(scopeFlags));
}

void AraModelUpdateController::notifyPlaybackRegionContentChanged(ARA::ARAPlaybackRegionHostRef, const ARA::ARAContentTimeRange* range,
                                                                  ARA::ContentUpdateScopes scopeFlags) noexcept
{
    LOGI() << "ARA: playback region content changed, range " << (range ? range->start : 0.0) << "+" << (range ? range->duration : 0.0)
           << (range ? "" : " (all)") << ", scope flags " << static_cast<unsigned>(static_cast<ARA::ARAContentUpdateFlags>(scopeFlags));
}

void AraModelUpdateController::notifyDocumentDataChanged() noexcept
{
    LOGI() << "ARA: document data changed";
}

// ---- AraArchivingController ----

ARA::ARASize AraArchivingController::getArchiveSize(ARA::ARAArchiveReaderHostRef) noexcept
{
    return 0;
}

bool AraArchivingController::readBytesFromArchive(ARA::ARAArchiveReaderHostRef, ARA::ARASize, ARA::ARASize, ARA::ARAByte[]) noexcept
{
    return false;
}

bool AraArchivingController::writeBytesToArchive(ARA::ARAArchiveWriterHostRef, ARA::ARASize, ARA::ARASize, const ARA::ARAByte[]) noexcept
{
    return false;
}

void AraArchivingController::notifyDocumentArchivingProgress(float) noexcept
{
}

void AraArchivingController::notifyDocumentUnarchivingProgress(float) noexcept
{
}

ARA::ARAPersistentID AraArchivingController::getDocumentArchiveID(ARA::ARAArchiveReaderHostRef) noexcept
{
    return nullptr;
}

// ---- AraAudioAccessController ----

ARA::ARAAudioReaderHostRef AraAudioAccessController::createAudioReaderForSource(ARA::ARAAudioSourceHostRef, bool) noexcept
{
    return nullptr;
}

bool AraAudioAccessController::readAudioSamples(ARA::ARAAudioReaderHostRef, ARA::ARASamplePosition, ARA::ARASampleCount,
                                                void* const[]) noexcept
{
    return false;
}

void AraAudioAccessController::destroyAudioReader(ARA::ARAAudioReaderHostRef) noexcept
{
}
