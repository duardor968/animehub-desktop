#include "app/window_rest.h"

#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>

#include <memory>

using animehub::app::WindowRest;
using namespace std::chrono_literals;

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
        new WindowRest(window_, 50ms);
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

    // Hidden, Qt gives it all back at once unless told not to: whoever comes back in a moment
    // would wait for it.
    void backInTimeEverythingIsStillThere() {
        new WindowRest(window_, 1h);
        QSignalSpy given(window_, &QQuickWindow::sceneGraphInvalidated);
        window_->hide();
        QTest::qWait(100);
        QVERIFY(window_->isSceneGraphInitialized());
        window_->show();
        QVERIFY(QTest::qWaitForWindowExposed(window_));
        QCOMPARE(given.size(), 0);
    }

    void onTheScreenItNeverRests() {
        new WindowRest(window_, 50ms);
        QSignalSpy given(window_, &QQuickWindow::sceneGraphInvalidated);
        window_->hide();
        window_->show();
        QTest::qWait(200);
        QCOMPARE(given.size(), 0);
        QVERIFY(window_->isSceneGraphInitialized());
    }

    // Started in the tray: nothing was ever drawn.
    void aWindowNeverShownRests() {
        root_.reset();
        QQuickWindow window;
        auto* item = new QQuickItem(window.contentItem());
        new WindowRest(&window, 50ms);
        QSignalSpy drawn(&window, &QQuickWindow::frameSwapped);
        window.show();
        QTRY_VERIFY(drawn.size() >= 3);
        QCOMPARE(item->window(), &window);
    }

private:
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
