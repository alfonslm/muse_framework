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

#pragma once

#include <atomic>
#include <map>
#include <memory> // FontDaw: ARA
#include <mutex>
#include <optional> // FontDaw: ARA
#include <thread>
#include <vector>

#include "../ivstplugininstance.h"

#include "modularity/ioc.h"
#include "async/asyncable.h"
#include "async/notification.h"
#include "async/channel.h"
#include "audio/common/iaudiothreadsecurer.h"
#include "audio/common/audiotypes.h"

#include "../ivstmodulesrepository.h"
#include "../vsttypes.h"
#include "../ara/arabindhook.h" // FontDaw: ARA
#include "vstcomponenthandler.h"

namespace muse::vst {
class VstPluginProvider;
//! FontDaw: public enable_shared_from_this, and always made with make_shared (VstInstancesRegister): the
//! ARA bind's `done` holds a weak_ptr to the instance (N1, vst/ara/arabindhook.h)
class VstPluginInstance : public IVstPluginInstance, public async::Asyncable, public std::enable_shared_from_this<VstPluginInstance>
{
    muse::GlobalInject<muse::audio::IAudioThreadSecurer> threadSecurer;
    muse::GlobalInject<IVstModulesRepository> modulesRepo;

public:
    VstPluginInstance(const muse::audio::AudioResourceId& resourceId);
    ~VstPluginInstance() override;

    const muse::audio::AudioResourceId& resourceId() const override;
    const std::string& name() const override;
    VstPluginInstanceId id() const override;

    PluginViewPtr createView() const override;

    PluginControllerPtr controller() const override;
    PluginComponentPtr component() const override;
    PluginMidiMappingPtr midiMapping() const override;
    std::optional<uint32_t> processContextRequirements() const override;

    bool setComponentActive(bool active) override;
    bool setProcessing(bool processing) override;

    void registerEditor(const void* editor, const std::function<void()>& close) override;
    void unregisterEditor(const void* editor) override;

    void updatePluginConfig(const muse::audio::AudioUnitConfig& config) override;
    void refreshConfig() override;

    void load();

    //! FontDaw (FD-303 open-stall): called before load(), by VstInstancesRegister: load() restores this state itself, before
    //! loadingCompleted()
    void setInitialConfig(const muse::audio::AudioUnitConfig& config);
    bool hasInitialConfig() const override;

    bool hasFailed() const override;
    async::Notification loadingFailed() const override;

    //! FontDaw: main thread only. Sets the two hooks between the instance and the ARA layer
    //! (vst/ara/arabindhook.h); empty functions clear them. With none set, every instance loads
    //! synchronously as before.
    static void setAraHooks(ara::AraBindHook bind, ara::AraReleaseHook release);

    //! Called before load(), by VstInstancesRegister, for a track effect only
    void setAraBindContext(const ara::AraBindContext& context);

    //! std::nullopt when no bind was asked for (no hook, no context, not ARA mode, or a copy);
    //! otherwise whether the bind succeeded (true) or the instance stays plain (false). Written on
    //! main, once, before loadingCompleted() is notified.
    std::optional<bool> araBound() const;

    //! Main thread, at shutdown only. Closes the editors, stops processing,
    //! deactivates and terminates the plugin and releases its module, so that the module's
    //! bundleExit / ModuleExit runs now. The instance stays alive but is no longer usable.
    //! PRECONDITION: the audio engine and driver have stopped (no process() call can run).
    //! Nothing synchronises this with the audio threads that read the provider
    //! (setComponentActive, setProcessing, component()), and an audio client's cached
    //! component pointer dangles afterwards. VSTModule::onDeinit() is the only caller.
    void unload();

    //! Main thread. Releases the plugins of instances that were destroyed on another thread,
    //! or before the main thread got round to it (see the destructor).
    static void releaseDeferredResources();

    //! Main thread, at shutdown. From now on, an instance destroyed on the main thread releases
    //! its plugin at once instead of deferring it to the main event loop, which no longer runs.
    static void setShuttingDown();

    bool isLoaded() const override;

    async::Notification loadingCompleted() const override;

    async::Channel<muse::audio::AudioUnitConfig> pluginSettingsChanged() const override;

    //! FontDaw (FD-232): the latency restart request of the component handler (kLatencyChanged)
    bool latencyRestartRequested() const override;
    void clearLatencyRestartRequest() override;

private:
    struct Resources {
        muse::audio::AudioResourceId resourceId;
        std::shared_ptr<VstPluginProvider> provider;
        PluginModulePtr module;
        bool isComponentActive = false;
        bool isProcessing = false;
    };

    Resources takeResources();
    void closeEditors();

    static void releaseResources(Resources& resources);
    static std::vector<Resources>& deferredResources();
    static std::mutex& deferredResourcesMutex();

    //! FontDaw (FD-303 open-stall): load() in steps, each on the main thread: the module, the creation of the plugin, and
    //! continueLoad(). The first two return false when the plugin cannot be loaded
    bool loadModule();
    bool createPlugin();
    bool askAraBind(); // whether a bind was asked for: it calls continueLoad()
    void setFailed();

    //! FontDaw: the rest of load(), from the process context requirements on. Runs at once, or from the bind's
    //! `done` on main; `bound` is std::nullopt when no bind was asked for.
    void continueLoad(std::optional<bool> bound);

    void syncControllerToComponentState();
    void rescanParams();
    std::optional<muse::audio::AudioUnitConfig> readState(); // FontDaw (FD-344): split out of rescanParams()
    void setPluginConfig(const muse::audio::AudioUnitConfig& config);
    void writeConfig(const muse::audio::AudioUnitConfig& config); // FontDaw (FD-303): split out of setPluginConfig()

    VstPluginInstanceId m_id = 0;
    muse::audio::AudioResourceId m_resourceId;

    PluginModulePtr m_module = nullptr;
    std::unique_ptr<VstPluginProvider> m_pluginProvider;

    Steinberg::FUnknownPtr<VstComponentHandler> m_componentHandlerPtr = nullptr;

    VstMemoryStream m_componentStateBuffer;
    VstMemoryStream m_controllerStateBuffer;
    mutable async::Channel<muse::audio::AudioUnitConfig> m_pluginSettingsChanges;

    std::atomic_bool m_isLoaded = false;
    async::Notification m_loadingCompleted;

    //! FontDaw (FD-303)
    std::optional<muse::audio::AudioUnitConfig> m_initialConfig; // set before load(), then only read
    std::atomic_bool m_hasFailed = false;
    async::Notification m_loadingFailed;

    //! FontDaw (FD-344 vst-state-gap): main thread only. No state is reported before setPluginConfig() has run
    //! once, which every owner of an instance asks for when it has loaded (with an empty config when nothing is stored)
    bool m_isConfigApplied = false;
    bool m_reportPending = false;

    //! FontDaw (FD-344): the plugin refused its stored state, and what it held right after (nothing, when it could not be read).
    //! The stored state stays in the project until the plugin holds something else
    bool m_isStateRefused = false;
    std::optional<muse::audio::AudioUnitConfig> m_stateAfterRefusal;

    std::optional<uint32_t> m_processContextRequirements;

    std::atomic_bool m_isComponentActive = false;
    std::atomic_bool m_isProcessing = false;

    std::mutex m_editorsMutex;
    std::map<const void*, std::function<void()> > m_editors;

    // FontDaw: ARA
    std::optional<ara::AraBindContext> m_araContext;
    std::optional<bool> m_araBound;

    std::thread::id m_mainThreadId;
};
}
