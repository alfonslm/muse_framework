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

#include <chrono>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "modularity/ioc.h"
#include "async/asyncable.h"
#include "audioplugins/iaudiopluginsloadguard.h"

#include "../ivstmodulesrepository.h"
#include "iaradocumentmodel.h"
#include "arabindhook.h"
#include "aradocumentcontroller.h"
#include "arahostinterfaces.h"

class QTimer;

//! The ARA host of the VST module (built only with MUSE_MODULE_VST_ARA). Sets the bind and release
//! hooks, owns the document controllers and the process-wide ARA initialisation. Main thread only.
namespace muse::vst::ara {
class AraHost : public async::Asyncable
{
    GlobalInject<IAraDocumentModel> documentModel;
    GlobalInject<IVstModulesRepository> modulesRepo;
    GlobalInject<muse::audioplugins::IAudioPluginsLoadGuard> loadGuard;

public:
    AraHost();
    ~AraHost();

    //! VSTModule::onInit: sets VstPluginInstance's bind and release hooks, subscribes to the model's
    //! channels (when a model is registered)
    void init();

    //! VSTModule::onDeinit (S5), after unloadAll() and the second releaseDeferredResources(), before the
    //! modules repository's deInit(): clears both hooks and drops pending binds (M1), destroys the
    //! remaining controllers, uninitialises ARA per factory, then lets the modules go
    void deinit();

    //! How long a bind waits for its track's document (S2); 2000 ms by default. For tests.
    void setBindTimeout(std::chrono::milliseconds timeout);

    //! For tests
    size_t controllerCount() const;
    size_t pendingBindCount() const;

private:
    //! The bind hook (M7). Plain at once: no model registered, not marked (context.araMode, S1), a copy,
    //! or canRunInAraMode() false (araplugincapability.h, S11). Otherwise documentFor(trackId), waiting
    //! for trackAnnounced() at most 2 seconds from the call (S2), then asking again: still unknown, or
    //! closed, means plain. Then the live factory from the component's IPlugInEntryPoint (S7), its API
    //! generation range checked, ARA initialised for it, the controller found or created, bind. One bind
    //! per life: a timeout or a failed bind leaves the instance plain, with a log and a trace line why.
    //! The module comes from IVstModulesRepository::pluginModule(resourceId). An insert on an aux track
    //! (isAuxTrack) is bound but logged as plain in an export copy (S4). O1: initialisation and binding
    //! run inside the scanner's load guard.
    void bindOrPlain(const AraBindContext& context, const PluginComponentPtr& component, const AraBindDone& done);

    //! The release hook (M1): cancels a pending bind for the component (its `done` is dropped), or
    //! unbinds it from its controller; destroys that controller when canBeDestroyed() (S9)
    void onRelease(const PluginComponentPtr& component);

    //! initializeARAWithConfiguration once per factory, process-wide, keyed by the factory ID string
    //! (not by Module object)
    void initialiseFactory(const ARA::ARAFactory* factory, const PluginModulePtr& module);
    void uninitialiseFactories();

    //! documentClosed: marks that document's controllers closed and destroys those with no bound
    //! instances left; the others go with their last instance (S9)
    void onDocumentClosed(const AraDocumentId& documentId);

    //! A bind waiting for its track's document. The timer is single-shot and runs the bind timeout.
    struct PendingBind {
        AraBindContext context;
        PluginComponentPtr component;
        AraBindDone done;
        std::unique_ptr<QTimer> timer;
    };

    //! Looks the document up and goes on; `timedOut` makes "not known yet" final (plain)
    void tryBind(Steinberg::Vst::IComponent* key, bool timedOut);
    //! Document known: the factory, the controller and the bind. True when bound.
    bool bindToDocument(const AraBindContext& context, const PluginComponentPtr& component, const AraDocumentId& documentId,
                        IAraDocumentModel& model);
    void onTrackAnnounced(muse::audio::TrackId trackId);
    void destroyIfPossible(const std::pair<AraDocumentId, std::string>& key);

    //! Posts the poster's functions to main; created first, so that it is destroyed last: it outlives
    //! every controller
    AraMainThreadPoster m_poster;
    std::chrono::milliseconds m_bindTimeout { 2000 };
    bool m_initialised = false;

    //! (document, factory ID) -> controller
    std::map<std::pair<AraDocumentId, std::string>, AraDocumentControllerPtr> m_controllers;
    //! factory ID -> (module that keeps the code loaded, factory)
    std::map<std::string, std::pair<PluginModulePtr, const ARA::ARAFactory*> > m_initialisedFactories;
    //! Binds waiting for their track, by component (cancelled by onRelease and deinit)
    std::map<Steinberg::Vst::IComponent*, PendingBind> m_pending;
    //! Bound component -> its controller and key in m_controllers, kept for the release
    std::map<Steinberg::Vst::IComponent*, std::pair<AraDocumentId, std::string> > m_boundTo;
};
}
