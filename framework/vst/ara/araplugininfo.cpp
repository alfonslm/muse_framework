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
#include "araplugininfo.h"

#include "ARA_API/ARAVST3.h"

#include "arapluginattrs.h"

#include "log.h"


//! The SDK only declares IMainFactory's interface ID (ARAVST3.h); a host defines it once, here
DEF_CLASS_IID(ARA::IMainFactory)

namespace {
//! A count above this is taken for garbage: the list is not read at all (not even clamped)
constexpr ::ARA::ARASize MAX_ARA_FACTORY_LIST_COUNT = 256;

muse::String joinWithCommas(const std::vector<muse::String>& parts)
{
    muse::String result;
    for (const muse::String& part : parts) {
        if (!result.isEmpty()) {
            result += u",";
        }
        result += part;
    }
    return result;
}
}

namespace muse::vst::ara {
void addAraAttributes(const ::ARA::ARAFactory& factory, audioplugins::PluginMeta& meta)
{
    using namespace ::ARA;

    meta.attributes[ARA_ATTRIBUTE] = u"true";

    if (ARA_IMPLEMENTS_FIELD(&factory, ARAFactory, highestSupportedApiGeneration)) {
        meta.attributes[ARA_API_GENERATIONS_ATTRIBUTE]
            = muse::String::number(static_cast<int>(factory.lowestSupportedApiGeneration))
              + u"-" + muse::String::number(static_cast<int>(factory.highestSupportedApiGeneration));
    }

    if (ARA_IMPLEMENTS_FIELD(&factory, ARAFactory, supportedPlaybackTransformationFlags)) {
        meta.attributes[ARA_PLAYBACK_TRANSFORMATIONS_ATTRIBUTE]
            = muse::String::number(static_cast<int>(factory.supportedPlaybackTransformationFlags));
    }

    if (ARA_IMPLEMENTS_FIELD(&factory, ARAFactory, analyzeableContentTypes)
        && factory.analyzeableContentTypes && factory.analyzeableContentTypesCount > MAX_ARA_FACTORY_LIST_COUNT) {
        LOGW() << "ARA factory declares " << factory.analyzeableContentTypesCount
               << " analyzeable content types, ignoring the list";
    } else if (ARA_IMPLEMENTS_FIELD(&factory, ARAFactory, analyzeableContentTypes)
               && factory.analyzeableContentTypes && factory.analyzeableContentTypesCount > 0) {
        std::vector<muse::String> types;
        for (ARASize i = 0; i < factory.analyzeableContentTypesCount; ++i) {
            types.push_back(muse::String::number(static_cast<int>(factory.analyzeableContentTypes[i])));
        }
        meta.attributes[ARA_CONTENT_TYPES_ATTRIBUTE] = joinWithCommas(types);
    }

    std::vector<muse::String> archiveIds;
    if (ARA_IMPLEMENTS_FIELD(&factory, ARAFactory, documentArchiveID) && factory.documentArchiveID) {
        archiveIds.push_back(muse::String::fromUtf8(factory.documentArchiveID));
    }
    if (ARA_IMPLEMENTS_FIELD(&factory, ARAFactory, compatibleDocumentArchiveIDs)
        && factory.compatibleDocumentArchiveIDs && factory.compatibleDocumentArchiveIDsCount > MAX_ARA_FACTORY_LIST_COUNT) {
        LOGW() << "ARA factory declares " << factory.compatibleDocumentArchiveIDsCount
               << " compatible document archive IDs, ignoring the list";
    } else if (ARA_IMPLEMENTS_FIELD(&factory, ARAFactory, compatibleDocumentArchiveIDs)
               && factory.compatibleDocumentArchiveIDs) {
        for (ARASize i = 0; i < factory.compatibleDocumentArchiveIDsCount; ++i) {
            if (factory.compatibleDocumentArchiveIDs[i]) {
                archiveIds.push_back(muse::String::fromUtf8(factory.compatibleDocumentArchiveIDs[i]));
            }
        }
    }
    if (!archiveIds.empty()) {
        meta.attributes[ARA_DOCUMENT_ARCHIVE_IDS_ATTRIBUTE] = joinWithCommas(archiveIds);
    }
}

std::optional<size_t> araMainFactoryClassIndex(const std::vector<std::pair<std::string, std::string> >& classes,
                                               const std::string& effectClassName)
{
    // several plug-ins in one binary: the ARA main factory and the audio effect class have the same name (ARAVST3.h)
    size_t effectClassCount = 0;
    std::optional<size_t> firstAraClass;
    for (size_t i = 0; i < classes.size(); ++i) {
        const auto& [category, name] = classes[i];
        if (category == kVstAudioEffectClass) {
            ++effectClassCount;
        } else if (category == kARAMainFactoryClass) {
            if (name == effectClassName) {
                return i;
            }
            if (!firstAraClass) {
                firstAraClass = i;
            }
        }
    }

    // no match by name: only a module with a single effect class can have just one ARA class that belongs to it
    if (effectClassCount == 1) {
        return firstAraClass;
    }

    return std::nullopt;
}

bool addAraAttributes(const PluginFactory& factory, const std::string& effectClassName, audioplugins::PluginMeta& meta)
{
    const auto classInfos = factory.classInfos();

    std::vector<std::pair<std::string, std::string> > classes;
    classes.reserve(classInfos.size());
    for (const ClassInfo& classInfo : classInfos) {
        classes.emplace_back(classInfo.category(), classInfo.name());
    }

    const std::optional<size_t> index = araMainFactoryClassIndex(classes, effectClassName);
    if (!index) {
        return false;
    }

    const ClassInfo& classInfo = classInfos[*index];

    // the instance owns the ARAFactory's validity: use it, then let go of it
    Steinberg::IPtr< ::ARA::IMainFactory > mainFactory = factory.createInstance< ::ARA::IMainFactory >(classInfo.ID());
    if (!mainFactory) {
        return false;
    }

    const ::ARA::ARAFactory* araFactory = mainFactory->getFactory();
    if (!araFactory) {
        return false;
    }

    addAraAttributes(*araFactory, meta);
    return true;
}
}
