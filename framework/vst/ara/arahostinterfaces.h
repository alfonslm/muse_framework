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
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include <QObject>

#include "audio/common/musicaltimemap.h"

#include "aramusicalcontext.h"

#include "ARA_Library/Dispatch/ARAHostDispatch.h"

//! The host interfaces a document controller is given (B1; design "Host interfaces"). Threads (S12,
//! SDK): content access only from inside the host's create, update or endEditing calls (main); model
//! updates only from inside notifyModelUpdates() (main); archiving only during store and restore;
//! playback requests from any non-render thread; audio readers (4b) from any non-realtime thread. So
//! nothing here runs on the driver thread, and no lock or allocation reaches it (B8, M5). Readers keep
//! the immutable snapshot of the map they were created on.
namespace muse::vst::ara {
//! Posts a function to the main thread from any thread, also from a plug-in thread the framework
//! never registered. It holds a plain QObject that lives on the main thread, so it must be created
//! there; a queued QMetaObject::invokeMethod on it is safe from any thread. Not async::Async: its
//! queues are created for each calling thread and never freed. The ARA host owns one poster and it
//! outlives every controller that uses it (step 5 wires it). Functions still queued when the poster is
//! destroyed are dropped (Qt removes the pending events of a destroyed QObject).
class AraMainThreadPoster
{
public:
    AraMainThreadPoster();

    void post(std::function<void()> fn);

private:
    std::unique_ptr<QObject> m_context;
};

//! kARAContentTypeTempoEntries and kARAContentTypeBarSignatures of the document's one musical
//! context, from the snapshot the ARA layer holds (aramusicalcontext.h). Later: key signatures and
//! chords from the score (D4).
class AraContentAccessController : public ARA::Host::ContentAccessControllerInterface
{
public:
    //! Main thread only, inside an edit cycle (the controller of step 3). Readers created before keep
    //! their own snapshot.
    void setMusicalTimeMap(std::shared_ptr<const muse::audio::MusicalTimeMap> map);

    //! The ref the controller passed when it created the document's one musical context. Any other
    //! ref is answered with "not available".
    void setMusicalContextHostRef(ARA::ARAMusicalContextHostRef ref);

    bool isMusicalContextContentAvailable(ARA::ARAMusicalContextHostRef musicalContextHostRef, ARA::ARAContentType type) noexcept override;
    ARA::ARAContentGrade getMusicalContextContentGrade(ARA::ARAMusicalContextHostRef musicalContextHostRef,
                                                       ARA::ARAContentType type) noexcept override;
    ARA::ARAContentReaderHostRef createMusicalContextContentReader(ARA::ARAMusicalContextHostRef musicalContextHostRef,
                                                                   ARA::ARAContentType type,
                                                                   const ARA::ARAContentTimeRange* range) noexcept override;

    //! No audio source content in 4a
    bool isAudioSourceContentAvailable(ARA::ARAAudioSourceHostRef audioSourceHostRef, ARA::ARAContentType type) noexcept override;
    ARA::ARAContentGrade getAudioSourceContentGrade(ARA::ARAAudioSourceHostRef audioSourceHostRef, ARA::ARAContentType type) noexcept override;
    ARA::ARAContentReaderHostRef createAudioSourceContentReader(ARA::ARAAudioSourceHostRef audioSourceHostRef, ARA::ARAContentType type,
                                                                const ARA::ARAContentTimeRange* range) noexcept override;

    ARA::ARAInt32 getContentReaderEventCount(ARA::ARAContentReaderHostRef contentReaderHostRef) noexcept override;
    const void* getContentReaderDataForEvent(ARA::ARAContentReaderHostRef contentReaderHostRef, ARA::ARAInt32 eventIndex) noexcept override;
    void destroyContentReader(ARA::ARAContentReaderHostRef contentReaderHostRef) noexcept override;

private:
    //! The converted events, computed once when the reader is created
    struct Reader {
        ARA::ARAContentType type = ARA::kARAContentTypeTempoEntries;
        std::vector<ARA::ARAContentTempoEntry> tempoEntries;
        std::vector<ARA::ARAContentBarSignature> barSignatures;
    };

    bool isSupportedType(ARA::ARAContentType type) const;

    std::shared_ptr<const muse::audio::MusicalTimeMap> m_map;
    ARA::ARAMusicalContextHostRef m_musicalContextHostRef = nullptr;
    std::map<const Reader*, std::unique_ptr<Reader> > m_readers;
};

//! One request of the plug-in to the host's player
struct AraPlaybackRequest {
    enum class Kind {
        Start,
        Stop,
        SetPosition,     // `start`: seconds
        SetCycleRange,   // `start` and `duration`: seconds
        EnableCycle      // `enable`
    };

    Kind kind = Kind::Start;
    double start = 0.0;
    double duration = 0.0;
    bool enable = false;
};

//! Start, stop, locate and cycle requests from the plug-in, for the player of the document's window
//! (IAraDocumentModel::request..., M2). SDK: called concurrently, but not from render threads; a
//! plug-in thread the framework never registered is possible (S12). Each call is posted to main
//! through the poster, where `deliver` runs only if the controller still exists (an alive token that
//! the posted function holds weakly). Step 3 connects `deliver` to IAraDocumentModel::request...(
//! documentId, ...).
class AraPlaybackController : public ARA::Host::PlaybackControllerInterface
{
public:
    AraPlaybackController(AraMainThreadPoster& poster, std::function<void(const AraPlaybackRequest&)> deliver);

    void requestStartPlayback() noexcept override;
    void requestStopPlayback() noexcept override;
    void requestSetPlaybackPosition(ARA::ARATimePosition timePosition) noexcept override;
    void requestSetCycleRange(ARA::ARATimePosition startTime, ARA::ARATimeDuration duration) noexcept override;
    void requestEnableCycle(bool enable) noexcept override;

private:
    void post(const AraPlaybackRequest& request);

    AraMainThreadPoster& m_poster;
    std::function<void(const AraPlaybackRequest&)> m_deliver;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};

//! Progress and "content changed": to the log in 4a, to the UI later. SDK: called only from inside
//! the host's notifyModelUpdates(), which AraDocumentController calls periodically (S6). In 4a the
//! plug-in reports and the host only logs.
class AraModelUpdateController : public ARA::Host::ModelUpdateControllerInterface
{
public:
    void notifyAudioSourceAnalysisProgress(ARA::ARAAudioSourceHostRef audioSourceHostRef, ARA::ARAAnalysisProgressState state,
                                           float value) noexcept override;
    void notifyAudioSourceContentChanged(ARA::ARAAudioSourceHostRef audioSourceHostRef, const ARA::ARAContentTimeRange* range,
                                         ARA::ContentUpdateScopes scopeFlags) noexcept override;
    void notifyAudioModificationContentChanged(ARA::ARAAudioModificationHostRef audioModificationHostRef,
                                               const ARA::ARAContentTimeRange* range,
                                               ARA::ContentUpdateScopes scopeFlags) noexcept override;
    void notifyPlaybackRegionContentChanged(ARA::ARAPlaybackRegionHostRef playbackRegionHostRef, const ARA::ARAContentTimeRange* range,
                                            ARA::ContentUpdateScopes scopeFlags) noexcept override;
    void notifyDocumentDataChanged() noexcept override;
};

//! Fails cleanly until B6 (ARA-side state does not survive a save before that)
class AraArchivingController : public ARA::Host::ArchivingControllerInterface
{
public:
    ARA::ARASize getArchiveSize(ARA::ARAArchiveReaderHostRef archiveReaderHostRef) noexcept override;
    bool readBytesFromArchive(ARA::ARAArchiveReaderHostRef archiveReaderHostRef, ARA::ARASize position, ARA::ARASize length,
                              ARA::ARAByte buffer[]) noexcept override;
    bool writeBytesToArchive(ARA::ARAArchiveWriterHostRef archiveWriterHostRef, ARA::ARASize position, ARA::ARASize length,
                             const ARA::ARAByte buffer[]) noexcept override;
    void notifyDocumentArchivingProgress(float value) noexcept override;
    void notifyDocumentUnarchivingProgress(float value) noexcept override;
    ARA::ARAPersistentID getDocumentArchiveID(ARA::ARAArchiveReaderHostRef archiveReaderHostRef) noexcept override;
};

//! Fails cleanly until 4b (no audio sources in 4a)
class AraAudioAccessController : public ARA::Host::AudioAccessControllerInterface
{
public:
    ARA::ARAAudioReaderHostRef createAudioReaderForSource(ARA::ARAAudioSourceHostRef audioSourceHostRef,
                                                          bool use64BitSamples) noexcept override;
    bool readAudioSamples(ARA::ARAAudioReaderHostRef audioReaderHostRef, ARA::ARASamplePosition samplePosition,
                          ARA::ARASampleCount samplesPerChannel, void* const buffers[]) noexcept override;
    void destroyAudioReader(ARA::ARAAudioReaderHostRef audioReaderHostRef) noexcept override;
};

//! O3: the address the host gives as ARAInterfaceConfiguration::assertFunctionAddress. It points to a
//! static function pointer, valid for the whole run, whose function writes a LOGE line with the
//! category, the address of the problematic argument and the diagnosis (the SDK passes no file or line).
ARA::ARAAssertFunction* araAssertFunctionAddress();

//! How many times the assert function has been called in this process (for tests: ARATestPlugIn's
//! validation must raise none)
size_t araAssertCount();
}
