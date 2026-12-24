#include "app/tool_tip.h"

#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QtQuickTest>

Q_IMPORT_QML_PLUGIN(AnimeHub_ControlsPlugin)

// As main() leaves the engine: the pages of both styles share AnimeHub's tooltip.
class Setup : public QObject {
    Q_OBJECT

public slots:
    void qmlEngineAvailable(QQmlEngine* engine) {
        QVERIFY(animehub::app::shareToolTip(*engine));
    }
};

QUICK_TEST_MAIN_WITH_SETUP(controls, Setup)

#include "controls_test.moc"
