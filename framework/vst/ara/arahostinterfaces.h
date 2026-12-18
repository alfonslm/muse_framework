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

//! The host interfaces a document controller is given (B1; design "Host interfaces"). Plug-ins may
//! call the content readers from their own threads: they read only an immutable snapshot of the map
//! and share no lock with the driver thread (B8, M5).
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

//! Start, stop, locate and cycle requests from the plug-in, forwarded to the player
class AraPlaybackController : public ARA::Host::PlaybackControllerInterface
{
    // TODO(FontDaw ARA 4a): requestStartPlayback, requestStopPlayback, requestSetPlaybackPosition,
    // requestSetCycleRange, requestEnableCycle; posted to main, then to the player.
};

//! Progress and "content changed": to the log in 4a, to the UI later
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
