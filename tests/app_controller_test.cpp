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

    // M1: Both JDownloaderView::connectAccount() and JDownloaderView::start() emit
    // remoteConnected() (without spuriously emitting connectionReady()) so pending Cloud JD
    // cancels drain immediately even when the saved device already matches.
    void jdownloaderViewConnectAccountDrainsPendingCloudCancelsImmediately() {
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });

        testing::FakeMyJdServer cloud_server;
        cloud_server.install(*f.server);
        downloads::myjd::Client cloud(*f.network, nullptr,
                                      f.server->url(QString()).adjusted(QUrl::StripTrailingSlash));

        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        settings.setJdownloader(app::AppSettings::JDownloader::Remote);
        settings.setJdownloaderDevice(cloud_server.deviceId);

        std::optional<platform::Credential> stored_cred;
        const auto makeView = [&](app::AppSettings& s, downloads::myjd::Client& c) {
            return std::make_unique<app::JDownloaderView>(
                s, c, QStringLiteral("AnimeHub/Test/MyJD"),
                app::JDownloaderView::System{
                    .findExecutable = [] { return QString(); },
                    .start = [](const QString&) { return false; },
                    .openUrl = [](const QUrl&) {},
                    .storeCredential =
                        [&](const QString&, const platform::Credential& cred) {
                            stored_cred = cred;
                            return true;
                        },
                    .readCredential = [&](const QString&) { return stored_cred; },
                    .removeCredential = [&](const QString&) { stored_cred.reset(); }});
        };

        // 1) connectAccount() drains job 77 immediately despite a 60s poll interval.
        f.downloadEngine = downloads::DownloadEngine::JDownloaderCloud;
        f.jdDevice = cloud_server.deviceId;
        f.myJDownloader = &cloud;
        f.jdPollInterval = std::chrono::seconds(60);
        const auto staging1 = QDir(f.downloadsDir).filePath(QStringLiteral("Frieren/.jd-cloud-77"));
        QVERIFY(QDir().mkpath(staging1));
        QVERIFY(f.repository->write(
            {.addPendingJdCancels = {{.engine = downloads::DownloadEngine::JDownloaderCloud,
                                      .engineDevice = cloud_server.deviceId,
                                      .engineJobId = 77,
                                      .engineDestination = staging1,
                                      .createdAt = QDateTime::currentDateTimeUtc()}}}));
        f.makeManager();
        QCOMPARE(f.manager->pendingJdCancelCount(), 1);
        QTest::qWait(50);

        auto view = makeView(settings, cloud);
        QSignalSpy setup_ready(view.get(), &app::JDownloaderView::connectionReady);
        QObject::connect(view.get(), &app::JDownloaderView::remoteConnected, f.manager.get(),
                         &downloads::DownloadManager::retryPendingJdCancels);

        cloud_server.jobLinks.insert(77, 88);
        cloud_server.jobMoved.insert(77, true);
        view->connectAccount(QStringLiteral("duardo@example.test"), QStringLiteral("clave-prueba"));
        QTRY_VERIFY_WITH_TIMEOUT(view->connected() && !view->busy(), 10'000);
        QTRY_COMPARE_WITH_TIMEOUT(f.manager->pendingJdCancelCount(), 0, 2'000);
        QVERIFY(cloud_server.abortedJobs.contains(77));
        QVERIFY(cloud_server.removedLinks.contains(88));
        QVERIFY(!QFileInfo::exists(staging1));
        QCOMPARE(setup_ready.size(), 0); // must not pop "JDownloader conectado" or close setup
        QVERIFY(stored_cred.has_value());

        // 2) Startup auto-login via JDownloaderView::start() also drains job 78 immediately.
        cloud.disconnectAccount();
        const auto staging2 = QDir(f.downloadsDir).filePath(QStringLiteral("Frieren/.jd-cloud-78"));
        QVERIFY(QDir().mkpath(staging2));
        QVERIFY(f.repository->write(
            {.addPendingJdCancels = {{.engine = downloads::DownloadEngine::JDownloaderCloud,
                                      .engineDevice = cloud_server.deviceId,
                                      .engineJobId = 78,
                                      .engineDestination = staging2,
                                      .createdAt = QDateTime::currentDateTimeUtc()}}}));
        f.restart();
        QCOMPARE(f.manager->pendingJdCancelCount(), 1);
        QTest::qWait(50);

        auto startup_view = makeView(settings, cloud);
        QSignalSpy startup_setup_ready(startup_view.get(), &app::JDownloaderView::connectionReady);
        QObject::connect(startup_view.get(), &app::JDownloaderView::remoteConnected,
                         f.manager.get(), &downloads::DownloadManager::retryPendingJdCancels);

        cloud_server.jobLinks.insert(78, 89);
        cloud_server.jobMoved.insert(78, true);
        startup_view->start();
        QTRY_VERIFY_WITH_TIMEOUT(startup_view->connected() && !startup_view->busy(), 10'000);
        QTRY_COMPARE_WITH_TIMEOUT(f.manager->pendingJdCancelCount(), 0, 2'000);
        QVERIFY(cloud_server.abortedJobs.contains(78));
        QVERIFY(cloud_server.removedLinks.contains(89));
        QVERIFY(!QFileInfo::exists(staging2));
        QCOMPARE(startup_setup_ready.size(), 0);
    }

    // B2: DownloadsView::remove on a disconnected JDownloaderCloud task must emit undoable()
    // BEFORE DownloadManager::jdCancelDeferred() so the reconnect notice is not overwritten.
    void downloadsViewRemoveDisconnectedCloudEmitsUndoableBeforeDeferredNotice() {
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });

        testing::FakeMyJdServer cloud_server;
        cloud_server.install(*f.server);
        downloads::myjd::Client cloud(*f.network, nullptr,
                                      f.server->url(QString()).adjusted(QUrl::StripTrailingSlash));
        bool connected = false;
        cloud.connectAccount(cloud_server.secrets, this,
                             [&](const auto& r) { connected = r.has_value(); });
        QTRY_VERIFY_WITH_TIMEOUT(connected, 10'000);

        f.downloadEngine = downloads::DownloadEngine::JDownloaderCloud;
        f.jdDevice = cloud_server.deviceId;
        f.myJDownloader = &cloud;
        f.jdPollInterval = std::chrono::seconds(5);
        f.resolveTo(testing::resolution(
            {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}));
        f.makeManager();

        const auto id =
            *f.manager->enqueue(testing::kFrieren, 1, testing::titleOf(testing::kFrieren),
                                downloads::TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(f.taskOf(id)->enginePhase == u"transferring", 10'000);

        cloud.disconnectAccount();
        QVERIFY(!cloud.isConnected());

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        app::DownloadsView view(*f.manager, service, player, settings);

        QStringList events;
        QObject::connect(&view, &app::DownloadsView::undoable, this,
                         [&](const QString&) { events.append(QStringLiteral("undoable")); });
        QObject::connect(f.manager.get(), &downloads::DownloadManager::jdCancelDeferred, this,
                         [&] { events.append(QStringLiteral("jd-deferred")); });

        view.cancelEpisodes({id});
        QTRY_VERIFY_WITH_TIMEOUT(events.contains(QStringLiteral("jd-deferred")), 10'000);
        QCOMPARE(events, (QStringList{QStringLiteral("undoable"), QStringLiteral("jd-deferred")}));
        QCOMPARE(f.manager->pendingJdCancelCount(), 1);
    }

    // M1 (AppController wiring): emitting JDownloaderView::remoteConnected() triggers
    // DownloadManager::retryPendingJdCancels() immediately without waiting for the 5s backoff.
    void appControllerWiresRemoteConnectedToRetryPendingJdCancels() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto closed = testing::closedPort();
        QVERIFY(closed.isValid());
        const auto port = static_cast<quint16>(closed.port());
        app::AppPaths paths;
        paths.data = root.path();
        paths.downloads = root.filePath(QStringLiteral("downloads"));
        paths.apiBase = QUrl(QStringLiteral("http://127.0.0.1:1/"));
        paths.isolated = true;
        paths.transfers = true;
        paths.smoke = true;
        paths.detectJDownloader = false;
        const auto db_path = root.filePath(QStringLiteral("library.sqlite3"));
        {
            const auto database = storage::Database::open(db_path);
            QVERIFY(database);
            QVERIFY((*database)->run(
                QStringLiteral("INSERT INTO jd_pending_cancel (engine, engine_endpoint, "
                               "engine_device, engine_job_id, engine_destination, created_at) "
                               "VALUES ('jd_local', ?, '', 77, '', ?)"),
                {closed.toString(), QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()}));
        }

        app::AppController controller(paths);
        QVERIFY2(controller.ready(), qPrintable(controller.problem()));
        controller.start();
        QTest::qWait(120); // boot attempt fails against closed port and enters 5s backoff

        HttpTestServer jd_server;
        jd_server.route("GET", "/linkgrabberv2/abort", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":true}"};
        });
        jd_server.route("GET", "/downloadsV2/queryLinks", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":[]}"};
        });
        jd_server.route("GET", "/linkgrabberv2/queryLinks", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":[]}"};
        });
        QVERIFY(jd_server.listen(port));

        QVERIFY(QMetaObject::invokeMethod(controller.jdownloader(), "remoteConnected"));
        QTRY_COMPARE_WITH_TIMEOUT(jd_server.count("/linkgrabberv2/abort"), 1, 1'500);
        QTRY_COMPARE_WITH_TIMEOUT(jd_server.count("/linkgrabberv2/queryLinks"), 1, 1'500);
    }
};

QTEST_MAIN(AppControllerTest)
#include "app_controller_test.moc"
