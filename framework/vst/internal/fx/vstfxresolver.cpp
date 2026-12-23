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

#include "vstfxresolver.h"

#include "vstfxprocessor.h"

// FontDaw: the ARA bind context of a track effect
#include "../../ara/arabindcontext.h"

#include "defer.h"

#include "log.h"

using namespace muse::vst;
using namespace muse::audio;
using namespace muse::audio::fx;

AudioResourceMetaList VstFxResolver::resolveResources() const
{
    return pluginModulesRepo()->fxModulesMeta();
}

void VstFxResolver::refresh()
{
    pluginModulesRepo()->refresh();
}

void VstFxResolver::clearAllFx()
{
    instancesRegister()->unregisterAllFx();

    AbstractFxResolver::clearAllFx();
}

IFxProcessorPtr VstFxResolver::createMasterFx(const AudioFxParams& fxParams, const audio::OutputSpec& outputSpec) const
{
    if (!pluginModulesRepo()->exists(fxParams.resourceMeta.id)) {
        return nullptr;
    }

    IVstPluginInstancePtr pluginPtr = instancesRegister()->makeAndRegisterMasterFxPlugin(fxParams.resourceMeta.id, fxParams.chainOrder);

    VstFxPtr fx = std::make_shared<VstFxProcessor>(pluginPtr, fxParams);
    fx->init(outputSpec);

    return fx;
}

IFxProcessorPtr VstFxResolver::createTrackFx(const TrackId trackId, const AudioFxParams& fxParams,
                                             const audio::OutputSpec& outputSpec) const
{
    if (!pluginModulesRepo()->exists(fxParams.resourceMeta.id)) {
        LOGE() << "Unable to create VST plugin"
               << ", pluginId: " << fxParams.resourceMeta.id
               << ", trackId: " << trackId;
        return nullptr;
    }

    // FontDaw: the ARA bind context goes along
    IVstPluginInstancePtr pluginPtr = instancesRegister()->makeAndRegisterFxPlugin(
        fxParams.resourceMeta.id, trackId, fxParams.chainOrder,
        ara::makeAraBindContext(fxParams.resourceMeta.id, trackId, fxParams, m_creatingCopy), fxParams.configuration);

    VstFxPtr fx = std::make_shared<VstFxProcessor>(pluginPtr, fxParams);
    fx->init(outputSpec);

    return fx;
}

// FontDaw: marks the effects of an export copy, which are never bound to ARA
std::vector<IFxProcessorPtr> VstFxResolver::createFxListCopy(const TrackId copyId, const AudioFxChain& fxChain,
                                                             const OutputSpec& outputSpec)
{
    //! NOTE: the resolver runs on the one audio engine thread, so no lock is needed
    m_creatingCopy = true;
    DEFER {
        m_creatingCopy = false;
    };

    return AbstractFxResolver::createFxListCopy(copyId, fxChain, outputSpec);
}

void VstFxResolver::removeMasterFx(const AudioResourceId& resoureId, AudioFxChainOrder chainOrder)
{
    instancesRegister()->unregisterMasterFxPlugin(resoureId, chainOrder);
}

void VstFxResolver::removeTrackFx(const TrackId trackId, const AudioResourceId& resoureId, AudioFxChainOrder chainOrder)
{
    instancesRegister()->unregisterFxPlugin(resoureId, trackId, chainOrder);
}
