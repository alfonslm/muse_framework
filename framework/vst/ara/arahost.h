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
#include <string>
#include <utility>

#include "modularity/ioc.h"
#include "async/asyncable.h"

#include "iaradocumentmodel.h"
#include "arabindhook.h"
#include "aradocumentcontroller.h"

//! The ARA host of the VST module (built only with MUSE_MODULE_VST_ARA). Sets the bind hook, owns the
//! document controllers and the process-wide ARA initialisation. Main thread only.
namespace muse::vst::ara {
class AraHost : public async::Asyncable
{
    GlobalInject<IAraDocumentModel> documentModel;

public:
    //! VSTModule::onInit: sets VstPluginInstance's bind hook, subscribes to the model's channels
    void init();

    //! VSTModule::onDeinit (S5), after unloadAll() and the second releaseDeferredResources(), before
    //! the modules repository's deInit(): destroy the remaining controllers, uninitialise ARA per
    //! factory, then let the modules go
    void deinit();

private:
    //! The hook (M7): plain at once for master effects, copies, non-ARA plug-ins (looked up in the
    //! register by id; the API generation range checked, #604) and unmarked inserts; otherwise find
    //! the document, waiting at most 2 seconds for trackAnnounced(), then bind. One bind per life: a
    //! timeout or a failed bind leaves the instance plain, with a log and a trace line why.
    void bindOrPlain(const AraBindContext& context, const PluginModulePtr& module, const PluginComponentPtr& component,
                     const AraBindDone& done);

    //! initializeARAWithConfiguration once per factory, process-wide, keyed by the factory ID string
    //! (not by Module object); O1: inside the scanner's load guard
    const ARA::ARAFactory* initialiseFactory(const PluginModulePtr& module);
    void uninitialiseFactories();

    AraDocumentControllerPtr controllerFor(const AraDocumentId& documentId, const PluginModulePtr& module,
                                           const ARA::ARAFactory* factory);

    //! At project close (documentClosing): destroy that project's controllers that have no bound
    //! instances left; one with instances alive stays until its last instance is released
    void onDocumentClosing(const AraDocumentId& documentId);

    //! (document, factory ID) -> controller
    std::map<std::pair<AraDocumentId, std::string>, AraDocumentControllerPtr> m_controllers;
    //! factory ID -> (module that keeps the code loaded, factory)
    std::map<std::string, std::pair<PluginModulePtr, const ARA::ARAFactory*> > m_initialisedFactories;
};
}
