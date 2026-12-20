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

#include <gtest/gtest.h>

#include "ARA_API/ARAInterface.h"
#include "ARA_API/ARAVST3.h"

#include "vst/ara/arapluginattrs.h"
#include "vst/ara/araplugininfo.h"
#include "vst/internal/vstpluginmetareader.h"

using namespace muse;
using namespace muse::vst;
using namespace muse::vst::ara;

namespace {
const ARA::ARAContentType CONTENT_TYPES[] = { ARA::kARAContentTypeNotes, ARA::kARAContentTypeTempoEntries };
const ARA::ARAPersistentID COMPATIBLE_IDS[] = { "com.example.archive.v1", nullptr, "com.example.archive.v0" };

ARA::ARAFactory makeFactory()
{
    ARA::ARAFactory factory = {};
    factory.structSize = sizeof(ARA::ARAFactory);
    factory.lowestSupportedApiGeneration = ARA::kARAAPIGeneration_2_0_Draft;
    factory.highestSupportedApiGeneration = ARA::kARAAPIGeneration_2_0_Final;
    factory.documentArchiveID = "com.example.archive.v2";
    factory.compatibleDocumentArchiveIDsCount = 3;
    factory.compatibleDocumentArchiveIDs = COMPATIBLE_IDS;
    factory.analyzeableContentTypesCount = 2;
    factory.analyzeableContentTypes = CONTENT_TYPES;
    factory.supportedPlaybackTransformationFlags = ARA::kARAPlaybackTransformationTimestretch
                                                   | ARA::kARAPlaybackTransformationTimestretchReflectingTempo;
    return factory;
}
}

TEST(Vst_AraPluginInfoTests, AddsAllAttributesFromAFullFactory)
{
    const ARA::ARAFactory factory = makeFactory();
    audioplugins::PluginMeta meta;

    addAraAttributes(factory, meta);

    EXPECT_EQ(meta.attributeVal(ARA_ATTRIBUTE), u"true");
    EXPECT_EQ(meta.attributeVal(ARA_API_GENERATIONS_ATTRIBUTE),
              String::number(static_cast<int>(ARA::kARAAPIGeneration_2_0_Draft)) + u"-"
              + String::number(static_cast<int>(ARA::kARAAPIGeneration_2_0_Final)));
    EXPECT_EQ(meta.attributeVal(ARA_PLAYBACK_TRANSFORMATIONS_ATTRIBUTE),
              String::number(static_cast<int>(factory.supportedPlaybackTransformationFlags)));
    EXPECT_EQ(meta.attributeVal(ARA_CONTENT_TYPES_ATTRIBUTE),
              String::number(static_cast<int>(ARA::kARAContentTypeNotes)) + u","
              + String::number(static_cast<int>(ARA::kARAContentTypeTempoEntries)));
    // the main ID first, then the compatible ones; the null entry is skipped
    EXPECT_EQ(meta.attributeVal(ARA_DOCUMENT_ARCHIVE_IDS_ATTRIBUTE),
              u"com.example.archive.v2,com.example.archive.v1,com.example.archive.v0");
    // set by the reader, not by this function
    EXPECT_TRUE(meta.attributes.find(ARA_CHECKED_ATTRIBUTE) == meta.attributes.cend());
}

TEST(Vst_AraPluginInfoTests, SkipsFieldsBeyondStructSize)
{
    ARA::ARAFactory factory = makeFactory();
    // an older plug-in whose struct ends after the API generations
    factory.structSize = ARA_IMPLEMENTED_STRUCT_SIZE(ARAFactory, highestSupportedApiGeneration);
    audioplugins::PluginMeta meta;

    addAraAttributes(factory, meta);

    EXPECT_EQ(meta.attributeVal(ARA_ATTRIBUTE), u"true");
    EXPECT_FALSE(meta.attributeVal(ARA_API_GENERATIONS_ATTRIBUTE).isEmpty());
    EXPECT_TRUE(meta.attributes.find(ARA_DOCUMENT_ARCHIVE_IDS_ATTRIBUTE) == meta.attributes.cend());
    EXPECT_TRUE(meta.attributes.find(ARA_CONTENT_TYPES_ATTRIBUTE) == meta.attributes.cend());
    EXPECT_TRUE(meta.attributes.find(ARA_PLAYBACK_TRANSFORMATIONS_ATTRIBUTE) == meta.attributes.cend());
}

TEST(Vst_AraPluginInfoTests, SkipsNullArraysAndStrings)
{
    ARA::ARAFactory factory = makeFactory();
    factory.documentArchiveID = nullptr;
    factory.compatibleDocumentArchiveIDs = nullptr;
    factory.analyzeableContentTypes = nullptr;
    audioplugins::PluginMeta meta;

    addAraAttributes(factory, meta);

    EXPECT_EQ(meta.attributeVal(ARA_ATTRIBUTE), u"true");
    EXPECT_FALSE(meta.attributeVal(ARA_PLAYBACK_TRANSFORMATIONS_ATTRIBUTE).isEmpty());
    EXPECT_TRUE(meta.attributes.find(ARA_DOCUMENT_ARCHIVE_IDS_ATTRIBUTE) == meta.attributes.cend());
    EXPECT_TRUE(meta.attributes.find(ARA_CONTENT_TYPES_ATTRIBUTE) == meta.attributes.cend());
}

TEST(Vst_AraPluginInfoTests, ReaderAsksForRereadingEntriesWithoutTheMark)
{
    const VstPluginMetaReader reader;

    audioplugins::PluginMeta oldEntry;
    EXPECT_TRUE(reader.needsRereading(oldEntry));

    audioplugins::PluginMeta checkedEntry;
    checkedEntry.attributes.emplace(ARA_CHECKED_ATTRIBUTE, u"true");
    EXPECT_FALSE(reader.needsRereading(checkedEntry));
}

TEST(Vst_AraPluginInfoTests, ReaderMarksAFailedRereadSoThatItIsNotAskedAgain)
{
    const VstPluginMetaReader reader;

    audioplugins::PluginMeta entry;
    ASSERT_TRUE(reader.needsRereading(entry));

    reader.markRereadFailed(entry);

    EXPECT_EQ(entry.attributeVal(ARA_CHECKED_ATTRIBUTE), u"failed");
    EXPECT_FALSE(reader.needsRereading(entry));
}

TEST(Vst_AraPluginInfoTests, DoesNotReadListsWithAGarbageCount)
{
    // the arrays are small and valid: the point is that the huge counts are never followed
    ARA::ARAFactory factory = makeFactory();
    factory.analyzeableContentTypesCount = 100000;
    factory.compatibleDocumentArchiveIDsCount = 100000;
    audioplugins::PluginMeta meta;

    addAraAttributes(factory, meta);

    EXPECT_EQ(meta.attributeVal(ARA_ATTRIBUTE), u"true");
    EXPECT_FALSE(meta.attributeVal(ARA_API_GENERATIONS_ATTRIBUTE).isEmpty());
    EXPECT_TRUE(meta.attributes.find(ARA_CONTENT_TYPES_ATTRIBUTE) == meta.attributes.cend());
    // documentArchiveID is no list: it is still there, the compatible IDs are not
    EXPECT_EQ(meta.attributeVal(ARA_DOCUMENT_ARCHIVE_IDS_ATTRIBUTE), u"com.example.archive.v2");
}

namespace {
using ClassList = std::vector<std::pair<std::string, std::string> >;
const std::string EFFECT = kVstAudioEffectClass;
const std::string ARA_MAIN = kARAMainFactoryClass;
}

TEST(Vst_AraPluginInfoTests, MainFactoryClass_OneEffectAndOneAraClassWithDifferentNames)
{
    const ClassList classes { { EFFECT, "Synth" }, { ARA_MAIN, "Synth ARA" } };

    const std::optional<size_t> index = araMainFactoryClassIndex(classes, "Synth");

    ASSERT_TRUE(index.has_value());
    EXPECT_EQ(*index, 1u);
}

TEST(Vst_AraPluginInfoTests, MainFactoryClass_TwoEffectsAreMatchedByName)
{
    const ClassList classes {
        { EFFECT, "One" }, { EFFECT, "Two" },
        { ARA_MAIN, "One" }, { ARA_MAIN, "Two" },
    };

    ASSERT_TRUE(araMainFactoryClassIndex(classes, "One").has_value());
    EXPECT_EQ(*araMainFactoryClassIndex(classes, "One"), 2u);
    ASSERT_TRUE(araMainFactoryClassIndex(classes, "Two").has_value());
    EXPECT_EQ(*araMainFactoryClassIndex(classes, "Two"), 3u);
}

TEST(Vst_AraPluginInfoTests, MainFactoryClass_TwoEffectsAndAnAraClassMatchingNeither)
{
    const ClassList classes { { EFFECT, "One" }, { EFFECT, "Two" }, { ARA_MAIN, "Other" } };

    EXPECT_FALSE(araMainFactoryClassIndex(classes, "One").has_value());
    EXPECT_FALSE(araMainFactoryClassIndex(classes, "Two").has_value());
}

TEST(Vst_AraPluginInfoTests, MainFactoryClass_NoAraClass)
{
    const ClassList classes { { EFFECT, "One" }, { "Component Controller Class", "One" } };

    EXPECT_FALSE(araMainFactoryClassIndex(classes, "One").has_value());
}
