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

//! One ARA document controller per (project, ARA factory) (B2, M8). Lives on main. Holds the plug-in
//! module, so that releasing one instance cannot unload the code the controller still runs.
//! 4a graph: document <- project; one musical context <- the map; one region sequence per track that
//! holds an ARA-mode insert, with name and colour; no audio sources and no playback regions.
namespace muse::vst::ara {
class AraDocumentController
{
public:
    AraDocumentController(const AraDocumentId& documentId, const PluginModulePtr& module, const ARA::ARAFactory* factory);
    ~AraDocumentController();

    // TODO(FontDaw ARA 4a): create the controller with the host instance (the five interfaces of
    // arahostinterfaces.h), then one edit cycle: document properties, the musical context with the
    // map's snapshot, the region sequences of araTracks().
    bool create(const IAraDocumentModel& model);

    //! A new map or new tracks: one edit cycle (beginEditing, update, endEditing), coalesced to one
    //! update per main-loop turn (M10)
    void update(const IAraDocumentModel& model);

    //! Binds an instance to this controller with the playback-renderer role (editor roles come with
    //! E2). Must run before setActive, setState, getProcessContextRequirements and the GUI (SDK).
    bool bind(const PluginComponentPtr& component);

    //! An instance of this controller is released (main): when it was the last, the owner destroys the
    //! controller after it
    void unbind(const PluginComponentPtr& component);
    bool hasBoundInstances() const;

private:
    AraDocumentId m_documentId;
    PluginModulePtr m_module;
    const ARA::ARAFactory* m_factory = nullptr;

    std::unique_ptr<AraContentAccessController> m_contentAccess;
    std::unique_ptr<AraPlaybackController> m_playback;
    std::unique_ptr<AraModelUpdateController> m_modelUpdate;
    std::unique_ptr<AraArchivingController> m_archiving;
    std::unique_ptr<AraAudioAccessController> m_audioAccess;

    // TODO(FontDaw ARA 4a): the SDK's DocumentController, the musical context ref, the region
    // sequence refs by track id, and the bound instances' playback-renderer extensions
};
using AraDocumentControllerPtr = std::shared_ptr<AraDocumentController>;
}
