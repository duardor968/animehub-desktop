#include "app/app_controller.h"
#include "http_test_server.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace animehub;
using animehub::testing::HttpTestServer;

namespace {

QByteArray fixture(const char* name) {
    QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/") + QLatin1StringView(name));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("missing fixture %s", name);
    }
    return file.readAll();
}

} // namespace

class AppControllerTest final : public QObject {
    Q_OBJECT

private slots:
    // Every page whose words or day move with the clock waits while the window is hidden, from
    // the start and whenever it goes back to the tray.
    void pagesStopTheirClocksWhileTheWindowIsHidden() {
        HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/home", fixture("home.json"));
        server.json("/api/v1/catalog", fixture("catalog.json"));
        server.json("/api/v1/schedule", fixture("schedule.json"));

        QTemporaryDir root;
        QVERIFY(root.isValid());
        app::AppPaths paths;
        paths.data = root.path();
        paths.downloads = root.filePath(QStringLiteral("downloads"));
        paths.apiBase = server.url(QStringLiteral("/api/v1/"));
        paths.isolated = true;
        paths.transfers = false;
        paths.smoke = true;
        paths.detectJDownloader = false;

        app::AppController controller(paths);
        QVERIFY2(controller.ready(), qPrintable(controller.problem()));
        controller.start();
        controller.catalog()->start();
        QTRY_VERIFY(controller.catalog()->recentEpisodes()->rowCount() > 0);

        controller.history()->setActive(true);
        controller.stats()->setActive(true);
        controller.yearInReview()->setActive(true);
        controller.libraryAnime()->history()->setActive(true);
        controller.catalogAnime()->history()->setActive(true);
        QTRY_VERIFY(!controller.stats()->loading() && !controller.yearInReview()->loading());

        const auto checkAll = [&](bool expected) {
            QCOMPARE(controller.library()->clockActive(), expected);
            QCOMPARE(controller.catalog()->clockActive(), expected);
            QCOMPARE(controller.history()->day().watching(), expected);
            QCOMPARE(controller.stats()->day().watching(), expected);
            QCOMPARE(controller.yearInReview()->day().watching(), expected);
            QCOMPARE(controller.libraryAnime()->history()->day().watching(), expected);
            QCOMPARE(controller.catalogAnime()->history()->day().watching(), expected);
        };

        // Started hidden: none of them ticks before the window is seen.
        QVERIFY(!controller.downloads()->windowShown());
        checkAll(false);

        // Shown: every open page keeps up with the clock.
        controller.downloads()->setWindowShown(true);
        checkAll(true);

        // Back in the tray: every one stops again.
        controller.downloads()->setWindowShown(false);
        checkAll(false);
    }
};

QTEST_MAIN(AppControllerTest)
#include "app_controller_test.moc"
