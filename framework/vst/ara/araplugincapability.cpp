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

#include "araplugincapability.h"

#include "muse_framework_config.h"

#include "arapluginattrs.h"

#ifdef MUSE_MODULE_VST_ARA
#include "ARA_API/ARAInterface.h"

#include "modularity/ioc.h"
#include "audioplugins/iknownaudiopluginsregister.h"

static_assert(muse::vst::ara::HOST_LOWEST_ARA_API_GENERATION == ARA::kARAAPIGeneration_2_0_Final,
              "the host's lowest ARA API generation");
static_assert(muse::vst::ara::HOST_HIGHEST_ARA_API_GENERATION == ARA::kARAAPIGeneration_2_3_Final,
              "the host's highest ARA API generation");

namespace {
//! "<lowest>-<highest>", two non-negative decimal numbers; anything else is malformed
bool parseGenerations(const muse::String& str, int& lowest, int& highest)
{
    const muse::StringList parts = str.split(muse::Char(u'-'));
    if (parts.size() != 2) {
        return false;
    }

    bool lowOk = false;
    bool highOk = false;
    lowest = parts.at(0).toInt(&lowOk);
    highest = parts.at(1).toInt(&highOk);

    return lowOk && highOk && lowest >= 0 && highest >= lowest;
}
}
#endif

bool muse::vst::ara::canRunInAraMode(const muse::audio::AudioResourceId& resourceId)
{
#ifdef MUSE_MODULE_VST_ARA
    auto knownPlugins = muse::modularity::globalIoc()->resolve<muse::audioplugins::IKnownAudioPluginsRegister>("vst");
    if (!knownPlugins) {
        return false;
    }

    const muse::audioplugins::AudioPluginInfoList list
        = knownPlugins->pluginInfoList([&resourceId](const muse::audioplugins::AudioPluginInfo& info) {
        return info.meta.id == resourceId;
    });

    if (list.empty()) {
        return false;
    }

    const muse::audioplugins::PluginMeta& meta = list.front().meta;
    if (meta.attributeVal(ARA_ATTRIBUTE) != u"true") {
        return false;
    }

    int lowest = 0;
    int highest = 0;
    if (!parseGenerations(meta.attributeVal(ARA_API_GENERATIONS_ATTRIBUTE), lowest, highest)) {
        return false;
    }

    return lowest <= HOST_HIGHEST_ARA_API_GENERATION && highest >= HOST_LOWEST_ARA_API_GENERATION;
#else
    (void)resourceId;
    return false;
#endif
}
