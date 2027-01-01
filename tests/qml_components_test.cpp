#include <QCoreApplication>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QWheelEvent>
#include <QtQuickTest>

Q_IMPORT_QML_PLUGIN(AnimeHub_ControlsPlugin)

namespace {

class WheelEventSender : public QObject {
    Q_OBJECT

public:
    Q_INVOKABLE void send(QQuickItem* item, int pixelX, int pixelY, int angleX, int angleY,
                          int modifiers = 0) const {
        if (!item)
            return;
        const auto center = item->boundingRect().center();
        sendAt(item, center.x(), center.y(), pixelX, pixelY, angleX, angleY, modifiers);
    }

    Q_INVOKABLE void sendAt(QQuickItem* item, qreal localX, qreal localY, int pixelX, int pixelY,
                            int angleX, int angleY, int modifiers = 0) const {
        if (!item || !item->window())
            return;
        auto* window = item->window();
        const auto pos = item->mapToScene(QPointF(localX, localY));
        QWheelEvent event(pos, window->mapToGlobal(pos), QPoint(pixelX, pixelY),
                          QPoint(angleX, angleY), Qt::NoButton, Qt::KeyboardModifiers(modifiers),
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window, &event);
    }
};

class Setup : public QObject {
    Q_OBJECT

public slots:
    void qmlEngineAvailable(QQmlEngine* engine) {
        engine->rootContext()->setContextProperty(QStringLiteral("wheelEvents"), &sender_);
    }

private:
    WheelEventSender sender_;
};

} // namespace

QUICK_TEST_MAIN_WITH_SETUP(qml_components, Setup)

#include "qml_components_test.moc"
