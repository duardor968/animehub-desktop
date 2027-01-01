#include "app/app_controller.h"
#include "app/storage_view.h"
#include "download_test_support.h"
#include "http_test_server.h"

#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSignalSpy>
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

    // Another folder for what is downloaded: what the one before keeps is said, and what is free is
    // read again whoever changes it.
    void anotherDownloadFolderSaysWhatStays() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        app::AppPaths paths;
        paths.data = root.path();
        paths.downloads = root.filePath(QStringLiteral("before"));
        paths.apiBase = QUrl(QStringLiteral("http://127.0.0.1:1/"));
        paths.isolated = true;
        paths.transfers = false;
        paths.smoke = true;
        paths.detectJDownloader = false;
        const auto episode = paths.downloads + QStringLiteral("/one-1.mp4");
        {
            const auto database =
                storage::Database::open(root.filePath(QStringLiteral("library.sqlite3")));
            QVERIFY(database);
            library::LibraryRepository library(**database);
            library::AnimeRecord anime;
            anime.slug = anime.title = QStringLiteral("one");
            api::Episode first;
            first.id = QStringLiteral("one1");
            first.number = 1;
            QVERIFY(library.saveSnapshot(anime));
            QVERIFY(library.setInLibrary(anime.slug, true));
            QVERIFY(library.syncEpisodes(anime.slug, {first}, false));
            QVERIFY(library.setEpisodeFile(anime.slug, 1, episode, 1000));
        }

        app::AppController controller(paths);
        QVERIFY2(controller.ready(), qPrintable(controller.problem()));
        // A test profile keeps its folder: here it is the change that is tried, in its own
        // settings.
        controller.settings()->setIsolated(false);
        QSignalSpy messages(&controller, &app::AppController::message);
        QSignalSpy read(controller.storage(), &app::StorageView::freeTextChanged);

        const auto after = root.filePath(QStringLiteral("after"));
        controller.changeDownloadFolder(after);
        QCOMPARE(controller.settings()->downloadDirectory(), after);
        QCOMPARE(messages.size(), 1);
        QCOMPARE(messages.first().first().toString(),
                 QStringLiteral("1 episodio sigue en ") +
                     QDir::toNativeSeparators(paths.downloads));
        QTRY_VERIFY(!read.isEmpty());

        // The same one again changes nothing, and from another place it says nothing by itself.
        controller.changeDownloadFolder(after);
        QCOMPARE(messages.size(), 1);
        QTest::qWait(50);
        read.clear();
        controller.settings()->setDownloadDirectory(paths.downloads);
        QTRY_VERIFY(!read.isEmpty());
        QCOMPARE(messages.size(), 1);
    }

    // What is done that the library says nothing of ends the undo of what was linked as any other.
    void whatTheLibrarySaysNothingOfEndsTheUndoOfLinking_data() {
        QTest::addColumn<std::function<void(app::AppController&)>>("act");
        const auto row = [](const char* name, const std::function<void(app::AppController&)>& act) {
            QTest::newRow(name) << act;
        };
        row("rule", [](app::AppController& app) { app.libraryAnime()->setKeepAhead(2); });
        row("download", [](app::AppController& app) { app.libraryAnime()->download(2); });
        row("AniList",
            [](app::AppController& app) { app.anilist()->exclude(QStringLiteral("one")); });
        row("playlist moved", [](app::AppController& app) { app.upNext()->move(0, 1); });
        row("playlist emptied", [](app::AppController& app) { app.upNext()->clear(); });
        row("download forgotten", [](app::AppController& app) { app.downloads()->forget(1); });
    }
    void whatTheLibrarySaysNothingOfEndsTheUndoOfLinking() {
        QFETCH(const std::function<void(app::AppController&)>, act);
        QTemporaryDir root;
        QVERIFY(root.isValid());
        app::AppPaths paths;
        paths.data = root.path();
        paths.downloads = root.filePath(QStringLiteral("downloads"));
        paths.apiBase = QUrl(QStringLiteral("http://127.0.0.1:1/"));
        paths.isolated = true;
        paths.transfers = // nothing leaves the queue without them
            QByteArrayView(QTest::currentDataTag()) == "download forgotten";
        paths.smoke = true;
        paths.detectJDownloader = false;
        const auto one = QStringLiteral("one");
        const auto video = root.filePath(QStringLiteral("one-1.mp4"));
        {
            QFile file(video);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write("video") == 5);
            file.close();
            const auto database =
                storage::Database::open(root.filePath(QStringLiteral("library.sqlite3")));
            QVERIFY(database);
            library::LibraryRepository library(**database);
            library::AnimeRecord anime;
            anime.slug = anime.title = QStringLiteral("mine");
            QList<api::Episode> episodes(2);
            for (int index = 0; index < 2; ++index) {
                episodes[index].id = QString::number(index);
                episodes[index].number = index + 1;
            }
            QVERIFY(library.saveSnapshot(anime));
            QVERIFY(library.join(anime.slug));
            QVERIFY(library.syncEpisodes(anime.slug, episodes, false));
            QVERIFY(library.upNext().put(
                {{.slug = anime.slug, .number = 1}, {.slug = anime.slug, .number = 2}},
                library::UpNext::Place::Last));
            QVERIFY((*database)->run(
                QStringLiteral(
                    "INSERT INTO download(id, slug, number, anime_title, state, target_path, "
                    "queue_order, created_at, updated_at) VALUES (1, 'mine', 1, 'mine', "
                    "'cancelled', ?, 1, 1, 1)"),
                {root.filePath(QStringLiteral("mine-1.mp4"))}));
            const auto before = backup::libraryNow(paths.data);
            QVERIFY(before);
            anime.slug = anime.title = one;
            QVERIFY(library.saveSnapshot(anime));
            QVERIFY(library.join(one, library::LibraryRepository::By::App));
            QVERIFY(library.syncEpisodes(one, episodes, false));
            QVERIFY(backup::linkFound(
                paths.data, {{.slug = one, .title = one, .number = 1, .path = video, .size = 5}},
                {}, {}, {.folder = root.path(), .added = {one}, .before = *before}));
        }

        const auto id = qScopeGuard([] { qunsetenv("ANIMEHUB_ANILIST_CLIENT_ID"); });
        qputenv("ANIMEHUB_ANILIST_CLIENT_ID", "1"); // nobody signs in
        app::AppController controller(paths);
        QVERIFY2(controller.ready(), qPrintable(controller.problem()));
        if (paths.transfers)
            controller.start();
        controller.backup()->refreshFiles();
        QTRY_VERIFY(!controller.backup()->linkedText().isEmpty());
        controller.libraryAnime()->open(one);
        QTRY_VERIFY(controller.libraryAnime()->loaded());
        QTest::qWait(200); // whatever opening it says
        QVERIFY(!controller.backup()->linkedText().isEmpty());
        act(controller);
        QTRY_COMPARE(controller.backup()->linkedText(), QString());
    }

    // Deleting a library work with multiple offline JDownloader tasks clears Descargas immediately
    // and emits a single coalesced reconnect notice via AppController::message.
    void offlineJdCancelEmitsSingleCoalescedNoticeAndHidesTasksFromDownloads() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto closed = testing::closedPort();
        QVERIFY(closed.isValid());
        app::AppPaths paths;
        paths.data = root.path();
        paths.downloads = root.filePath(QStringLiteral("downloads"));
        paths.apiBase = QUrl(QStringLiteral("http://127.0.0.1:1/"));
        paths.isolated = true;
        paths.transfers = true;
        paths.smoke = true;
        paths.detectJDownloader = false;
        const auto slug = QStringLiteral("steins-gate");
        {
            const auto database =
                storage::Database::open(root.filePath(QStringLiteral("library.sqlite3")));
            QVERIFY(database);
            library::LibraryRepository library(**database);
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = QStringLiteral("Steins;Gate");
            QVERIFY(library.saveSnapshot(anime));
            QVERIFY(library.setInLibrary(slug, true));
            for (const int ep : {21, 22}) {
                const auto target =
                    QDir(paths.downloads)
                        .filePath(QStringLiteral("Steins;Gate/Steins;Gate - %1").arg(ep));
                const auto staging =
                    QDir(paths.downloads)
                        .filePath(QStringLiteral("Steins;Gate/.jd-stage-%1").arg(ep));
                QVERIFY(QDir().mkpath(staging));
                QVERIFY((*database)->run(
                    QStringLiteral(
                        "INSERT INTO download (slug, number, anime_title, state, target_path, "
                        "error_code, queue_order, created_at, updated_at, engine, "
                        "engine_endpoint, engine_job_id, engine_link_ids, engine_submission, "
                        "engine_phase, engine_destination) VALUES (?, ?, 'Steins;Gate', 'failed', "
                        "?, 'engine', ?, 1000, 1000, 'jd_local', ?, ?, ?, ?, 'transferring', ?)"),
                    {slug, ep, target, ep, closed.toString(), 70 + ep,
                     QStringLiteral("[%1]").arg(80 + ep), QStringLiteral("sub-%1").arg(ep),
                     staging}));
            }
        }

        app::AppController controller(paths);
        QVERIFY2(controller.ready(), qPrintable(controller.problem()));
        controller.start();
        QTRY_COMPARE(controller.downloads()->current()->rowCount(), 1);
        QVERIFY(controller.downloads()->barVisible());

        QSignalSpy notices(&controller, &app::AppController::message);
        QVERIFY(controller.library()->removePersonal({slug}));

        QTRY_COMPARE(controller.downloads()->current()->rowCount(), 0);
        QCOMPARE(controller.downloads()->queue()->rowCount(), 0);
        QCOMPARE(controller.downloads()->active()->rowCount(), 0);
        QVERIFY(!controller.downloads()->barVisible());
        QTRY_COMPARE_WITH_TIMEOUT(notices.size(), 1, 10'000);
        QCOMPARE(notices.first().at(0).toString(),
                 QStringLiteral("Se cancelará también en JDownloader al reconectar"));
        QCOMPARE(notices.first().at(1).toBool(), false);
    }
};

QTEST_MAIN(AppControllerTest)
#include "app_controller_test.moc"
