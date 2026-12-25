#include "app/window_rest.h"

#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>

#include <private/qfontengine_p.h>
#include <private/qquickitem_p.h>
#include <private/qrawfont_p.h>
#include <private/qsgadaptationlayer_p.h>
#include <private/qsgdistancefieldglyphnode_p_p.h>

#include <memory>
#include <typeinfo>

using animehub::app::WindowRest;
using namespace std::chrono_literals;

namespace {

bool nothingPlays() {
    return false;
}

// How the first glyphs under a node are drawn.
const QSGDistanceFieldTextMaterial* glyphsUnder(const QSGNode* node) {
    if (!node) {
        return nullptr;
    }
    if (node->type() == QSGNode::GeometryNodeType) {
        if (const auto* glyphs = dynamic_cast<const QSGDistanceFieldTextMaterial*>(
                static_cast<const QSGGeometryNode*>(node)->material())) {
            return glyphs;
        }
    }
    for (const auto* child = node->firstChild(); child; child = child->nextSibling()) {
        if (const auto* glyphs = glyphsUnder(child)) {
            return glyphs;
        }
    }
    return nullptr;
}

} // namespace

// A window in the tray gives its graphics back, and comes back as it was left.
class WindowRestTest final : public QObject {
    Q_OBJECT

private slots:
    void init() {
        QQmlComponent component(&engine_);
        component.setData(R"(
            import QtQuick
            Window {
                width: 300; height: 300; visible: true
                property alias list: list
                property alias text: text
                ListView {
                    id: list
                    width: 300; height: 200
                    model: 40
                    delegate: Rectangle { required property int index; width: 300; height: 50 }
                }
                TextInput { id: text; y: 220; width: 300; focus: true }
                property alias steady: steady
                property alias changed: changed
                property alias above: above
                property alias below: below
                Text { id: above; y: 210 }
                Text { id: steady; y: 250; text: "Animes" }
                Text { id: changed; y: 270; text: "Ep. 4" }
                Text { id: below; y: 230 }
            }
        )",
                          QUrl());
        root_.reset(component.create());
        QVERIFY2(root_, qPrintable(component.errorString()));
        window_ = qobject_cast<QQuickWindow*>(root_.get());
        QVERIFY(window_ && QTest::qWaitForWindowExposed(window_));
        QTRY_VERIFY(window_->isSceneGraphInitialized());
    }

    void cleanup() {
        root_.reset();
    }

    void aHiddenWindowGivesItsGraphicsBack() {
        auto* rest = new WindowRest(window_, nothingPlays);
        QSignalSpy given(window_, &QQuickWindow::sceneGraphInvalidated);
        auto* list = root_->property("list").value<QQuickItem*>();
        auto* text = root_->property("text").value<QQuickItem*>();
        list->setProperty("contentY", 620.0);
        list->setProperty("currentIndex", 14);
        text->setProperty("text", QStringLiteral("frie"));
        text->setProperty("cursorPosition", 2);

        // Again and again, with nothing lost on the way.
        for (int round = 1; round <= 5; ++round) {
            window_->hide();
            rest->patience().start(0ms);
            QTRY_COMPARE(given.size(), round);
            QVERIFY(!window_->isSceneGraphInitialized());
            QSignalSpy drawn(window_, &QQuickWindow::frameSwapped);
            window_->show();
            // The frames until it is seen are asked for by itself.
            QTRY_VERIFY(drawn.size() >= 3);
            QVERIFY(window_->isSceneGraphInitialized());
        }

        QCOMPARE(root_->property("list").value<QQuickItem*>(), list);
        QCOMPARE(list->property("contentY").toReal(), 620.0);
        QCOMPARE(list->property("currentIndex").toInt(), 14);
        QCOMPARE(text->property("text").toString(), QStringLiteral("frie"));
        QCOMPARE(text->property("cursorPosition").toInt(), 2);
        QCOMPARE(window_->activeFocusItem(), text);
    }

    // Hidden, Qt gives it all back at once unless told not to: whoever comes back after an episode
    // would wait for it.
    void itWaitsForWhoWatchesAnEpisode() {
        auto* rest = new WindowRest(window_, nothingPlays);
        QSignalSpy given(window_, &QQuickWindow::sceneGraphInvalidated);
        QVERIFY(!rest->patience().isActive());
        window_->hide();
        QVERIFY(rest->patience().isActive());
        QCOMPARE(rest->patience().intervalAsDuration(), 45min);
        QVERIFY(window_->isSceneGraphInitialized());
        window_->show();
        QVERIFY(!rest->patience().isActive());
        QVERIFY(QTest::qWaitForWindowExposed(window_));
        QCOMPARE(given.size(), 0);
        QVERIFY(window_->isSceneGraphInitialized());
        // The next time it waits as long again.
        window_->hide();
        QVERIFY(rest->patience().remainingTimeAsDuration() > 40min);
    }

    // A film is longer than the wait.
    void itWaitsWhileSomethingPlays() {
        bool playing = true;
        auto* rest = new WindowRest(window_, [&playing] { return playing; });
        QSignalSpy given(window_, &QQuickWindow::sceneGraphInvalidated);
        QSignalSpy due(&rest->patience(), &QTimer::timeout);
        window_->hide();
        rest->patience().start(0ms);
        QTRY_COMPARE(due.size(), 1);
        QVERIFY(rest->patience().isActive());
        QCOMPARE(rest->patience().intervalAsDuration(), 45min);
        QCOMPARE(given.size(), 0);
        playing = false;
        rest->patience().start(0ms);
        QTRY_COMPARE(given.size(), 1);
        QVERIFY(!rest->patience().isActive());
    }

    // The letters come back with the edges they had, those that changed and those that did not.
    void theLettersComeBackAsTheyWere() {
        // Grey, or coloured for the pixels of the screen.
        const auto edges = [this](const char* name) {
            const auto* drawn = glyphsOf(name);
            return !drawn ? QString()
                   : typeid(*drawn) == typeid(QSGDistanceFieldTextMaterial)
                       ? QStringLiteral("grey")
                       : QStringLiteral("coloured");
        };
        QTRY_COMPARE(edges("changed"), QStringLiteral("coloured"));
        QSignalSpy drawn(window_, &QQuickWindow::frameSwapped);
        root_->property("changed").value<QQuickItem*>()->setProperty("text",
                                                                     QStringLiteral("Ep. 5"));
        // Qt draws it so since 6.12; once it does not, WindowRest has nothing to remember.
        QTRY_COMPARE(edges("changed"), QStringLiteral("grey"));
        QTRY_VERIFY(!drawn.isEmpty());

        auto* rest = new WindowRest(window_, nothingPlays);
        // Twice: it also remembers what it put back.
        for (int round = 0; round < 2; ++round) {
            QSignalSpy given(window_, &QQuickWindow::sceneGraphInvalidated);
            window_->hide();
            rest->patience().start(0ms);
            QTRY_COMPARE(given.size(), 1);
            drawn.clear();
            window_->show();
            QTRY_VERIFY(drawn.size() >= 3);
            QCOMPARE(edges("changed"), QStringLiteral("grey"));
            QCOMPARE(edges("steady"), QStringLiteral("coloured"));
        }
    }

    // Two widths of a font share its letters, those of the first one drawn, as two optical sizes
    // do: after the rest the first one is the same.
    void theLettersComeBackFromTheSameFont() {
        const auto width = [this](const char* name) {
            const auto& font = glyphsOf(name)->glyphCache()->referenceFont();
            return static_cast<int>(QRawFontPrivate::get(font)->fontEngine->fontDef.stretch);
        };
        QTRY_VERIFY(glyphsOf("steady"));
        const int before = width("steady");
        // One made before it and one after it, whichever way the scene is made again.
        for (const auto* later : {"above", "below"}) {
            auto* text = root_->property(later).value<QQuickItem*>();
            auto font = text->property("font").value<QFont>();
            font.setStretch(150);
            text->setProperty("font", font);
            text->setProperty("text", QStringLiteral("Animes"));
            QTRY_VERIFY(glyphsOf(later));
            QCOMPARE(width(later), before);
        }
        auto* rest = new WindowRest(window_, nothingPlays);
        for (int round = 0; round < 2; ++round) {
            QSignalSpy given(window_, &QQuickWindow::sceneGraphInvalidated);
            window_->hide();
            rest->patience().start(0ms);
            QTRY_COMPARE(given.size(), 1);
            QSignalSpy drawn(window_, &QQuickWindow::frameSwapped);
            window_->show();
            QTRY_VERIFY(drawn.size() >= 3);
            for (const auto* name : {"steady", "above", "below"}) {
                QCOMPARE(width(name), before);
            }
        }
    }

    // Started in the tray: nothing was ever drawn.
    void aWindowNeverShownRests() {
        root_.reset();
        QQuickWindow window;
        auto* item = new QQuickItem(window.contentItem());
        new WindowRest(&window, nothingPlays);
        QSignalSpy drawn(&window, &QQuickWindow::frameSwapped);
        window.show();
        QTRY_VERIFY(drawn.size() >= 3);
        QCOMPARE(item->window(), &window);
    }

    // Shown and hidden again before it was seen: the next time it waits for its frames as well.
    void hiddenBeforeItWasSeenItWaitsAgain() {
        root_.reset();
        QQuickWindow window;
        auto* rest = new WindowRest(&window, nothingPlays);
        window.show();
        QVERIFY(rest->covers());
        window.hide();
        QVERIFY(rest->patience().isActive());
        window.show();
        QVERIFY(rest->covers());
        QTRY_VERIFY(!rest->covers());
        // Seen by now, it has nothing to wait for.
        window.hide();
        window.show();
        QVERIFY(!rest->covers());
    }

private:
    const QSGDistanceFieldTextMaterial* glyphsOf(const char* name) const {
        auto* item = root_->property(name).value<QQuickItem*>();
        return glyphsUnder(QQuickItemPrivate::get(item)->paintNode);
    }

    QQmlEngine engine_;
    std::unique_ptr<QObject> root_;
    QQuickWindow* window_ = nullptr;
};

int main(int argc, char** argv) {
    // The render loop of the app, whose scene can be given back; with no card to draw on.
    qputenv("QT_QUICK_BACKEND", "rhi");
    qputenv("QSG_RHI_BACKEND", "null");
    qputenv("QSG_RENDER_LOOP", "threaded");
    QGuiApplication app(argc, argv);
    WindowRestTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "window_rest_test.moc"
