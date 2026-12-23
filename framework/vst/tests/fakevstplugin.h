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
#include <stdexcept>
#include <string>
#include <vector>

#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "public.sdk/source/vst/hosting/module.h"

#include "vst/vsttypes.h"

namespace muse::vst::tests {
//! What the fake plug-in does and what the host did with it, shared by its component and its controller
struct FakePluginData {
    //! The state of the component: "default" until the host sets another
    std::string state = "default";

    //! The plug-in tells the host about a change (endEdit) as soon as it gets the component handler
    bool reportsChangeWhileLoading = false;

    //! setState() refuses the state and keeps what the plug-in had
    bool refusesState = false;

    //! setState() refuses by throwing, and getState() throws as long as this is set
    bool throwsInSetState = false;
    bool throwsInGetState = false;

    //! The controller's own setState() refuses
    bool controllerRefusesState = false;

    std::vector<std::string> calls;
    Steinberg::IPtr<Steinberg::Vst::IComponentHandler> handler;

    void reportChange()
    {
        if (handler) {
            handler->beginEdit(0);
            handler->endEdit(0);
        }
    }
};

using FakePluginDataPtr = std::shared_ptr<FakePluginData>;

inline std::string readAll(Steinberg::IBStream* stream)
{
    std::string result;
    char buf[64];
    Steinberg::int32 read = 0;
    while (stream->read(buf, sizeof(buf), &read) == Steinberg::kResultOk && read > 0) {
        result.append(buf, static_cast<size_t>(read));
    }
    return result;
}

//! A component without buses: enough for loading, state and release
class FakeComponent : public Steinberg::Vst::IComponent, public Steinberg::Vst::IConnectionPoint
{
public:
    explicit FakeComponent(FakePluginDataPtr data)
        : m_data(std::move(data)) { FUNKNOWN_CTOR }
    virtual ~FakeComponent() { FUNKNOWN_DTOR }

    static const Steinberg::FUID& cid()
    {
        static const Steinberg::FUID id(0x46444157, 0x54455354, 0x434F4D50, 0x00000001);
        return id;
    }

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown*) override
    {
        m_data->calls.push_back("initialize");
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API terminate() override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API getControllerClassId(Steinberg::TUID classId) override;
    Steinberg::tresult PLUGIN_API setIoMode(Steinberg::Vst::IoMode) override { return Steinberg::kNotImplemented; }
    Steinberg::int32 PLUGIN_API getBusCount(Steinberg::Vst::MediaType, Steinberg::Vst::BusDirection) override { return 0; }

    Steinberg::tresult PLUGIN_API getBusInfo(Steinberg::Vst::MediaType, Steinberg::Vst::BusDirection, Steinberg::int32,
                                             Steinberg::Vst::BusInfo&) override { return Steinberg::kResultFalse; }

    Steinberg::tresult PLUGIN_API getRoutingInfo(Steinberg::Vst::RoutingInfo&, Steinberg::Vst::RoutingInfo&) override
    {
        return Steinberg::kNotImplemented;
    }

    Steinberg::tresult PLUGIN_API activateBus(Steinberg::Vst::MediaType, Steinberg::Vst::BusDirection, Steinberg::int32,
                                              Steinberg::TBool) override { return Steinberg::kResultFalse; }

    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool) override { return Steinberg::kResultOk; }

    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream* stream) override
    {
        m_data->calls.push_back("setState");
        if (m_data->throwsInSetState) {
            throw std::runtime_error("setState");
        }
        if (m_data->refusesState) {
            return Steinberg::kResultFalse;
        }
        m_data->state = readAll(stream);
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream* stream) override
    {
        if (m_data->throwsInGetState) {
            throw std::runtime_error("getState");
        }
        return stream->write(m_data->state.data(), static_cast<Steinberg::int32>(m_data->state.size()), nullptr);
    }

    // IConnectionPoint: the SDK's host code refuses a component and a controller that cannot be connected
    Steinberg::tresult PLUGIN_API connect(Steinberg::Vst::IConnectionPoint*) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API disconnect(Steinberg::Vst::IConnectionPoint*) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage*) override { return Steinberg::kResultOk; }

    DECLARE_FUNKNOWN_METHODS

private:
    FakePluginDataPtr m_data;
};

class FakeController : public Steinberg::Vst::IEditController, public Steinberg::Vst::IConnectionPoint
{
public:
    explicit FakeController(FakePluginDataPtr data)
        : m_data(std::move(data)) { FUNKNOWN_CTOR }
    virtual ~FakeController() { FUNKNOWN_DTOR }

    static const Steinberg::FUID& cid()
    {
        static const Steinberg::FUID id(0x46444157, 0x54455354, 0x434F4E54, 0x00000001);
        return id;
    }

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown*) override { return Steinberg::kResultOk; }

    Steinberg::tresult PLUGIN_API terminate() override
    {
        m_data->handler = nullptr;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream*) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream*) override
    {
        return m_data->controllerRefusesState ? Steinberg::kResultFalse : Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream*) override { return Steinberg::kNotImplemented; }
    Steinberg::int32 PLUGIN_API getParameterCount() override { return 0; }

    Steinberg::tresult PLUGIN_API getParameterInfo(Steinberg::int32, Steinberg::Vst::ParameterInfo&) override
    {
        return Steinberg::kResultFalse;
    }

    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue,
                                                        Steinberg::Vst::String128) override { return Steinberg::kResultFalse; }

    Steinberg::tresult PLUGIN_API getParamValueByString(Steinberg::Vst::ParamID, Steinberg::Vst::TChar*,
                                                        Steinberg::Vst::ParamValue&) override { return Steinberg::kResultFalse; }

    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue v) override
    {
        return v;
    }

    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue v) override
    {
        return v;
    }

    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized(Steinberg::Vst::ParamID) override { return 0.0; }

    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue) override
    {
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API setComponentHandler(Steinberg::Vst::IComponentHandler* handler) override
    {
        m_data->handler = handler;
        if (m_data->reportsChangeWhileLoading) {
            m_data->reportChange();
        }
        return Steinberg::kResultOk;
    }

    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString) override { return nullptr; }

    // IConnectionPoint: the SDK's host code refuses a component and a controller that cannot be connected
    Steinberg::tresult PLUGIN_API connect(Steinberg::Vst::IConnectionPoint*) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API disconnect(Steinberg::Vst::IConnectionPoint*) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage*) override { return Steinberg::kResultOk; }

    DECLARE_FUNKNOWN_METHODS

private:
    FakePluginDataPtr m_data;
};

IMPLEMENT_REFCOUNT(FakeComponent)
IMPLEMENT_REFCOUNT(FakeController)

inline Steinberg::tresult PLUGIN_API FakeComponent::queryInterface(const Steinberg::TUID _iid, void** obj)
{
    QUERY_INTERFACE(_iid, obj, Steinberg::FUnknown::iid, Steinberg::Vst::IComponent)
    QUERY_INTERFACE(_iid, obj, Steinberg::IPluginBase::iid, Steinberg::Vst::IComponent)
    QUERY_INTERFACE(_iid, obj, Steinberg::Vst::IComponent::iid, Steinberg::Vst::IComponent)
    QUERY_INTERFACE(_iid, obj, Steinberg::Vst::IConnectionPoint::iid, Steinberg::Vst::IConnectionPoint)
    *obj = nullptr;
    return Steinberg::kNoInterface;
}

inline Steinberg::tresult PLUGIN_API FakeController::queryInterface(const Steinberg::TUID _iid, void** obj)
{
    QUERY_INTERFACE(_iid, obj, Steinberg::FUnknown::iid, Steinberg::Vst::IEditController)
    QUERY_INTERFACE(_iid, obj, Steinberg::IPluginBase::iid, Steinberg::Vst::IEditController)
    QUERY_INTERFACE(_iid, obj, Steinberg::Vst::IEditController::iid, Steinberg::Vst::IEditController)
    QUERY_INTERFACE(_iid, obj, Steinberg::Vst::IConnectionPoint::iid, Steinberg::Vst::IConnectionPoint)
    *obj = nullptr;
    return Steinberg::kNoInterface;
}

inline Steinberg::tresult PLUGIN_API FakeComponent::getControllerClassId(Steinberg::TUID classId)
{
    FakeController::cid().toTUID(classId);
    return Steinberg::kResultOk;
}

class FakeFactory : public Steinberg::IPluginFactory
{
public:
    explicit FakeFactory(FakePluginDataPtr data)
        : m_data(std::move(data)) { FUNKNOWN_CTOR }
    virtual ~FakeFactory() { FUNKNOWN_DTOR }

    Steinberg::tresult PLUGIN_API getFactoryInfo(Steinberg::PFactoryInfo*) override { return Steinberg::kResultFalse; }
    Steinberg::int32 PLUGIN_API countClasses() override { return 1; }

    Steinberg::tresult PLUGIN_API getClassInfo(Steinberg::int32, Steinberg::PClassInfo* info) override
    {
        Steinberg::TUID cid;
        FakeComponent::cid().toTUID(cid);
        *info = Steinberg::PClassInfo(cid, Steinberg::PClassInfo::kManyInstances, kVstAudioEffectClass, "Fake");
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API createInstance(Steinberg::FIDString cid, Steinberg::FIDString iid, void** obj) override
    {
        Steinberg::IPtr<Steinberg::FUnknown> object;
        if (FakeComponent::cid() == Steinberg::FUID::fromTUID(cid)) {
            object = Steinberg::owned(static_cast<Steinberg::Vst::IComponent*>(new FakeComponent(m_data)));
        } else if (FakeController::cid() == Steinberg::FUID::fromTUID(cid)) {
            object = Steinberg::owned(static_cast<Steinberg::Vst::IEditController*>(new FakeController(m_data)));
        }
        return object ? object->queryInterface(iid, obj) : Steinberg::kNoInterface;
    }

    DECLARE_FUNKNOWN_METHODS

private:
    FakePluginDataPtr m_data;
};

IMPLEMENT_FUNKNOWN_METHODS(FakeFactory, Steinberg::IPluginFactory, Steinberg::IPluginFactory::iid)

//! A plug-in module that lives in the test program instead of a bundle on disk
class FakeModule : public VST3::Hosting::Module
{
public:
    explicit FakeModule(FakePluginDataPtr data)
    {
        factory = PluginFactory(Steinberg::owned(static_cast<Steinberg::IPluginFactory*>(new FakeFactory(std::move(data)))));
    }

    ~FakeModule() noexcept override = default;

protected:
    bool load(const std::string&, std::string&) override { return true; }
};
}
