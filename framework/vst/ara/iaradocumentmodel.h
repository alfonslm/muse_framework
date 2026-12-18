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
#include <optional>
#include <string>
#include <vector>

#include "modularity/imoduleinterface.h"
#include "async/channel.h"
#include "audio/common/audiotypes.h"
#include "audio/common/musicaltimemap.h"

//! What ARA documents hold, as FontDaw's model sees them (design docs/fontdaw/design/ara-host, "Where
//! the code goes": the framework must not know the arrangement model). The app implements this
//! interface once, as a global registry that every window's playback feeds (M2); the ARA host in
//! vst/ara/ reads it, on the main thread only. When no implementation is registered (framework tests,
//! an app without the ARA side), the host makes every instance plain at once.
//! Step 4a: one document per open project (per window), one musical context, one region sequence per
//! track that holds an ARA-mode insert. Audio sources and playback regions come with 4b.
namespace muse::vst::ara {
//! Identifies an open project for the session's lifetime (not saved). TrackId is process-unique
//! (AudioContext::newTrackId), so a track belongs to at most one document.
using AraDocumentId = std::string;

//! A track that holds an ARA-mode insert: one region sequence in its document
struct AraTrackInfo {
    muse::audio::TrackId trackId = -1;
    std::string name;
    //! 0xRRGGBB; std::nullopt when the track has no colour
    std::optional<uint32_t> color;
};

//! The key of an insert's configuration map (AudioFxParams::configuration) that marks ARA mode (M6).
//! It changes only through the mixer's "ARA mode" item, which removes the insert and adds it again
//! (S10, note B of framework #58), never in place. The bind hook reads it from the engine's
//! AudioFxParams (AraBindContext::araMode), not from this model (S1 of the 4a check).
inline constexpr const char* ARA_MODE_CONFIG_KEY = "araMode";

class IAraDocumentModel : MODULE_GLOBAL_INTERFACE
{
    INTERFACE_ID(IAraDocumentModel)

public:
    virtual ~IAraDocumentModel() = default;

    //! The open document the track belongs to; std::nullopt while the track is not known on main yet
    //! (the normal case at load: see trackAnnounced()) or after its document was closed. The hook asks
    //! again after a wait and goes plain if the document has closed meanwhile (S9).
    virtual std::optional<AraDocumentId> documentFor(muse::audio::TrackId trackId) const = 0;

    //! A track of any kind (instrument, aux, audio track of the arrangement) became known on main
    virtual async::Channel<muse::audio::TrackId> trackAnnounced() const = 0;

    //! An aux track: the mixer offers no ARA mode there in 4a (S4), so an aux insert that carries the
    //! mark anyway (an edited or foreign file) is bound live, and logged at bind as plain in an export
    virtual bool isAuxTrack(muse::audio::TrackId trackId) const = 0;

    //! The document's musical map: the same map plain VST3 plug-ins are told about (M9). A new snapshot
    //! replaces the old one; it is never changed in place.
    virtual std::shared_ptr<const muse::audio::MusicalTimeMap> musicalTimeMap(const AraDocumentId& documentId) const = 0;
    virtual async::Channel<AraDocumentId> musicalTimeMapChanged() const = 0;

    //! The tracks that hold an ARA-mode insert, with name and colour (4a: region sequences)
    virtual std::vector<AraTrackInfo> araTracks(const AraDocumentId& documentId) const = 0;
    virtual async::Channel<AraDocumentId> araTracksChanged() const = 0;

    //! The plug-in's playback requests, for the player of that document's window (M2). Called on main
    //! (the host interface posts them there, S12); a request for a closed document is ignored.
    virtual void requestStartPlayback(const AraDocumentId& documentId) = 0;
    virtual void requestStopPlayback(const AraDocumentId& documentId) = 0;
    virtual void requestSetPlaybackPosition(const AraDocumentId& documentId, double timePosition) = 0;
    virtual void requestSetCycleRange(const AraDocumentId& documentId, double startTime, double duration) = 0;
    virtual void requestEnableCycle(const AraDocumentId& documentId, bool enable) = 0;

    //! The document is closed (its window's project replaced or closed, or the window itself closed).
    //! The host destroys its controllers once no bound instances are left (M8, S9).
    virtual async::Channel<AraDocumentId> documentClosed() const = 0;
};
}
