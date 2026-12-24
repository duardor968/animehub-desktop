#include "app/display.h"
#include "app/downloads_view.h"
#include "download_test_support.h"
#include "downloads/aria2.h"
#include "http_test_server.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMetaProperty>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

using namespace animehub;
using animehub::testing::HttpTestServer;

namespace {

// What the API answers when asked for the episode's sources: links of these servers.
QByteArray resolution(const QStringList& providers) {
    QJsonArray links;
    for (const auto& provider : providers) {
        links.append(QJsonObject{{QStringLiteral("provider"), provider},
                                 {QStringLiteral("url"), QStringLiteral("https://host.test/x")}});
    }
    const QJsonObject episode{{QStringLiteral("episodeNumber"), 1},
                              {QStringLiteral("audio"), QStringLiteral("SUB")},
                              {QStringLiteral("errorCode"), QJsonValue::Null},
                              {QStringLiteral("links"), links}};
    return QJsonDocument(
               QJsonObject{{QStringLiteral("data"),
                            QJsonObject{{QStringLiteral("packageName"), QStringLiteral("A")},
                                        {QStringLiteral("episodes"), QJsonArray{episode}}}}})
        .toJson(QJsonDocument::Compact);
}

// A queue, a library and the page over them. Nothing leaves the computer: the API is a local
// test server, JDownloader points at a closed port and aria2 does not exist, so only
// JDownloader's tasks look for their sources.
struct Fixture {
    QTemporaryDir root;
    HttpTestServer server;
    std::unique_ptr<storage::Database> db;
    std::unique_ptr<library::LibraryRepository> repo;
    std::unique_ptr<downloads::DownloadRepository> queue;
    QNetworkAccessManager network;
    std::unique_ptr<api::ApiClient> api;
    std::unique_ptr<library::LibraryService> library;
    std::unique_ptr<downloads::Aria2> aria;
    std::unique_ptr<downloads::mega::Api> mega;
    std::unique_ptr<downloads::pixeldrain::Api> pixeldrain;
    std::unique_ptr<downloads::DownloadManager> manager;
    std::unique_ptr<playback::Player> player;
    std::unique_ptr<app::AppSettings> settings;
    library::AnimeRecord anime;
    // The servers the downloads use, as AppSettings would give them.
    QList<api::Provider> providers{api::Provider::Mega, api::Provider::Pixeldrain};

    QStringList open_files;

    // The episode's sources are on these servers.
    void serve(const QStringList& servers) {
        server.route("POST", "/api/v1/anime/a/downloads/resolve",
                     [body = resolution(servers)](const HttpTestServer::Request&) {
                         return HttpTestServer::Response{.body = body};
                     });
    }
    [[nodiscard]] int resolves() const {
        return server.count("/api/v1/anime/a/downloads/resolve");
    }

    // How soon what the database refused is saved again.
    std::chrono::milliseconds saveRetryInterval = std::chrono::seconds(5);

    [[nodiscard]] downloads::DownloadManager::Services services() const {
        downloads::DownloadManager::Services services{*api,        *aria,  *mega,
                                                      *pixeldrain, *queue, *repo};
        services.saveRetryInterval = saveRetryInterval;
        return services;
    }

    bool open() {
        if (!server.listen()) {
            return false;
        }
        auto opened = storage::Database::open(root.filePath(QStringLiteral("library.sqlite3")));
        if (!opened) {
            return false;
        }
        db = std::move(*opened);
        repo = std::make_unique<library::LibraryRepository>(*db);
        queue = std::make_unique<downloads::DownloadRepository>(*db);
        api = std::make_unique<api::ApiClient>(
            network, api::ApiClient::Options{.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                             .cacheDirectory = root.path()});
        library = std::make_unique<library::LibraryService>(
            *repo, *api, nullptr,
            [this](const QString& path,
                   qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                const auto kept =
                    root.filePath(QStringLiteral("bin-") + QFileInfo(path).fileName());
                if (!QFile::rename(path, kept)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return kept;
            },
            [](const QString& from, const QString& to) { return QFile::rename(from, to); },
            [this](const QString& path) { return open_files.contains(path); });
        aria = std::make_unique<downloads::Aria2>(
            network, root.filePath(QStringLiteral("missing/aria2c.exe")), QByteArray("test"));
        mega = std::make_unique<downloads::mega::Api>(network);
        pixeldrain = std::make_unique<downloads::pixeldrain::Api>(network);
        manager = std::make_unique<downloads::DownloadManager>(
            services(), [this] { return downloads::DownloadSettings{.providers = providers}; });
        player = std::make_unique<playback::Player>(
            *repo, [] { return playback::PlayerSettings{}; }, [](const QString&) { return false; });
        settings = std::make_unique<app::AppSettings>(root.filePath(QStringLiteral("settings.ini")),
                                                      root.filePath(QStringLiteral("Anime")));
        anime.slug = QStringLiteral("a");
        anime.title = QStringLiteral("A");
        return static_cast<bool>(repo->saveSnapshot(anime));
    }

    // A completed episode whose video is on disk, as the library records it.
    std::optional<downloads::Task> addOnDisk(double number, qint64 bytes) {
        auto task = add(number, downloads::TaskState::Completed);
        if (!task || !QDir().mkpath(QFileInfo(task->targetPath).absolutePath())) {
            return std::nullopt;
        }
        task->targetPath += QStringLiteral(".mp4");
        QFile file(task->targetPath);
        if (!file.open(QIODevice::WriteOnly) || file.write("video") != 5) {
            return std::nullopt;
        }
        file.close();
        task->bytesDone = task->bytesTotal = bytes;
        task->finishedAt = QDateTime::currentDateTime();
        if (!queue->save(*task) || !repo->setEpisodeFile(anime.slug, number, task->targetPath, 5)) {
            return std::nullopt;
        }
        return task;
    }

    std::optional<downloads::Task>
    add(double number, downloads::TaskState state,
        downloads::DownloadEngine engine = downloads::DownloadEngine::Native) {
        return addFor(anime.slug, anime.title, number, state, engine);
    }

    std::optional<downloads::Task>
    addFor(const QString& slug, const QString& title, double number, downloads::TaskState state,
           downloads::DownloadEngine engine = downloads::DownloadEngine::Native) {
        auto task = queue->create(
            slug, number, title, api::Audio::Sub, downloads::TaskOrigin::Manual,
            root.filePath(QStringLiteral("Anime/%1/%1 - %2").arg(slug, QString::number(number))),
            engine, QStringLiteral("http://127.0.0.1:1"));
        if (!task) {
            return std::nullopt;
        }
        task->state = state;
        return queue->save(*task) ? std::optional(*task) : std::nullopt;
    }

    void reloadManager(bool transfers = false) {
        if (manager) {
            manager->shutdown([] {});
        }
        manager = std::make_unique<downloads::DownloadManager>(
            services(), [this] { return downloads::DownloadSettings{.providers = providers}; });
        manager->start(transfers);
    }

    ~Fixture() {
        if (manager) {
            manager->shutdown([] {});
        }
    }
};

} // namespace

class DownloadsViewTest : public QObject {
    Q_OBJECT
private slots:
    void mixedEnginesAndUncertainSubmission_data() {
        QTest::addColumn<int>("state");
        QTest::addColumn<QString>("phase");
        QTest::addColumn<qint64>("jobId");
        QTest::addColumn<QString>("expectedDetail");
        QTest::newRow("uncertain-send")
            << int(downloads::TaskState::Failed) << QStringLiteral("submitting") << qint64(0)
            << QStringLiteral("sin confirmar");
        QTest::newRow("offline-progress")
            << int(downloads::TaskState::Waiting) << QStringLiteral("transferring") << qint64(42)
            << QStringLiteral("Sin conexión");
        QTest::newRow("extracting")
            << int(downloads::TaskState::Downloading) << QStringLiteral("extracting") << qint64(42)
            << QStringLiteral("Extrayendo");
    }
    void mixedEnginesAndUncertainSubmission() {
        QFETCH(int, state);
        QFETCH(QString, phase);
        QFETCH(qint64, jobId);
        QFETCH(QString, expectedDetail);
        Fixture f;
        QVERIFY(f.open());
        auto native = f.add(1, downloads::TaskState::Paused);
        QVERIFY(native);
        native->bytesDone = 38;
        native->bytesTotal = 100;
        QVERIFY(f.queue->save(*native));
        auto jd = f.add(2, static_cast<downloads::TaskState>(state),
                        downloads::DownloadEngine::JDownloaderLocal);
        QVERIFY(jd);
        jd->engineSubmission = QStringLiteral("intent");
        jd->enginePhase = phase;
        jd->engineJobId = jobId;
        jd->issue = downloads::TaskIssue::Engine;
        jd->bytesDone = 62;
        jd->bytesTotal = 100;
        QVERIFY(f.queue->save(*jd));
        f.manager->start(false); // No aria2, API or JD traffic.
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        // JDownloader has its task: only the paused native one is AnimeHub's to act on.
        QVERIFY(!view.canPauseAll());
        QVERIFY(view.canResumeAll());
        QVERIFY(!view.canRetryFailed());
        QCOMPARE(view.current()->rows().size(), 1);
        const auto& series = view.current()->rows().first();
        QCOMPARE(series.episodes.size(), 2);
        QVERIFY(series.canResume);
        QVERIFY(!series.canPause);
        QVERIFY(!series.canRetry);
        QCOMPARE(series.episodes[0].progress, .38);
        QCOMPARE(series.episodes[1].progress, .62);
        QVERIFY(!series.episodes[1].canPause);
        QVERIFY(!series.episodes[1].canResume);
        QVERIFY(!series.episodes[1].canRetry);
        QVERIFY(series.episodes[1].detail.contains(expectedDetail));
        // The engine and the destination, on one line, only where JDownloader takes part.
        const auto line = QStringLiteral("JDownloader · ") +
                          QDir::toNativeSeparators(f.root.filePath(QStringLiteral("Anime/a")));
        QCOMPARE(series.engineLine, line);
        for (const auto& episode : series.episodes) {
            QVERIFY(!episode.detail.contains(QStringLiteral("Incorporad")));
        }
        QVERIFY(!series.summary.contains(QStringLiteral("Incorporad")));
    }

    // A hand-over that never reached JDownloader says why, and the episode can go again.
    void handOverThatNeverReachedJDownloaderSaysWhy() {
        Fixture f;
        QVERIFY(f.open());
        auto jd =
            f.add(1, downloads::TaskState::Failed, downloads::DownloadEngine::JDownloaderLocal);
        QVERIFY(jd);
        jd->issue = downloads::TaskIssue::Engine;
        jd->issueDetail = QStringLiteral(
            "JDownloader no responde en este PC. Activa su API local o usa MyJDownloader.");
        QVERIFY(f.queue->save(*jd));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto& episode = view.current()->rows().first().episodes.first();
        QCOMPARE(episode.detail, jd->issueDetail);
        QVERIFY(episode.canRetry);
        QCOMPARE(view.current()->rows().first().engineLine,
                 QStringLiteral("JDownloader · ") +
                     QDir::toNativeSeparators(f.root.filePath(QStringLiteral("Anime/a"))));
    }

    void nativeSeriesSaysNothingOfItsEngine() {
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(f.add(1, downloads::TaskState::Paused));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto& series = view.current()->rows().first();
        QCOMPARE(series.engineLine, QString());
    }

    // "Reanudar todo" brings back only what "Pausar todo" stopped; what the user paused on
    // its own waits for them, unless nothing was paused all together.
    void resumingAllLeavesWhatThePersonPaused() {
        Fixture f;
        QVERIFY(f.open());
        const auto queued = f.add(1, downloads::TaskState::Queued);
        const auto paused = f.add(2, downloads::TaskState::Paused);
        QVERIFY(queued && paused);
        f.manager->start(); // aria2 never starts, so the queued one waits for it
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto state = [&](qint64 id) { return f.manager->task(id)->state; };
        QCOMPARE(state(queued->id), downloads::TaskState::Queued);
        QTRY_VERIFY(view.canPauseAll());

        view.pauseAll();
        QCOMPARE(state(queued->id), downloads::TaskState::Paused);
        QVERIFY(f.manager->task(queued->id)->pausedWithAll);
        QVERIFY(!f.manager->task(paused->id)->pausedWithAll);
        QTRY_VERIFY(!view.canPauseAll() && view.canResumeAll());

        view.resumeAll();
        QCOMPARE(state(queued->id), downloads::TaskState::Queued);
        QCOMPARE(state(paused->id), downloads::TaskState::Paused);

        view.resumeAll();
        QCOMPARE(state(paused->id), downloads::TaskState::Queued);
    }

    // A finished series says how many episodes it brought, their size and when, and its row
    // shows the poster, not the backdrop the top of the page uses.
    void completedSeriesSaysWhenItFinished() {
        Fixture f;
        f.anime.posterUrl = QUrl(QStringLiteral("https://img.test/poster.webp"));
        f.anime.backdropUrl = QUrl(QStringLiteral("https://img.test/backdrop.webp"));
        QVERIFY(f.open());
        QVERIFY(f.addOnDisk(1, 100'000'000));
        QVERIFY(f.addOnDisk(2, 186'000'000));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.completed()->rows().size(), 1);
        const auto& series = view.completed()->rows().first();
        // One date format on the page: "31 oct", as every date it shows.
        QCOMPARE(series.summary, QStringLiteral("2 episodios · 286 MB · ") +
                                     app::display::date(QDateTime::currentDateTime()));
        QCOMPARE(series.poster, f.anime.posterUrl);
        QVERIFY(series.hasFolder);
        QVERIFY(!series.filesGone);
        QVERIFY(series.episodes.first().hasFile);
        QVERIFY(!view.barVisible());
    }

    // One file in use does not cost the undo of the others, nor the row of the series.
    void movingASeriesToTheBinUndoesWhatWent() {
        Fixture f;
        QVERIFY(f.open());
        const auto playing = f.addOnDisk(1, 5);
        const auto idle = f.addOnDisk(2, 5);
        QVERIFY(playing && idle);
        f.open_files.append(playing->targetPath);
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QSignalSpy undoable(&view, &app::DownloadsView::undoable);
        view.trashSeries(f.anime.slug);
        QCOMPARE(undoable.size(), 1);
        QCOMPARE(undoable.first().first().toString(),
                 QStringLiteral("1 episodio movido a la Papelera · ") + app::display::bytes(5) +
                     QStringLiteral(". Un archivo sigue en el disco: está en uso."));
        QVERIFY(QFile::exists(playing->targetPath) && !QFile::exists(idle->targetPath));
        QCOMPARE(view.completed()->rows().size(), 1);
        view.undo();
        QVERIFY(QFile::exists(idle->targetPath));
    }

    // Dark Summoner's case: its videos were deleted and its folder is empty. The row says so,
    // offers to download them again, and has nothing to watch nor a folder to open.
    void completedSeriesWithoutItsFilesSaysTheyAreGone() {
        Fixture f;
        QVERIFY(f.open());
        const auto first = f.addOnDisk(1, 100'000'000);
        const auto second = f.addOnDisk(2, 100'000'000);
        QVERIFY(first && second);
        QVERIFY(QFile::remove(first->targetPath) && QFile::remove(second->targetPath));
        QVERIFY(QDir(QFileInfo(first->targetPath).absolutePath()).isEmpty());
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.completed()->rows().size(), 1);
        const auto& series = view.completed()->rows().first();
        QVERIFY(series.filesGone);
        QVERIFY(series.summary.startsWith(QStringLiteral("Archivos eliminados · 2 episodios")));
        QCOMPARE(series.watchText, QString());
        QVERIFY(!series.hasFolder);
        QCOMPARE(series.filesOnDisk, 0);
        QCOMPARE(series.episodes.first().detail, QStringLiteral("Archivo eliminado"));
        QVERIFY(!series.episodes.first().hasFile);
    }

    // MEGA's quota, kept across a restart by the episode waiting for it, is said where the
    // download shows: the top of the page, its row and the bar.
    void megaQuotaIsSaidWhereTheDownloadShows() {
        Fixture f;
        QVERIFY(f.open());
        auto waiting = f.add(1, downloads::TaskState::Waiting);
        QVERIFY(waiting);
        waiting->issue = downloads::TaskIssue::Quota;
        waiting->issueDetail = downloads::kMegaStatedTime;
        waiting->retryAt = QDateTime::currentDateTimeUtc().addSecs(3600);
        QVERIFY(f.queue->save(*waiting));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto quota = f.manager->megaQuota();
        QVERIFY(quota && quota->known);
        const auto said = QStringLiteral("MEGA llegó a su límite · se libera a las ") +
                          app::display::time(waiting->retryAt);
        QCOMPARE(view.headerNotice(), said);
        QCOMPARE(view.barNotice(), said);
        QCOMPARE(view.current()->rows().first().notice, said);
        QCOMPARE(view.current()->rows().first().episodes.first().detail, said);
        // Under the bar, the episode without a second time: the notice above says it.
        QCOMPARE(view.headerDetail(), QStringLiteral("Episodio 1 · En espera"));
        // Waiting, it can try now, from its row and from its episode.
        QVERIFY(view.current()->rows().first().canRetryNow);
        QVERIFY(view.current()->rows().first().episodes.first().canRetryNow);
        QVERIFY(!view.current()->rows().first().canRetry);
        QCOMPARE(
            app::display::megaQuota(quota->until, false, QStringLiteral("sigue con Pixeldrain")),
            QStringLiteral("MEGA llegó a su límite · sigue con Pixeldrain"));
    }

    // One time for one wait: an episode waiting for its own retry does not borrow another
    // series' MEGA quota and its time; a wait whose time went by while AnimeHub was closed is
    // over, and the episode is back in line.
    void oneTimeForOneWait() {
        Fixture f;
        QVERIFY(f.open());
        const auto wait = [&f](const QString& slug, double number, downloads::TaskIssue issue,
                               qint64 seconds) -> std::optional<downloads::Task> {
            auto task = f.queue->create(slug, number, slug.toUpper(), api::Audio::Sub,
                                        downloads::TaskOrigin::Manual,
                                        f.root.filePath(slug + QString::number(number)));
            if (!task)
                return std::nullopt;
            task->state = downloads::TaskState::Waiting;
            task->issue = issue;
            if (issue == downloads::TaskIssue::Quota)
                task->issueDetail = downloads::kMegaStatedTime;
            task->retryAt = QDateTime::currentDateTimeUtc().addSecs(seconds);
            if (!f.queue->save(*task))
                return std::nullopt;
            return *task;
        };
        const auto own = wait(QStringLiteral("a"), 1, downloads::TaskIssue::Connection, 600);
        const auto gone = wait(QStringLiteral("a"), 2, downloads::TaskIssue::Quota, -600);
        const auto quota = wait(QStringLiteral("b"), 1, downloads::TaskIssue::Quota, 3600);
        QVERIFY(own && gone && quota);
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.headerSlug(), QStringLiteral("a"));
        QCOMPARE(view.headerNotice(), QString());
        QCOMPARE(view.headerDetail(), QStringLiteral("Episodio 1 · Se reintenta a las ") +
                                          app::display::time(own->retryAt));
        // The page's bar still says what holds MEGA back.
        QVERIFY(view.barNotice().startsWith(QStringLiteral("MEGA llegó a su límite")));
        QCOMPARE(f.manager->task(gone->id)->state, downloads::TaskState::Queued);
        QCOMPARE(f.manager->task(gone->id)->issue, downloads::TaskIssue::None);
        QCOMPARE(view.current()->rows().first().episodes.at(1).detail, QStringLiteral("En cola"));
    }

    // transfer.it's quota is its own: its wait never reads as MEGA's nor borrows MEGA's time.
    void transferItQuotaIsNotSaidAsMegas() {
        Fixture f;
        QVERIFY(f.open());
        const auto wait = [&f](const QString& slug, const QString& detail,
                               qint64 seconds) -> std::optional<downloads::Task> {
            auto task =
                f.queue->create(slug, 1, slug.toUpper(), api::Audio::Sub,
                                downloads::TaskOrigin::Manual, f.root.filePath(slug + u'1'));
            if (!task)
                return std::nullopt;
            task->state = downloads::TaskState::Waiting;
            task->issue = downloads::TaskIssue::Quota;
            task->issueDetail = detail;
            task->retryAt = QDateTime::currentDateTimeUtc().addSecs(seconds);
            if (!f.queue->save(*task))
                return std::nullopt;
            return *task;
        };
        const auto transfer_it = wait(QStringLiteral("a"), downloads::kTransferItQuota, 600);
        const auto mega = wait(QStringLiteral("b"), downloads::kMegaStatedTime, 3600);
        QVERIFY(transfer_it && mega);
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.headerSlug(), QStringLiteral("a"));
        QCOMPARE(view.headerNotice(), QString());
        QCOMPARE(view.headerDetail(), QStringLiteral("Episodio 1 · Se reintenta a las ") +
                                          app::display::time(transfer_it->retryAt));
        const auto shown = view.current()->rows();
        QCOMPARE(shown.first().episodes.first().detail,
                 QStringLiteral("transfer.it llegó a su límite. Se reintenta a las %1.")
                     .arg(app::display::time(transfer_it->retryAt)));
        QCOMPARE(shown.first().notice, QString());
        const auto queued = view.queue()->rows();
        QCOMPARE(queued.size(), 1);
        QVERIFY(queued.first().notice.startsWith(QStringLiteral("MEGA llegó a su límite")));
    }

    // The bar shows unambiguous active copy (never counting already-completed episodes as "X de
    // Y").
    void barCountsTheLineAsSteam() {
        Fixture f;
        f.anime.posterUrl = QUrl(QStringLiteral("https://img.test/poster.webp"));
        QVERIFY(f.open());
        auto done = f.add(1, downloads::TaskState::Completed);
        QVERIFY(done);
        done->finishedAt = QDateTime::currentDateTime();
        QVERIFY(f.queue->save(*done));
        auto running = f.add(2, downloads::TaskState::Downloading);
        QVERIFY(running);
        running->bytesDone = 45;
        running->bytesTotal = 100;
        QVERIFY(f.queue->save(*running));
        QVERIFY(f.add(3, downloads::TaskState::Failed));
        f.manager->start(false); // the state stays as stored: nothing transfers
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QVERIFY(view.barVisible());
        QCOMPARE(view.barMode(), app::DownloadsView::Mode::Active);
        QCOMPARE(view.barState(), QStringLiteral("active"));
        QVERIFY(!view.barPaused());
        QVERIFY(!view.barError());
        QCOMPARE(view.barText(), QStringLiteral("Descargando A · Ep. 2"));
        QVERIFY(!view.barText().contains(QStringLiteral(" de ")));
        QCOMPARE(view.barProgress(), 0.45);
        QCOMPARE(view.barPercent(), QStringLiteral("45 %"));
        QCOMPARE(view.barPercentText(), QStringLiteral("45 %"));
        QCOMPARE(view.activeSeriesCount(), 1);
        QCOMPARE(view.activeTaskCount(), 1);
        QCOMPARE(view.pendingTaskCount(), 2);
        QCOMPARE(view.headerTaskCount(), 3);
        QCOMPARE(view.headerTasks()->rowCount(), 3);
        // The top of the page: the series' figures on its line, the episode's under the bar,
        // each named once.
        QVERIFY2(view.headerEpisode().startsWith(QStringLiteral("1 de 3 descargados")),
                 qPrintable(view.headerEpisode()));
        QVERIFY(!view.headerEpisode().contains(QStringLiteral("Episodio")));
        QCOMPARE(view.headerDetail(), QStringLiteral("Episodio 2 · 0 KB de 0 KB"));
        QCOMPARE(view.barProblem(), QStringLiteral("1 con error"));
        QCOMPARE(view.barPoster(), f.anime.posterUrl);
    }

    // Only what is still paused counts: one paused all together and then cancelled does not
    // keep the rest waiting.
    void aCancelledTaskDoesNotHoldBackResumingAll() {
        Fixture f;
        QVERIFY(f.open());
        const auto queued = f.add(1, downloads::TaskState::Queued);
        const auto paused = f.add(2, downloads::TaskState::Paused);
        QVERIFY(queued && paused);
        f.manager->start();
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        view.pauseAll();
        f.manager->cancel(queued->id);
        QCOMPARE(f.manager->task(queued->id)->state, downloads::TaskState::Cancelled);
        view.resumeAll();
        QCOMPARE(f.manager->task(paused->id)->state, downloads::TaskState::Queued);
    }

    // Cancelling a series from the page: one transaction and one signal per episode.
    void cancellingAHundredEpisodesIsOneTransaction() {
        Fixture f;
        QVERIFY(f.open());
        for (int i = 1; i <= 100; ++i) {
            QVERIFY(f.add(i, downloads::TaskState::Paused));
        }
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QSignalSpy changed(f.manager.get(), &downloads::DownloadManager::taskChanged);
        QSignalSpy removed(f.manager.get(), &downloads::DownloadManager::taskRemoved);
        const auto db = f.root.filePath(QStringLiteral("library.sqlite3"));
        const int before = animehub::testing::walCommitCount(db);
        view.cancelSeries(f.anime.slug);
        QCOMPARE(animehub::testing::walCommitCount(db) - before, 1);
        QCOMPARE(changed.size() + removed.size(), 100);
        QVERIFY(f.manager->tasks().isEmpty());
        QVERIFY(f.queue->all()->isEmpty());
    }

    // What the person asks for and is not done is said every time, also after the first notice.
    void anActionThatCannotBeSavedIsSaidEveryTime() {
        Fixture f;
        QVERIFY(f.open());
        const auto paused = f.add(1, downloads::TaskState::Paused);
        const auto queued = f.add(2, downloads::TaskState::Queued);
        QVERIFY(paused && queued);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QSignalSpy message(&view, &app::DownloadsView::message);
        QSignalSpy save_failed(f.manager.get(), &downloads::DownloadManager::saveFailed);
        QVERIFY(f.db->run(
            QStringLiteral("CREATE TEMP TRIGGER no_update BEFORE UPDATE ON download BEGIN SELECT "
                           "RAISE(ABORT, 'disk full'); END")));
        view.pause(queued->id); // applies; the window gives this first notice
        QCOMPARE(save_failed.size(), 1);
        QCOMPARE(message.size(), 0);
        int said = 0;
        for (const auto& action : std::initializer_list<std::function<void()>>{
                 [&] { view.resume(paused->id); }, [&] { view.resume(paused->id); },
                 [&] { view.resumeSeries(f.anime.slug); }, [&] { view.resumeAll(); },
                 [&] { view.forceTask(paused->id); }, [&] { view.prioritize(f.anime.slug); }}) {
            action();
            QCOMPARE(message.size(), ++said);
            QCOMPARE(message.last().first().toString(),
                     QStringLiteral("No se pudo guardar la cola de descargas."));
            QVERIFY(message.last().at(1).toBool());
        }
        QCOMPARE(f.manager->task(paused->id)->state, downloads::TaskState::Paused);
        QCOMPARE(save_failed.size(), 1);
    }

    // Finished while the library cannot be written: its file is there, not "eliminado".
    void anEpisodeTheLibraryCouldNotRecordYetIsNotSaidGone() {
        Fixture f;
        QVERIFY(f.open());
        auto task = f.add(1, downloads::TaskState::Queued);
        QVERIFY(task);
        QVERIFY(QDir().mkpath(QFileInfo(task->targetPath).absolutePath()));
        task->targetPath += QStringLiteral(".mp4");
        task->bytesTotal = 5;
        QFile file(task->targetPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("video"), 5);
        // Linux stamps files with a clock some milliseconds behind: written after it was asked for.
        QVERIFY(file.flush() &&
                file.setFileTime(task->createdAt.addSecs(1), QFileDevice::FileModificationTime));
        file.close();
        QVERIFY(f.queue->save(*task));
        QVERIFY(f.db->run(QStringLiteral("PRAGMA busy_timeout = 60")));
        auto other = storage::Database::open(f.root.filePath(QStringLiteral("library.sqlite3")));
        QVERIFY(other);
        QVERIFY((*other)->run(QStringLiteral("BEGIN IMMEDIATE")));
        f.manager->start(true); // recognised as finished, and not recorded
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(f.manager->task(task->id)->state, downloads::TaskState::Completed);
        const auto rows = view.completed();
        using Role = app::DownloadSeriesModel::Role;
        QCOMPARE(rows->rowCount(), 1);
        QVERIFY(!rows->data(rows->index(0), Role::FilesGoneRole).toBool());
        QVERIFY((*other)->run(QStringLiteral("ROLLBACK")));
    }

    // Recorded later, the page looks for its video again by itself.
    void anEpisodeRecordedLaterShowsItsFile() {
        Fixture f;
        f.saveRetryInterval = std::chrono::milliseconds(20);
        QVERIFY(f.open());
        auto task = f.add(1, downloads::TaskState::Queued);
        QVERIFY(task);
        QVERIFY(QDir().mkpath(QFileInfo(task->targetPath).absolutePath()));
        task->targetPath += QStringLiteral(".mp4");
        task->bytesTotal = 5;
        QFile file(task->targetPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("video"), 5);
        // Linux stamps files with a clock some milliseconds behind: written after it was asked for.
        QVERIFY(file.flush() &&
                file.setFileTime(task->createdAt.addSecs(1), QFileDevice::FileModificationTime));
        file.close();
        QVERIFY(f.queue->save(*task));
        QVERIFY(f.db->run(QStringLiteral("PRAGMA busy_timeout = 20")));
        auto other = storage::Database::open(f.root.filePath(QStringLiteral("library.sqlite3")));
        QVERIFY(other);
        QVERIFY((*other)->run(QStringLiteral("BEGIN IMMEDIATE")));
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto episode = [&view, &task] {
            for (const auto& row : view.completed()->rows()) {
                for (const auto& episode : row.episodes) {
                    if (episode.id == task->id) {
                        return episode;
                    }
                }
            }
            return app::DownloadEpisodeRow{};
        };
        QVERIFY(f.manager->recordPending(task->id));
        QCOMPARE(episode().id, task->id);
        QVERIFY(!episode().hasFile);

        QVERIFY((*other)->run(QStringLiteral("ROLLBACK")));
        QTRY_VERIFY(!f.manager->recordPending(task->id));
        QTRY_VERIFY(episode().hasFile);
        QCOMPARE(episode().filePath, task->targetPath);
        QVERIFY(episode().detail != QStringLiteral("Archivo eliminado"));
    }

    // An episode only on servers JDownloader downloads, while it is not used, offers it: only
    // while the window shows and once a session. Connected, the episode goes again; only on a
    // server turned off, it offers turning it on, which "No volver a mostrar" keeps away.
    void anEpisodeNoEnabledServerHasOffersWhatWouldDownloadIt() {
        Fixture f;
        QVERIFY(f.open());
        f.serve({QStringLiteral("MP4UPLOAD"), QStringLiteral("ONE_FICHIER")});
        const auto task =
            f.add(1, downloads::TaskState::Queued, downloads::DownloadEngine::JDownloaderLocal);
        QVERIFY(task);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto state = [&] { return f.manager->task(task->id)->state; };
        f.manager->start();
        QTRY_COMPARE(state(), downloads::TaskState::Failed);
        QCOMPARE(f.manager->task(task->id)->issue, downloads::TaskIssue::NoSource);
        QCOMPARE(view.offer(), QString()); // the window is hidden

        view.setWindowShown(true);
        QCOMPARE(view.offer(), QStringLiteral("jdownloader"));
        QCOMPARE(view.offerTitle(), QStringLiteral("A · Episodio 1"));
        QCOMPARE(view.offerText(),
                 QStringLiteral("Este episodio solo está en 1Fichier y MP4Upload, "
                                "que se descargan con JDownloader."));
        view.dismissOffer(false);
        QCOMPARE(view.offer(), QString());
        QVERIFY(!f.settings->jdownloaderOfferHidden());

        // Failing again in the same session, it does not come back.
        f.manager->retry(task->id);
        QTRY_COMPARE(f.resolves(), 2);
        QTRY_COMPARE(state(), downloads::TaskState::Failed);
        QCOMPARE(view.offer(), QString());

        // The setup connected JDownloader: the episode goes again, and the API looks again.
        f.settings->setJdownloader(app::AppSettings::JDownloader::Local);
        QSignalSpy messages(&view, &app::DownloadsView::message);
        view.retryWithJdownloader();
        QCOMPARE(messages.size(), 1);
        QCOMPARE(messages.first().first().toString(),
                 QStringLiteral("JDownloader conectado · 1 episodio en cola"));
        QTRY_COMPARE(f.resolves(), 3);
        QVERIFY(QJsonDocument::fromJson(f.server.requests().last().body)
                    .object()
                    .value(u"refresh")
                    .toBool());

        // With JDownloader, 1Fichier is still off: turning it on is offered.
        QTRY_COMPARE(state(), downloads::TaskState::Failed);
        QCOMPARE(view.offer(), QStringLiteral("servers"));
        QCOMPARE(view.offerText(),
                 QStringLiteral("Este episodio solo está en 1Fichier, desactivado en Ajustes."));
        view.acceptOffer(true);
        QCOMPARE(view.offer(), QString());
        QVERIFY(!f.settings->disabledProviders().contains(QStringLiteral("ONE_FICHIER")));
        QTRY_COMPARE(f.resolves(), 4);
        QVERIFY(QJsonDocument::fromJson(f.server.requests().last().body)
                    .object()
                    .value(u"refresh")
                    .toBool());
        // Kept for later sessions.
        QVERIFY(app::AppSettings(f.root.filePath(QStringLiteral("settings.ini")), f.root.path())
                    .serversOfferHidden());
    }

    // "No volver a mostrar" holds in a new session; and an episode no longer failed when the
    // window shows offers nothing.
    void offersStayAwayWhenHiddenOrNoLongerWanted() {
        Fixture f;
        QVERIFY(f.open());
        f.settings->hideJdownloaderOffer();
        f.serve({QStringLiteral("MP4UPLOAD")});
        const auto first =
            f.add(1, downloads::TaskState::Queued, downloads::DownloadEngine::JDownloaderLocal);
        QVERIFY(first);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        view.setWindowShown(true);
        f.manager->start();
        QTRY_COMPARE(f.manager->task(first->id)->state, downloads::TaskState::Failed);
        QCOMPARE(view.offer(), QString());

        Fixture g;
        QVERIFY(g.open());
        g.serve({QStringLiteral("MP4UPLOAD")});
        const auto second =
            g.add(1, downloads::TaskState::Queued, downloads::DownloadEngine::JDownloaderLocal);
        QVERIFY(second);
        app::DownloadsView later(*g.manager, *g.library, *g.player, *g.settings);
        g.manager->start();
        QTRY_COMPARE(g.manager->task(second->id)->state, downloads::TaskState::Failed);
        g.manager->forget(second->id);
        later.setWindowShown(true);
        QCOMPARE(later.offer(), QString());
    }

    // Speed samples track native vs total separately, clamp JD speed >= 0, keep totalChanged
    // separate from speedChanged, and clear jdActive as soon as JD stops contributing.
    void speedSamplesClampedJdSpeedAndSignalSplit() {
        Fixture f;
        QVERIFY(f.open());
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

        const auto* meta = view.metaObject();
        const auto notify_name = [meta](const char* prop) {
            return meta->property(meta->indexOfProperty(prop)).notifySignal().name();
        };
        QCOMPARE(notify_name("totalText"), QByteArray("totalChanged"));
        QCOMPARE(notify_name("speedText"), QByteArray("speedChanged"));
        QCOMPARE(notify_name("nativeSpeedSamples"), QByteArray("speedChanged"));
        QCOMPARE(notify_name("nativeSpeedText"), QByteArray("speedChanged"));
        QCOMPARE(notify_name("jdSpeedText"), QByteArray("speedChanged"));
        QCOMPARE(notify_name("jdActive"), QByteArray("jdActiveChanged"));
        QCOMPARE(notify_name("headerSingleEpisode"), QByteArray("headerChanged"));
        QCOMPARE(notify_name("barProgress"), QByteArray("barChanged"));
        QCOMPARE(notify_name("canPauseAll"), QByteArray("controlsChanged"));

        QCOMPARE(view.speedSamples().size(), 60);
        QCOMPARE(view.nativeSpeedSamples().size(), 60);
        QVERIFY(!view.jdActive());
        QVERIFY(!view.headerSingleEpisode());

        QSignalSpy speed_spy(&view, &app::DownloadsView::speedChanged);
        QSignalSpy total_spy(&view, &app::DownloadsView::totalChanged);
        QSignalSpy summary_spy(&view, &app::DownloadsView::jdActiveChanged);
        QSignalSpy bar_spy(&view, &app::DownloadsView::barChanged);
        QSignalSpy header_spy(&view, &app::DownloadsView::headerChanged);

        view.recordSpeedSample(3'500'000, 1'500'000);
        QCOMPARE(speed_spy.size(), 1);
        QCOMPARE(total_spy.size(), 0);
        QCOMPARE(summary_spy.size(), 1);
        QVERIFY(view.jdActive());
        QCOMPARE(view.speedSamples().last(), 3'500'000.0);
        QCOMPARE(view.nativeSpeedSamples().last(), 1'500'000.0);
        QCOMPARE(view.speedText(), QStringLiteral("3,5 MB/s"));
        QCOMPARE(view.nativeSpeedText(), QStringLiteral("1,5 MB/s"));
        QCOMPARE(view.jdSpeedText(), QStringLiteral("2,0 MB/s"));

        // Even if native exceeds total on an out-of-sync sample, JD speed clamps at 0 KB/s
        // and jdActive clears immediately.
        view.recordSpeedSample(1'000'000, 2'500'000);
        QCOMPARE(speed_spy.size(), 2);
        QCOMPARE(total_spy.size(), 0);
        QCOMPARE(summary_spy.size(), 2);
        QCOMPARE(view.jdSpeedText(), QStringLiteral("0 KB/s"));
        QVERIFY(!view.jdActive());
        // The speed says nothing to the bar's other parts nor the header.
        QCOMPARE(bar_spy.size(), 0);
        QCOMPARE(header_spy.size(), 0);
    }

    // Files and folders are looked at again for what changed: not for an anime without
    // downloads, only that series' for one with them, only that task's when a task moves.
    void diskIsLookedAtForWhatChanged() {
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(f.addOnDisk(1, 100'000'000));
        QVERIFY(f.addOnDisk(2, 100'000'000));
        library::AnimeRecord other;
        other.slug = QStringLiteral("b");
        other.title = QStringLiteral("B");
        QVERIFY(f.repo->saveSnapshot(other));
        const auto b_task = f.addFor(other.slug, other.title, 1, downloads::TaskState::Completed);
        QVERIFY(b_task);
        QVERIFY(QDir().mkpath(QFileInfo(b_task->targetPath).absolutePath()));
        QFile b_file(b_task->targetPath);
        QVERIFY(b_file.open(QIODevice::WriteOnly));
        b_file.close();
        QVERIFY(f.repo->setEpisodeFile(other.slug, 1, b_task->targetPath, 0));
        library::AnimeRecord unrelated;
        unrelated.slug = QStringLiteral("c");
        unrelated.title = QStringLiteral("C");
        QVERIFY(f.repo->saveSnapshot(unrelated));
        QVERIFY(f.repo->setInLibrary(unrelated.slug, true));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QStringList looked;
        view.setDiskProbe([&looked](const QString& path, bool directory) {
            looked.append(path);
            const QFileInfo file(path);
            return directory ? file.isDir() : file.isFile();
        });
        view.setWindowShown(false);
        view.setWindowShown(true); // everything once: the user may have moved files meanwhile
        QTRY_VERIFY(!looked.isEmpty());
        QTest::qWait(100);
        QVERIFY(looked.size() >= 5); // a's two files and folder, b's file and folder
        QCOMPARE(view.completed()->rows().size(), 2);

        looked.clear();
        f.library->announce(unrelated.slug);
        QTest::qWait(150);
        QCOMPARE(looked, QStringList());

        f.library->announce(f.anime.slug); // the player saved a position
        QTRY_VERIFY(!looked.isEmpty());
        QTest::qWait(100);
        for (const auto& path : std::as_const(looked)) {
            QVERIFY2(path.contains(QStringLiteral("/Anime/a")), qPrintable(path));
        }

        looked.clear();
        emit f.manager->taskChanged(b_task->id);
        QTRY_VERIFY(!looked.isEmpty());
        QTest::qWait(100);
        for (const auto& path : std::as_const(looked)) {
            QVERIFY2(path.contains(QStringLiteral("/Anime/b")), qPrintable(path));
        }
        QVERIFY(looked.size() <= 2); // its file and its folder
    }

    void headerSingleEpisodeAndJdActiveFromTasks() {
        Fixture single;
        QVERIFY(single.open());
        QVERIFY(single.add(1, downloads::TaskState::Downloading));
        single.manager->start(false);
        app::DownloadsView single_view(*single.manager, *single.library, *single.player,
                                       *single.settings);
        QVERIFY(single_view.headerSingleEpisode());
        QVERIFY(!single_view.jdActive());

        Fixture mixed;
        QVERIFY(mixed.open());
        QVERIFY(mixed.add(1, downloads::TaskState::Downloading));
        QVERIFY(mixed.add(2, downloads::TaskState::Downloading,
                          downloads::DownloadEngine::JDownloaderLocal));
        mixed.manager->start(false);
        app::DownloadsView mixed_view(*mixed.manager, *mixed.library, *mixed.player,
                                      *mixed.settings);
        QVERIFY(!mixed_view.headerSingleEpisode());
        QVERIFY(mixed_view.jdActive());
    }

    // 1 anime, 1 active episode: clean bar copy, backdrop exposure, hero summary and rich
    // per-episode expansion roles for both card and compact table views.
    void singleAnimeSingleActiveEpisodeAndHeroMetadata() {
        Fixture f;
        f.anime.posterUrl = QUrl(QStringLiteral("https://img.test/poster.webp"));
        f.anime.backdropUrl = QUrl(QStringLiteral("https://img.test/backdrop.webp"));
        QVERIFY(f.open());
        const QUrl still1(QStringLiteral("https://img.test/ep1.webp"));
        const QUrl still6(QStringLiteral("https://img.test/ep6.webp"));
        QVERIFY(f.repo->syncEpisodes(f.anime.slug,
                                     {api::Episode{.id = QStringLiteral("e1"),
                                                   .number = 1,
                                                   .title = QStringLiteral("El inicio"),
                                                   .imageUrl = still1},
                                      api::Episode{.id = QStringLiteral("e6"),
                                                   .number = 6,
                                                   .title = QStringLiteral("El viaje"),
                                                   .imageUrl = still6}},
                                     false));
        QVERIFY(f.addOnDisk(1, 442'000'000));
        auto running = f.add(6, downloads::TaskState::Downloading);
        QVERIFY(running);
        running->provider = api::Provider::Mega;
        running->bytesDone = 288'000'000;
        running->bytesTotal = 450'000'000;
        QVERIFY(f.queue->save(*running));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

        QCOMPARE(view.barState(), QStringLiteral("active"));
        QCOMPARE(view.barText(), QStringLiteral("Descargando A · Ep. 6"));
        QVERIFY(!view.barText().contains(QStringLiteral(" de ")));
        QCOMPARE(view.barProgress(), 288.0 / 450.0);
        QCOMPARE(view.barPercentText(), QStringLiteral("64 %"));
        QCOMPARE(view.barPercent(), QStringLiteral("64 %"));
        QCOMPARE(view.activeSeriesCount(), 1);
        QCOMPARE(view.activeTaskCount(), 1);
        QCOMPARE(view.pendingTaskCount(), 1);
        QCOMPARE(view.headerBackdrop(), QStringLiteral("https://img.test/backdrop.webp"));
        QCOMPARE(view.headerTaskCount(), 2);
        QCOMPARE(view.headerActiveSummary(), QStringLiteral("Ep. 6 · 64 % · 288 MB de 450 MB"));

        view.recordSpeedSample(6'800'000, 6'800'000);
        QCOMPARE(view.barSpeedText(), QStringLiteral("6,8 MB/s"));
        QCOMPARE(view.totalSpeedText(), QStringLiteral("6,8 MB/s"));

        auto* tasks = view.headerTasks();
        QCOMPARE(tasks->rowCount(), 2);
        using Role = app::DownloadEpisodesModel::Role;
        const auto ep1 = tasks->index(0);
        QCOMPARE(tasks->data(ep1, Role::EpisodeRole).toString(), QStringLiteral("1"));
        QCOMPARE(tasks->data(ep1, Role::TitleRole).toString(), QStringLiteral("El inicio"));
        QCOMPARE(tasks->data(ep1, Role::StillUrlRole).toUrl(), still1);
        QCOMPARE(tasks->data(ep1, Role::StateGroupRole).toString(), QStringLiteral("completed"));
        QCOMPARE(tasks->data(ep1, Role::StateTextRole).toString(), QStringLiteral("Completado"));
        QCOMPARE(tasks->data(ep1, Role::PercentTextRole).toString(), QStringLiteral("100 %"));
        QCOMPARE(tasks->data(ep1, Role::SpeedTextRole).toString(), QStringLiteral("—"));
        QCOMPARE(tasks->data(ep1, Role::SizeTextRole).toString(),
                 QStringLiteral("442 MB · En disco"));
        QVERIFY(tasks->data(ep1, Role::CanPlayRole).toBool());
        QVERIFY(!tasks->data(ep1, Role::FilePathRole).toString().isEmpty());
        QVERIFY(!tasks->data(ep1, Role::CanCancelRole).toBool());

        const auto ep6 = tasks->index(1);
        QCOMPARE(tasks->data(ep6, Role::EpisodeRole).toString(), QStringLiteral("6"));
        QCOMPARE(tasks->data(ep6, Role::TitleRole).toString(), QStringLiteral("El viaje"));
        QCOMPARE(tasks->data(ep6, Role::StillUrlRole).toUrl(), still6);
        QCOMPARE(tasks->data(ep6, Role::StateGroupRole).toString(), QStringLiteral("running"));
        QCOMPARE(tasks->data(ep6, Role::StateTextRole).toString(), QStringLiteral("Descargando"));
        QCOMPARE(tasks->data(ep6, Role::PercentTextRole).toString(), QStringLiteral("64 %"));
        QCOMPARE(tasks->data(ep6, Role::SizeTextRole).toString(),
                 QStringLiteral("288 MB de 450 MB"));
        QCOMPARE(tasks->data(ep6, Role::ProviderRole).toString(), QStringLiteral("MEGA"));
        QVERIFY(!tasks->data(ep6, Role::CanPlayRole).toBool());
        QVERIFY(tasks->data(ep6, Role::FilePathRole).toString().isEmpty());
        QVERIFY(tasks->data(ep6, Role::CanPauseRole).toBool());
        QVERIFY(tasks->data(ep6, Role::CanCancelRole).toBool());

        // Without a dedicated backdrop, headerBackdrop stays empty so QML blurs headerPoster.
        Fixture poster_only;
        poster_only.anime.posterUrl = QUrl(QStringLiteral("https://img.test/poster-only.webp"));
        QVERIFY(poster_only.open());
        QVERIFY(poster_only.add(1, downloads::TaskState::Downloading));
        poster_only.manager->start(false);
        app::DownloadsView poster_view(*poster_only.manager, *poster_only.library,
                                       *poster_only.player, *poster_only.settings);
        QCOMPARE(poster_view.headerBackdrop(), QString());
        QCOMPARE(poster_view.headerPoster(), poster_only.anime.posterUrl);
    }

    // 1 anime, 2 parallel active episodes: Hero summary names both episodes with percents,
    // and the bottom bar shows "2 ep. activos" with combined progress.
    void singleAnimeParallelActiveEpisodes() {
        Fixture f;
        QVERIFY(f.open());
        auto done = f.addFor(QStringLiteral("frieren"), QStringLiteral("Frieren"), 1,
                             downloads::TaskState::Completed);
        auto ep4 = f.addFor(QStringLiteral("frieren"), QStringLiteral("Frieren"), 4,
                            downloads::TaskState::Downloading);
        auto ep5 = f.addFor(QStringLiteral("frieren"), QStringLiteral("Frieren"), 5,
                            downloads::TaskState::Downloading);
        auto ep6 = f.addFor(QStringLiteral("frieren"), QStringLiteral("Frieren"), 6,
                            downloads::TaskState::Queued);
        QVERIFY(done && ep4 && ep5 && ep6);
        ep4->bytesDone = 64;
        ep4->bytesTotal = 100;
        ep5->bytesDone = 29;
        ep5->bytesTotal = 100;
        QVERIFY(f.queue->save(*ep4) && f.queue->save(*ep5));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

        QCOMPARE(view.barState(), QStringLiteral("active"));
        QCOMPARE(view.activeSeriesCount(), 1);
        QCOMPARE(view.activeTaskCount(), 2);
        QCOMPARE(view.pendingTaskCount(), 3);
        QCOMPARE(view.barText(), QStringLiteral("Descargando Frieren · 2 ep. activos · Ep. 4"));
        QCOMPARE(view.barProgress(), 0.465);
        QCOMPARE(view.barPercentText(), QStringLiteral("47 %"));
        QCOMPARE(view.headerProgress(), 0.465);
        QCOMPARE(view.headerTaskCount(), 4);
        QCOMPARE(view.headerTasks()->rowCount(), 4);
        QCOMPARE(view.headerActiveSummary(),
                 QStringLiteral("Ep. 4 (64 %) y Ep. 5 (29 %) · 1 de 4 completados"));
    }

    // 2 animes downloading in parallel: activeSeriesCount == 2, barText leads with
    // "Descargando 2 animes", the 2nd anime sits in `active` with full expandable tasks, and
    // finishing Anime 1 strictly decreases pending counts without jumping backwards.
    void parallelAnimesAndCompletionNeverJumpsBackwards() {
        Fixture f;
        QVERIFY(f.open());
        const auto title1 = QStringLiteral("Frieren: Beyond Journey's End");
        const auto title2 = QStringLiteral("Solo Leveling");
        auto a1_ep1 =
            f.addFor(QStringLiteral("frieren"), title1, 1, downloads::TaskState::Completed);
        auto a1_ep2 =
            f.addFor(QStringLiteral("frieren"), title1, 2, downloads::TaskState::Downloading);
        auto a2_ep1 =
            f.addFor(QStringLiteral("solo-leveling"), title2, 1, downloads::TaskState::Downloading);
        auto a2_ep2 =
            f.addFor(QStringLiteral("solo-leveling"), title2, 2, downloads::TaskState::Queued);
        QVERIFY(a1_ep1 && a1_ep2 && a2_ep1 && a2_ep2);
        a1_ep2->bytesDone = 60;
        a1_ep2->bytesTotal = 100;
        a2_ep1->bytesDone = 20;
        a2_ep1->bytesTotal = 100;
        a2_ep1->provider = api::Provider::Pixeldrain;
        QVERIFY(f.queue->save(*a1_ep2) && f.queue->save(*a2_ep1));
        f.manager->start(false);
        {
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

            QCOMPARE(view.barState(), QStringLiteral("active"));
            QCOMPARE(view.activeSeriesCount(), 2);
            QCOMPARE(view.activeTaskCount(), 2);
            QCOMPARE(view.pendingTaskCount(), 3);
            QVERIFY2(view.barText().startsWith(QStringLiteral("Descargando 2 animes")),
                     qPrintable(view.barText()));
            QCOMPARE(view.barText(),
                     QStringLiteral("Descargando 2 animes · 2 ep. activos · Frieren ep. 2"));
            QCOMPARE(view.barProgress(), 0.40);
            QCOMPARE(view.barPercentText(), QStringLiteral("40 %"));
            QCOMPARE(view.current()->rowCount(), 1);
            QCOMPARE(view.current()->rows().first().slug, QStringLiteral("frieren"));
            QCOMPARE(view.active()->rowCount(), 1);
            QCOMPARE(view.active()->rows().first().slug, QStringLiteral("solo-leveling"));

            // Expanding the parallel anime under "También descargando" exposes the full episode
            // model.
            using SRole = app::DownloadSeriesModel::Role;
            using ERole = app::DownloadEpisodesModel::Role;
            const auto active_idx = view.active()->index(0);
            QCOMPARE(view.active()->data(active_idx, SRole::TaskCountRole).toInt(), 2);
            QCOMPARE(view.active()->data(active_idx, SRole::ActiveCountRole).toInt(), 1);
            auto* active_tasks = view.active()
                                     ->data(active_idx, SRole::TasksRole)
                                     .value<app::DownloadEpisodesModel*>();
            auto* active_eps = view.active()
                                   ->data(active_idx, SRole::EpisodesRole)
                                   .value<app::DownloadEpisodesModel*>();
            QVERIFY(active_tasks != nullptr);
            QCOMPARE(active_tasks, active_eps);
            QCOMPARE(active_tasks->rowCount(), 2);
            QCOMPARE(active_tasks->data(active_tasks->index(0), ERole::StateGroupRole).toString(),
                     QStringLiteral("running"));
            QCOMPARE(active_tasks->data(active_tasks->index(0), ERole::PercentTextRole).toString(),
                     QStringLiteral("20 %"));
            QCOMPARE(active_tasks->data(active_tasks->index(0), ERole::ProviderRole).toString(),
                     QStringLiteral("Pixeldrain"));
            QVERIFY(active_tasks->data(active_tasks->index(0), ERole::CanCancelRole).toBool());
            QCOMPARE(active_tasks->data(active_tasks->index(1), ERole::StateGroupRole).toString(),
                     QStringLiteral("queued"));
            QCOMPARE(active_tasks->data(active_tasks->index(1), ERole::PercentTextRole).toString(),
                     QStringLiteral("En cola"));
        }

        // Completing Anime 1 moves it to completed and promotes Anime 2 without jumping counters.
        a1_ep2->state = downloads::TaskState::Completed;
        a1_ep2->bytesDone = 100;
        a1_ep2->finishedAt = QDateTime::currentDateTime();
        QVERIFY(f.queue->save(*a1_ep2));
        f.reloadManager(false);
        app::DownloadsView after(*f.manager, *f.library, *f.player, *f.settings);

        QCOMPARE(after.completed()->rowCount(), 1);
        QCOMPARE(after.completed()->rows().first().slug, QStringLiteral("frieren"));
        QCOMPARE(after.current()->rowCount(), 1);
        QCOMPARE(after.current()->rows().first().slug, QStringLiteral("solo-leveling"));
        QCOMPARE(after.active()->rowCount(), 0);
        QCOMPARE(after.activeSeriesCount(), 1);
        QCOMPARE(after.activeTaskCount(), 1);
        QCOMPARE(after.pendingTaskCount(), 2);
        QCOMPARE(after.barText(), QStringLiteral("Descargando Solo Leveling · Ep. 1"));
        QCOMPARE(after.barProgress(), 0.20);
        QCOMPARE(after.barPercentText(), QStringLiteral("20 %"));
    }

    // Paused, error and idle states: counts reflect only unfinished tasks and barSpeedText stays
    // empty whenever nothing is actively running.
    void pausedErrorAndIdleBarStates() {
        // Idle.
        Fixture idle;
        QVERIFY(idle.open());
        idle.manager->start(false);
        app::DownloadsView idle_view(*idle.manager, *idle.library, *idle.player, *idle.settings);
        QVERIFY(!idle_view.barVisible());
        QCOMPARE(idle_view.barState(), QStringLiteral("idle"));
        QVERIFY(!idle_view.barPaused());
        QVERIFY(!idle_view.barError());
        QCOMPARE(idle_view.barText(), QString());
        QCOMPARE(idle_view.pendingTaskCount(), 0);
        QCOMPARE(idle_view.headerTaskCount(), 0);
        QCOMPARE(idle_view.headerActiveSummary(), QString());

        // Paused singular (2 completed + 1 paused -> counts only the 1 pending episode).
        Fixture paused_one;
        QVERIFY(paused_one.open());
        QVERIFY(paused_one.add(1, downloads::TaskState::Completed));
        QVERIFY(paused_one.add(2, downloads::TaskState::Completed));
        QVERIFY(paused_one.add(3, downloads::TaskState::Paused));
        paused_one.manager->start(false);
        app::DownloadsView paused_one_view(*paused_one.manager, *paused_one.library,
                                           *paused_one.player, *paused_one.settings);
        QVERIFY(paused_one_view.barVisible());
        QCOMPARE(paused_one_view.barState(), QStringLiteral("paused"));
        QVERIFY(paused_one_view.barPaused());
        QVERIFY(!paused_one_view.barError());
        QCOMPARE(paused_one_view.barText(), QStringLiteral("En pausa · 1 episodio pendiente"));
        QCOMPARE(paused_one_view.pendingTaskCount(), 1);
        QCOMPARE(paused_one_view.activeTaskCount(), 0);
        QCOMPARE(paused_one_view.activeSeriesCount(), 0);
        QCOMPARE(paused_one_view.barProgress(), 0.0);
        QCOMPARE(paused_one_view.barPercentText(), QString());
        paused_one_view.recordSpeedSample(5'000'000, 5'000'000);
        QCOMPARE(paused_one_view.barSpeedText(), QString());
        QCOMPARE(paused_one_view.totalSpeedText(), QStringLiteral("5,0 MB/s"));

        // Paused plural (2 completed + 2 paused + 1 queued -> 3 pendientes).
        Fixture paused_many;
        QVERIFY(paused_many.open());
        QVERIFY(paused_many.add(1, downloads::TaskState::Completed));
        QVERIFY(paused_many.add(2, downloads::TaskState::Completed));
        QVERIFY(paused_many.add(3, downloads::TaskState::Paused));
        QVERIFY(paused_many.add(4, downloads::TaskState::Paused));
        QVERIFY(paused_many.add(5, downloads::TaskState::Queued));
        paused_many.manager->start(false);
        app::DownloadsView paused_many_view(*paused_many.manager, *paused_many.library,
                                            *paused_many.player, *paused_many.settings);
        QCOMPARE(paused_many_view.barState(), QStringLiteral("paused"));
        QVERIFY(paused_many_view.barPaused());
        QCOMPARE(paused_many_view.barText(), QStringLiteral("En pausa · 3 episodios pendientes"));
        QCOMPARE(paused_many_view.pendingTaskCount(), 3);

        // Queued and nothing paused: it waits its turn, "En pausa" would be false.
        Fixture queued_one;
        QVERIFY(queued_one.open());
        QVERIFY(queued_one.add(1, downloads::TaskState::Queued));
        queued_one.manager->start(false);
        app::DownloadsView queued_one_view(*queued_one.manager, *queued_one.library,
                                           *queued_one.player, *queued_one.settings);
        QCOMPARE(queued_one_view.barText(), QStringLiteral("En cola · 1 episodio pendiente"));

        // Error singular (1 completed + 1 failed).
        Fixture err_one;
        QVERIFY(err_one.open());
        QVERIFY(err_one.add(1, downloads::TaskState::Completed));
        QVERIFY(err_one.add(2, downloads::TaskState::Failed));
        err_one.manager->start(false);
        app::DownloadsView err_one_view(*err_one.manager, *err_one.library, *err_one.player,
                                        *err_one.settings);
        QCOMPARE(err_one_view.barState(), QStringLiteral("error"));
        QVERIFY(err_one_view.barError());
        QVERIFY(!err_one_view.barPaused());
        QCOMPARE(err_one_view.barText(), QStringLiteral("1 descarga con error"));
        QCOMPARE(err_one_view.barProblem(), QString());
        QCOMPARE(err_one_view.pendingTaskCount(), 1);

        // Error plural (2 failed).
        Fixture err_many;
        QVERIFY(err_many.open());
        QVERIFY(err_many.add(1, downloads::TaskState::Failed));
        QVERIFY(err_many.add(2, downloads::TaskState::Failed));
        err_many.manager->start(false);
        app::DownloadsView err_many_view(*err_many.manager, *err_many.library, *err_many.player,
                                         *err_many.settings);
        QCOMPARE(err_many_view.barState(), QStringLiteral("error"));
        QVERIFY(err_many_view.barError());
        QCOMPARE(err_many_view.barText(), QStringLiteral("2 descargas con error"));
        QCOMPARE(err_many_view.pendingTaskCount(), 2);
    }

    void spanishGrammarInHeroAndWatchText() {
        // Spanish singular/plural ETA phrases used in hero summary & detail.
        QCOMPARE(app::display::shortRemainingPhrase(1), QStringLiteral("queda 1 s"));
        QCOMPARE(app::display::shortRemainingPhrase(2), QStringLiteral("quedan 2 s"));
        QCOMPARE(app::display::shortRemainingPhrase(60), QStringLiteral("queda 1 min"));
        QCOMPARE(app::display::shortRemainingPhrase(3600), QStringLiteral("queda 1 h"));
        QCOMPARE(app::display::remainingPhrase(1), QStringLiteral("queda menos de un minuto"));
        QCOMPARE(app::display::remainingPhrase(3600), QStringLiteral("queda 1 h"));
        QVERIFY(!app::display::remainingPhrase(3600).contains(QStringLiteral("0 min")));

        // Cancelled task uses masculine "Cancelado" in display::download().
        downloads::Task cancelled_task;
        cancelled_task.state = downloads::TaskState::Cancelled;
        QCOMPARE(app::display::download(cancelled_task), QStringLiteral("Cancelado"));

        // Completed watching episode uses unified "Continuar ep. 1" (no middle dot).
        Fixture watching;
        QVERIFY(watching.open());
        QVERIFY(watching.addOnDisk(1, 100'000'000));
        QVERIFY(watching.repo->setWatchState(QStringLiteral("a"), 1, library::WatchState::Watching,
                                             300'000, 1'440'000));
        watching.manager->start(false);
        app::DownloadsView vw(*watching.manager, *watching.library, *watching.player,
                              *watching.settings);
        QCOMPARE(vw.completed()->rows().size(), 1);
        QCOMPARE(vw.completed()->rows().first().watchText, QStringLiteral("Continuar ep. 1"));
    }

    void isolatedProfileBlocksExternalFolderAndFileLaunches() {
        Fixture f;
        QVERIFY(f.open());
        const auto completed = f.addOnDisk(1, 100'000'000);
        QVERIFY(completed);
        f.manager->start(false);

        QStringList opened;
        QStringList revealed;
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings, nullptr,
                                app::DownloadsView::Shell{
                                    .open = [&](const QString& path) { opened.append(path); },
                                    .reveal = [&](const QString& path) { revealed.append(path); }});

        f.settings->setIsolated(true);
        view.openSeriesFolder(QStringLiteral("a"));
        view.showFile(completed->id);
        QVERIFY(opened.isEmpty());
        QVERIFY(revealed.isEmpty());

        f.settings->setIsolated(false);
        view.openSeriesFolder(QStringLiteral("a"));
        view.showFile(completed->id);
        QCOMPARE(opened.size(), 1);
        QCOMPARE(revealed, QStringList{completed->targetPath});
    }

    // Completed series whose on-disk episodes are all watched keep a "Volver a ver" primary
    // action (playing the first on-disk episode), and completed JDownloader rows omit the
    // noisy "JDownloader · <folder>" hand-off line once moved into the library folder.
    void completedWatchedSeriesOffersRewatchAndHidesJdEngineLine() {
        Fixture f;
        QVERIFY(f.open());
        const auto ep1 = f.addOnDisk(1, 100'000'000);
        const auto ep2 = f.addOnDisk(2, 120'000'000);
        QVERIFY(ep1 && ep2);
        auto jd1 = *ep1;
        jd1.engine = downloads::DownloadEngine::JDownloaderLocal;
        jd1.enginePhase = QStringLiteral("completed");
        auto jd2 = *ep2;
        jd2.engine = downloads::DownloadEngine::JDownloaderLocal;
        jd2.enginePhase = QStringLiteral("completed");
        QVERIFY(f.queue->save(jd1) && f.queue->save(jd2));
        QVERIFY(f.repo->setWatchState(QStringLiteral("a"), 1, library::WatchState::Watched, 0, 0));
        QVERIFY(f.repo->setWatchState(QStringLiteral("a"), 2, library::WatchState::Watched, 0, 0));
        f.manager->start(false);

        QStringList played;
        playback::Player player(
            *f.repo, [] { return playback::PlayerSettings{.kind = playback::PlayerKind::System}; },
            [&](const QString& path) {
                played.append(path);
                return true;
            });
        {
            app::DownloadsView view(*f.manager, *f.library, player, *f.settings);

            QCOMPARE(view.completed()->rows().size(), 1);
            const auto& series = view.completed()->rows().first();
            QCOMPARE(series.engineLine, QString());
            QCOMPARE(series.watchText, QStringLiteral("Volver a ver"));

            view.watchNext(QStringLiteral("a"));
            QCOMPARE(played, QStringList{jd1.targetPath});
        }

        // If episode 1 was removed from disk, "Volver a ver" falls back to episode 2 on disk.
        QVERIFY(QFile::remove(jd1.targetPath));
        played.clear();
        f.reloadManager(false);
        app::DownloadsView after(*f.manager, *f.library, player, *f.settings);
        QCOMPARE(after.completed()->rows().size(), 1);
        QCOMPARE(after.completed()->rows().first().watchText, QStringLiteral("Volver a ver"));
        after.watchNext(QStringLiteral("a"));
        QCOMPARE(played, QStringList{jd2.targetPath});
    }

    // Active slots copy ("En curso: 2/2" and "En curso: 3/2", never "cupos" or "(forzadas)"),
    // forced roles, forceTask/forceSeries and global queue toggle.
    void jd2SlotsCopyForceAndGlobalQueueToggle() {
        // 1) Active transfer slots formatting (normal 2/2 and forced 3/2) + live maxConcurrent
        // sync.
        {
            Fixture f;
            QVERIFY(f.open());
            auto ep1 = f.add(1, downloads::TaskState::Downloading);
            auto ep2 = f.add(2, downloads::TaskState::Downloading);
            QVERIFY(ep1 && ep2);
            f.manager->start(false);
            {
                app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

                QCOMPARE(view.activeTransferCount(), 2);
                QCOMPARE(view.maxConcurrent(), 2);
                QCOMPARE(view.activeSlotsText(), QStringLiteral("En curso: 2/2"));
                QVERIFY(
                    !view.activeSlotsText().contains(QStringLiteral("cupos"), Qt::CaseInsensitive));
            }

            auto ep3 = f.add(3, downloads::TaskState::Downloading);
            QVERIFY(ep3);
            ep3->forced = true;
            QVERIFY(f.queue->save(*ep3));
            f.reloadManager(false);
            app::DownloadsView forced_view(*f.manager, *f.library, *f.player, *f.settings);

            QCOMPARE(forced_view.activeTransferCount(), 3);
            QCOMPARE(forced_view.forcedActiveCount(), 1);
            QCOMPARE(forced_view.maxConcurrent(), 2);
            QCOMPARE(forced_view.activeSlotsText(), QStringLiteral("En curso: 3/2"));
            QVERIFY(!forced_view.activeSlotsText().contains(QStringLiteral("cupos"),
                                                            Qt::CaseInsensitive));
            QVERIFY(!forced_view.activeSlotsText().contains(QStringLiteral("forzad"),
                                                            Qt::CaseInsensitive));

            using ERole = app::DownloadEpisodesModel::Role;
            auto* tasks = forced_view.headerTasks();
            QCOMPARE(tasks->rowCount(), 3);
            const auto ep3_idx = tasks->index(2);
            QVERIFY(tasks->data(ep3_idx, ERole::ForcedRole).toBool());
            QVERIFY(!tasks->data(ep3_idx, ERole::CanForceRole).toBool());
            QCOMPARE(tasks->data(ep3_idx, ERole::StateTextRole).toString(),
                     QStringLiteral("Descargando · Forzada"));
            QCOMPARE(forced_view.current()->rows().first().forcedCount, 1);

            // Live concurrency bump from AppSettings immediately updates DownloadsView.
            f.settings->setMaxConcurrent(4);
            QCOMPARE(forced_view.maxConcurrent(), 4);
            QCOMPARE(forced_view.activeSlotsText(), QStringLiteral("En curso: 3/4"));
        }

        // 2) Global queue toggle + forceTask + forceSeries.
        {
            Fixture f;
            QVERIFY(f.open());
            const auto ep1 =
                f.addFor(QStringLiteral("a"), QStringLiteral("A"), 1, downloads::TaskState::Queued);
            const auto ep2 =
                f.addFor(QStringLiteral("b"), QStringLiteral("B"), 1, downloads::TaskState::Queued);
            const auto ep3 =
                f.addFor(QStringLiteral("b"), QStringLiteral("B"), 2, downloads::TaskState::Queued);
            QVERIFY(ep1 && ep2 && ep3);
            f.manager->start(true);
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

            QVERIFY(view.queueRunning());
            QVERIFY(!view.barQueuePaused());
            QVERIFY(view.current()->rows().first().hasForceable);

            using ERole = app::DownloadEpisodesModel::Role;
            QVERIFY(view.headerTasks()
                        ->data(view.headerTasks()->index(0), ERole::CanForceRole)
                        .toBool());

            // Pause global queue -> persisted in settings, reflected in bar and episode state.
            view.toggleQueueRunning();
            QVERIFY(!view.queueRunning());
            QVERIFY(!f.settings->queueRunning());
            QVERIFY(view.barQueuePaused());
            QCOMPARE(view.barBannerText(), QStringLiteral("Cola en pausa · 3 en cola"));
            QCOMPARE(view.headerTasks()
                         ->data(view.headerTasks()->index(0), ERole::StateTextRole)
                         .toString(),
                     QStringLiteral("Cola en pausa"));

            // Force individual task and entire queued series while queue is paused.
            view.forceTask(ep1->id);
            QVERIFY(f.manager->task(ep1->id)->forced);
            QVERIFY(
                view.headerTasks()->data(view.headerTasks()->index(0), ERole::ForcedRole).toBool());
            QVERIFY(!view.headerTasks()
                         ->data(view.headerTasks()->index(0), ERole::CanForceRole)
                         .toBool());

            view.forceSeries(QStringLiteral("b"));
            QVERIFY(f.manager->task(ep2->id)->forced);
            QVERIFY(f.manager->task(ep3->id)->forced);

            // Resume global queue.
            view.toggleQueueRunning();
            QVERIFY(view.queueRunning());
            QVERIFY(f.settings->queueRunning());
            QVERIFY(!view.barQueuePaused());
        }
    }

    // Schedule window blocking, wait text (today & tomorrow), temporary override via
    // toggleQueueRunning / clearScheduleOverride, and oneShotScheduleExpired auto-clearing.
    void schedulerBlockedOverrideAndOneShotAutoClear() {
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(f.add(1, downloads::TaskState::Queued));
        QVERIFY(f.add(2, downloads::TaskState::Queued));

        QDateTime now_local(QDate::currentDate(), QTime(14, 30, 0), QTimeZone::LocalTime);
        f.manager->shutdown([] {});
        f.manager = std::make_unique<downloads::DownloadManager>(
            downloads::DownloadManager::Services{*f.api,
                                                 *f.aria,
                                                 *f.mega,
                                                 *f.pixeldrain,
                                                 *f.queue,
                                                 *f.repo,
                                                 nullptr,
                                                 {},
                                                 std::chrono::seconds(40),
                                                 std::chrono::milliseconds(700),
                                                 std::chrono::seconds(5),
                                                 [&now_local] { return now_local; }},
            [&f] { return f.settings->downloads(); });

        f.settings->setScheduleStartMinute(23 * 60);
        f.settings->setScheduleEndMinute(7 * 60);
        f.settings->setScheduleDaysMask(0x7F);
        f.settings->setScheduleMode(1);
        f.manager->start(true);

        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QVERIFY(view.queueRunning());
        QVERIFY(view.scheduleBlocked());
        QVERIFY(!view.scheduleOverridden());
        QCOMPARE(view.scheduleSummary(), QStringLiteral("23:00\u201307:00"));
        QCOMPARE(view.scheduleWaitText(), QStringLiteral("Esperando horario · inicia a las 23:00"));
        QVERIFY(view.barWaitingSchedule());
        QCOMPARE(view.barBannerText(), QStringLiteral("Esperando horario (23:00) · 2 en cola"));
        using ERole = app::DownloadEpisodesModel::Role;
        QCOMPARE(
            view.headerTasks()->data(view.headerTasks()->index(0), ERole::StateTextRole).toString(),
            QStringLiteral("Esperando horario · 23:00"));

        // Clicking "Reanudar cola" while schedule-blocked overrides until the next boundary.
        view.toggleQueueRunning();
        QVERIFY(view.queueRunning());
        QVERIFY(!view.scheduleBlocked());
        QVERIFY(view.scheduleOverridden());
        QVERIFY(!view.barWaitingSchedule());

        // Returning to schedule restores the block cleanly.
        view.clearScheduleOverride();
        QVERIFY(!view.scheduleOverridden());
        QVERIFY(view.scheduleBlocked());

        // Disabling today's weekday shifts the next allowed start to tomorrow.
        const int today_bit = 1 << (now_local.date().dayOfWeek() - 1);
        f.settings->setScheduleDaysMask(0x7F ^ today_bit);
        QVERIFY(view.scheduleBlocked());
        QCOMPARE(view.scheduleWaitText(), QStringLiteral("Esperando horario · mañana 23:00"));

        // One-shot StartAt clears itself in AppSettings once the scheduled time passes.
        const QDateTime one_shot_local = now_local.addSecs(3600); // 15:30 today
        f.settings->setScheduleStartAtMs(one_shot_local.toUTC().toMSecsSinceEpoch());
        f.settings->setScheduleMode(2);
        QVERIFY(view.scheduleBlocked());
        QCOMPARE(view.scheduleSummary(), QStringLiteral("Inicia 15:30"));

        now_local = one_shot_local.addSecs(60);
        f.manager->evaluateSchedule();
        QCOMPARE(f.settings->scheduleMode(), 0);
        QCOMPARE(f.settings->scheduleStartAtMs(), qint64{0});
        QVERIFY(!view.scheduleBlocked());
        QCOMPARE(view.scheduleSummary(), QStringLiteral("Programar"));
    }
};
QTEST_GUILESS_MAIN(DownloadsViewTest)
#include "downloads_view_test.moc"
