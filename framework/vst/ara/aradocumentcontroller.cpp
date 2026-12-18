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
#include "aradocumentcontroller.h"

#include <QObject>
#include <QTimer>

#include "ARA_API/ARAVST3.h"

#include "log.h"

//! The SDK only declares these interface IDs (ARAVST3.h); a host defines them once, here
DEF_CLASS_IID(ARA::IPlugInEntryPoint)
DEF_CLASS_IID(ARA::IPlugInEntryPoint2)

using namespace muse::vst::ara;

namespace {
//! SDK: notifyModelUpdates() must be called periodically whenever the host is not editing (S6)
constexpr int NOTIFY_MODEL_UPDATES_INTERVAL_MS = 50;

//! 0xRRGGBB to ARA's 0..1 floats
ARA::ARAColor toAraColor(uint32_t rgb)
{
    ARA::ARAColor color;
    color.r = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
    color.g = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
    color.b = static_cast<float>(rgb & 0xFF) / 255.0f;
    return color;
}

using SequenceProperties = ARA::SizedStruct<ARA_STRUCT_MEMBER(ARARegionSequenceProperties, color)>;
using MusicalContextProperties = ARA::SizedStruct<ARA_STRUCT_MEMBER(ARAMusicalContextProperties, color)>;
using DocumentProperties = ARA::SizedStruct<ARA_STRUCT_MEMBER(ARADocumentProperties, name)>;
}

AraDocumentController::AraDocumentController(const AraDocumentId& documentId, const PluginModulePtr& module,
                                             const ARA::ARAFactory* factory, AraMainThreadPoster& poster)
    : m_documentId(documentId), m_module(module), m_factory(factory), m_poster(poster)
{
}

AraDocumentController::~AraDocumentController()
{
    m_notifyTimer.reset();
    m_alive.reset();

    if (m_controller) {
        // SDK: everything in the document graph goes before the controller. A region sequence refers to
        // the musical context, so the sequences go first.
        destroyAllGraphObjects();
        m_controller->destroyDocumentController();
        m_controller.reset();
    }
    // the host instance and its interfaces go after the controller; the module (declared first) last
}

bool AraDocumentController::create(const IAraDocumentModel& model)
{
    if (m_controller) {
        return true;
    }
    if (!m_factory || !ARA_IMPLEMENTS_FIELD(m_factory, ARAFactory, createDocumentControllerWithDocument)
        || !m_factory->createDocumentControllerWithDocument) {
        LOGE() << "ARA: the factory cannot create document controllers, document " << m_documentId;
        return false;
    }

    m_model = &model;
    m_dirty = false;

    m_contentAccess = std::make_unique<AraContentAccessController>();
    m_playback = std::make_unique<AraPlaybackController>(m_poster, [this](const AraPlaybackRequest& request) {
        if (!m_model) {
            return;
        }
        switch (request.kind) {
        case AraPlaybackRequest::Kind::Start:
            m_model->requestStartPlayback(m_documentId);
            break;
        case AraPlaybackRequest::Kind::Stop:
            m_model->requestStopPlayback(m_documentId);
            break;
        case AraPlaybackRequest::Kind::SetPosition:
            m_model->requestSetPlaybackPosition(m_documentId, request.start);
            break;
        case AraPlaybackRequest::Kind::SetCycleRange:
            m_model->requestSetCycleRange(m_documentId, request.start, request.duration);
            break;
        case AraPlaybackRequest::Kind::EnableCycle:
            m_model->requestEnableCycle(m_documentId, request.enable);
            break;
        }
    });
    m_modelUpdate = std::make_unique<AraModelUpdateController>();
    m_archiving = std::make_unique<AraArchivingController>();
    m_audioAccess = std::make_unique<AraAudioAccessController>();

    m_hostInstance = std::make_unique<ARA::Host::DocumentControllerHostInstance>(
        m_audioAccess.get(), m_archiving.get(), m_contentAccess.get(), m_modelUpdate.get(), m_playback.get());

    const std::string documentName = "FontDaw " + m_documentId;
    DocumentProperties documentProperties;
    documentProperties.name = documentName.c_str();

    const ARA::ARADocumentControllerInstance* instance
        = m_factory->createDocumentControllerWithDocument(m_hostInstance.get(), &documentProperties);
    if (!instance || !instance->documentControllerRef || !instance->documentControllerInterface) {
        LOGE() << "ARA: the plug-in did not create a document controller, document " << m_documentId;
        m_hostInstance.reset();
        m_playback.reset();
        m_contentAccess.reset();
        m_modelUpdate.reset();
        m_archiving.reset();
        m_audioAccess.reset();
        return false;
    }
    m_controller = std::make_unique<ARA::Host::DocumentController>(instance);

    // The graph: the one musical context with the map's snapshot, and a region sequence per track
    m_controller->beginEditing();
    m_editing = true;

    m_map = model.musicalTimeMap(m_documentId);
    m_contentAccess->setMusicalTimeMap(m_map);
    const ARA::ARAMusicalContextHostRef contextHostRef = reinterpret_cast<ARA::ARAMusicalContextHostRef>(&m_musicalContextToken);
    m_contentAccess->setMusicalContextHostRef(contextHostRef);

    MusicalContextProperties contextProperties;
    contextProperties.name = "FontDaw musical map";
    contextProperties.orderIndex = 0;
    contextProperties.color = nullptr;
    m_musicalContext = m_controller->createMusicalContext(contextHostRef, &contextProperties);

    int orderIndex = 0;
    for (const AraTrackInfo& track : model.araTracks(m_documentId)) {
        createSequence(track, orderIndex++);
    }

    m_editing = false;
    m_controller->endEditing();

    // S6: never inside an edit cycle, which is synchronous on main
    m_notifyTimer = std::make_unique<QTimer>();
    m_notifyTimer->setInterval(NOTIFY_MODEL_UPDATES_INTERVAL_MS);
    QObject::connect(m_notifyTimer.get(), &QTimer::timeout, m_notifyTimer.get(), [this]() {
        notifyModelUpdates();
    });
    m_notifyTimer->start();

    return true;
}

void AraDocumentController::createSequence(const AraTrackInfo& track, int orderIndex)
{
    auto sequence = std::make_unique<Sequence>();
    sequence->name = track.name;
    sequence->color = track.color;
    sequence->orderIndex = orderIndex;

    SequenceProperties properties;
    properties.name = sequence->name.c_str();
    properties.orderIndex = orderIndex;
    properties.musicalContextRef = m_musicalContext;
    ARA::ARAColor color;
    if (track.color) {
        color = toAraColor(*track.color);
        properties.color = &color;
    } else {
        properties.color = nullptr;
    }

    sequence->ref = m_controller->createRegionSequence(reinterpret_cast<ARA::ARARegionSequenceHostRef>(sequence.get()), &properties);
    if (!sequence->ref) {
        LOGW() << "ARA: the plug-in did not create a region sequence for track " << track.trackId;
    }
    m_sequences[track.trackId] = std::move(sequence);
}

void AraDocumentController::updateSequence(Sequence& sequence, const AraTrackInfo& track, int orderIndex)
{
    if (sequence.name == track.name && sequence.color == track.color && sequence.orderIndex == orderIndex) {
        return;
    }
    sequence.name = track.name;
    sequence.color = track.color;
    sequence.orderIndex = orderIndex;

    if (!sequence.ref) {
        return;
    }

    SequenceProperties properties;
    properties.name = sequence.name.c_str();
    properties.orderIndex = orderIndex;
    properties.musicalContextRef = m_musicalContext;
    ARA::ARAColor color;
    if (track.color) {
        color = toAraColor(*track.color);
        properties.color = &color;
    } else {
        properties.color = nullptr;
    }
    m_controller->updateRegionSequenceProperties(sequence.ref, &properties);
}

void AraDocumentController::destroyAllGraphObjects()
{
    m_controller->beginEditing();
    m_editing = true;
    for (auto& [trackId, sequence] : m_sequences) {
        if (sequence->ref) {
            m_controller->destroyRegionSequence(sequence->ref);
        }
    }
    m_sequences.clear();
    if (m_musicalContext) {
        m_controller->destroyMusicalContext(m_musicalContext);
        m_musicalContext = nullptr;
    }
    m_editing = false;
    m_controller->endEditing();
}

void AraDocumentController::update(const IAraDocumentModel& model)
{
    m_model = &model;
    m_dirty = true;
    if (m_flushPending || !m_controller) {
        return;
    }
    m_flushPending = true;
    m_poster.post([this, alive = std::weak_ptr<int>(m_alive)]() {
        if (alive.lock()) {
            flushPendingUpdate();
        }
    });
}

void AraDocumentController::flushPendingUpdate()
{
    m_flushPending = false;
    if (!m_dirty || !m_controller || !m_model) {
        return;
    }
    m_dirty = false;

    m_controller->beginEditing();
    m_editing = true;

    // A new snapshot first, so that a reader created by the plug-in during endEditing sees it
    std::shared_ptr<const muse::audio::MusicalTimeMap> map = m_model->musicalTimeMap(m_documentId);
    if (map != m_map) {
        m_map = map;
        m_contentAccess->setMusicalTimeMap(m_map);
        if (m_musicalContext) {
            // only the tempo and bar information changed: the signal and the notes remain as they were
            m_controller->updateMusicalContextContent(m_musicalContext, nullptr, ARA::ContentUpdateScopes::timelineIsAffected());
        }
    }

    const std::vector<AraTrackInfo> tracks = m_model->araTracks(m_documentId);
    std::map<muse::audio::TrackId, bool> listed;
    int orderIndex = 0;
    for (const AraTrackInfo& track : tracks) {
        listed[track.trackId] = true;
        auto it = m_sequences.find(track.trackId);
        if (it == m_sequences.end()) {
            createSequence(track, orderIndex);
        } else {
            updateSequence(*it->second, track, orderIndex);
        }
        ++orderIndex;
    }

    for (auto it = m_sequences.begin(); it != m_sequences.end();) {
        if (listed.find(it->first) == listed.end()) {
            if (it->second->ref) {
                m_controller->destroyRegionSequence(it->second->ref);
            }
            it = m_sequences.erase(it);
        } else {
            ++it;
        }
    }

    m_editing = false;
    m_controller->endEditing();
}

void AraDocumentController::notifyModelUpdates()
{
    if (!m_controller || m_editing) {
        return;
    }
    m_controller->notifyModelUpdates();
}

bool AraDocumentController::bind(const PluginComponentPtr& component)
{
    if (!m_controller || !component) {
        return false;
    }

    Steinberg::Vst::IComponent* key = component.get();
    auto existing = m_bound.find(key);
    if (existing != m_bound.end()) {
        return existing->second != nullptr;
    }

    const ARA::ARAPlugInExtensionInstance* instance = nullptr;

    // S5: all three roles known and assigned, so an editor opened from the instance shows its ARA UI
    constexpr ARA::ARAPlugInInstanceRoleFlags roles = static_cast<ARA::ARAPlugInInstanceRoleFlags>(
        ARA::kARAPlaybackRendererRole | ARA::kARAEditorRendererRole | ARA::kARAEditorViewRole);

    Steinberg::FUnknownPtr<ARA::IPlugInEntryPoint2> entryPoint2(key);
    if (entryPoint2.getInterface()) {
        instance = entryPoint2->bindToDocumentControllerWithRoles(m_controller->getRef(), roles, roles);
    } else {
        // An ARA 1 plug-in: the deprecated call, which stands for all three roles (ARAVST3.h)
        Steinberg::FUnknownPtr<ARA::IPlugInEntryPoint> entryPoint(key);
        if (entryPoint.getInterface()) {
            instance = entryPoint->bindToDocumentController(m_controller->getRef());
        } else {
            LOGE() << "ARA: the component has no ARA entry point, document " << m_documentId;
        }
    }

    if (!instance) {
        LOGW() << "ARA: binding failed, document " << m_documentId;
        return false;
    }

    m_bound[key] = instance;
    return true;
}

void AraDocumentController::unbind(const PluginComponentPtr& component)
{
    if (component) {
        m_bound.erase(component.get());
    }
}

bool AraDocumentController::hasBoundInstances() const
{
    return !m_bound.empty();
}

void AraDocumentController::setDocumentClosed()
{
    m_documentClosed = true;
}

bool AraDocumentController::canBeDestroyed() const
{
    return m_documentClosed && m_bound.empty();
}
