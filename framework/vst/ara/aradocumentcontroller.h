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

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QTimer;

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
    //! `poster` is owned by the ARA host and outlives the controller; `module` may be null in tests
    AraDocumentController(const AraDocumentId& documentId, const PluginModulePtr& module, const ARA::ARAFactory* factory,
                          AraMainThreadPoster& poster);
    ~AraDocumentController();

    //! Creates the SDK's document controller with the host instance (the five interfaces of
    //! arahostinterfaces.h), then one edit cycle: the musical context with the map's snapshot (set on
    //! the content access controller first, so the plug-in can read it at once) and one region
    //! sequence per araTracks() entry. Starts the notifyModelUpdates() timer (S6). `model` must outlive
    //! the controller. False (logged) when the factory fails to create the controller.
    bool create(const IAraDocumentModel& model);

    //! A new map or new tracks: one edit cycle (beginEditing, update, endEditing), coalesced to one
    //! update per main-loop turn (M10): the flush is posted through the poster once, however many
    //! updates come before it runs
    void update(const IAraDocumentModel& model);

    //! The flush that update() posts; public for tests. Does nothing when nothing is pending.
    void flushPendingUpdate();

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
    //! One region sequence of the document. Its address is the host ref.
    struct Sequence {
        ARA::ARARegionSequenceRef ref = nullptr;
        std::string name;
        std::optional<uint32_t> color;
        int orderIndex = 0;
    };

    void createSequence(const AraTrackInfo& track, int orderIndex);
    void updateSequence(Sequence& sequence, const AraTrackInfo& track, int orderIndex);
    void destroyAllGraphObjects();

    AraDocumentId m_documentId;
    PluginModulePtr m_module;
    const ARA::ARAFactory* m_factory = nullptr;
    AraMainThreadPoster& m_poster;
    bool m_documentClosed = false;

    const IAraDocumentModel* m_model = nullptr;

    std::unique_ptr<AraContentAccessController> m_contentAccess;
    std::unique_ptr<AraPlaybackController> m_playback;
    std::unique_ptr<AraModelUpdateController> m_modelUpdate;
    std::unique_ptr<AraArchivingController> m_archiving;
    std::unique_ptr<AraAudioAccessController> m_audioAccess;

    //! The SDK's wrapper and the instance it was created from; the host instance must stay valid until
    //! the controller is destroyed
    std::unique_ptr<ARA::Host::DocumentControllerHostInstance> m_hostInstance;
    std::unique_ptr<ARA::Host::DocumentController> m_controller;

    ARA::ARAMusicalContextRef m_musicalContext = nullptr;
    //! Its address is the musical context's host ref
    int m_musicalContextToken = 0;
    std::shared_ptr<const muse::audio::MusicalTimeMap> m_map;
    std::map<muse::audio::TrackId, std::unique_ptr<Sequence> > m_sequences;

    //! The bound components (not owned) with their plug-in extension instances
    std::map<Steinberg::Vst::IComponent*, const ARA::ARAPlugInExtensionInstance*> m_bound;

    std::unique_ptr<QTimer> m_notifyTimer;
    bool m_editing = false;
    bool m_dirty = false;
    bool m_flushPending = false;
    //! Posted flushes hold it weakly: they do nothing once the controller is gone
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
using AraDocumentControllerPtr = std::shared_ptr<AraDocumentController>;
}
