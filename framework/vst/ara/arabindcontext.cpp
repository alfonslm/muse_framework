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

#include "arabindcontext.h"

#include "arapluginattrs.h"

using namespace muse::vst::ara;

AraBindContext muse::vst::ara::makeAraBindContext(const muse::audio::AudioResourceId& resourceId, muse::audio::TrackId trackId,
                                                  const muse::audio::AudioFxParams& params, bool isCopy)
{
    AraBindContext context;
    context.resourceId = resourceId;
    context.trackId = trackId;
    context.chainOrder = params.chainOrder;
    context.isCopy = isCopy;

    const auto it = params.configuration.find(ARA_MODE_CONFIG_KEY);
    context.araMode = it != params.configuration.end() && it->second == "true";

    return context;
}
