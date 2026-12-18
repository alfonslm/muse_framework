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
#include <vector>

#include "audio/common/audiotypes.h"

#include "ARA_API/ARAInterface.h"

#include "../vsttypes.h"
#include "iaradocumentmodel.h"
#include "arahostinterfaces.h"

//! One ARA document controller per (document, ARA factory) (B2, M8). Lives on main. Holds the plug-in
//! module, so that releasing one instance cannot unload the code the controller still runs.
//! Lifetime (S9): created with the first bound instance of its factory in the document; destroyed when
//! the document is closed and no bound instance is left (so toggling ARA mode on the only insert does
//! not re-create the document; 4b and B6 need the document to outlive its instances).
//! 4a graph: document <- project; one musical context <- the map; one region sequence per track that
//! holds an ARA-mode insert, with name and colour; no audio sources and no playback regions.
namespace muse::vst::ara {
class AraDocumentController
{
public:
    //! `factory` comes from the bound component's IPlugInEntryPoint::getFactory() (S7)
    AraDocumentController(const AraDocumentId& documentId, const PluginModulePtr& module, const ARA::ARAFactory* factory);
    ~AraDocumentController();

    // TODO(FontDaw ARA 4a): create the controller with the host instance (the five interfaces of
    // arahostinterfaces.h), then one edit cycle: document properties, the musical context with the
    // map's snapshot, the region sequences of araTracks(). Starts the notifyModelUpdates() timer (S6).
    bool create(const IAraDocumentModel& model);

    //! A new map or new tracks: one edit cycle (beginEditing, update, endEditing), coalesced to one
    //! update per main-loop turn (M10)
    void update(const IAraDocumentModel& model);

    //! SDK: must be called periodically whenever not editing; model update callbacks arrive only inside
    //! it (S6). A main-thread timer per controller, never inside an edit cycle.
    void notifyModelUpdates();

    //! Binds a component with all three roles, playback renderer, editor renderer and editor view (S5;
    //! worklist B4), so an editor opened from the instance shows its ARA UI; no selection calls yet.
    //! Must run before setActive, setState, getProcessContextRequirements and the GUI (SDK).
    bool bind(const PluginComponentPtr& component);

    //! The component is about to be terminated (the release hook, main; M1)
    void unbind(const PluginComponentPtr& component);
    bool hasBoundInstances() const;

    void setDocumentClosed();
    //! Closed and no bound instance left: the owner destroys it (S9)
    bool canBeDestroyed() const;

private:
    AraDocumentId m_documentId;
    PluginModulePtr m_module;
    const ARA::ARAFactory* m_factory = nullptr;
    bool m_documentClosed = false;

    std::unique_ptr<AraContentAccessController> m_contentAccess;
    std::unique_ptr<AraPlaybackController> m_playback;
    std::unique_ptr<AraModelUpdateController> m_modelUpdate;
    std::unique_ptr<AraArchivingController> m_archiving;
    std::unique_ptr<AraAudioAccessController> m_audioAccess;

    // TODO(FontDaw ARA 4a): the SDK's DocumentController, the musical context ref, the region
    // sequence refs by track id, the bound components with their plug-in extension instances, the
    // notifyModelUpdates() timer
};
using AraDocumentControllerPtr = std::shared_ptr<AraDocumentController>;
}
