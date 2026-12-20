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

#include "arahost.h"

#include <algorithm>
#include <vector>

#include <QObject>
#include <QTimer>

#include "ARA_API/ARAVST3.h"

#include "../internal/vstplugininstance.h"
#include "../internal/vsttrace.h"
#include "araplugincapability.h"

#include "log.h"

using namespace muse::vst;
using namespace muse::vst::ara;

namespace {
//! Brackets one in-process load in the scanner's load guard (O1)
class LoadGuardScope
{
public:
    LoadGuardScope(const std::shared_ptr<muse::audioplugins::IAudioPluginsLoadGuard>& guard, const muse::audio::AudioResourceId& id)
        : m_guard(guard), m_id(id)
    {
        if (m_guard) {
            m_guard->beginLoad(m_id);
        }
    }

    ~LoadGuardScope()
    {
        if (m_guard) {
            m_guard->endLoad(m_id);
        }
    }

private:
    std::shared_ptr<muse::audioplugins::IAudioPluginsLoadGuard> m_guard;
    muse::audio::AudioResourceId m_id;
};

}

bool muse::vst::ara::araFactoryIdUsable(const ARA::ARAFactory* factory)
{
    return factory && factory->factoryID && factory->factoryID[0] != '\0';
}

AraHost::AraHost() = default;

AraHost::~AraHost()
{
    deinit();
}

void AraHost::setBindTimeout(std::chrono::milliseconds timeout)
{
    m_bindTimeout = timeout;
}

size_t AraHost::controllerCount() const
{
    return m_controllers.size();
}

size_t AraHost::pendingBindCount() const
{
    return m_pending.size();
}

void AraHost::init()
{
    m_initialised = true;

    VstPluginInstance::setAraHooks(
        [this](const AraBindContext& context, const PluginComponentPtr& component, const AraBindDone& done) {
        bindOrPlain(context, component, done);
    },
        [this](const PluginComponentPtr& component) {
        onRelease(component);
    });

    std::shared_ptr<IAraDocumentModel> model = documentModel();
    if (!model) {
        LOGI() << "ARA host: no document model, every instance plain";
        return;
    }

    model->trackAnnounced().onReceive(this, [this](muse::audio::TrackId trackId) {
        onTrackAnnounced(trackId);
    });

    auto updateDocument = [this](const AraDocumentId& documentId) {
        std::shared_ptr<IAraDocumentModel> m = documentModel();
        if (!m) {
            return;
        }
        for (auto& [key, controller] : m_controllers) {
            if (key.first == documentId) {
                controller->update(*m);
            }
        }
    };
    model->musicalTimeMapChanged().onReceive(this, updateDocument);
    model->araTracksChanged().onReceive(this, updateDocument);

    model->documentClosed().onReceive(this, [this](const AraDocumentId& documentId) {
        onDocumentClosed(documentId);
    });

    LOGI() << "ARA host: ready";
}

void AraHost::deinit()
{
    if (!m_initialised) {
        return;
    }
    m_initialised = false;

    // S5: no new binds and no releases reach the host from here on
    VstPluginInstance::setAraHooks({}, {});
    async_disconnectAll();

    // pending binds: timers stopped, `done` never called
    for (auto& [key, pending] : m_pending) {
        if (pending.timer) {
            pending.timer->stop();
        }
    }
    m_pending.clear();

    m_boundTo.clear();
    m_controllers.clear();

    uninitialiseFactories();
}

void AraHost::bindOrPlain(const AraBindContext& context, const PluginComponentPtr& component, const AraBindDone& done)
{
    auto plain = [&](const char* why) {
        if (trace::isEnabled()) {
            trace::log("ARA host: %s plain (%s)", context.resourceId.c_str(), why);
        }
        done(false);
    };

    std::shared_ptr<IAraDocumentModel> model = documentModel();
    if (!model) {
        plain("no document model");
        return;
    }

    if (!component) {
        plain("no component");
        return;
    }

    if (!canRunInAraMode(context.resourceId)) {
        plain("canRunInAraMode is false");
        return;
    }

    Steinberg::Vst::IComponent* key = component.get();
    if (m_pending.count(key) != 0 || m_boundTo.count(key) != 0) {
        LOGW() << "ARA host: a bind for this component exists already, resource " << context.resourceId;
        plain("bind exists already");
        return;
    }

    PendingBind pending;
    pending.context = context;
    pending.component = component;
    pending.done = done;
    m_pending.emplace(key, std::move(pending));

    // Known at once: no timer
    if (model->documentFor(context.trackId)) {
        tryBind(key, false);
        return;
    }

    auto timer = std::make_unique<QTimer>();
    timer->setSingleShot(true);
    QObject::connect(timer.get(), &QTimer::timeout, timer.get(), [this, key]() {
        tryBind(key, true);
    });
    timer->start(static_cast<int>(m_bindTimeout.count()));
    m_pending.at(key).timer = std::move(timer);

    if (trace::isEnabled()) {
        trace::log("ARA host: %s waits for track %d", context.resourceId.c_str(), static_cast<int>(context.trackId));
    }
}

void AraHost::onTrackAnnounced(muse::audio::TrackId trackId)
{
    std::vector<Steinberg::Vst::IComponent*> keys;
    for (const auto& [key, pending] : m_pending) {
        if (pending.context.trackId == trackId) {
            keys.push_back(key);
        }
    }

    for (Steinberg::Vst::IComponent* key : keys) {
        tryBind(key, false);
    }
}

void AraHost::tryBind(Steinberg::Vst::IComponent* key, bool timedOut)
{
    auto it = m_pending.find(key);
    if (it == m_pending.end()) {
        return;
    }

    std::shared_ptr<IAraDocumentModel> model = documentModel();
    std::optional<AraDocumentId> documentId;
    if (model) {
        documentId = model->documentFor(it->second.context.trackId);
    }

    if (!documentId && !timedOut) {
        return;
    }

    // Decided: take the bind out of the map. Its timer is deleted later, as this call may run inside it.
    PendingBind pending = std::move(it->second);
    m_pending.erase(it);
    if (pending.timer) {
        pending.timer->stop();
        pending.timer.release()->deleteLater();
    }

    const AraBindContext& context = pending.context;
    bool bound = false;
    if (documentId) {
        bound = bindToDocument(context, pending.component, *documentId, *model);
    } else {
        LOGW() << "ARA host: track " << context.trackId << " was not announced in time (or its document closed), resource "
               << context.resourceId << ": plain";
        if (trace::isEnabled()) {
            trace::log("ARA host: %s plain (track %d not announced in time)", context.resourceId.c_str(),
                       static_cast<int>(context.trackId));
        }
    }

    pending.done(bound);
}

bool AraHost::bindToDocument(const AraBindContext& context, const PluginComponentPtr& component, const AraDocumentId& documentId,
                             IAraDocumentModel& model)
{
    auto fail = [&](const char* why) {
        if (trace::isEnabled()) {
            trace::log("ARA host: %s plain (%s)", context.resourceId.c_str(), why);
        }
        return false;
    };

    // S7: the live factory of the component
    Steinberg::FUnknownPtr<ARA::IPlugInEntryPoint> entryPoint(component.get());
    const ARA::ARAFactory* factory = entryPoint.getInterface() ? entryPoint->getFactory() : nullptr;
    if (!factory) {
        LOGW() << "ARA host: the component of " << context.resourceId << " has no ARA factory: plain";
        return fail("no ARA factory");
    }

    const int lowest = std::max<int>(factory->lowestSupportedApiGeneration, HOST_LOWEST_ARA_API_GENERATION);
    const int highest = std::min<int>(factory->highestSupportedApiGeneration, HOST_HIGHEST_ARA_API_GENERATION);
    if (lowest > highest) {
        LOGW() << "ARA host: no common ARA API generation with " << context.resourceId << " (plug-in "
               << factory->lowestSupportedApiGeneration << "-" << factory->highestSupportedApiGeneration << "): plain";
        return fail("no common API generation");
    }

    // A factory without an ID is not bound: checked before ARA is initialised for it
    if (!araFactoryIdUsable(factory)) {
        LOGW() << "ARA host: the ARA factory of " << context.resourceId << " has a null or empty factory ID: plain";
        return fail("factory ID null or empty");
    }

    PluginModulePtr module = modulesRepo() ? modulesRepo()->pluginModule(context.resourceId) : nullptr;

    // O1: initialisation, controller creation and bind run inside the load guard
    LoadGuardScope guard(loadGuard(), context.resourceId);

    initialiseFactory(factory, module);

    const ControllerKey controllerKey { documentId, factory };
    AraDocumentControllerPtr controller;
    auto cit = m_controllers.find(controllerKey);
    if (cit != m_controllers.end()) {
        controller = cit->second;
    } else {
        controller = std::make_shared<AraDocumentController>(documentId, module, factory, m_poster);
        if (!controller->create(model)) {
            LOGW() << "ARA host: the document controller could not be created for " << context.resourceId << ": plain";
            return fail("controller creation failed");
        }
        m_controllers[controllerKey] = controller;
    }

    if (!controller->bind(component)) {
        // A controller made for this bind stays: the document is open and the next instance uses it
        LOGW() << "ARA host: binding " << context.resourceId << " failed: plain";
        return fail("bind failed");
    }

    m_boundTo[component.get()] = controllerKey;

    if (model.isAuxTrack(context.trackId)) {
        LOGW() << "ARA insert on an aux track: bound live, plain in an export copy";
    }

    if (trace::isEnabled()) {
        trace::log("ARA host: %s bound, track %d", context.resourceId.c_str(), static_cast<int>(context.trackId));
    }
    return true;
}

void AraHost::onRelease(const PluginComponentPtr& component)
{
    if (!component) {
        return;
    }

    Steinberg::Vst::IComponent* key = component.get();

    auto pit = m_pending.find(key);
    if (pit != m_pending.end()) {
        if (pit->second.timer) {
            pit->second.timer->stop();
        }
        m_pending.erase(pit);
        return;
    }

    auto bit = m_boundTo.find(key);
    if (bit == m_boundTo.end()) {
        return;
    }

    const ControllerKey controllerKey = bit->second;
    m_boundTo.erase(bit);

    auto cit = m_controllers.find(controllerKey);
    if (cit != m_controllers.end()) {
        cit->second->unbind(component);
        destroyIfPossible(controllerKey);
    }
}

void AraHost::destroyIfPossible(const ControllerKey& key)
{
    auto it = m_controllers.find(key);
    if (it != m_controllers.end() && it->second->canBeDestroyed()) {
        AraDocumentControllerPtr controller = it->second;
        m_controllers.erase(it);
        controller.reset();
    }
}

void AraHost::onDocumentClosed(const AraDocumentId& documentId)
{
    std::vector<ControllerKey> keys;
    for (auto& [key, controller] : m_controllers) {
        if (key.first == documentId) {
            controller->setDocumentClosed();
            keys.push_back(key);
        }
    }

    for (const auto& key : keys) {
        destroyIfPossible(key);
    }
}

void AraHost::initialiseFactory(const ARA::ARAFactory* factory, const PluginModulePtr& module)
{
    if (m_initialisedFactories.count(factory) != 0) {
        return;
    }

    ARA::ARAInterfaceConfiguration config {};
    config.structSize = ARA_IMPLEMENTED_STRUCT_SIZE(ARAInterfaceConfiguration, assertFunctionAddress);
    config.desiredApiGeneration = std::min<ARA::ARAAPIGeneration>(factory->highestSupportedApiGeneration,
                                                                  static_cast<ARA::ARAAPIGeneration>(HOST_HIGHEST_ARA_API_GENERATION));
    config.assertFunctionAddress = araAssertFunctionAddress();

    factory->initializeARAWithConfiguration(&config);

    // The module stays loaded until uninitializeARA()
    m_initialisedFactories[factory] = module;
}

void AraHost::uninitialiseFactories()
{
    for (auto& [factory, module] : m_initialisedFactories) {
        factory->uninitializeARA();
    }
    m_initialisedFactories.clear();
}
