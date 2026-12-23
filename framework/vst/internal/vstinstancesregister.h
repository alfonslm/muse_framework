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

#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "../ivstinstancesregister.h"
#include "async/asyncable.h"
#include "modularity/ioc.h"

#include "../ivstconfiguration.h" // FontDaw (FD-303)

namespace muse::vst {
class VstPluginInstance;
class VstInstancesRegister : public IVstInstancesRegister, public async::Asyncable
{
    muse::GlobalInject<IVstConfiguration> configuration; // FontDaw (FD-303)

public:
    // make
    IVstPluginInstancePtr makeAndRegisterInstrPlugin(const muse::audio::AudioResourceId& resourceId,
                                                     const muse::audio::TrackId trackId,
                                                     const muse::audio::AudioUnitConfig& storedConfig) override;

    IVstPluginInstancePtr makeAndRegisterFxPlugin(const muse::audio::AudioResourceId& resourceId, const muse::audio::TrackId trackId,
                                                  const muse::audio::AudioFxChainOrder chainOrder,
                                                  const std::optional<ara::AraBindContext>& araContext, // FontDaw: ARA
                                                  const muse::audio::AudioUnitConfig& storedConfig) override;

    IVstPluginInstancePtr makeAndRegisterMasterFxPlugin(const muse::audio::AudioResourceId& resourceId,
                                                        const muse::audio::AudioFxChainOrder chainOrder) override;

    // register
    void registerInstrPlugin(const muse::audio::TrackId trackId, IVstPluginInstancePtr instance) override;

    void registerFxPlugin(const muse::audio::TrackId trackId, const muse::audio::AudioFxChainOrder chainOrder,
                          IVstPluginInstancePtr instance) override;

    void registerMasterFxPlugin(const muse::audio::AudioFxChainOrder chainOrder, IVstPluginInstancePtr instance) override;

    // get
    IVstPluginInstancePtr instanceById(const VstPluginInstanceId id) const override;
    IVstPluginInstancePtr instrumentPlugin(const muse::audio::AudioResourceId& resourceId,
                                           const muse::audio::TrackId trackId) const override;
    IVstPluginInstancePtr fxPlugin(const muse::audio::AudioResourceId& resourceId, const muse::audio::TrackId trackId,
                                   const muse::audio::AudioFxChainOrder chainOrder) const override;
    IVstPluginInstancePtr masterFxPlugin(const muse::audio::AudioResourceId& resourceId,
                                         const muse::audio::AudioFxChainOrder chainOrder) const override;

    // unregister
    void unregisterById(const VstPluginInstanceId id) override;
    void unregisterInstrPlugin(const muse::audio::AudioResourceId& resourceId, const muse::audio::TrackId trackId) override;
    void unregisterFxPlugin(const muse::audio::AudioResourceId& resourceId, const muse::audio::TrackId trackId,
                            const muse::audio::AudioFxChainOrder chainOrder) override;
    void unregisterMasterFxPlugin(const muse::audio::AudioResourceId& resourceId, const muse::audio::AudioFxChainOrder chainOrder) override;

    void unregisterAllInstrPlugin() override;
    void unregisterAllFx() override;

    //! Main thread, at shutdown, with the audio engine stopped.
    //! Drops the registered instances and unloads every plugin instance still alive
    //! (see VstPluginInstance::unload), whoever still holds it.
    void unloadAll();

private:
    void trackInstance(const std::shared_ptr<VstPluginInstance>& instance);

    mutable std::mutex m_mutex;

    enum class Type {
        Undefined = 0,
        Instrument,
        Effect
    };

    struct Key {
        Type type = Type::Undefined;
        muse::audio::AudioResourceId resourceId;
        muse::audio::TrackId trackId = -1;
        muse::audio::AudioFxChainOrder chainOrder = 0;

        inline bool operator ==(const Key& k) const
        {
            return type == k.type && trackId == k.trackId && resourceId == k.resourceId && chainOrder == k.chainOrder;
        }

        inline bool operator <(const Key& k) const
        {
            if (type != k.type) {
                return type < k.type;
            }

            if (trackId != k.trackId) {
                return trackId < k.trackId;
            }

            if (resourceId != k.resourceId) {
                return resourceId < k.resourceId;
            }

            return chainOrder < k.chainOrder;
        }
    };

    std::map<Key, IVstPluginInstancePtr> m_instances;

    //! Every instance made here, registered or not, to unload them at shutdown
    std::vector<std::weak_ptr<VstPluginInstance> > m_madeInstances;
};
}
