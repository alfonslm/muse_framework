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

#include <memory>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlNetworkAccessManagerFactory>
#include <QQuickItem>

#include "global/types/mnemonicstring.h"

// FontDaw (FD-443 untrusted-names-in-rich-text-labels): the label itself, with an engine that notes every request

using namespace muse;

namespace {
const QString IMAGE = "<img src=\"http://localhost:1/x.png\">";

class NotingManager : public QNetworkAccessManager
{
public:
    NotingManager(QStringList& requests, QObject* parent)
        : QNetworkAccessManager(parent), m_requests(requests) {}

protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice* data) override
    {
        m_requests << request.url().toString();
        return QNetworkAccessManager::createRequest(op, request, data);
    }

private:
    QStringList& m_requests;
};

class NotingFactory : public QQmlNetworkAccessManagerFactory
{
public:
    QNetworkAccessManager* create(QObject* parent) override { return new NotingManager(requests, parent); }

    QStringList requests;
};
}

class UiComponents_StyledTextLabelTests : public ::testing::Test
{
protected:
    void SetUp() override { m_engine.setNetworkAccessManagerFactory(&m_factory); }

    //! What the engine is asked for when the label shows the text
    QStringList requestsFor(const QString& text, const QVariantMap& properties = {})
    {
        m_factory.requests.clear();

        QQmlComponent component(&m_engine, QUrl::fromLocalFile(QString(muse_uicomponents_qml_tests_DATA_ROOT) + "/StyledTextLabel.qml"));
        QVariantMap all = properties;
        all["text"] = text;
        std::unique_ptr<QObject> label(component.createWithInitialProperties(all));
        EXPECT_TRUE(label) << component.errorString().toStdString();

        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 200) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }

        return m_factory.requests;
    }

    NotingFactory m_factory;
    QQmlEngine m_engine;
};

//! The probe works: as rich text the image is asked for
TEST_F(UiComponents_StyledTextLabelTests, AnImageInRichTextIsAskedFor)
{
    EXPECT_FALSE(requestsFor(IMAGE, { { "textFormat", Qt::AutoText } }).empty());
    EXPECT_FALSE(requestsFor(IMAGE, { { "textFormat", Qt::RichText } }).empty());
}

TEST_F(UiComponents_StyledTextLabelTests, ByDefaultAnImageIsText)
{
    EXPECT_EQ(requestsFor(IMAGE), QStringList());
    EXPECT_EQ(requestsFor("Violin " + IMAGE + " <b>1</b>"), QStringList());
}

//! A menu item's title: underlined, so it has to be rich text
TEST_F(UiComponents_StyledTextLabelTests, AnImageInAnUnderlinedTitleIsText)
{
    const MnemonicString title(TranslatableString::untranslatable(u"&Open " + String::fromQString(IMAGE)));

    EXPECT_EQ(requestsFor(title.qTranslatedWithMnemonicUnderline(), { { "textFormat", Qt::RichText } }), QStringList());
}
