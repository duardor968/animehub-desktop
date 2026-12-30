#include "app/focus_path.h"

#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <memory>

using animehub::app::FocusPath;
using animehub::app::InputModality;

namespace {
constexpr qreal kTabs = 40;
}

// The keyboard through a page: Tab takes the rows of a list as they are seen, and what it reaches
// is brought into view, clear of what lies over the edges.
class FocusPathTest final : public QObject {
    Q_OBJECT

private slots:
    void init() {
        // As a page made by a Repeater has.
        engine_.rootContext()->setContextProperty(QStringLiteral("index"), 1);
        QQmlComponent component(&engine_);
        component.setData(R"(
            import QtQuick
            Window {
                width: 300; height: 300; visible: true
                property alias list: list
                property alias page: page
                component Stop: Rectangle { activeFocusOnTab: true; width: 100; height: 30 }
                ListView {
                    id: list
                    property real pinnedTop: 0
                    property real pinnedBottom: 0
                    width: 300; height: 300
                    model: 40
                    header: Stop { objectName: "header" }
                    footer: Stop { objectName: "footer" }
                    delegate: Stop { required property int index; objectName: index; height: 50 }
                }
                Flickable {
                    id: page
                    property bool settling: false
                    width: 300; height: 300; visible: !list.visible
                    contentHeight: 1000
                    Stop { objectName: "first"; y: 0 }
                    Stop { objectName: "low"; y: 700 }
                    Stop { objectName: "tall"; y: 740; height: 400 }
                }
            }
        )",
                          QUrl());
        root_.reset(component.create());
        QVERIFY2(root_, qPrintable(component.errorString()));
        window_ = qobject_cast<QQuickWindow*>(root_.get());
        QVERIFY(window_ && QTest::qWaitForWindowExposed(window_));
        window_->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window_));
        list_ = root_->property("list").value<QQuickItem*>();
        page_ = root_->property("page").value<QQuickItem*>();
        modality_ = std::make_unique<InputModality>();
        new FocusPath(window_, modality_.get(), kTabs);
    }
    void cleanup() {
        root_.reset();
        modality_.reset();
    }

    void tabTakesTheRowsAsTheyAreSeen() {
        // Down and back up: the rows above are made after the ones below them.
        QVERIFY(QMetaObject::invokeMethod(list_, "positionViewAtEnd"));
        QTRY_VERIFY(row(39));
        list_->setProperty("contentY", 900);
        QTRY_VERIFY(row(22));
        row(22)->forceActiveFocus(Qt::TabFocusReason);
        for (const int next : {23, 24, 25, 26, 27, 28}) {
            QTest::keyClick(window_, Qt::Key_Tab);
            QCOMPARE(focused(), QString::number(next));
            QTRY_VERIFY(seen(row(next)) && row(next + 1));
        }
        for (int next = 27; next >= 1; --next) {
            QTest::keyClick(window_, Qt::Key_Tab, Qt::ShiftModifier);
            QCOMPARE(focused(), QString::number(next));
            QTRY_VERIFY(seen(row(next)) && row(next - 1));
        }
        for (const auto* last : {"0", "header"}) {
            QTest::keyClick(window_, Qt::Key_Tab, Qt::ShiftModifier);
            QCOMPARE(focused(), QString::fromLatin1(last));
        }
    }

    void whatItReachesComesClearOfTheEdges() {
        list_->setProperty("visible", false);
        QTest::keyClick(window_, Qt::Key_Tab);
        QCOMPARE(focused(), QStringLiteral("first"));
        QTest::keyClick(window_, Qt::Key_Tab);
        QCOMPARE(focused(), QStringLiteral("low"));
        QTRY_COMPARE(page_->property("contentY").toReal(), 446.0); // 700 + 30 + 16 - 300
        // Taller than the room: from its top, under the window's tabs.
        QTest::keyClick(window_, Qt::Key_Tab);
        QTRY_COMPARE(page_->property("contentY").toReal(), 684.0); // 740 - 40 - 16
        QTest::keyClick(window_, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_COMPARE(page_->property("contentY").toReal(), 644.0);
        QTest::keyClick(window_, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_COMPARE(page_->property("contentY").toReal(), 0.0); // never past the start
    }

    void aPageSaysWhatItPinsOverItsEdges() {
        list_->setProperty("pinnedTop", 100);
        list_->setProperty("pinnedBottom", 80);
        QTest::keyClick(window_, Qt::Key_Tab);
        for (int next = 0; next < 6; ++next) {
            QTest::keyClick(window_, Qt::Key_Tab);
            QCOMPARE(focused(), QString::number(next));
        }
        // The sixth row ends at 30 + 6 × 50, and the last 80 are covered.
        QTRY_COMPARE(list_->mapToScene({}).y() + bottomOf(row(5)), 300.0 - 80 - 16);
        list_->setProperty("contentY", 400);
        row(9)->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE(row(9)->mapToScene({}).y(), 116.0);
    }

    void whatIsOnItsWayIsLookedForWhereItGoes() {
        list_->setVisible(false);
        page_->setProperty("settling", true);
        auto* first = page_->findChild<QQuickItem*>(QStringLiteral("first"));
        auto* low = page_->findChild<QQuickItem*>(QStringLiteral("low"));
        QVERIFY(first && low);
        QTest::keyClick(window_, Qt::Key_Tab);
        QCOMPARE(focused(), QStringLiteral("first"));
        QTest::keyClick(window_, Qt::Key_Tab);
        QCOMPARE(focused(), QStringLiteral("low"));
        QCoreApplication::processEvents();
        QCOMPARE(page_->property("contentY").toReal(), 0.0);
        low->setY(400);
        page_->setProperty("settling", false);
        QCOMPARE(page_->property("contentY").toReal(), 146.0); // 400 + 30 + 16 - 300
        // Once: what is looked at afterwards stays.
        page_->setProperty("contentY", 0);
        page_->setProperty("settling", true);
        page_->setProperty("settling", false);
        QCoreApplication::processEvents();
        QCOMPARE(page_->property("contentY").toReal(), 0.0);
    }

    void thePointerMovesNothing() {
        QTest::mouseClick(window_, Qt::LeftButton, {}, QPoint(250, 10));
        QVERIFY(row(6));
        row(6)->forceActiveFocus(Qt::MouseFocusReason);
        QCoreApplication::processEvents();
        QCOMPARE(list_->property("contentY").toReal(), -30.0); // the header is before the start
    }

private:
    [[nodiscard]] QQuickItem* row(int index) const {
        QQuickItem* item = nullptr;
        QMetaObject::invokeMethod(list_, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, item),
                                  Q_ARG(int, index));
        return item;
    }
    [[nodiscard]] QString focused() const {
        const auto* item = window_->activeFocusItem();
        return item ? item->objectName() : QString();
    }
    [[nodiscard]] static qreal bottomOf(const QQuickItem* item) {
        return item->mapToScene({0, item->height()}).y();
    }
    [[nodiscard]] static bool seen(const QQuickItem* item) {
        return item && item->mapToScene({}).y() >= kTabs && bottomOf(item) <= 300;
    }

    QQmlEngine engine_;
    std::unique_ptr<QObject> root_;
    std::unique_ptr<InputModality> modality_;
    QQuickWindow* window_ = nullptr;
    QQuickItem* list_ = nullptr;
    QQuickItem* page_ = nullptr;
};

QTEST_MAIN(FocusPathTest)
#include "focus_path_test.moc"
