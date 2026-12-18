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
#include "async/notification.h"
#include "audio/common/audiotypes.h"
#include "audio/common/musicaltimemap.h"

//! What an ARA document holds, as FontDaw's model sees it (design docs/fontdaw/design/ara-host,
//! "Where the code goes": the framework must not know the arrangement model). The app implements
//! this interface and registers it; the ARA host in vst/ara/ only reads it, on the main thread.
//! Step 4a: one document per open project, one musical context, one region sequence per track that
//! holds an ARA-mode insert. Audio sources and playback regions come with 4b.
namespace muse::vst::ara {
//! Identifies an open project for the lifetime of the session (not saved)
using AraDocumentId = std::string;

//! An effect insert as the hook asks about it (M7)
struct AraInsertInfo {
    AraDocumentId documentId;
    //! The insert's configuration says "ARA mode" (key ARA_MODE_CONFIG_KEY). The ARA capability itself
    //! is looked up in the known-plug-ins register by id, never read from the insert's saved meta (#604).
    bool araMode = false;
};

//! A track that holds an ARA-mode insert: one region sequence in the document
struct AraTrackInfo {
    muse::audio::TrackId trackId = -1;
    std::string name;
    //! 0xRRGGBB; std::nullopt when the track has no colour
    std::optional<uint32_t> color;
};

//! The key of an insert's configuration map (AudioFxParams::configuration) that marks ARA mode (M6).
//! It changes only through the mixer's "ARA mode" item, which removes the insert and adds it again
//! (S10, note B of framework #58), never in place.
inline constexpr const char* ARA_MODE_CONFIG_KEY = "araMode";

class IAraDocumentModel : MODULE_GLOBAL_INTERFACE
{
    INTERFACE_ID(IAraDocumentModel)

public:
    virtual ~IAraDocumentModel() = default;

    //! Which open project the track belongs to and whether this insert is marked for ARA mode.
    //! std::nullopt: the track is not known (yet) on the main thread; see trackAnnounced().
    virtual std::optional<AraInsertInfo> insertFor(muse::audio::TrackId trackId, muse::audio::AudioFxChainOrder chainOrder,
                                                   const muse::audio::AudioResourceId& resourceId) const = 0;

    //! A track became known on the main thread (the hook waits for this, at most 2 seconds; M7, S2)
    virtual async::Channel<muse::audio::TrackId> trackAnnounced() const = 0;

    //! The document's musical map: the same map plain VST3 plug-ins are told about (M9). A new
    //! snapshot replaces the old one; it is never changed in place.
    virtual std::shared_ptr<const muse::audio::MusicalTimeMap> musicalTimeMap(const AraDocumentId& documentId) const = 0;
    virtual async::Channel<AraDocumentId> musicalTimeMapChanged() const = 0;

    //! The tracks that hold an ARA-mode insert, with name and colour (4a: region sequences)
    virtual std::vector<AraTrackInfo> araTracks(const AraDocumentId& documentId) const = 0;
    virtual async::Channel<AraDocumentId> araTracksChanged() const = 0;

    //! The project is being closed: the host destroys its document (M8), independent of Playback::deinit()
    virtual async::Channel<AraDocumentId> documentClosing() const = 0;
};
}
