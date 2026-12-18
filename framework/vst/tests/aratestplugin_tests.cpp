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

// Tests against Celemony's ARATestPlugIn (built by tests/aratestplugin, Linux only).
// Covers worklist items F1 (the test plug-in builds and loads) and A2 (the scan detects ARA).
// Binding to a document (A3), graph edits (B3) and save/load (B6) follow in step 4.

#include <gtest/gtest.h>

#include "global/io/path.h"

#include "vst/ara/arapluginattrs.h"
#include "vst/internal/vstpluginmetareader.h"

using namespace muse;
using namespace muse::vst;
using namespace muse::vst::ara;

TEST(Vst_AraTestPlugInTests, ScanFindsTheTestPlugInAsAra)
{
    const VstPluginMetaReader reader;

    const auto result = reader.readMeta(io::path_t(MUSE_ARA_TEST_PLUGIN_PATH));

    ASSERT_TRUE(result.ret) << result.ret.toString();
    ASSERT_EQ(result.val.size(), 1u);

    const audioplugins::PluginMeta& meta = result.val.front();
    EXPECT_EQ(meta.id, "ARATestPlugIn");
    EXPECT_EQ(meta.vendor, "ARA SDK Examples");
    EXPECT_EQ(meta.attributeVal(ARA_ATTRIBUTE), u"true");
    EXPECT_EQ(meta.attributeVal(ARA_CHECKED_ATTRIBUTE), u"true");
    EXPECT_EQ(meta.attributeVal(ARA_API_GENERATIONS_ATTRIBUTE), u"3-6");
    EXPECT_TRUE(meta.attributeVal(ARA_DOCUMENT_ARCHIVE_IDS_ATTRIBUTE)
                .contains(u"org.ara-audio.examples.testplugin.aradocumentarchive.version1"));
    EXPECT_FALSE(meta.attributeVal(ARA_CONTENT_TYPES_ATTRIBUTE).isEmpty());
}

TEST(Vst_AraTestPlugInTests, ScannedTestPlugInNeedsNoRereading)
{
    const VstPluginMetaReader reader;

    const auto result = reader.readMeta(io::path_t(MUSE_ARA_TEST_PLUGIN_PATH));

    ASSERT_TRUE(result.ret) << result.ret.toString();
    ASSERT_FALSE(result.val.empty());
    EXPECT_FALSE(reader.needsRereading(result.val.front()));
}
