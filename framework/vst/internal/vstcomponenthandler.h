/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2021 MuseScore Limited and others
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
#ifndef MUSE_VST_VSTCOMPONENTHANDLER_H
#define MUSE_VST_VSTCOMPONENTHANDLER_H

#include <atomic>
#include <chrono>
#include <string>

#include "async/notification.h"
#include "async/channel.h"

#include "vsttypes.h"

namespace muse::vst {
class VstAdvancedHandler : public IAdvancedComponentHandler
{
    DECLARE_FUNKNOWN_METHODS
public:
    VstAdvancedHandler(async::Notification notifier);
    virtual ~VstAdvancedHandler() = default;

    void setSuppressNotify(bool suppress);
    bool suppressNotify() const;

    Steinberg::tresult setDirty(Steinberg::TBool state) override;
    Steinberg::tresult requestOpenEditor(Steinberg::FIDString name) override;
    Steinberg::tresult startGroupEdit() override;
    Steinberg::tresult finishGroupEdit() override;

private:
    async::Notification m_paramsChanged;
    std::atomic_bool m_suppressNotify = false;
};

//! The clock of ProcessContext::systemTime (vstprocesscontext.h), for plugins that ask the host for it
class VstSystemTimeHandler : public Steinberg::Vst::IComponentHandlerSystemTime
{
    DECLARE_FUNKNOWN_METHODS
public:
    VstSystemTimeHandler();
    virtual ~VstSystemTimeHandler() = default;

    Steinberg::tresult PLUGIN_API getSystemTime(Steinberg::int64& systemTime) override;
};

class VstComponentHandler : public IComponentHandler
{
    DECLARE_FUNKNOWN_METHODS
public:
    VstComponentHandler();
    virtual ~VstComponentHandler() = default;

    async::Channel<PluginParamId, PluginParamValue> pluginParamChanged() const;
    async::Notification pluginParamsChanged() const;

    // Suppress pluginParamsChanged() while applying config programmatically,
    // to avoid triggering a rescan of the state we are currently writing
    void setSuppressNotify(bool suppress);

    //! The plugin's name in VST trace lines (vsttrace.h)
    void setTraceName(const std::string& name);

    //! FontDaw (FD-232): the plugin asked for a restart because its latency changed (kLatencyChanged).
    //! Set from any thread, polled by the engine.
    bool latencyRestartRequested() const;
    void clearLatencyRestartRequest();

private:
    Steinberg::tresult beginEdit(Steinberg::Vst::ParamID id) override;
    Steinberg::tresult performEdit(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valueNormalized) override;
    Steinberg::tresult endEdit(Steinberg::Vst::ParamID id) override;
    Steinberg::tresult restartComponent(Steinberg::int32 flags) override;

    async::Channel<PluginParamId, PluginParamValue> m_paramChanged;
    async::Notification m_paramsChangedNotify;

    Steinberg::FUnknownPtr<VstAdvancedHandler> m_advancedHandler = nullptr;
    Steinberg::IPtr<VstSystemTimeHandler> m_systemTimeHandler = nullptr;

    std::string m_traceName;
    int m_traceEditCount = 0;
    std::chrono::steady_clock::time_point m_traceEditWindowStart;

    //! FontDaw (FD-232)
    std::atomic<bool> m_latencyRestartRequested { false };
};
}

#endif // MUSE_VST_VSTCOMPONENTHANDLER_H
