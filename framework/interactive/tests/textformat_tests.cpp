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

#include "interactive/iinteractive.h"
#include "interactive/qml/Muse/Interactive/errordetailsmodel.h"

using namespace muse;
using namespace muse::interactive;

// FontDaw (FD-443 untrusted-names-in-rich-text-labels)

TEST(Interactive_TextFormatTests, ADialogsTextIsPlainUnlessMarkupIsAskedFor)
{
    EXPECT_EQ(IInteractive::Text("a").format, IInteractive::TextFormat::PlainText);
    EXPECT_EQ(IInteractive::Text(std::string("a")).format, IInteractive::TextFormat::PlainText);
    EXPECT_EQ(IInteractive::Text().format, IInteractive::TextFormat::PlainText);
}

TEST(Interactive_TextFormatTests, ErrorDetailsKeepOnlyBold)
{
    ErrorDetailsModel model;
    model.load("<b>Incomplete measure</b>: \"<img src=\"http://example.com/x.png\"> & Co\" part score\nsecond");

    ASSERT_EQ(model.rowCount(), 2);
    const auto text = [&model](int row, const QByteArray& role) {
        return model.data(model.index(row, 0), model.roleNames().key(role)).toString();
    };

    EXPECT_EQ(text(0, "errorText"),
              QString("<b>Incomplete measure</b>: &quot;&lt;img src=&quot;http://example.com/x.png&quot;&gt; &amp; Co&quot; part score"));
    EXPECT_EQ(text(0, "errorPlainText"), QString("Incomplete measure: \"<img src=\"http://example.com/x.png\"> & Co\" part score"));
    EXPECT_EQ(text(1, "errorText"), QString("second"));
}
