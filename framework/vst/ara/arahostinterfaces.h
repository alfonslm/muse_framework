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

#include <memory>

#include "audio/common/musicaltimemap.h"

#include "ARA_Library/Dispatch/ARAHostDispatch.h"

//! The host interfaces a document controller is given (B1; design "Host interfaces"). Threads (S12,
//! SDK): content access only from inside the host's create, update or endEditing calls (main); model
//! updates only from inside notifyModelUpdates() (main); archiving only during store and restore;
//! playback requests from any non-render thread; audio readers (4b) from any non-realtime thread. So
//! nothing here runs on the driver thread, and no lock or allocation reaches it (B8, M5). Readers keep
//! the immutable snapshot of the map they were created on.
namespace muse::vst::ara {
//! kARAContentTypeTempoEntries and kARAContentTypeBarSignatures of the document's one musical
//! context, from the snapshot the ARA layer holds (aramusicalcontext.h). Later: key signatures and
//! chords from the score (D4).
class AraContentAccessController : public ARA::Host::ContentAccessControllerInterface
{
public:
    // TODO(FontDaw ARA 4a): isMusicalContextContentAvailable, getMusicalContextContentGrade,
    // createMusicalContextContentReader, getContentReaderEventCount, getContentReaderDataForEvent,
    // destroyContentReader; audio source content is unavailable in 4a. A reader keeps its own
    // shared_ptr to the snapshot it was created on.
    void setMusicalTimeMap(std::shared_ptr<const muse::audio::MusicalTimeMap> map);
};

//! Start, stop, locate and cycle requests from the plug-in, for the player of the document's window
//! (IAraDocumentModel::request..., M2). SDK: called concurrently, but not from render threads; a
//! plug-in thread the framework never registered is possible (S12).
class AraPlaybackController : public ARA::Host::PlaybackControllerInterface
{
    // TODO(FontDaw ARA 4a): requestStartPlayback, requestStopPlayback, requestSetPlaybackPosition,
    // requestSetCycleRange, requestEnableCycle. Each is posted to main with QMetaObject::invokeMethod
    // (Qt::QueuedConnection) on a QObject that lives on main, which is safe from any thread; not
    // async::Async, whose per-thread queues are created for each calling thread and never freed. It is
    // guarded against the controller being destroyed before delivery (a weak reference checked on
    // main); then IAraDocumentModel::request...(documentId, ...).
};

//! Progress and "content changed": to the log in 4a, to the UI later. SDK: called only from inside
//! the host's notifyModelUpdates(), which AraDocumentController calls periodically (S6).
class AraModelUpdateController : public ARA::Host::ModelUpdateControllerInterface
{
    // TODO(FontDaw ARA 4a): notifyAudioSourceAnalysisProgress, notifyAudioSourceContentChanged,
    // notifyAudioModificationContentChanged, notifyPlaybackRegionContentChanged,
    // notifyDocumentDataChanged (2.3); each a log line, and a trace line with MUSE_VST_TRACE=1.
};

//! Fails cleanly until B6 (ARA-side state does not survive a save before that)
class AraArchivingController : public ARA::Host::ArchivingControllerInterface
{
    // TODO(FontDaw ARA 4a): empty implementation that fails cleanly (no archive reader or writer)
};

//! Fails cleanly until 4b (no audio sources in 4a)
class AraAudioAccessController : public ARA::Host::AudioAccessControllerInterface
{
    // TODO(FontDaw ARA 4a): empty implementation that fails cleanly
};

//! O3: the SDK's assert callback becomes a log line
void installAraAssertHandler();
}
