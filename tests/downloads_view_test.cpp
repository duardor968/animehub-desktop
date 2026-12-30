#include "app/connection_pace.h"
#include "app/display.h"
#include "app/downloads_view.h"
#include "download_test_support.h"
#include "downloads/aria2.h"
#include "http_test_server.h"
#include "library_dump.h"
#include "util/in_pool.h"

#include <QAbstractItemModelTester>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMetaProperty>
#include <QNetworkAccessManager>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimeZone>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>

#ifdef Q_OS_LINUX
#include <fcntl.h>
#endif

using namespace animehub;
using animehub::app::SpeedHistory;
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

    std::function<qint64(const QString&)> freeSpace; // the disk's when empty

    downloads::DownloadSchedule schedule;
    std::function<QDateTime()> nowLocal;

    // Where new downloads go, and whether they go in line at once.
    QString directory;
    bool starts = true;
    [[nodiscard]] downloads::DownloadSettings downloadSettings() const {
        return {.directory = directory,
                .providers = providers,
                .enqueueStartsQueue = starts,
                .schedule = schedule};
    }

    [[nodiscard]] downloads::DownloadManager::Services services() const {
        downloads::DownloadManager::Services services{*api,        *aria,  *mega,
                                                      *pixeldrain, *queue, *repo};
        services.saveRetryInterval = saveRetryInterval;
        services.freeSpace = freeSpace;
        services.nowLocal = nowLocal;
        return services;
    }

    // With the disk read now; -1 when the manager never says that it has.
    qint64 missingSpace(const QString& slug) {
        bool read = false;
        manager->readRoom(manager.get(), [&read] { read = true; });
        return QTest::qWaitFor([&read] { return read; }, 20'000) ? manager->missingSpace(slug) : -1;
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
            services(), [this] { return downloadSettings(); });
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

    void reloadManager(bool transfers = false, bool queue_running = true) {
        if (manager) {
            manager->shutdown([] {});
        }
        manager = std::make_unique<downloads::DownloadManager>(
            services(), [this] { return downloadSettings(); });
        manager->setQueueRunning(queue_running);
        manager->start(transfers);
    }

    ~Fixture() {
        if (manager) {
            manager->shutdown([] {});
        }
    }
};

// An hour of a download that gets its bytes as `arrives` says, with the server answering as
// `online` does (nothing: never), `late` seconds after: when it was asked, and when «Sin conexión»
// began and ended.
struct Hour {
    QList<double> asked;
    QList<double> held; // of them, those told nothing of a cut: a "yes", or a byte before it
    QList<double> cut;
    QList<double> back;
};
template <typename Arrives, typename Online>
Hour hourOf(const Arrives& arrives, const Online& online, double hours = 1, double late = 0) {
    using Time = app::ConnectionPace::Time;
    app::ConnectionPace pace{app::ConnectionPace::Times{}};
    Hour hour;
    Time since{};
    bool cut = false;
    const auto say = [&hour, &cut](bool is, double second) {
        if (std::exchange(cut, is) != is) {
            (is ? hour.cut : hour.back).append(second);
        }
    };
    std::optional<std::pair<double, bool>> answer; // on its way
    for (Time now{}; now < std::chrono::duration<double, std::ratio<3600>>(hours);
         now += std::chrono::milliseconds(100)) {
        const double second = static_cast<double>(now.count()) / 1000;
        if (arrives(second)) {
            pace.arrived();
            since = now;
            if (!pace.checking() && std::exchange(answer, {})) {
                hour.held.append(hour.asked.last());
            }
            say(false, second);
        }
        if ((!answer || pace.checking()) && pace.wait(now, since, {}) == Time::zero()) {
            pace.asked(now, since);
            hour.asked.append(second);
            answer.reset();
            if (const std::optional<bool> is = online(second)) {
                answer = {second + late, *is};
            }
        }
        if (answer && second >= answer->first) {
            const bool is = std::exchange(answer, {})->second;
            if (is && !cut && !pace.checking()) {
                hour.held.append(hour.asked.last());
            }
            say(pace.answered(now, is), second);
        }
    }
    return hour;
}
// The most of them in any hour.
qsizetype mostInAnHour(const QList<double>& asked) {
    qsizetype most = 0;
    for (auto first = asked.begin(); first != asked.end(); ++first) {
        most = std::max(most,
                        std::distance(first, std::lower_bound(first, asked.end(), *first + 3600)));
    }
    return most;
}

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
            "JDownloader no responde en este equipo. Activa su API local o usa MyJDownloader.");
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
        const auto before = testing::everythingIn(*f.db);
        view.trashSeries(f.anime.slug);
        QCOMPARE(undoable.size(), 1);
        QCOMPARE(undoable.first().first().toString(),
                 QStringLiteral("1 episodio movido a la Papelera · ") + app::display::bytes(5) +
                     QStringLiteral(". Un archivo sigue en el disco: está en uso."));
        QVERIFY(QFile::exists(playing->targetPath) && !QFile::exists(idle->targetPath));
        QCOMPARE(view.completed()->rows().size(), 1);
        view.undo();
        QVERIFY(QFile::exists(idle->targetPath));
        COMPARE_LIBRARY(testing::everythingIn(*f.db), before);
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
        f.library->verifyFilesAsync(); // as AnimeHub does once it knows the disks
        QTRY_VERIFY(view.completed()->rows().first().filesGone);
        QTRY_VERIFY(view.completed()->rows().first().summary.startsWith(
            QStringLiteral("Archivos eliminados · 2 episodios")));
        const auto& series = view.completed()->rows().first();
        QVERIFY(series.filesGone);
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
        QCOMPARE(view.barNotice(), said);
        QCOMPARE(view.current()->rows().first().notice, said);
        QCOMPARE(view.current()->rows().first().episodes.first().detail, said);
        // In the bar, without a second time: the notice says it.
        QCOMPARE(view.barText(), QStringLiteral("A · Ep. 1 · En espera"));
        QCOMPARE(view.barTail(), QStringLiteral(" · Ep. 1 · En espera"));
        // Waiting, it can try now, from its row and from its episode.
        QVERIFY(view.current()->rows().first().canRetryNow);
        QVERIFY(view.current()->rows().first().episodes.first().canRetryNow);
        QVERIFY(!view.current()->rows().first().canRetry);
        QCOMPARE(
            app::display::megaQuota(quota->until, false, QStringLiteral("sigue con Pixeldrain")),
            QStringLiteral("MEGA llegó a su límite · sigue con Pixeldrain"));
    }

    // The bar counts everything that waits, not only the first one, and says until when.
    void theBarSaysAllThatWaits() {
        const auto now = QDateTime::currentDateTimeUtc(); // one for what waits and what is expected
        const auto waits = [now](Fixture& f, const char* slug, int from, int to,
                                 const QString& detail, downloads::TaskIssue issue,
                                 qint64 seconds) {
            for (int number = from; number <= to; ++number) {
                const auto name = QString::fromLatin1(slug);
                auto task = f.addFor(name, name.toUpper(), number, downloads::TaskState::Waiting);
                task->issue = issue;
                task->issueDetail = detail;
                task->retryAt = now.addSecs(seconds);
                QVERIFY(f.queue->save(*task));
            }
        };
        using downloads::TaskIssue;
        const auto at = [now](qint64 seconds) {
            return QStringLiteral("Se reintenta a las ") + app::display::time(now.addSecs(seconds));
        };
        Fixture mega;
        QVERIFY(mega.open());
        waits(mega, "a", 1, 10, downloads::kMegaStatedTime, TaskIssue::Quota, 3600);
        mega.manager->start(false);
        app::DownloadsView one(*mega.manager, *mega.library, *mega.player, *mega.settings);
        QCOMPARE(one.barText(), QStringLiteral("A · Ep. 1 a 10 · En espera"));
        QVERIFY(one.barNotice().contains(QStringLiteral("se libera a las ")));

        waits(mega, "b", 1, 2, downloads::kMegaStatedTime, TaskIssue::Quota, 3600);
        mega.reloadManager();
        app::DownloadsView two(*mega.manager, *mega.library, *mega.player, *mega.settings);
        QCOMPARE(two.barText(), QStringLiteral("12 episodios · En espera"));

        // transfer.it's quota has no notice: its time goes with it.
        Fixture transfer_it;
        QVERIFY(transfer_it.open());
        waits(transfer_it, "a", 1, 2, downloads::kTransferItQuota, TaskIssue::Quota, 600);
        transfer_it.manager->start(false);
        app::DownloadsView held(*transfer_it.manager, *transfer_it.library, *transfer_it.player,
                                *transfer_it.settings);
        QCOMPARE(held.barText(), QStringLiteral("A · Ep. 1 y 2 · ") + at(600));

        Fixture away;
        QVERIFY(away.open());
        waits(away, "a", 3, 3, {}, TaskIssue::Network, 600);
        away.manager->start(false);
        app::DownloadsView off(*away.manager, *away.library, *away.player, *away.settings);
        QCOMPARE(off.barText(), QStringLiteral("Sin conexión · A · Ep. 3 · ") + at(600));
        QVERIFY(off.offline());
    }

    // Without its disk a download has no time to try again: no place gives one.
    void aDiskThatIsNotThereIsSaidWhereTheDownloadShows() {
        Fixture f;
        QVERIFY(f.open());
        auto waiting = f.add(1, downloads::TaskState::Waiting);
        QVERIFY(waiting);
        waiting->issue = downloads::TaskIssue::DiskAway;
        QVERIFY(f.queue->save(*waiting));
        f.manager->start(false);
        QCOMPARE(f.manager->task(waiting->id)->issue, downloads::TaskIssue::DiskAway);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto said = QStringLiteral("El disco no está conectado");
        const auto& row = view.current()->rows().first();
        QCOMPARE(row.problemText, said);
        QCOMPARE(row.episodes.first().detail, said + u'.');
        QVERIFY(row.canRetryNow);
        QVERIFY(!row.canRetry);
        QVERIFY2(view.barText().endsWith(QStringLiteral(" · Ep. 1 · ") + said),
                 qPrintable(view.barText()));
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
        QCOMPARE(view.current()->rows().first().notice, QString());
        const auto said = view.current()->rows().first().episodes.first().detail;
        QVERIFY2(
            said.endsWith(
                QStringLiteral("Se reintenta a las %1.").arg(app::display::time(own->retryAt))),
            qPrintable(said));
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
        QCOMPARE(view.current()->rows().first().notice, QString());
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
        running->bytesDone = 45'000'000;
        running->bytesTotal = 100'000'000;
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
        // How far is of the whole: one of the three, and almost half of another.
        QCOMPARE(view.barProgress(), 1.45 / 3);
        QCOMPARE(view.barPercent(), QStringLiteral("48 %"));
        QCOMPARE(view.barPercentText(), QStringLiteral("48 %"));
        QCOMPARE(view.activeSeriesCount(), 1);
        QCOMPARE(view.activeTaskCount(), 1);
        QCOMPARE(view.pendingTaskCount(), 2);
        QCOMPARE(view.headerTasks()->rowCount(), 3);
        QCOMPARE(view.headerTasks()->rowCount(), 3);
        // The top of the page: what it does, and what there is of the series.
        const auto on_view = view.current()->rows().first();
        QCOMPARE(on_view.summary, QStringLiteral("Descargando ep. 2"));
        QVERIFY2(on_view.amountText.startsWith(QStringLiteral("1 de 3 descargados")),
                 qPrintable(on_view.amountText));
        QCOMPARE(view.headerProgress(), view.barProgress());
        QCOMPARE(view.headerFigures(), QStringLiteral("48 % · 1 de 3 descargados"));
        QCOMPARE(view.headerTasks()->rows().at(1).sizeText, QStringLiteral("45 MB de 100 MB"));
        QCOMPARE(view.barProblem(), QStringLiteral("1 con error"));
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
                 [&] { view.forceTask(paused->id); }, [&] { view.forceSeries(f.anime.slug); }}) {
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
        g.manager->removeAll({second->id});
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
        QCOMPARE(notify_name("speedHistory"), QByteArray("speedChanged"));
        QCOMPARE(notify_name("nativeSpeedText"), QByteArray("speedChanged"));
        QCOMPARE(notify_name("jdSpeedText"), QByteArray("speedChanged"));
        QCOMPARE(notify_name("jdActive"), QByteArray("jdActiveChanged"));
        QCOMPARE(notify_name("barProgress"), QByteArray("barChanged"));
        QCOMPARE(notify_name("canPauseAll"), QByteArray("controlsChanged"));

        QVERIFY(view.speedHistory().readings().isEmpty());
        QVERIFY(!view.jdActive());

        QSignalSpy speed_spy(&view, &app::DownloadsView::speedChanged);
        QSignalSpy total_spy(&view, &app::DownloadsView::totalChanged);
        QSignalSpy summary_spy(&view, &app::DownloadsView::jdActiveChanged);
        QSignalSpy bar_spy(&view, &app::DownloadsView::barChanged);
        QSignalSpy header_spy(&view, &app::DownloadsView::headerChanged);

        view.recordSpeed({.at = 1000, .total = 3'500'000, .native = 1'500'000});
        QCOMPARE(speed_spy.size(), 1);
        QCOMPARE(total_spy.size(), 0);
        QCOMPARE(summary_spy.size(), 1);
        QVERIFY(view.jdActive());
        QCOMPARE(view.speedHistory().readings().last(),
                 (app::SpeedReading{.at = 1000, .total = 3'500'000, .native = 1'500'000}));
        QCOMPARE(view.speedText(), QStringLiteral("3,5 MB/s"));
        QCOMPARE(view.nativeSpeedText(), QStringLiteral("1,5 MB/s"));
        QCOMPARE(view.jdSpeedText(), QStringLiteral("2,0 MB/s"));

        // Even if native exceeds total on an out-of-sync sample, JD speed clamps at 0 KB/s
        // and jdActive clears immediately.
        view.recordSpeed({.at = 3000, .total = 1'000'000, .native = 2'500'000});
        QCOMPARE(speed_spy.size(), 2);
        QCOMPARE(total_spy.size(), 0);
        QCOMPARE(summary_spy.size(), 2);
        QCOMPARE(view.jdSpeedText(), QStringLiteral("0 KB/s"));
        QVERIFY(!view.jdActive());
        // The speed says nothing to the bar's other parts nor the header.
        QCOMPARE(bar_spy.size(), 0);
        QCOMPARE(header_spy.size(), 0);
    }

    // The history rises from nothing with a transfer, says what the page says, and is not looked at
    // any more once nothing downloads.
    void theSpeedIsReadOnlyWhileSomethingDownloads() {
        using animehub::testing::FakeTransferEngine;
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        const auto slug = animehub::testing::kFrieren;
        f.server->json("/api/file/ep1/info", R"({"name":"ep1.mp4","size":65536})");
        f.server->route(
            "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .body = animehub::testing::resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/ep1")}})};
            });
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 65536;
            entry.completedBytes = 1024;
            entry.bytesPerSecond = 3'000'000;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            QVERIFY(view.speedHistory().readings().isEmpty());
            const auto id = f.manager->enqueue(slug, 1, animehub::testing::titleOf(slug),
                                               downloads::TaskOrigin::Manual);
            QVERIFY(id);
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), QStringLiteral("3,0 MB/s"), 20'000);
            const auto rising = view.speedHistory().readings();
            QCOMPARE(rising.size(), 2);
            QCOMPARE(rising.first().total, 0);
            QVERIFY(rising.last().at - rising.first().at >= SpeedHistory::kInterval.count());
            QCOMPARE(rising.last().native, 3'000'000);
            QCOMPARE(view.barSpeedText(), view.totalSpeedText());
            QVERIFY(view.headerFigures().contains(view.totalSpeedText()));

            f.manager->pause(*id);
            const auto still = [&view] {
                const auto& all = view.speedHistory().readings();
                return all.size() > 3 && all.last().total == 0 && all.at(all.size() - 2).total == 0;
            };
            QTRY_VERIFY_WITH_TIMEOUT(still(), 20'000);
            const auto stopped = view.speedHistory();
            QTest::qWait(SpeedHistory::kInterval + std::chrono::milliseconds(500));
            QCOMPARE(view.speedHistory(), stopped);
        }
        f.cleanup();
    }

    // While something goes on the last speed stays until there is a new one, in every place, and
    // never for long: an episode after another, the same one after a pause. What stops says none at
    // once.
    void theLastSpeedStaysUntilThereIsANewOne() {
        using animehub::testing::FakeTransferEngine;
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        f.maxConcurrent = 1;
        const auto frieren = animehub::testing::kFrieren;
        const auto bebop = animehub::testing::kBebop;
        for (const auto& slug : {frieren, bebop}) {
            f.server->route(
                "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
                [](const HttpTestServer::Request&) {
                    return HttpTestServer::Response{
                        .body = animehub::testing::resolution(
                            {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/e")}})};
                });
        }
        f.server->json("/api/file/e/info", R"({"name":"e.mp4","size":40000})");
        qint64 speed = 3'000'000; // of what begins
        f.makeManager(true, [&speed](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 40'000;
            entry.completedBytes = 5'000;
            entry.bytesPerSecond = speed;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            const auto none = QStringLiteral("0 KB/s");
            const auto three = QStringLiteral("3,0 MB/s");
            for (const auto& [slug, number] :
                 {std::pair{frieren, 1}, {frieren, 2}, {bebop, 1}, {bebop, 2}}) {
                QVERIFY(f.manager->enqueue(slug, number, animehub::testing::titleOf(slug),
                                           downloads::TaskOrigin::Manual));
            }
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), three, 20'000);

            // Whether every place says the same for as long as something goes.
            QStringList wrong;
            const auto look = [&] {
                if (view.barMode() != app::DownloadsView::Mode::Active) {
                    return;
                }
                const auto& lead = view.current()->rows().first();
                for (const auto& said :
                     {view.totalSpeedText(), view.barSpeedText(), lead.runningSpeedText}) {
                    if (said != three || !view.headerFigures().contains(said)) {
                        wrong.append(lead.summary + QStringLiteral(": ") + said +
                                     QStringLiteral(" | ") + view.headerFigures());
                    }
                }
            };
            connect(&view, &app::DownloadsView::barChanged, this, look);
            connect(&view, &app::DownloadsView::speedChanged, this, look, Qt::QueuedConnection);
            const auto gid = [&f] { return f.engine->activeGids().value(0); };
            const auto next = [&](int started) {
                f.engine->complete(gid(), QByteArray(40'000, 'v'));
                QTRY_COMPARE_WITH_TIMEOUT(f.engine->addCount(), started, 20'000);
            };
            speed = 0;
            next(2); // the next episode
            QTest::qWait(1'500);
            QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
            QCOMPARE(view.totalSpeedText(), three);
            // A new one takes its place as soon as it comes.
            f.engine->setProgress(gid(), 6'000, 40'000, 3'100'000);
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), QStringLiteral("3,1 MB/s"), 1'500);
            f.engine->setProgress(gid(), 7'000, 40'000, 3'000'000);
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), three, 5'000);

            wrong.clear();
            next(3); // another series
            QTest::qWait(500);
            QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
            QCOMPARE(view.current()->rows().first().slug, bebop);

            // Nothing new for long: there is none. Measured from the last one that was real.
            f.engine->setProgress(gid(), 6'000, 40'000, 3'000'000);
            QTest::qWait(2'500); // one of its looks
            f.engine->setProgress(gid(), 6'000, 40'000, 0);
            QElapsedTimer since;
            since.start();
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), none, 10'000);
            QVERIFY2(since.elapsed() >= 2'000 && since.elapsed() < 5'000,
                     qPrintable(QString::number(since.elapsed())));
            QCOMPARE(view.current()->rows().first().runningSpeedText, QString());

            // Paused it says none, however short; going on, what it had. The pause does not count.
            f.engine->setProgress(gid(), 7'000, 40'000, 3'000'000);
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), three, 5'000);
            f.manager->pauseSeries(bebop);
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), none, 1'000);
            QTest::qWait(3'500);
            QCOMPARE(view.totalSpeedText(), none);
            wrong.clear();
            for (const auto& paused : f.engine->pausedGids()) {
                f.engine->setProgress(paused, 7'000, 40'000, 0);
                f.engine->pause(paused);
            }
            f.manager->resumeSeries(bebop);
            QTRY_COMPARE_WITH_TIMEOUT(view.barMode(), app::DownloadsView::Mode::Active, 5'000);
            QTest::qWait(500);
            QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
            QCOMPARE(view.totalSpeedText(), three);
        }
        f.cleanup();
    }

    // Of two episodes at once, the first to bring something says how fast it goes.
    void anyEpisodeEndsTheLastSpeed() {
        using animehub::testing::FakeTransferEngine;
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        f.maxConcurrent = 2;
        const auto slug = animehub::testing::kFrieren;
        f.server->route(
            "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .body = animehub::testing::resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/e")}})};
            });
        f.server->json("/api/file/e/info", R"({"name":"e.mp4","size":40000})");
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 40'000;
            entry.completedBytes = 5'000;
            entry.bytesPerSecond = 1'500'000;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            for (const double number : {1, 2}) {
                QVERIFY(f.manager->enqueue(slug, number, animehub::testing::titleOf(slug),
                                           downloads::TaskOrigin::Manual));
            }
            const auto both = QStringLiteral("3,0 MB/s");
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), both, 20'000);
            for (const qsizetype first : {0, 1}) {
                f.manager->pauseSeries(slug);
                QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), QStringLiteral("0 KB/s"), 1'000);
                for (const auto& gid : f.engine->pausedGids()) {
                    f.engine->setProgress(gid, 7'000, 40'000, 0);
                    f.engine->pause(gid);
                }
                f.manager->resumeSeries(slug);
                QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), both, 1'000);
                QTRY_COMPARE_WITH_TIMEOUT(f.engine->activeGids().size(), 2, 5'000);
                f.engine->setProgress(f.engine->activeGids().at(first), 8'000, 40'000, 2'000'000);
                QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), QStringLiteral("2,0 MB/s"), 1'200);
                for (const auto& gid : f.engine->activeGids()) {
                    f.engine->setProgress(gid, 9'000, 40'000, 1'500'000);
                }
                QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), both, 5'000);
            }
        }
        f.cleanup();
    }

    // A series taken from the first episode to the last, two at a time, beside another one:
    // whatever comes and goes, how far it is only goes on, and the bar, the lead and the row agree.
    void figuresGoOnAndAgreeFromTheFirstEpisodeToTheLast() {
        using animehub::testing::FakeTransferEngine;
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        constexpr qint64 kSize = 40'000;
        const auto frieren = animehub::testing::kFrieren;
        const auto bebop = animehub::testing::kBebop;
        for (const auto& slug : {frieren, bebop}) {
            f.server->route(
                "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
                [slug](const HttpTestServer::Request& request) {
                    const auto number = QJsonDocument::fromJson(request.body)
                                            .object()
                                            .value(QStringLiteral("episodeNumbers"))
                                            .toArray()
                                            .first()
                                            .toInt();
                    return HttpTestServer::Response{
                        .body = animehub::testing::resolution(
                            {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/%1%2")
                                                .arg(slug.left(3))
                                                .arg(number)}})};
                });
        }
        for (const auto& slug : {frieren, bebop}) {
            for (int number = 1; number <= 5; ++number) {
                f.server->json("/api/file/" + slug.left(3).toLatin1() + QByteArray::number(number) +
                                   "/info",
                               R"({"name":"ep.mp4","size":40000})");
            }
        }
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = kSize;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            QStringList wrong;
            double bar = 0;
            QHash<QString, double> series; // how far each was last time
            const auto look = [&] {
                if (view.barMode() != app::DownloadsView::Mode::Active) {
                    return;
                }
                if (view.barProgress() < bar) {
                    wrong.append(QStringLiteral("bar %1 -> %2").arg(bar).arg(view.barProgress()));
                }
                bar = view.barProgress();
                qint64 speed = 0;
                for (auto* section : {view.current(), view.active(), view.queue()}) {
                    for (const auto& row : section->rows()) {
                        if (row.progress < series.value(row.slug)) {
                            wrong.append(QStringLiteral("%1 %2 -> %3")
                                             .arg(row.slug)
                                             .arg(series.value(row.slug))
                                             .arg(row.progress));
                        }
                        series.insert(row.slug, row.progress);
                        speed += row.runningSpeedText.isEmpty() ? 0 : 1;
                    }
                }
                const auto& lead = view.current()->rows().first();
                if (view.headerProgress() != lead.progress) {
                    wrong.append(QStringLiteral("lead %1, row %2")
                                     .arg(view.headerProgress())
                                     .arg(lead.progress));
                }
                if (lead.progress > 0 && !lead.runningSpeedText.isEmpty() &&
                    !view.headerFigures().contains(lead.runningSpeedText)) {
                    wrong.append(view.headerFigures());
                }
                if (speed == 1 && view.active()->rows().isEmpty() &&
                    view.totalSpeedText() != lead.runningSpeedText) {
                    wrong.append(view.totalSpeedText() + QStringLiteral(" and ") +
                                 lead.runningSpeedText);
                }
                if (!view.barSpeedText().isEmpty() &&
                    view.barSpeedText() != view.totalSpeedText()) {
                    wrong.append(view.barSpeedText());
                }
            };
            connect(&view, &app::DownloadsView::barChanged, this, look);
            connect(&view, &app::DownloadsView::headerChanged, this, look);
            // These two come before the rows are whole, which is before any frame.
            connect(&view, &app::DownloadsView::speedChanged, this, look, Qt::QueuedConnection);
            connect(view.current(), &QAbstractItemModel::dataChanged, this, look,
                    Qt::QueuedConnection);

            // One series ends long before the other: the line does not lose what it did.
            QVERIFY(f.manager->enqueue(bebop, 1, animehub::testing::titleOf(bebop),
                                       downloads::TaskOrigin::Manual));
            for (int number = 1; number <= 5; ++number) {
                QVERIFY(f.manager->enqueue(frieren, number, animehub::testing::titleOf(frieren),
                                           downloads::TaskOrigin::Manual));
            }
            // An eighth of each at a time, with the page looking in between.
            const auto finished = [&view] {
                qsizetype episodes = 0;
                for (const auto& row : view.completed()->rows()) {
                    episodes += row.episodes.size();
                }
                return episodes;
            };
            QElapsedTimer guard;
            guard.start();
            while (finished() < 6 && guard.elapsed() < 60'000) {
                for (const auto& entry : f.engine->entries()) {
                    if (entry.status != downloads::ITransferEngine::Transfer::Status::Active) {
                        continue;
                    }
                    const auto next = entry.completedBytes + 5'000;
                    if (next >= kSize) {
                        f.engine->complete(entry.gid, QByteArray(kSize, 'v'));
                    } else {
                        f.engine->setProgress(entry.gid, next, kSize, 1'000'000);
                    }
                }
                QTest::qWait(70); // one of the page's rebuilds
            }
            QCOMPARE(finished(), 6);
            QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(u'\n')));
            QVERIFY2(bar > 0.9, qPrintable(QString::number(bar)));
        }
        f.cleanup();
    }

    // How long the whole series takes, with several of its episodes at once: a size that is not
    // known yet counts as the ones of its series that are, and it says that it does.
    void timeLeftIsOfTheSeries_data() {
        using State = downloads::TaskState;
        QTest::addColumn<bool>("sized");
        QTest::addColumn<State>("last"); // of the fourth episode
        QTest::addColumn<QString>("figures");
        QTest::newRow("every size known")
            << true << State::Queued
            << QStringLiteral("25 % · 3,0 MB/s · 0 de 4 descargados · 100 MB de 400 MB · "
                              "quedan 2 min");
        QTest::newRow("two without one")
            << false << State::Queued
            << QStringLiteral("25 % · 3,0 MB/s · 0 de 4 descargados · quedan aprox. 2 min");
        // The time of the others would be beside the size of all of them.
        const auto all = QStringLiteral("25 % · 3,0 MB/s · 0 de 4 descargados · 100 MB de 400 MB");
        QTest::newRow("one paused") << true << State::Paused << all;
        QTest::newRow("one with an error") << true << State::Failed << all;
    }
    void timeLeftIsOfTheSeries() {
        using animehub::testing::FakeTransferEngine;
        QFETCH(bool, sized);
        QFETCH(downloads::TaskState, last);
        QFETCH(QString, figures);
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        const auto slug = animehub::testing::kFrieren;
        for (int number = 1; number <= 4; ++number) {
            auto task =
                f.repository->create(slug, number, animehub::testing::titleOf(slug),
                                     api::Audio::Sub, downloads::TaskOrigin::Manual,
                                     f.root->filePath(QStringLiteral("Anime/f/%1").arg(number)));
            QVERIFY(task);
            task->bytesTotal = sized ? 100'000'000 : 0;
            task->state = number == 4 ? last : downloads::TaskState::Queued;
            QVERIFY(f.repository->save(*task));
        }
        f.server->route(
            "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .body = animehub::testing::resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/e")}})};
            });
        f.server->json("/api/file/e/info", R"({"name":"e.mp4","size":100000000})");
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 100'000'000;
            entry.completedBytes = 50'000'000;
            entry.bytesPerSecond = 1'500'000;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            QTRY_COMPARE_WITH_TIMEOUT(view.headerFigures(), figures, 20'000);
            QCOMPARE(
                view.barText(),
                QStringLiteral("Descargando %1 · Ep. 1 y 2").arg(animehub::testing::titleOf(slug)));
            QCOMPARE(view.barPercent(), QStringLiteral("25 %"));
            QCOMPARE(view.totalSpeedText(), QStringLiteral("3,0 MB/s"));
            QCOMPARE(view.barSpeedText(), view.totalSpeedText());
            // One stops: what the total and the series say goes with it, both at once.
            f.manager->pauseSeries(slug);
            QTRY_COMPARE(view.totalSpeedText(), QStringLiteral("0 KB/s"));
            QCOMPARE(view.barSpeedText(), QString());
        }
        f.cleanup();
    }

    // Without connection what transfers says so, once nothing has arrived for a while and the
    // answer is that there is none, whatever the average of what did arrive still says; and it goes
    // back to its own words with the first byte.
    void whatTransfersSaysThatThereIsNoConnection() {
        using animehub::testing::FakeTransferEngine;
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        const auto slug = animehub::testing::kFrieren;
        f.server->json("/api/file/ep1/info", R"({"name":"ep1.mp4","size":100000})");
        f.server->route(
            "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .body = animehub::testing::resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/ep1")}})};
            });
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 100'000;
            entry.completedBytes = 40'000;
            entry.bytesPerSecond = 1'000'000; // the engine's average outlives the last byte
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            bool online = true;
            bool answers = true;
            int asked = 0;
            QElapsedTimer since;
            qint64 apart = 0; // of the last two times
            std::function<void(bool)> unanswered;
            view.setConnectionProbe(
                [&](const std::function<void(bool)>& answer) {
                    ++asked;
                    apart = since.isValid() ? since.restart() : (since.start(), 0);
                    if (answers) {
                        answer(online);
                    } else {
                        unanswered = answer;
                    }
                },
                {.quiet = std::chrono::milliseconds(80),
                 .again = std::chrono::milliseconds(800),
                 .soon = std::chrono::minutes(1)});
            QVERIFY(f.manager->enqueue(slug, 1, animehub::testing::titleOf(slug),
                                       downloads::TaskOrigin::Manual));
            const auto downloading =
                QStringLiteral("Descargando %1 · Ep. 1").arg(animehub::testing::titleOf(slug));
            // A server that sends nothing is not the connection.
            QTRY_VERIFY_WITH_TIMEOUT(asked >= 2, 20'000);
            QCOMPARE(view.barText(), downloading);
            QVERIFY(!view.disconnected());
            QCOMPARE(view.barSpeedText(), QStringLiteral("1,0 MB/s"));

            // A byte before the answer does not make it be asked again at once.
            answers = false;
            int last = asked;
            QTRY_COMPARE_WITH_TIMEOUT(asked, last + 1, 20'000);
            f.engine->setProgress(f.engine->activeGids().first(), 40'100, 100'000, 1'000'000);
            QTRY_COMPARE_WITH_TIMEOUT(asked, last + 2, 20'000);
            QVERIFY2(apart >= 750, qPrintable(QString::number(apart)));
            answers = true;

            // Stopped, there is nothing to ask for.
            f.manager->pauseSeries(slug);
            QTRY_VERIFY(view.barPaused());
            last = asked;
            QTest::qWait(1'000);
            QCOMPARE(asked, last);

            online = false;
            f.manager->resumeSeries(slug);
            const auto said = QStringLiteral("Sin conexión · se reanuda al volver");
            QTRY_COMPARE_WITH_TIMEOUT(view.barText(), said, 20'000);
            // What starts again right after has none either, and nobody has to ask.
            last = asked;
            f.manager->pauseSeries(slug);
            QTRY_VERIFY(view.barPaused());
            f.manager->resumeSeries(slug);
            QTRY_COMPARE_WITH_TIMEOUT(view.barText(), said, 20'000);
            QCOMPARE(asked, last);
            QVERIFY(view.disconnected());
            QCOMPARE(view.barTail(), QString());
            QCOMPARE(view.barPercent(), QStringLiteral("40 %")); // where it stopped
            const auto lead = view.current()->rows().first();
            QCOMPARE(lead.summary, QString());
            QCOMPARE(lead.problemText, said);
            QCOMPARE(lead.problems.first().action, QString());
            QCOMPARE(lead.episodes.first().stateText, QStringLiteral("Sin conexión"));
            // Nothing goes, in any of the places, nor is there a time for it.
            QCOMPARE(view.totalSpeedText(), QStringLiteral("0 KB/s"));
            QCOMPARE(view.barSpeedText(), QString());
            QCOMPARE(lead.runningSpeedText, QString());
            QCOMPARE(lead.episodes.first().speedText, QStringLiteral("—"));
            QCOMPARE(lead.episodes.first().etaText, QString());
            QCOMPARE(view.headerFigures(), QStringLiteral("40 % · 40 KB de 100 KB"));

            answers = false; // it is the byte that says it is back
            const auto gid = f.engine->activeGids().first();
            f.engine->setProgress(gid, 50'000, 100'000, 1'000'000);
            QTRY_COMPARE_WITH_TIMEOUT(view.barText(), downloading, 20'000);
            QVERIFY(!view.disconnected());
            QCOMPARE(view.current()->rows().first().summary, QStringLiteral("Descargando ep. 1"));
            QCOMPARE(view.barSpeedText(), QStringLiteral("1,0 MB/s"));

            // The server is asked then, and more bytes do not make its answer old: it was the
            // connection, and the next cut is said as soon as the first one.
            f.engine->setProgress(gid, 60'000, 100'000, 1'000'000);
            QTRY_COMPARE(f.manager->tasks().first().bytesDone, 60'000);
            answers = true;
            unanswered(true);
            QTRY_COMPARE_WITH_TIMEOUT(view.barText(), said, 20'000);

            // With another in line, both are in the words.
            f.maxConcurrent = 1;
            QVERIFY(f.manager->enqueue(slug, 2, animehub::testing::titleOf(slug),
                                       downloads::TaskOrigin::Manual));
            QTRY_COMPARE(view.current()->rows().first().summary,
                         QStringLiteral("Ep. 1 · 1 en cola"));
            QCOMPARE(view.current()->rows().first().problemText, said);
        }
        f.cleanup();
    }

    // The server is asked about the connection when it says something, and never often.
    void theServerIsAskedLittle() {
        const auto every = [](double period) {
            return [period](double second) { return std::fmod(second + 1e-6, period) < 0.1; };
        };
        const auto always = [](bool is) { return [is](double) { return is; }; };

        // What downloads as usual asks nothing.
        QCOMPARE(hourOf(every(0.7), always(true)).asked, QList<double>());
        QCOMPARE(hourOf(every(2.9), always(false)).asked, QList<double>());

        // A silence, once; whatever comes in the minute after the answer is the same one.
        const auto silent = hourOf(always(false), always(true));
        QCOMPARE(silent.asked.first(2), (QList<double>{3, 68}));
        const auto halting = hourOf(every(3.6), always(true));
        const auto unheard =
            hourOf(every(3.6), [](double) -> std::optional<bool> { return std::nullopt; });
        for (const auto& hour : {halting, unheard}) {
            for (qsizetype index = 1; index < hour.asked.size(); ++index) {
                QVERIFY(hour.asked[index] - hour.asked[index - 1] >= 60);
            }
            QVERIFY(hour.cut.isEmpty());
        }

        // Without a connection, soon for a minute and then once in a while.
        const auto gone = hourOf(always(false), always(false));
        QCOMPARE(gone.asked.first(7), (QList<double>{3, 18, 33, 48, 63, 128, 193}));

        // The server is down and what downloads gets its bytes in fits: it is not the connection,
        // as the question with bytes coming tells.
        const auto down = hourOf(every(3.6), always(false));
        QCOMPARE(down.asked, (QList<double>{3, 3.6}));
        QCOMPARE(down.cut, QList<double>{3});

        // A second cut is told as soon as the first one.
        const auto twice = [](double second) {
            return second <= 100 || (second > 140 && second <= 400);
        };
        QCOMPARE(hourOf(twice, [&twice](double second) { return twice(second); }).cut,
                 (QList<double>{103, 403}));
        // Also when the transfer took its time to go on after the first one.
        const auto slow = [](double second) {
            return second <= 10 || (second > 100 && second <= 105);
        };
        QCOMPARE(hourOf(slow, [](double second) { return second > 20 && second <= 105; }).cut,
                 (QList<double>{13, 108}));

        for (const auto& hour : {silent, halting, gone, down}) {
            QVERIFY(mostInAnHour(hour.asked) <= 60);
        }
        // Whatever comes and goes, and however late it answers.
        QRandomGenerator random(20);
        for (int round = 0; round < 40; ++round) {
            const double period = 3.1 + random.bounded(60.0);
            const double share = random.bounded(1.0);
            const double answers = 1 + random.bounded(600.0);
            const auto asked =
                hourOf([&](double second) { return std::fmod(second, period) < period * share; },
                       [&](double second) { return std::fmod(second, answers) < answers / 2; }, 4,
                       round % 2 * random.bounded(20.0))
                    .asked;
            QVERIFY2(mostInAnHour(asked) <= 60,
                     qPrintable(QStringLiteral("%1 %2 %3").arg(period).arg(share).arg(answers)));
        }
    }

    // The two promises, in hours of cuts of every length: «Sin conexión» is said three seconds into
    // a cut, or a minute and a half after that when twenty questions were asked in the hour before,
    // and it goes with the first byte, or in a minute and a half without one; and nobody asks more
    // than sixty times.
    void aCutIsSaidAndGoesInTime() {
        struct Cut {
            double begin;
            double end;
            double bytes; // the transfer may take its time to go on
        };
        constexpr double kStep = 0.1;
        QRandomGenerator random(29);
        const auto between = [&random](double least, double most) {
            return least * std::pow(most / least, random.generateDouble()); // of every size
        };
        int soon = 0;
        int spent = 0;
        for (int round = 0; round < 60; ++round) {
            const double calm = between(20, 1200);
            const double late = round % 3 == 0 ? 0 : between(0.1, 4);
            QList<Cut> cuts;
            for (double at = between(5, calm); at < 7200;) {
                const double end = at + between(1, 900);
                cuts.append({at, end, end + (round % 2 == 0 ? 0 : between(0.1, 300))});
                at = cuts.last().bytes + between(5, calm);
            }
            const auto in = [&cuts](double second, double Cut::* end) {
                return std::ranges::any_of(
                    cuts, [&](const Cut& cut) { return second > cut.begin && second < cut.*end; });
            };
            const auto hour =
                hourOf([&](double second) { return !in(second, &Cut::bytes); },
                       [&](double second) { return !in(second, &Cut::end); }, 2, late);
            QVERIFY(mostInAnHour(hour.asked) <= 60);
            const auto first_after = [](const QList<double>& times, double second) {
                const auto it = std::ranges::lower_bound(times, second);
                return it == times.end() ? std::numeric_limits<double>::infinity() : *it;
            };
            for (const auto& cut : cuts) {
                const auto asked_before = std::ranges::count_if(hour.asked, [&](double second) {
                    return second > cut.begin + 3 - 3600 && second < cut.begin + 3;
                });
                double wait = asked_before < 20 ? 3 : 93;
                // One that was over before it was asked, or answered: another one right after is
                // said when it is asked again.
                for (const auto second : hour.held) {
                    if (second < cut.begin) {
                        wait = std::max(wait, second + late + 65 - cut.begin);
                    }
                }
                const double most = wait + late + 3 * kStep;
                const auto why = [&] {
                    return QStringLiteral("round %1: %2 to %3, bytes at %4, %5 asked, late %6")
                        .arg(round)
                        .arg(cut.begin)
                        .arg(cut.end)
                        .arg(cut.bytes)
                        .arg(asked_before)
                        .arg(late);
                };
                const double said = first_after(hour.cut, cut.begin);
                if (cut.begin + most < std::min(cut.end, 7200.0)) {
                    ++(asked_before < 20 ? soon : spent);
                    QVERIFY2(said <= cut.begin + most, qPrintable(why()));
                }
                if (said < cut.end) {
                    const double gone = first_after(hour.back, cut.end - kStep);
                    QVERIFY2(gone <= std::min(cut.bytes, cut.end + 90 + late) + 3 * kStep ||
                                 cut.bytes > 7100,
                             qPrintable(why()));
                }
            }
        }
        QVERIFY(soon > 200);
        QVERIFY(spent > 20);
    }

    // JDownloader is only asked how far it is every few seconds: until then its silence says
    // nothing, and nobody asks about the connection.
    void whatJdownloaderBringsIsNotAskedAboutBeforeItTells() {
        Fixture f;
        QVERIFY(f.open());
        auto task = f.add(1, downloads::TaskState::Downloading,
                          downloads::DownloadEngine::JDownloaderLocal);
        QVERIFY(task);
        task->engineSubmission = QStringLiteral("intent");
        task->enginePhase = QStringLiteral("transferring");
        task->engineJobId = 42;
        task->bytesDone = 40'000'000;
        task->bytesTotal = 100'000'000;
        QVERIFY(f.queue->save(*task));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        int asked = 0;
        view.setConnectionProbe([&asked](const std::function<void(bool)>&) { ++asked; },
                                {.quiet = std::chrono::milliseconds(20)});
        f.settings->setMaxConcurrent(f.settings->maxConcurrent() + 1); // looked at again
        QTRY_COMPARE(view.maxConcurrent(), f.settings->maxConcurrent());
        QCOMPARE(view.barMode(), app::DownloadsView::Mode::Active);
        QTest::qWait(300);
        QCOMPARE(asked, 0);
    }

    // What is taken out takes its speed with it, everywhere and at once, whether the others of its
    // series go on or not; and what is left says a size and a time of the same episodes, none of
    // them paused.
    void whatIsTakenOutTakesItsSpeedWithIt() {
        using animehub::testing::FakeTransferEngine;
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        f.maxConcurrent = 3;
        const auto frieren = animehub::testing::kFrieren;
        const auto bebop = animehub::testing::kBebop;
        const auto dandadan = animehub::testing::kDandadan;
        QHash<QString, qint64> ids;
        const auto add = [&f, &ids](const QString& slug, int number, downloads::TaskState state) {
            auto task = f.repository->create(
                slug, number, animehub::testing::titleOf(slug), api::Audio::Sub,
                downloads::TaskOrigin::Manual,
                f.root->filePath(QStringLiteral("Anime/%1/%2").arg(slug).arg(number)));
            QVERIFY(task);
            task->state = state;
            task->bytesTotal = 100'000'000;
            QVERIFY(f.repository->save(*task));
            ids.insert(slug + QString::number(number), task->id);
        };
        add(frieren, 1, downloads::TaskState::Queued);
        add(frieren, 2, downloads::TaskState::Queued);
        add(bebop, 1, downloads::TaskState::Queued);
        add(bebop, 2, downloads::TaskState::Paused);
        add(dandadan, 1, downloads::TaskState::Paused);
        for (const auto& slug : {frieren, bebop}) {
            f.server->route(
                "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
                [](const HttpTestServer::Request&) {
                    return HttpTestServer::Response{
                        .body = animehub::testing::resolution(
                            {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/e")}})};
                });
        }
        f.server->json("/api/file/e/info", R"({"name":"e.mp4","size":100000000})");
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 100'000'000;
            entry.completedBytes = 40'000'000;
            entry.bytesPerSecond = 1'000'000;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), QStringLiteral("3,0 MB/s"), 20'000);
            // Three of 60 MB each; the two paused are not on their way.
            QTRY_COMPARE(view.lineLeftText(), QStringLiteral("Quedan en total 180 MB · 1 min"));

            // What each place said the first time the page no longer had it.
            QString total;
            QString foot;
            QString row;
            const auto rows = [&view](const QString& slug) {
                for (auto* section : {view.current(), view.active(), view.queue()}) {
                    for (const auto& series : section->rows()) {
                        if (series.slug == slug) {
                            return std::optional(series);
                        }
                    }
                }
                return std::optional<app::DownloadSeriesRow>();
            };
            const auto take = [&](const QString& slug, int number) {
                const auto had = rows(slug)->episodes.size();
                total.clear();
                const auto look = connect(&view, &app::DownloadsView::barChanged, this, [&] {
                    const auto now = rows(slug);
                    if (total.isEmpty() && (!now || now->episodes.size() < had)) {
                        total = view.totalSpeedText();
                        foot = view.barSpeedText();
                        row = now ? now->runningSpeedText : QString();
                    }
                });
                view.cancel(ids.value(slug + QString::number(number)));
                QTRY_VERIFY(!total.isEmpty());
                disconnect(look);
            };
            take(frieren, 1); // the other one goes on
            QCOMPARE(total, QStringLiteral("2,0 MB/s"));
            QCOMPARE(foot, total);
            QCOMPARE(row, QStringLiteral("1,0 MB/s"));
            QCOMPARE(view.lineLeftText(), QStringLiteral("Quedan en total 120 MB · 1 min"));
            take(bebop, 1); // nothing else of it was going
            QCOMPARE(total, QStringLiteral("1,0 MB/s"));
            QCOMPARE(foot, total);
            // One series goes: its own figures say it.
            QCOMPARE(view.lineLeftText(), QString());
            take(frieren, 2);
            QCOMPARE(total, QStringLiteral("0 KB/s"));
            QCOMPARE(foot, QString());
            QCOMPARE(view.lineLeftText(), QString()); // two series, both paused
        }
        f.cleanup();
    }

    // What has just finished is said for a moment before the bar goes, and from then on goes before
    // what the library is missing.
    void theBarSaysWhatHasJustFinished() {
        using animehub::testing::FakeTransferEngine;
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        const auto slug = animehub::testing::kFrieren;
        const auto title = animehub::testing::titleOf(slug);
        f.server->json("/api/file/ep/info", R"({"name":"ep.mp4","size":100000})");
        f.server->route(
            "POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .body = animehub::testing::resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/ep")}})};
            });
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 100'000;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            QVERIFY(!view.finishedSome());
            // Taken out with all of it here, it has not finished: the bar goes without saying so.
            QVERIFY(f.manager->enqueue(slug, 9, title, downloads::TaskOrigin::Manual));
            QTRY_COMPARE_WITH_TIMEOUT(f.engine->activeGids().size(), 1, 20'000);
            f.engine->setProgress(f.engine->activeGids().first(), 100'000, 100'000, 0);
            QTRY_COMPARE_WITH_TIMEOUT(view.barProgress(), 1.0, 20'000);
            QVERIFY(view.barVisible());
            view.cancelSeries(slug);
            QTRY_VERIFY(!view.barVisible());
            QCOMPARE(view.barProgress(), 1.0);
            QVERIFY(!view.barDone() && !view.finishedSome());

            for (const int number : {1, 2}) {
                QVERIFY(f.manager->enqueue(slug, number, title, downloads::TaskOrigin::Manual));
            }
            QTRY_COMPARE_WITH_TIMEOUT(f.engine->activeGids().size(), 2, 20'000);
            for (const auto& gid : f.engine->activeGids()) {
                f.engine->complete(gid, QByteArray(100'000, 'v'));
            }
            QTRY_COMPARE_WITH_TIMEOUT(view.barState(), QStringLiteral("done"), 20'000);
            QCOMPARE(view.barText(), title + QStringLiteral(" · Ep. 1 y 2 descargados"));
            QCOMPARE(view.barProgress(), 1.0);
            QVERIFY(view.barVisible() && view.barDone() && view.finishedSome());
            QCOMPARE(view.headerMode(), app::DownloadsView::Mode::Idle);
            QTRY_VERIFY_WITH_TIMEOUT(!view.barVisible(), 12'000);
            QCOMPARE(view.barText(), title + QStringLiteral(" · Ep. 1 y 2 descargados"));
            QVERIFY(view.barDone()); // on its way out it still says so

            // What comes next starts from nothing, and says only its own end.
            QVERIFY(f.manager->enqueue(slug, 3, title, downloads::TaskOrigin::Manual));
            QTRY_COMPARE_WITH_TIMEOUT(f.engine->activeGids().size(), 1, 20'000);
            QTRY_VERIFY(view.barVisible() && !view.barDone());
            f.engine->complete(f.engine->activeGids().first(), QByteArray(100'000, 'v'));
            QTRY_COMPARE_WITH_TIMEOUT(view.barText(), title + QStringLiteral(" · Ep. 3 descargado"),
                                      20'000);
        }
        f.cleanup();
    }

    // With several series in line, what is left of all of it: known bytes, never a size for what
    // has none, and no time while part of it cannot be told.
    void whatIsLeftOfTheWholeLine() {
        using State = downloads::TaskState;
        Fixture f;
        QVERIFY(f.open());
        const auto add = [&f](const char* slug, double number, qint64 done, qint64 total,
                              State state = State::Queued) {
            const auto name = QString::fromLatin1(slug);
            auto task = f.addFor(name, name.toUpper(), number, state);
            task->bytesDone = done;
            task->bytesTotal = total;
            QVERIFY(f.queue->save(*task));
        };
        const auto left = [&f] {
            f.reloadManager();
            return app::DownloadsView(*f.manager, *f.library, *f.player, *f.settings)
                .lineLeftText();
        };
        add("a", 1, 100'000'000, 400'000'000);
        QCOMPARE(left(), QString()); // one series: its own figures say it
        add("b", 1, 0, 0);
        QCOMPARE(left(), QStringLiteral("Quedan en total 300 MB y 1 ep. de tamaño desconocido"));
        add("b", 2, 0, 500'000'000);
        QCOMPARE(left(), QStringLiteral("Quedan en total 800 MB y 1 ep. de tamaño desconocido"));
        // What is paused waits for the person, and does not count.
        add("b", 3, 0, 700'000'000, State::Paused);
        add("c", 1, 0, 900'000'000, State::Paused);
        QCOMPARE(left(), QStringLiteral("Quedan en total 800 MB y 1 ep. de tamaño desconocido"));
        {
            f.reloadManager(true);
            app::DownloadsView held(*f.manager, *f.library, *f.player, *f.settings);
            QVERIFY(!held.lineLeftText().isEmpty());
            held.pauseQueue(); // nor does what the queue holds
            QTRY_COMPARE(held.lineLeftText(), QString());
            QCOMPARE(held.queue()->rows().size(), 2);
        }
        // The schedule holds it until an hour that is known: it goes then, and nobody can tell how
        // long it takes.
        {
            QDateTime now(QDate(2026, 12, 28), QTime(14, 30), QTimeZone::LocalTime);
            f.schedule = {.mode = downloads::ScheduleMode::Window};
            f.nowLocal = [&now] { return now; };
            QCOMPARE(left(),
                     QStringLiteral("Quedan en total 800 MB y 1 ep. de tamaño desconocido"));
            f.schedule.daysMask = 0; // an hour that never comes
            QCOMPARE(left(), QString());
            f.schedule = {};
            f.nowLocal = {};
        }
        // What JDownloader has goes on whatever the queue does.
        for (const auto& slug : {QStringLiteral("d"), QStringLiteral("e")}) {
            auto task = f.addFor(slug, slug.toUpper(), 1, State::Waiting,
                                 downloads::DownloadEngine::JDownloaderLocal);
            task->engineSubmission = QStringLiteral("intent");
            task->enginePhase = QStringLiteral("transferring");
            task->engineJobId = 42;
            task->issue = downloads::TaskIssue::Engine;
            task->bytesTotal = 50'000'000;
            QVERIFY(f.queue->save(*task));
        }
        {
            f.reloadManager(false, false);
            const app::DownloadsView held(*f.manager, *f.library, *f.player, *f.settings);
            QVERIFY(!held.queueRunning());
            QCOMPARE(held.lineLeftText(), QStringLiteral("Quedan en total 100 MB"));
        }

        Fixture unknown;
        QVERIFY(unknown.open());
        for (const auto& slug : {QStringLiteral("a"), QStringLiteral("b")}) {
            QVERIFY(unknown.addFor(slug, slug.toUpper(), 1, State::Queued));
        }
        unknown.reloadManager();
        const app::DownloadsView view(*unknown.manager, *unknown.library, *unknown.player,
                                      *unknown.settings);
        QCOMPARE(view.lineLeftText(), QString());
    }

    // How much is left is of all that goes by itself, an hour or a limit included; the time, only
    // when nothing of it waits for one. Two of Frieren download 50 of their 100 MB each, at
    // 3 MB/s, and there is one more of each of the others.
    void theTimeIsOnlyOfWhatGoesNow_data() {
        using State = downloads::TaskState;
        using downloads::DownloadEngine;
        using downloads::ScheduleMode;
        const auto day = [](int hour, int minute) {
            return QDateTime(QDate(2026, 12, 28), QTime(hour, minute), QTimeZone::LocalTime);
        };
        const downloads::DownloadSchedule nights{.mode = ScheduleMode::Window};
        QTest::addColumn<QList<downloads::Task>>("others");
        QTest::addColumn<downloads::DownloadSchedule>("schedule");
        QTest::addColumn<QDateTime>("now");
        QTest::addColumn<QString>("line");
        QTest::addColumn<bool>("timed"); // the series and its episodes
        const auto all = QStringLiteral("Quedan en total 200 MB");
        const auto timed = QStringLiteral("Quedan en total 200 MB · 2 min");
        QTest::newRow("its turn") << QList{downloads::Task{}} << downloads::DownloadSchedule{}
                                  << day(12, 0) << timed << true;
        QTest::newRow("a limit that ends in five hours")
            << QList{downloads::Task{.state = State::Waiting,
                                     .issue = downloads::TaskIssue::Quota,
                                     .retryAt = QDateTime::currentDateTimeUtc().addSecs(5 * 3600)}}
            << downloads::DownloadSchedule{} << day(12, 0) << all << true;
        QTest::newRow("in its hours, for long")
            << QList{downloads::Task{}} << nights << day(2, 0) << timed << true;
        QTest::newRow("in its hours, to end in twenty seconds")
            << QList{downloads::Task{}} << nights << day(6, 59).addSecs(40) << all << false;
        // «Descargar ahora» before a window of one minute, which the whole line outlives or not.
        const downloads::DownloadSchedule minute{
            .mode = ScheduleMode::Window, .startMinute = 15 * 60, .endMinute = 15 * 60 + 1};
        QTest::newRow("before its hours, to end after them")
            << QList{downloads::Task{}} << minute << day(14, 59).addSecs(58) << all << true;
        QTest::newRow("before its hours, to end within them")
            << QList{downloads::Task{}} << minute << day(14, 59).addSecs(50) << timed << true;
        const downloads::Task waits{.state = State::Downloading,
                                    .engine = DownloadEngine::JDownloaderLocal,
                                    .engineJobId = 42,
                                    .engineSubmission = QStringLiteral("intent")};
        QTest::newRow("JDownloader waits for something of its own")
            << QList{waits} << downloads::DownloadSchedule{} << day(12, 0) << all << true;
        auto moves = waits;
        moves.engineJobId = 43;
        QTest::newRow("JDownloader moves another one meanwhile")
            << QList{waits, moves} << downloads::DownloadSchedule{} << day(12, 0)
            << QStringLiteral("Quedan en total 300 MB · 2 min") << true;
    }
    void theTimeIsOnlyOfWhatGoesNow() {
        using animehub::testing::FakeTransferEngine;
        QFETCH(QList<downloads::Task>, others);
        QFETCH(QString, line);
        QFETCH(bool, timed);
        animehub::testing::FakeDownloadFixture f;
        f.init(false);
        QFETCH(downloads::DownloadSchedule, schedule);
        f.schedule = schedule;
        QFETCH(QDateTime, now);
        f.nowLocal = [&now] { return now; };
        const auto add = [&f](const QString& slug, double number, const downloads::Task& like) {
            auto task = f.repository->create(
                slug, number, animehub::testing::titleOf(slug), api::Audio::Sub,
                downloads::TaskOrigin::Manual,
                f.root->filePath(QStringLiteral("Anime/%1/%2").arg(slug).arg(number)));
            QVERIFY(task);
            task->bytesTotal = 100'000'000;
            task->state = like.state;
            task->issue = like.issue;
            task->retryAt = like.retryAt;
            task->engine = like.engine;
            task->engineEndpoint = f.server->url().toString();
            task->engineSubmission = like.engineSubmission;
            task->engineJobId = like.engineJobId;
            QVERIFY(f.repository->save(*task));
        };
        const auto frieren = animehub::testing::kFrieren;
        add(frieren, 1, {});
        add(frieren, 2, {});
        const QStringList series{animehub::testing::kBebop, animehub::testing::kDandadan};
        for (qsizetype index = 0; index < others.size(); ++index) {
            add(series[index], 1, others[index]);
        }
        f.server->route(
            "POST", "/api/v1/anime/" + frieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .body = animehub::testing::resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/e")}})};
            });
        f.server->json("/api/file/e/info", R"({"name":"e.mp4","size":100000000})");
        // JDownloader moves the 43 while the 42 waits.
        f.server->route("GET", "/downloadsV2/queryLinks", [](const auto& request) {
            const QByteArray running =
                QUrl::fromPercentEncoding(request.query).contains(QStringLiteral("[43]")) ? "true"
                                                                                          : "false";
            return HttpTestServer::Response{
                .body = R"({"data":[{"uuid":9,"name":"a.mp4","bytesTotal":100000000,"running":)" +
                        running + "}]}"};
        });
        f.makeManager(true, [](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            entry.totalBytes = 100'000'000;
            entry.completedBytes = 50'000'000;
            entry.bytesPerSecond = 1'500'000;
            return std::nullopt;
        });
        library::LibraryService library(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        {
            app::DownloadsView view(*f.manager, library, player, settings);
            f.manager->setQueueRunning(true, true);
            QTRY_COMPARE_WITH_TIMEOUT(view.totalSpeedText(), QStringLiteral("3,0 MB/s"), 20'000);
            QTRY_COMPARE_WITH_TIMEOUT(view.lineLeftText(), line, 20'000);
            for (const auto& task : f.manager->tasks()) {
                if (task.handedOver()) { // as JDownloader told of it
                    QCOMPARE(task.state, downloads::TaskState::Downloading);
                    QCOMPARE(task.enginePhase, task.engineJobId == 43
                                                   ? QStringLiteral("transferring")
                                                   : QStringLiteral("waiting"));
                }
            }
            QCOMPARE(view.headerFigures(),
                     QStringLiteral("50 % · 3,0 MB/s · 0 de 2 descargados · 100 MB de 200 MB") +
                         (timed ? QStringLiteral(" · quedan 33 s") : QString()));
            QCOMPARE(view.current()->rows().first().episodes.first().etaText,
                     timed ? QStringLiteral("quedan 33 s") : QString());
        }
        f.cleanup();
    }

    // What was added goes in line even if it does not fit; how much is missing counts everything
    // in line for that disk, an episode without a size as the others.
    void whatDoesNotFitIsSaid() {
        using State = downloads::TaskState;
        constexpr qint64 kMb = 1'000'000;
        constexpr qint64 kMargin = 256LL * 1024 * 1024;
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(QDir().mkpath(f.root.filePath(QStringLiteral("Anime"))));
        qint64 room = 0;
        f.freeSpace = [&room](const QString&) { return room; };
        const auto add = [&f](const QString& slug, double number, State state, qint64 done,
                              qint64 total) {
            auto task = f.addFor(slug, slug.toUpper(), number, state);
            task->bytesDone = done;
            task->bytesTotal = total;
            task->provider = api::Provider::Pixeldrain;
            return f.queue->save(*task);
        };
        const auto a = QStringLiteral("a");
        const auto b = QStringLiteral("b");
        QVERIFY(add(b, 1, State::Queued, 0, 0));
        f.reloadManager();
        // Nothing is known of it: a disk that is full says so all the same.
        QCOMPARE(f.missingSpace(b), kMargin);
        room = -1; // one that does not say it: nothing is known, nothing is told
        QCOMPARE(f.missingSpace(b), 0);
        room = kMargin;
        QCOMPARE(f.missingSpace(b), 0);
        room = 0;
        QVERIFY(add(a, 1, State::Completed, 400 * kMb, 400 * kMb));
        QVERIFY(add(a, 2, State::Queued, 100 * kMb, 400 * kMb));
        QVERIFY(add(a, 3, State::Queued, 0, 0));
        QVERIFY(add(a, 4, State::Failed, 0, 900 * kMb));
        f.reloadManager();
        // 300 of A's second, and the ones without a size as the other three: (400 + 400 + 900) / 3.
        const qint64 needed = 300 * kMb + 2 * (1700 * kMb / 3) + kMargin;
        room = needed;
        QCOMPARE(f.missingSpace(a), 0);
        room = needed - 500 * kMb;
        QCOMPARE(f.missingSpace(a), 500 * kMb);
        QCOMPARE(f.missingSpace(b), 500 * kMb);
        QCOMPARE(f.missingSpace(QStringLiteral("other")), 0);

        // MEGA's bytes stay beside the video while it is written from them.
        auto mega = f.addFor(b, QStringLiteral("B"), 2, State::Queued);
        mega->bytesTotal = 100 * kMb;
        QVERIFY(f.queue->save(*mega));
        room = 0;
        const qint64 before = f.missingSpace(b);
        f.reloadManager();
        // B's unknown one is now as its own series': 100 instead of 566.
        QCOMPARE(f.missingSpace(b), before - 1700 * kMb / 3 + 100 * kMb + 100 * kMb + 100 * kMb);

        // What an episode taken out left behind is given back before a download goes without room.
        auto gone = f.addFor(QStringLiteral("c"), QStringLiteral("C"), 1, State::Paused);
        gone->targetPath += QStringLiteral(".mp4");
        gone->bytesDone = 3 * kMb;
        gone->bytesTotal = 10 * kMb;
        QVERIFY(f.queue->save(*gone));
        QVERIFY(QDir().mkpath(QFileInfo(gone->targetPath).absolutePath()));
        animehub::testing::FakeTransferEngine::writeBytes(
            gone->targetPath + QStringLiteral(".part"), QByteArray(3 * kMb, 'v'));
        f.reloadManager(true);
        const auto with_it = f.missingSpace(b);
        QCOMPARE(f.manager->removeAll({gone->id}).size(), 1);
        // The 7 it had left, and the 3 it had.
        QCOMPARE(f.missingSpace(b), with_it - 7 * kMb - 3 * kMb);
    }

    // The folder downloads go to was changed with a series half way: it has episodes on two disks,
    // and the one that misses the most is the one that is told.
    void everyDiskOfTheSeriesCounts() {
        constexpr qint64 kMb = 1'000'000;
        constexpr qint64 kMargin = 256LL * 1024 * 1024;
        const QTemporaryDir other(QStringLiteral("/dev/shm/animehub-XXXXXX"));
        Fixture f;
        QVERIFY(f.open());
        if (!other.isValid() ||
            QStorageInfo(other.path()).device() == QStorageInfo(f.root.path()).device()) {
            QSKIP("there is only one disk");
        }
        QHash<QString, qint64> room; // by where the disk is
        f.freeSpace = [&](const QString& folder) {
            return room.value(folder.startsWith(other.path()) ? other.path() : f.root.path());
        };
        const auto add = [&](const QString& slug, double number, const QString& directory,
                             qint64 bytes) {
            auto task = f.queue->create(
                slug, number, slug.toUpper(), api::Audio::Sub, downloads::TaskOrigin::Manual,
                QDir(directory).filePath(QStringLiteral("%1/%2").arg(slug).arg(number)));
            task->bytesTotal = bytes;
            task->provider = api::Provider::Pixeldrain;
            return f.queue->save(*task);
        };
        const auto a = QStringLiteral("a");
        const auto b = QStringLiteral("b");
        QVERIFY(add(a, 1, f.root.path(), 100 * kMb));
        QVERIFY(add(a, 2, other.path(), 300 * kMb));
        QVERIFY(add(b, 1, f.root.path(), 50 * kMb));
        f.reloadManager();
        room = {{f.root.path(), 1000 * kMb}, {other.path(), 1000 * kMb}};
        QCOMPARE(f.missingSpace(a), 0);
        room.insert(other.path(), kMargin + 100 * kMb);
        QCOMPARE(f.missingSpace(a), 200 * kMb);
        QCOMPARE(f.missingSpace(b), 0); // nothing of it goes there
        room.insert(f.root.path(), kMargin);
        QCOMPARE(f.missingSpace(a), 200 * kMb);
        QCOMPARE(f.missingSpace(b), 150 * kMb);
        room.insert(f.root.path(), 0);
        QCOMPARE(f.missingSpace(a), kMargin + 150 * kMb);
    }

    // The figure is made with what was read of the disk, away from the window's thread.
    void theRoomIsReadAwayFromTheWindow() {
        using State = downloads::TaskState;
        constexpr qint64 kMargin = 256LL * 1024 * 1024;
        const auto a = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open());
        std::atomic<int> looks = 0;
        std::atomic<bool> in_window = false;
        std::atomic<bool> answers = true;
        QSemaphore disk;
        f.freeSpace = [&, window = QThread::currentThread()](const QString&) -> qint64 {
            ++looks;
            in_window = in_window || QThread::currentThread() == window;
            if (!answers) {
                disk.acquire();
            }
            return 0;
        };
        QVERIFY(f.addFor(a, QStringLiteral("A"), 1, State::Queued));
        f.reloadManager();
        QCOMPARE(f.manager->missingSpace(a), 0); // nobody has looked
        QCOMPARE(looks, 0);
        QCOMPARE(f.missingSpace(a), kMargin);
        QCOMPARE(f.manager->missingSpace(a), kMargin);
        QCOMPARE(looks, 1);
        QVERIFY(!in_window);

        // A disk that does not answer keeps nobody waiting, and its room is not known.
        answers = false;
        const auto answer_all = qScopeGuard([&] {
            answers = true;
            disk.release(2);
            util::pool().waitForDone();
        });
        int told = 0;
        const auto tell = [&told] { ++told; };
        QObject receiver;
        f.manager->readRoom(&receiver, tell);
        f.manager->readRoom(&receiver, tell);
        QCOMPARE(told, 0);
        QTRY_COMPARE_WITH_TIMEOUT(told, 2, 20'000);
        QCOMPARE(f.manager->missingSpace(a), 0);
        // One look at a time: the second one waited for the first.
        QCOMPARE(looks, 2);
        answers = true;
        disk.release();
        QTRY_COMPARE_WITH_TIMEOUT(looks, 3, 20'000);
        QTRY_COMPARE_WITH_TIMEOUT(f.manager->missingSpace(a), kMargin, 20'000);
        QCOMPARE(told, 2);
    }

    // What the person left for later does not go until they say so.
    void whatIsForLaterTakesNoRoom() {
        constexpr qint64 kMargin = 256LL * 1024 * 1024;
        const auto a = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open());
        f.freeSpace = [](const QString&) { return 0; };
        f.directory = f.root.filePath(QStringLiteral("Anime"));
        f.starts = false;
        f.reloadManager(true);
        QVERIFY(f.manager->enqueue(a, 1, QStringLiteral("A"), downloads::TaskOrigin::Manual));
        QVERIFY(f.manager->tasks().first().held);
        QCOMPARE(f.missingSpace(a), 0);
        f.starts = true;
        QVERIFY(f.manager->enqueue(a, 2, QStringLiteral("A"), downloads::TaskOrigin::Manual));
        QCOMPARE(f.missingSpace(a), kMargin);
    }

    // What an episode taken out left is worth what it takes on the disk, and is not taken from a
    // room nobody knows.
    void whatWasTakenOutGivesBackWhatItTakes() {
        using State = downloads::TaskState;
        constexpr qint64 kMb = 1'000'000;
        constexpr qint64 kMargin = 256LL * 1024 * 1024;
        const auto a = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open());
        qint64 room = 0;
        f.freeSpace = [&room](const QString&) { return room; };
        QVERIFY(f.addFor(a, QStringLiteral("A"), 1, State::Queued));
        const auto left = [&f](double number, const auto& write) {
            auto gone = f.addFor(QStringLiteral("c"), QStringLiteral("C"), number, State::Paused);
            gone->targetPath += QStringLiteral(".mp4");
            gone->bytesDone = kMb;
            QDir().mkpath(QFileInfo(gone->targetPath).absolutePath());
            write(gone->targetPath + QStringLiteral(".part"));
            return f.queue->save(*gone) ? gone->id : 0;
        };
        // Four hundred megabytes with nothing in them, and three with all of theirs.
        const auto hollow = left(1, [](const QString& path) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.resize(400 * kMb));
        });
        const auto whole = left(2, [](const QString& path) {
            animehub::testing::FakeTransferEngine::writeBytes(path, QByteArray(3 * kMb, 'v'));
        });
#ifdef Q_OS_LINUX
        // More than all that is missing.
        const auto heavy = left(3, [](const QString& path) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(posix_fallocate(file.handle(), 0, 300 * kMb), 0);
        });
#endif
        f.reloadManager(true, false);
        QCOMPARE(f.manager->removeAll({hollow, whole}).size(), 2);
#ifdef Q_OS_LINUX
        room = 100 * kMb;
        QCOMPARE(f.missingSpace(a), kMargin - room - 3 * kMb);
        QCOMPARE(f.manager->removeAll({heavy}).size(), 1);
        QCOMPARE(f.missingSpace(a), 0);
#endif
        room = std::numeric_limits<qint64>::max();
        QCOMPARE(f.missingSpace(a), 0);
    }

    // A file being checked is all there: nothing of it is left, and no figure is said of it.
    void whatIsBeingCheckedIsDownloaded() {
        Fixture f;
        QVERIFY(f.open());
        auto task = f.add(1, downloads::TaskState::Verifying);
        QVERIFY(task);
        task->bytesDone = 3'000'000; // decrypted
        task->bytesTotal = 300'000'000;
        QVERIFY(f.queue->save(*task));
        QCOMPARE(downloads::downloadedShare(*task), 1.0);
        QCOMPARE(app::display::download(*task), QStringLiteral("Comprobando el archivo…"));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.barText(), QStringLiteral("Comprobando A · Ep. 1"));
        QCOMPARE(view.headerProgress(), 1.0);
        // Nor how far: all of it is here, and 100 % is of what is done.
        QCOMPARE(view.barPercent(), QString());
        QCOMPARE(view.headerFigures(), QStringLiteral("300 MB"));
        const auto episode = view.headerTasks()->rows().first();
        QCOMPARE(episode.progress, 1.0);
        QCOMPARE(episode.stateText, QStringLiteral("Comprobando"));
        QCOMPARE(episode.percentText, QStringLiteral("Comprobando"));
        QCOMPARE(episode.sizeText, QStringLiteral("—"));
    }

    // A disk may take minutes to answer, or never do it: the list goes by what the library found
    // the last time, off the window's thread, and asks it to look again when it may have changed.
    void theListReadsNoDisk() {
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
        QVERIFY(f.repo->setEpisodeFile(other.slug, 1, b_task->targetPath, 0));
        library::AnimeRecord unrelated;
        unrelated.slug = QStringLiteral("c");
        unrelated.title = QStringLiteral("C");
        QVERIFY(f.repo->saveSnapshot(unrelated));
        QVERIFY(f.repo->setInLibrary(unrelated.slug, true));

        int looks = 0;
        int rounds = 0;
        library::FileStates found;
        const auto look = [&looks](const QString&) {
            ++looks;
            return library::FileState::Here;
        };
        f.library->setWhereabouts(
            {.of = look,
             .asker = [look] { return library::Whereabouts::Ask(look); },
             .find =
                 [&](const QStringList&, std::function<void(const library::FileStates&)> then) {
                     ++rounds;
                     QMetaObject::invokeMethod(
                         f.library.get(), [&found, then = std::move(then)] { then(found); },
                         Qt::QueuedConnection);
                     return true;
                 }});
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QTRY_COMPARE(view.completed()->rows().size(), 2);
        const auto b_away = [&] {
            const auto* row = view.completed()->row(other.slug);
            return row && row->summary.startsWith(
                              QString(app::display::absence(library::FileState::Away)).chopped(1));
        };
        QVERIFY(!b_away());

        // The person may have moved files, or taken the disk, meanwhile.
        rounds = 0;
        found = {{b_task->targetPath, library::FileState::Away}};
        view.setWindowShown(false);
        view.setWindowShown(true);
        QCOMPARE(rounds, 1);
        QTRY_VERIFY(b_away());

        f.library->announce(unrelated.slug);
        f.library->announce(f.anime.slug); // the player saved a position
        emit f.manager->taskChanged(b_task->id);
        QTest::qWait(150);
        QCOMPARE(rounds, 1);
        QVERIFY(b_away());

        found = {};
        f.library->verifyFilesAsync(); // it is back
        QTRY_VERIFY(!b_away());
        QCOMPARE(looks, 0);
    }

    void jdActiveFromTasks() {
        Fixture single;
        QVERIFY(single.open());
        QVERIFY(single.add(1, downloads::TaskState::Downloading));
        single.manager->start(false);
        app::DownloadsView single_view(*single.manager, *single.library, *single.player,
                                       *single.settings);
        QVERIFY(!single_view.jdActive());

        Fixture mixed;
        QVERIFY(mixed.open());
        QVERIFY(mixed.add(1, downloads::TaskState::Downloading));
        QVERIFY(mixed.add(2, downloads::TaskState::Downloading,
                          downloads::DownloadEngine::JDownloaderLocal));
        mixed.manager->start(false);
        app::DownloadsView mixed_view(*mixed.manager, *mixed.library, *mixed.player,
                                      *mixed.settings);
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
        QCOMPARE(view.barProgress(), (1 + 288.0 / 450.0) / 2);
        QCOMPARE(view.barPercentText(), QStringLiteral("82 %"));
        QCOMPARE(view.barPercent(), QStringLiteral("82 %"));
        QCOMPARE(view.activeSeriesCount(), 1);
        QCOMPARE(view.activeTaskCount(), 1);
        QCOMPARE(view.pendingTaskCount(), 1);
        QCOMPARE(view.headerBackdrop(), QStringLiteral("https://img.test/backdrop.webp"));
        QCOMPARE(view.headerTasks()->rowCount(), 2);
        QCOMPARE(view.headerFigures(),
                 QStringLiteral("82 % · 1 de 2 descargados · 730 MB de 892 MB"));

        view.recordSpeed({.at = 1000, .total = 6'800'000, .native = 6'800'000});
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
        QVERIFY(tasks->data(ep1, Role::HasFileRole).toBool());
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
        QVERIFY(!tasks->data(ep6, Role::HasFileRole).toBool());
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

    // 1 anime, 2 parallel active episodes: the bar and the lead name both, with the figures of the
    // whole series; each episode has its own in its row.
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
        QCOMPARE(view.barText(), QStringLiteral("Descargando Frieren · Ep. 4 y 5"));
        QCOMPARE(view.barTail(), QStringLiteral(" · Ep. 4 y 5"));
        QCOMPARE(view.current()->rows().first().summary,
                 QStringLiteral("Descargando ep. 4 y 5 · 1 en cola"));
        QCOMPARE(view.barProgress(), 1.93 / 4);
        QCOMPARE(view.barPercentText(), QStringLiteral("48 %"));
        QCOMPARE(view.headerProgress(), 1.93 / 4);
        QCOMPARE(view.headerTasks()->rowCount(), 4);
        QCOMPARE(view.headerTasks()->rowCount(), 4);
        QCOMPARE(view.headerFigures(), QStringLiteral("48 % · 1 de 4 descargados"));
        QCOMPARE(view.headerTasks()->rows().at(1).percentText, QStringLiteral("64 %"));
        QCOMPARE(view.headerTasks()->rows().at(2).percentText, QStringLiteral("29 %"));
    }

    // The bar on top and the line under it are of the series, whatever its last episode does: it
    // does not start again with it.
    void theBarOnTopIsOfWhatItsLineSays_data() {
        QTest::addColumn<int>("state");
        QTest::addColumn<qint64>("bytes");
        QTest::addColumn<double>("progress");
        QTest::addColumn<QString>("figures");
        const auto row = [](const char* name, downloads::TaskState state, qint64 bytes,
                            double progress, const QString& figures) {
            QTest::newRow(name) << static_cast<int>(state) << bytes << progress << figures;
        };
        const auto series = QStringLiteral("3 de 4 descargados · 320 MB de 400 MB");
        const auto begun = QStringLiteral("80 % · ") + series;
        row("paused", downloads::TaskState::Paused, 20'000'000, 0.8, begun);
        row("in line", downloads::TaskState::Queued, 20'000'000, 0.8, begun);
        row("with an error", downloads::TaskState::Failed, 20'000'000, 0.8, begun);
        row("looking for its file again", downloads::TaskState::Resolving, 20'000'000, 0.8, begun);
        row("looking for its file", downloads::TaskState::Resolving, 0, 0.75,
            QStringLiteral("75 % · 3 de 4 descargados · 300 MB de 400 MB"));
        row("transferring", downloads::TaskState::Downloading, 20'000'000, 0.8, begun);
        row("being checked", downloads::TaskState::Verifying, 20'000'000, 1,
            QStringLiteral("3 de 4 descargados · 400 MB"));
    }
    void theBarOnTopIsOfWhatItsLineSays() {
        QFETCH(int, state);
        QFETCH(qint64, bytes);
        QFETCH(double, progress);
        QFETCH(QString, figures);
        Fixture f;
        QVERIFY(f.open());
        for (const double number : {1, 2, 3, 4}) {
            auto task = f.add(number, number < 4 ? downloads::TaskState::Completed
                                                 : static_cast<downloads::TaskState>(state));
            QVERIFY(task);
            task->bytesTotal = 100'000'000;
            task->bytesDone = number < 4 ? task->bytesTotal : bytes;
            QVERIFY(f.queue->save(*task));
        }
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.headerProgress(), progress);
        QCOMPARE(view.headerFigures(), figures);
        const auto& row = view.current()->rows().first();
        QCOMPARE(row.percentText,
                 progress < 1 ? figures.section(QStringLiteral(" · "), 0, 0) : QString());
    }

    // 2 animes downloading in parallel: activeSeriesCount == 2, barText names the one on view and
    // says how many more, the 2nd anime sits in `active` with full expandable tasks, and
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
        a1_ep2->bytesDone = 60'000;
        a1_ep2->bytesTotal = 100'000;
        a2_ep1->bytesDone = 20'000;
        a2_ep1->bytesTotal = 100'000;
        a2_ep1->provider = api::Provider::Pixeldrain;
        QVERIFY(f.queue->save(*a1_ep2) && f.queue->save(*a2_ep1));
        f.manager->start(false);
        {
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

            QCOMPARE(view.barState(), QStringLiteral("active"));
            QCOMPARE(view.activeSeriesCount(), 2);
            QCOMPARE(view.activeTaskCount(), 2);
            QCOMPARE(view.pendingTaskCount(), 3);
            QCOMPARE(view.barText(),
                     QStringLiteral("Descargando %1 · Ep. 2 · 1 anime más").arg(title1));
            QCOMPARE(view.barTail(), QStringLiteral(" · Ep. 2 · 1 anime más"));
            QCOMPARE(view.barProgress(), 1.8 / 4);
            QCOMPARE(view.barPercentText(), QStringLiteral("45 %"));
            QCOMPARE(view.current()->rowCount(), 1);
            QCOMPARE(view.current()->rows().first().slug, QStringLiteral("frieren"));
            QCOMPARE(view.active()->rowCount(), 1);
            QCOMPARE(view.active()->rows().first().slug, QStringLiteral("solo-leveling"));

            // Expanding the parallel anime under "También descargando" exposes the full episode
            // model.
            using SRole = app::DownloadSeriesModel::Role;
            using ERole = app::DownloadEpisodesModel::Role;
            const auto active_idx = view.active()->index(0);
            QCOMPARE(view.active()->rows().first().episodes.size(), 2);
            QCOMPARE(view.active()->rows().first().activeCount, 1);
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
        a1_ep2->bytesDone = 100'000;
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
        QCOMPARE(after.barProgress(), 0.10);
        QCOMPARE(after.barPercentText(), QStringLiteral("10 %"));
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
        QCOMPARE(idle_view.headerTasks()->rowCount(), 0);
        QCOMPARE(idle_view.headerFigures(), QString());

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
        QCOMPARE(paused_one_view.barProgress(), 2.0 / 3); // where it stopped
        QCOMPARE(paused_one_view.barPercentText(), QString());
        paused_one_view.recordSpeed({.at = 1000, .total = 5'000'000, .native = 5'000'000});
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
        QCOMPARE(queued_one_view.barText(), QStringLiteral("En cola · 1 episodio"));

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

        // Unstarted completed series says "Ver ep. 1"; once episode 1 is watched and episode 2 is
        // on disk at position 0, it switches to "Continuar ep. 2".
        Fixture series;
        QVERIFY(series.open());
        QVERIFY(series.addOnDisk(1, 100'000'000));
        QVERIFY(series.addOnDisk(2, 100'000'000));
        series.manager->start(false);
        app::DownloadsView vs(*series.manager, *series.library, *series.player, *series.settings);
        QCOMPARE(vs.completed()->rows().size(), 1);
        QCOMPARE(vs.completed()->rows().first().watchText, QStringLiteral("Ver ep. 1"));
        QVERIFY(series.repo->setWatchState(QStringLiteral("a"), 1, library::WatchState::Watched));
        series.library->announce(QStringLiteral("a"));
        QTRY_COMPARE(vs.completed()->rows().first().watchText, QStringLiteral("Continuar ep. 2"));

        // Single-episode movie omits "ep. X": "Ver" unstarted, "Continuar" mid-way, "Volver a ver"
        // once watched.
        Fixture movie;
        QVERIFY(movie.open());
        movie.anime.episodeCount = 1;
        movie.anime.status = api::AnimeStatus::Finished;
        QVERIFY(movie.repo->saveSnapshot(movie.anime));
        QVERIFY(movie.addOnDisk(1, 100'000'000));
        movie.manager->start(false);
        app::DownloadsView vm(*movie.manager, *movie.library, *movie.player, *movie.settings);
        QCOMPARE(vm.completed()->rows().size(), 1);
        QCOMPARE(vm.completed()->rows().first().watchText, QStringLiteral("Ver"));
        QVERIFY(movie.repo->setWatchState(QStringLiteral("a"), 1, library::WatchState::Watching,
                                          300'000, 5'400'000));
        movie.library->announce(QStringLiteral("a"));
        QTRY_COMPARE(vm.completed()->rows().first().watchText, QStringLiteral("Continuar"));
        QVERIFY(movie.repo->setWatchState(QStringLiteral("a"), 1, library::WatchState::Watched));
        movie.library->announce(QStringLiteral("a"));
        QTRY_COMPARE(vm.completed()->rows().first().watchText, QStringLiteral("Volver a ver"));

        // Finished single-episode work without explicit episodeCount also omits "ep. X".
        Fixture finished_single;
        QVERIFY(finished_single.open());
        finished_single.anime.episodeCount = std::nullopt;
        finished_single.anime.status = api::AnimeStatus::Finished;
        QVERIFY(finished_single.repo->saveSnapshot(finished_single.anime));
        QVERIFY(finished_single.addOnDisk(1, 100'000'000));
        finished_single.manager->start(false);
        app::DownloadsView vf(*finished_single.manager, *finished_single.library,
                              *finished_single.player, *finished_single.settings);
        QCOMPARE(vf.completed()->rows().size(), 1);
        QCOMPARE(vf.completed()->rows().first().watchText, QStringLiteral("Ver"));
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
        QSignalSpy looked(f.library.get(), &library::LibraryService::animeChanged);
        f.library->verifyFilesAsync(); // as AnimeHub does once it knows the disks
        QTRY_VERIFY(!looked.isEmpty());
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

            QCOMPARE(forced_view.current()->rows().first().forcedCount, 1);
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
        QCOMPARE(view.scheduleWaitText(),
                 QStringLiteral("Esperando horario · empieza a las 23:00"));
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
        QCOMPARE(view.scheduleSummary(), QStringLiteral("Empieza a las 15:30"));

        now_local = one_shot_local.addSecs(60);
        f.manager->evaluateSchedule();
        QCOMPARE(f.settings->scheduleMode(), 0);
        QCOMPARE(f.settings->scheduleStartAtMs(), qint64{0});
        QVERIFY(!view.scheduleBlocked());
        QCOMPARE(view.scheduleSummary(), QStringLiteral("Programar"));

        // One chosen that has passed by the time it is taken starts at once.
        f.settings->setScheduleWindow(23 * 60, 7 * 60, 0x7F);
        QVERIFY(view.scheduleBlocked());
        f.settings->setScheduleStartAt(now_local.addSecs(-20).toMSecsSinceEpoch());
        QVERIFY(!view.scheduleBlocked());
        QCOMPARE(f.settings->scheduleMode(), 0);
    }

    // The queue's button is one thing with one name: header, bar and tray read it from here.
    void theQueuesButtonSaysWhatItDoes() {
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(f.add(1, downloads::TaskState::Queued));
        auto now = QDateTime(QDate::currentDate(), QTime(14, 30), QTimeZone::LocalTime);
        f.manager->shutdown([] {});
        auto services = f.services();
        services.nowLocal = [&now] { return now; };
        f.manager = std::make_unique<downloads::DownloadManager>(
            services, [&f] { return f.settings->downloads(); });
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.queueActionText(), QStringLiteral("Pausar cola"));
        QVERIFY(!view.queueStarts());
        view.toggleQueueRunning();
        QCOMPARE(view.queueActionText(), QStringLiteral("Reanudar cola"));
        QVERIFY(view.queueStarts());
        view.toggleQueueRunning();
        QVERIFY(view.queueRunning());

        f.settings->setScheduleStartMinute(23 * 60);
        f.settings->setScheduleEndMinute(7 * 60);
        f.settings->setScheduleDaysMask(0x7F);
        QSignalSpy controls(&view, &app::DownloadsView::controlsChanged);
        f.settings->setScheduleMode(1);
        QVERIFY(controls.size() > 0);
        QCOMPARE(view.queueActionText(), QStringLiteral("Iniciar ahora"));
        QVERIFY(view.queueStarts());
        view.toggleQueueRunning();
        QVERIFY(!view.scheduleBlocked());
        QCOMPARE(view.queueActionText(), QStringLiteral("Pausar cola"));
        // Paused beats the schedule: nothing starts in either.
        view.clearScheduleOverride();
        view.pauseQueue();
        QCOMPARE(view.queueActionText(), QStringLiteral("Reanudar cola"));
    }

    // What was paused one by one, or all together, starts with the queue's own button, and what
    // failed is tried again with it: one name on the page, the bar and the tray.
    void theQueuesButtonMovesWhatIsLeft() {
        Fixture f;
        QVERIFY(f.open());
        const auto one = f.add(1, downloads::TaskState::Queued);
        const auto other = f.add(2, downloads::TaskState::Queued);
        QVERIFY(one && other);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        using Action = app::DownloadsView::QueueAction;
        const auto states = [&] {
            return QList{f.manager->task(one->id)->state, f.manager->task(other->id)->state};
        };
        using State = downloads::TaskState;
        QCOMPARE(view.queueAction(), Action::Pause);
        view.pause(one->id);
        QCOMPARE(view.queueAction(), Action::Pause); // the other one goes on
        view.pause(other->id);
        QVERIFY(view.queueRunning());
        QTRY_COMPARE(view.queueAction(), Action::All);
        QCOMPARE(view.queueActionText(), QStringLiteral("Reanudar todo"));
        QVERIFY(view.queueStarts());
        view.toggleQueueRunning();
        QCOMPARE(states(), (QList{State::Queued, State::Queued}));
        QTRY_COMPARE(view.queueActionText(), QStringLiteral("Pausar cola"));
        // The whole queue stopped is another thing: what was paused by hand stays so.
        view.pause(one->id);
        view.toggleQueueRunning();
        QTRY_COMPARE(view.queueAction(), Action::Resume);
        view.toggleQueueRunning();
        QCOMPARE(states(), (QList{State::Paused, State::Queued}));

        Fixture failed;
        QVERIFY(failed.open());
        const auto lost = failed.add(1, State::Failed);
        QVERIFY(lost);
        failed.manager->start(true);
        app::DownloadsView left(*failed.manager, *failed.library, *failed.player, *failed.settings);
        QCOMPARE(left.queueAction(), Action::Retry);
        QCOMPARE(left.queueActionText(), QStringLiteral("Reintentar fallidos"));
        left.toggleQueueRunning();
        QVERIFY(failed.manager->task(lost->id)->state != State::Failed);
        QTRY_COMPARE(left.queueActionText(), QStringLiteral("Pausar cola"));
    }

    // What its servers no longer have is not there for trying again: nothing offers it for all of
    // the failures, and the ones that may go well are the ones that try. From its own row the
    // episode can still be looked for.
    void onlyWhatMayGoWellIsRetriedAllTogether() {
        using State = downloads::TaskState;
        using downloads::TaskIssue;
        Fixture f;
        QVERIFY(f.open());
        const auto fail = [&f](double number, TaskIssue issue) {
            auto task = f.add(number, State::Failed);
            task->issue = issue;
            return f.queue->save(*task) ? task->id : 0;
        };
        const auto removed = fail(1, TaskIssue::SourceRemoved);
        const auto nowhere = fail(2, TaskIssue::NoSource);
        QVERIFY(removed && nowhere);
        f.manager->start(true);
        {
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
            QVERIFY(!view.canRetryFailed());
            QVERIFY(view.queueAction() != app::DownloadsView::QueueAction::Retry);
            QCOMPARE(view.barText(), QStringLiteral("2 descargas con error"));
            QVERIFY(view.current()->rows().first().canRetry);
        }
        const auto cut = fail(3, TaskIssue::Connection);
        QVERIFY(cut);
        f.reloadManager(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.queueAction(), app::DownloadsView::QueueAction::Retry);
        view.toggleQueueRunning();
        QVERIFY(f.manager->task(cut)->state != State::Failed);
        QCOMPARE(f.manager->task(removed)->state, State::Failed);
        QCOMPARE(f.manager->task(nowhere)->state, State::Failed);
    }

    // Under a kilobyte nothing has begun: its size is said, never "0 KB de".
    void whatHasNotBegunOnlySaysItsSize() {
        Fixture f;
        QVERIFY(f.open());
        for (const auto& [number, state, done] :
             {std::tuple{1, downloads::TaskState::Downloading, 0},
              {2, downloads::TaskState::Queued, 400},
              {3, downloads::TaskState::Paused, 500}}) {
            auto task = f.add(number, state);
            QVERIFY(task);
            task->bytesDone = done;
            task->bytesTotal = 300'000'000;
            QVERIFY(f.queue->save(*task));
        }
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto& row = view.current()->rows().first();
        QCOMPARE(row.amountText, QStringLiteral("900 MB"));
        QCOMPARE(row.progress, 0.0);
        QCOMPARE(row.cancelText, QString()); // nothing worth asking about
        QCOMPARE(view.headerFigures(), QStringLiteral("0 de 3 descargados · 900 MB"));
        QStringList said{row.amountText, row.summary, view.headerFigures(), view.barText()};
        for (const auto& episode : row.episodes) {
            QVERIFY2(!episode.detail.contains(QStringLiteral("0 KB de")),
                     qPrintable(episode.detail));
            QCOMPARE(episode.sizeText, QStringLiteral("300 MB"));
            said.append(episode.percentText);
        }
        for (const auto& text : std::as_const(said)) {
            QVERIFY2(!text.contains(QStringLiteral("0 KB")), qPrintable(text));
        }
    }

    // "Mover al principio" and "Mover al final" are there while they change something: past a
    // series whose every episode is already coming down there is nobody to go before.
    void theEndsOfTheLineAreWhereNothingWouldChange() {
        Fixture f;
        QVERIFY(f.open());
        const auto anime = [&f](const char* name) {
            const auto slug = QString::fromLatin1(name);
            return f.repo->saveSnapshot({.slug = slug, .title = slug.toUpper()}).has_value();
        };
        const auto add = [&f](const char* name, double number, downloads::TaskState state) {
            const auto slug = QString::fromLatin1(name);
            return f.addFor(slug, slug.toUpper(), number, state).has_value();
        };
        using State = downloads::TaskState;
        QVERIFY(anime("b") && anime("c"));
        QVERIFY(add("a", 1, State::Downloading));
        QVERIFY(add("b", 1, State::Queued) && add("c", 1, State::Queued));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.current()->rows().first().slug, QStringLiteral("a"));
        const auto ends = [&view](qsizetype index) {
            const auto& row = view.queue()->rows()[index];
            return QPair{row.first, row.last};
        };
        QCOMPARE(view.queue()->rows().size(), 2);
        QCOMPARE(ends(0), QPair(true, false));
        QCOMPARE(ends(1), QPair(false, true));

        // With another episode of the one on top still to come, the next series can go before it.
        QVERIFY(add("a", 2, State::Queued));
        f.reloadManager();
        app::DownloadsView longer(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(longer.queue()->rows().size(), 2);
        QVERIFY(!longer.queue()->rows().first().first);
        QVERIFY(longer.current()->rows().first().first);
    }

    void aLineThatNobodyPausedIsQueued() {
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(f.add(1, downloads::TaskState::Queued));
        f.manager->start(false);
        app::DownloadsView one(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(one.barState(), QStringLiteral("queued"));
        QVERIFY(!one.barPaused());
        QCOMPARE(one.barText(), QStringLiteral("En cola · 1 episodio"));

        QVERIFY(f.add(2, downloads::TaskState::Queued));
        auto waiting = f.add(3, downloads::TaskState::Waiting);
        waiting->issue = downloads::TaskIssue::Network;
        waiting->retryAt = QDateTime::currentDateTimeUtc().addSecs(600);
        QVERIFY(f.queue->save(*waiting));
        QVERIFY(f.add(4, downloads::TaskState::Failed));
        f.reloadManager();
        app::DownloadsView many(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(many.barState(), QStringLiteral("queued"));
        QCOMPARE(many.barText(), QStringLiteral("En cola · 3 episodios"));
        QCOMPARE(many.barProblem(), QStringLiteral("1 con error"));

        // One paused among them, and it says so.
        QVERIFY(f.add(5, downloads::TaskState::Paused));
        f.reloadManager();
        app::DownloadsView held(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(held.barState(), QStringLiteral("paused"));
        QCOMPARE(held.barText(), QStringLiteral("En pausa · 5 episodios pendientes"));
    }

    void aFoldedSeriesSaysWhyAndWhatToDo_data() {
        using downloads::TaskIssue;
        using downloads::TaskState;
        QTest::addColumn<int>("state");
        QTest::addColumn<int>("issue");
        QTest::addColumn<QString>("detail");
        QTest::addColumn<bool>("jdownloader");
        QTest::addColumn<QString>("submission"); // what JDownloader has of it
        QTest::addColumn<QString>("one");
        QTest::addColumn<QString>("two");
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("actionText");
        const auto row = [](const char* name, TaskState state, TaskIssue issue,
                            const QString& detail, const QString& one, const QString& two,
                            const QString& action, const QString& text, bool jd = false,
                            const QString& submission = {}) {
            QTest::newRow(name) << int(state) << int(issue) << detail << jd << submission << one
                                << (two.isEmpty() ? one : two) << action << text;
        };
        const auto retry = QStringLiteral("retry");
        const auto again = QStringLiteral("Reintentar");
        row("no space", TaskState::Failed, TaskIssue::NoSpace, QStringLiteral("123"),
            QStringLiteral("No queda espacio en el disco"), {}, retry, again);
        row("folder", TaskState::Failed, TaskIssue::Storage, QStringLiteral("D:/x"),
            QStringLiteral("No se puede escribir en la carpeta de descargas"), {}, retry, again);
        row("disk away", TaskState::Waiting, TaskIssue::DiskAway, {},
            QStringLiteral("El disco no está conectado"), {}, QStringLiteral("wait"),
            QStringLiteral("Reintentar ahora"));
        row("damaged", TaskState::Failed, TaskIssue::Integrity, {},
            QStringLiteral("El archivo llegó dañado varias veces"), QStringLiteral("2 dañados"),
            retry, again);
        row("removed", TaskState::Failed, TaskIssue::SourceRemoved, {},
            QStringLiteral("El servidor ya no tiene este archivo"),
            QStringLiteral("2 retirados del servidor"), QStringLiteral("remove"),
            QStringLiteral("Quitar de la lista"));
        row("no servers", TaskState::Failed, TaskIssue::NoSource, {},
            QStringLiteral("Sin servidores disponibles"), {}, retry, again);
        row("aria2", TaskState::Failed, TaskIssue::Engine, {},
            QStringLiteral("El motor de descargas se detuvo"), {}, retry, again);
        row("MEGA", TaskState::Waiting, TaskIssue::Quota, downloads::kMegaStatedTime,
            QStringLiteral("MEGA llegó a su límite · se libera a las 15:20"), {},
            QStringLiteral("wait"), QStringLiteral("Reintentar ahora"));
        row("MEGA without its time", TaskState::Waiting, TaskIssue::Quota, {},
            QStringLiteral("MEGA llegó a su límite · se reintenta a las 15:20"), {},
            QStringLiteral("wait"), QStringLiteral("Reintentar ahora"));
        row("transfer.it", TaskState::Waiting, TaskIssue::Quota, downloads::kTransferItQuota,
            QStringLiteral("transfer.it llegó a su límite · se reintenta a las 15:20"), {},
            QStringLiteral("wait"), QStringLiteral("Reintentar ahora"));
        row("network", TaskState::Waiting, TaskIssue::Network, {},
            // The rest, and the way out, is in the band over it.
            QStringLiteral("En espera · se reintenta a las 15:20"), {}, {}, {});
        row("JDownloader closed", TaskState::Failed, TaskIssue::Engine,
            QStringLiteral("JDownloader no responde en este equipo."),
            QStringLiteral("JDownloader no responde en este equipo"), {},
            QStringLiteral("jdownloader"), QStringLiteral("Conectar JDownloader"), true);
        row("JDownloader without an answer", TaskState::Failed, TaskIssue::Engine, {},
            QStringLiteral("Envío sin confirmar · revisa la descarga en JDownloader antes de "
                           "volver a enviarla"),
            {}, QStringLiteral("remove"), QStringLiteral("Quitar de la lista"), true,
            QStringLiteral("intent"));
        row("JDownloader's own", TaskState::Failed, TaskIssue::Integrity,
            QStringLiteral("JDownloader no pudo extraer el archivo."),
            QStringLiteral("JDownloader no pudo extraer el archivo"),
            QStringLiteral("2 con error en JDownloader"), retry, again, true);
    }
    void aFoldedSeriesSaysWhyAndWhatToDo() {
        QFETCH(int, state);
        QFETCH(int, issue);
        QFETCH(QString, detail);
        QFETCH(bool, jdownloader);
        QFETCH(QString, submission);
        QFETCH(QString, one);
        QFETCH(QString, two);
        QFETCH(QString, action);
        QFETCH(QString, actionText);
        Fixture f;
        QVERIFY(f.open());
        const auto stuck = [&](double number) {
            auto task = f.add(number, static_cast<downloads::TaskState>(state),
                              jdownloader ? downloads::DownloadEngine::JDownloaderLocal
                                          : downloads::DownloadEngine::Native);
            task->issue = static_cast<downloads::TaskIssue>(issue);
            task->issueDetail = detail;
            task->engineSubmission = submission;
            // A disk comes back when it does, not at a time.
            if (task->state == downloads::TaskState::Waiting &&
                task->issue != downloads::TaskIssue::DiskAway) {
                task->retryAt = QDateTime(QDate::currentDate().addDays(1), QTime(15, 20));
            }
            return static_cast<bool>(f.queue->save(*task));
        };
        QVERIFY(stuck(1));
        QVERIFY(f.add(2, downloads::TaskState::Paused));
        f.reloadManager();
        {
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
            const auto& series = view.current()->rows().first();
            QCOMPARE(series.problemText, one);
            QCOMPARE(series.problems.size(), 1);
            QCOMPARE(series.problems.first().count, 1);
            QCOMPARE(series.problems.first().action, action);
            QCOMPARE(series.problems.first().actionText, actionText);
            const auto index = view.current()->index(0);
            const auto role = [&](app::DownloadSeriesModel::Role wanted) {
                return view.current()->data(index, wanted);
            };
            QCOMPARE(role(app::DownloadSeriesModel::ProblemTextRole).toString(), one);
            QCOMPARE(role(app::DownloadSeriesModel::ProblemActionRole).toString(), action);
            QCOMPARE(role(app::DownloadSeriesModel::ProblemActionTextRole).toString(), actionText);
            QCOMPARE(role(app::DownloadSeriesModel::ProblemsRole)
                         .toList()
                         .first()
                         .toMap()
                         .value(QStringLiteral("text"))
                         .toString(),
                     one);
        }
        QVERIFY(stuck(3));
        f.reloadManager();
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.current()->rows().first().problemText, two);
        QCOMPARE(view.current()->rows().first().problems.first().count, 2);
    }

    // A row in line says what its series does and with which episodes; what there is of it apart.
    void aSeriesInLineSaysWhatItDoes_data() {
        using downloads::TaskState;
        QTest::addColumn<QList<int>>("states"); // of the episodes, from the first
        // One that the queue stopped, and one that the person did.
        constexpr int kStopped = -1;
        QTest::addColumn<bool>("queueRunning");
        QTest::addColumn<QString>("summary");
        QTest::addColumn<QString>("amount");
        const auto of = [](const char* name, const QList<int>& states, const char* summary,
                           const char* amount, bool running) {
            QTest::newRow(name) << states << running << QString::fromUtf8(summary)
                                << QString::fromUtf8(amount);
        };
        const auto row = [&of](const char* name, const QList<TaskState>& states,
                               const char* summary, const char* amount = "1,0 GB",
                               bool running = true) {
            QList<int> values;
            for (const auto state : states) {
                values.append(int(state));
            }
            of(name, values, summary, amount, running);
        };
        constexpr auto kQueued = TaskState::Queued;
        constexpr auto kPaused = TaskState::Paused;
        constexpr auto kFailed = TaskState::Failed;
        constexpr auto kDone = TaskState::Completed;
        row("one in line", {kQueued}, "En cola · Ep. 1", "500 MB");
        row("two in line", {kQueued, kQueued}, "En cola · Ep. 1 y 2");
        row("a run", {kDone, kQueued, kQueued, kQueued}, "En cola · Ep. 2 a 4",
            "1 de 4 descargados · 500 MB de 2,0 GB");
        row("apart", {kQueued, kDone, kQueued, kDone, kQueued}, "En cola · Ep. 1, 3 y 5",
            "2 de 5 descargados · 1,0 GB de 2,5 GB");
        row("many apart", {kQueued, kDone, kQueued, kQueued, kDone, kQueued},
            "En cola · 4 episodios", "2 de 6 descargados · 1,0 GB de 3,0 GB");
        row("paused", {kPaused, kPaused, kPaused}, "En pausa · Ep. 1 a 3", "1,5 GB");
        row("some paused", {kQueued, kPaused}, "En cola · Ep. 1 · 1 en pausa");
        row("queue on hold", {kQueued, kQueued}, "Cola en pausa · Ep. 1 y 2", "1,0 GB", false);
        // Those that were going are held with the ones in line; what the person paused stays
        // paused.
        const int queued = int(kQueued);
        of("two of them going", {kStopped, kStopped, queued, queued}, "Cola en pausa · Ep. 1 a 4",
           "2,0 GB", false);
        of("all of them going", {kStopped, kStopped}, "Cola en pausa · Ep. 1 y 2", "1,0 GB", false);
        of("the only one", {kStopped}, "Cola en pausa · Ep. 1", "500 MB", false);
        of("one paused apart", {kStopped, int(kPaused), queued},
           "Cola en pausa · Ep. 1 y 3 · 1 en pausa", "1,5 GB", false);
        of("one failed", {int(kFailed), kStopped, queued}, "Ep. 1 · 2 en cola", "1,5 GB", false);
        // Every one that runs, whatever it does.
        row("going", {TaskState::Downloading, TaskState::Downloading, kQueued, kPaused},
            "Descargando ep. 1 y 2 · 1 en cola · 1 en pausa", "2,0 GB");
        row("each at one thing",
            {TaskState::Verifying, TaskState::Downloading, TaskState::Resolving, kQueued},
            "Descargando ep. 2 · comprobando ep. 1 · buscando ep. 3 · 1 en cola",
            "500 MB de 2,0 GB");
        of("all paused by hand, the queue too", {int(kPaused), int(kPaused), int(kPaused)},
           "En pausa · Ep. 1 a 3", "1,5 GB", false);
        // The reason goes before: "No queda espacio en el disco · Ep. 1 · 2 en cola".
        row("failed", {kFailed, kQueued, kQueued}, "Ep. 1 · 2 en cola", "1,5 GB");
    }
    void aSeriesInLineSaysWhatItDoes() {
        QFETCH(QList<int>, states);
        QFETCH(bool, queueRunning);
        QFETCH(QString, summary);
        QFETCH(QString, amount);
        Fixture f;
        QVERIFY(f.open());
        double number = 0;
        for (const auto state : std::as_const(states)) {
            auto task = f.add(++number, state < 0 ? downloads::TaskState::Paused
                                                  : static_cast<downloads::TaskState>(state));
            QVERIFY(task);
            task->pausedWithAll = state < 0;
            task->bytesTotal = 500'000'000;
            if (task->state == downloads::TaskState::Completed) {
                task->bytesDone = task->bytesTotal;
            }
            QVERIFY(f.queue->save(*task));
        }
        if (!queueRunning) {
            f.manager->setQueueRunning(false);
        }
        f.manager->start(!queueRunning); // on hold, nothing goes out
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto series = view.current()->rows().first();
        QCOMPARE(series.summary, summary);
        QCOMPARE(series.amountText, amount);
    }

    // Whatever its episodes do, all of them are in the words, each once: those with a problem are
    // counted with it while others run, and named beside it when none does.
    void everyEpisodeIsInTheWords_data() {
        QTest::addColumn<bool>("queueRunning");
        QTest::newRow("queue on its way") << true;
        QTest::newRow("queue on hold") << false;
    }
    void everyEpisodeIsInTheWords() {
        using downloads::TaskIssue;
        using downloads::TaskState;
        QFETCH(bool, queueRunning);
        struct Kind {
            TaskState state;
            TaskIssue issue = TaskIssue::None;
            bool withAll = false;
            int most = 1;
        };
        const QList<Kind> kinds{
            {.state = TaskState::Downloading, .most = 2},
            {.state = TaskState::Resolving},
            {.state = TaskState::Queued, .most = 2},
            {.state = TaskState::Paused},
            {.state = TaskState::Paused, .withAll = true},
            {.state = TaskState::Failed, .issue = TaskIssue::NoSpace, .most = 2},
            {.state = TaskState::Waiting, .issue = TaskIssue::Quota},
            {.state = TaskState::Waiting}};
        Fixture f;
        QVERIFY(f.open());
        // Every mix of them, each a series.
        int mixes = 1;
        for (const auto& kind : kinds) {
            mixes *= kind.most + 1;
        }
        for (int mix = 1; mix < mixes; ++mix) {
            const auto slug = QStringLiteral("s%1").arg(mix);
            double number = 0;
            int rest = mix;
            for (const auto& kind : kinds) {
                for (int left = rest % (kind.most + 1); left > 0; --left) {
                    auto task = f.addFor(slug, slug, ++number, kind.state);
                    QVERIFY(task);
                    task->issue = kind.issue;
                    task->pausedWithAll = kind.withAll;
                    task->retryAt = kind.issue == TaskIssue::Quota
                                        ? QDateTime(QDate::currentDate().addDays(1), QTime(15, 0))
                                        : QDateTime();
                    QVERIFY(f.queue->save(*task));
                }
                rest /= kind.most + 1;
            }
        }
        f.manager->setQueueRunning(queueRunning);
        f.manager->start(!queueRunning); // nothing goes out
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);

        static const QRegularExpression kRun(QStringLiteral("[Ee]p\\. (\\d+) a (\\d+)"));
        static const QRegularExpression kNamed(
            QStringLiteral("[Ee]p\\. (\\d+(?:(?:, | y )\\d+)*)"));
        static const QRegularExpression kCount(QStringLiteral("(?:^| )(\\d+) \\p{L}"));
        const auto told = [](const QString& words) {
            qsizetype episodes = 0;
            for (const auto& part : words.split(QStringLiteral(" · "), Qt::SkipEmptyParts)) {
                if (const auto run = kRun.match(part); run.hasMatch()) {
                    episodes += run.captured(2).toInt() - run.captured(1).toInt() + 1;
                } else if (const auto named = kNamed.match(part); named.hasMatch()) {
                    episodes += 1 + named.captured(1).count(u',') + named.captured(1).count(u'y');
                } else if (const auto counted = kCount.match(part); counted.hasMatch()) {
                    episodes += counted.captured(1).toInt();
                }
            }
            return episodes;
        };
        auto rows = view.current()->rows() + view.queue()->rows() + view.active()->rows();
        QCOMPARE(rows.size(), mixes - 1);
        QHash<QString, QList<downloads::Task>> tasks;
        for (const auto& task : f.manager->tasks()) {
            tasks[task.slug].append(task);
        }
        QStringList wrong;
        for (const auto& row : std::as_const(rows)) {
            const auto with = [its = tasks.value(row.slug)](const auto& what) {
                return std::ranges::count_if(its, what);
            };
            const auto troubled =
                with([](const downloads::Task& task) { return task.issue != TaskIssue::None; });
            const auto stopped = with([queueRunning](const downloads::Task& task) {
                return !queueRunning && (task.state == TaskState::Queued || task.pausedWithAll);
            });
            const auto stuck = with([](const downloads::Task& task) {
                return task.state == TaskState::Failed || task.state == TaskState::Waiting;
            });
            const bool right =
                told(row.summary) + (row.running ? told(row.problemText) : 0) ==
                    row.episodes.size() &&
                (row.running || told(row.problemText) == 0 || told(row.problemText) == troubled) &&
                row.summary.contains(QStringLiteral("Cola en pausa")) ==
                    (stopped > 0 && stuck == 0 && !row.running);
            if (!right) {
                wrong.append(QStringLiteral("%1 of them: %2 | %3")
                                 .arg(row.episodes.size())
                                 .arg(row.summary, row.problemText));
            }
        }
        QVERIFY2(wrong.isEmpty(),
                 qPrintable(QString::number(wrong.size()) + u'\n' +
                            wrong.first(std::min<qsizetype>(8, wrong.size())).join(u'\n')));
    }

    // The queue paused and resumed: the series that was going stays on top, whatever goes before
    // it.
    void theSeriesThatWasGoingStaysOnTop() {
        using downloads::TaskState;
        Fixture f;
        QVERIFY(f.open());
        const auto other = QStringLiteral("b");
        auto waits = f.add(1, TaskState::Waiting);
        QVERIFY(waits);
        waits->issue = downloads::TaskIssue::Quota;
        waits->issueDetail = downloads::kMegaStatedTime;
        waits->retryAt = QDateTime::currentDateTime().addSecs(3600);
        QVERIFY(f.queue->save(*waits));
        auto stopped = f.addFor(other, QStringLiteral("B"), 1, TaskState::Paused);
        QVERIFY(stopped);
        stopped->pausedWithAll = true;
        QVERIFY(f.queue->save(*stopped));
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.headerSlug(), other);
        QCOMPARE(view.headerMode(), app::DownloadsView::Mode::Paused);
        QVERIFY(view.current()->rows().first().canResume);
        // What the person paused does not come before what goes on by itself.
        f.manager->resume(stopped->id);
        f.manager->pause(stopped->id);
        QTRY_COMPARE(view.headerSlug(), f.anime.slug);
    }

    void withoutAConnectionItSaysSoAndTriesAgain() {
        Fixture f;
        QVERIFY(f.open());
        for (const double number : {1, 2}) {
            auto task = f.add(number, downloads::TaskState::Waiting);
            QVERIFY(task);
            task->issue = number == 1 ? downloads::TaskIssue::Network : downloads::TaskIssue::Quota;
            task->retryAt = QDateTime::currentDateTime().addSecs(3600);
            QVERIFY(f.queue->save(*task));
        }
        f.manager->setQueueRunning(false); // nothing goes out
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QVERIFY(view.offline());
        QSignalSpy controls(&view, &app::DownloadsView::controlsChanged);
        view.retryOffline();
        QTRY_VERIFY(!view.offline());
        QVERIFY(!controls.isEmpty());
        // What waits for MEGA goes on waiting.
        const auto state = [&](qsizetype index) {
            const auto id = view.current()->rows().first().episodes[index].id;
            return f.manager->task(id)->state;
        };
        QCOMPARE(state(1), downloads::TaskState::Waiting);
        QCOMPARE(state(0), downloads::TaskState::Queued);
    }

    // Dragged out of the page: the videos there are, not the ones someone deleted.
    void aFinishedSeriesGivesItsVideos() {
        Fixture f;
        QVERIFY(f.open());
        const auto first = f.addOnDisk(1, 100);
        const auto second = f.addOnDisk(2, 100);
        QVERIFY(first && second);
        QVERIFY(QFile::remove(second->targetPath));
        f.manager->start(false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const QList<QUrl> there{QUrl::fromLocalFile(first->targetPath)};
        f.library->verifyFilesAsync(); // as AnimeHub does once it knows the disks
        QTRY_COMPARE(view.files(f.anime.slug), there);
        QCOMPARE(view.files(f.anime.slug, first->id), there);
        QVERIFY(view.files(f.anime.slug, second->id).isEmpty());
        QVERIFY(view.files(QStringLiteral("other")).isEmpty());
    }

    void severalReasonsReadInOneLine() {
        using downloads::TaskIssue;
        using downloads::TaskState;
        Fixture f;
        QVERIFY(f.open());
        const auto at = [](int hour, int minute) {
            return QDateTime(QDate::currentDate().addDays(1), QTime(hour, minute));
        };
        double number = 0;
        const auto stuck = [&](TaskState state, TaskIssue issue, const QDateTime& retry = {},
                               const QString& detail = {}) {
            auto task = f.add(++number, state);
            task->issue = issue;
            task->retryAt = retry;
            task->issueDetail = detail;
            return static_cast<bool>(f.queue->save(*task));
        };
        const auto text = [&f] {
            f.reloadManager();
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
            return view.current()->rows().first().problemText;
        };
        QVERIFY(
            stuck(TaskState::Waiting, TaskIssue::Quota, at(15, 40), downloads::kTransferItQuota));
        QVERIFY(
            stuck(TaskState::Waiting, TaskIssue::Quota, at(15, 20), downloads::kMegaStatedTime));
        QCOMPARE(text(), QStringLiteral("1 en espera de transfer.it hasta las 15:40 · "
                                        "1 en espera de MEGA hasta las 15:20"));
        QVERIFY(stuck(TaskState::Failed, TaskIssue::SourceRemoved));
        QCOMPARE(text(), QStringLiteral("1 retirado del servidor · "
                                        "1 en espera de transfer.it hasta las 15:40 · "
                                        "1 en espera de MEGA hasta las 15:20"));
        // The most shared first, and a line that does not grow without end.
        QVERIFY(stuck(TaskState::Failed, TaskIssue::NoSpace));
        QVERIFY(stuck(TaskState::Failed, TaskIssue::NoSpace));
        QCOMPARE(text(), QStringLiteral("2 sin espacio · 1 retirado del servidor · "
                                        "1 en espera de transfer.it hasta las 15:40 · 1 más"));
        // In full for the pointer.
        f.reloadManager();
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.current()->index(0).data(app::DownloadSeriesModel::ProblemWholeRole),
                 QStringLiteral("2 sin espacio en el disco · 1 retirado del servidor · "
                                "1 en espera de transfer.it hasta las 15:40 · 1 más"));
    }

    void aWaitOfTheNetworkAmongOthersSaysWhenItTriesAgain() {
        Fixture f;
        QVERIFY(f.open());
        for (const int number : {1, 2}) {
            auto task = f.add(number, downloads::TaskState::Waiting);
            task->issue = downloads::TaskIssue::Network;
            task->retryAt = QDateTime(QDate::currentDate().addDays(1), QTime(15 + number, 0));
            QVERIFY(f.queue->save(*task));
        }
        auto failed = f.add(3, downloads::TaskState::Failed);
        failed->issue = downloads::TaskIssue::Integrity;
        QVERIFY(f.queue->save(*failed));
        f.reloadManager();
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QCOMPARE(view.current()->rows().first().problemText,
                 QStringLiteral("1 dañado · 2 en espera, se reintentan a las 16:00"));
        QVERIFY(view.offline());
        // Nor does each episode say again why, which the band over them does.
        const auto& waits = view.current()->rows().first().episodes.first();
        QCOMPARE(waits.detail, QStringLiteral("En espera · se reintenta a las 16:00"));
        QVERIFY(waits.waitsOffline && waits.canRetryNow);
        QVERIFY(!view.current()->rows().first().episodes.last().waitsOffline);

        // With something on its way there is no band: the series says why, and has its way out.
        QVERIFY(f.addFor(QStringLiteral("b"), QStringLiteral("B"), 1,
                         downloads::TaskState::Downloading));
        f.reloadManager();
        app::DownloadsView going(*f.manager, *f.library, *f.player, *f.settings);
        QVERIFY(!going.offline());
        const auto* row = going.queue()->row(f.anime.slug);
        QVERIFY(row);
        QCOMPARE(row->problemText,
                 QStringLiteral("1 dañado · 2 sin conexión con AnimeHub, se reintentan a las "
                                "16:00"));
        QCOMPARE(row->problems.last().action, QStringLiteral("wait"));
        QVERIFY(!row->episodes.first().waitsOffline);
        QCOMPARE(row->episodes.first().detail,
                 QStringLiteral("No hay conexión con AnimeHub. Se reintenta a las 16:00."));
    }

    // Without a connection, what has a way out of its own keeps its button.
    void theBandDoesNotTakeTheWayOutOfTheRest() {
        Fixture f;
        QVERIFY(f.open());
        for (const int number : {1, 2, 3}) {
            auto task = f.add(number, downloads::TaskState::Waiting);
            task->issue = number < 3 ? downloads::TaskIssue::Network : downloads::TaskIssue::Quota;
            task->retryAt = QDateTime(QDate::currentDate().addDays(1), QTime(15, 0));
            QVERIFY(f.queue->save(*task));
        }
        f.reloadManager();
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QVERIFY(view.offline());
        const auto index = view.current()->index(0);
        QCOMPARE(
            index.data(app::DownloadSeriesModel::ProblemTextRole).toString(),
            QStringLiteral("2 en espera, se reintentan a las 15:00 · 1 en espera de MEGA hasta "
                           "las 15:00"));
        QCOMPARE(index.data(app::DownloadSeriesModel::ProblemActionRole).toString(),
                 QStringLiteral("wait"));
        QCOMPARE(index.data(app::DownloadSeriesModel::ProblemActionTextRole).toString(),
                 QStringLiteral("Reintentar ahora"));
    }

    // The same fixes as the offers, from the row, whenever the person wants.
    void theActionOfAProblemFixesIt() {
        Fixture f;
        QVERIFY(f.open());
        f.settings->hideJdownloaderOffer();
        f.settings->hideServersOffer();
        f.serve({QStringLiteral("MP4UPLOAD"), QStringLiteral("ONE_FICHIER")});
        const auto task =
            f.add(1, downloads::TaskState::Queued, downloads::DownloadEngine::JDownloaderLocal);
        QVERIFY(task);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto problem = [&view] {
            const auto& rows = view.current()->rows();
            return rows.isEmpty() || rows.first().problems.isEmpty()
                       ? app::DownloadProblem{}
                       : rows.first().problems.first();
        };
        f.manager->start();
        QTRY_COMPARE(problem().action, QStringLiteral("jdownloader"));
        QCOMPARE(problem().text, QStringLiteral("Solo está en 1Fichier y MP4Upload, que se "
                                                "descargan con JDownloader"));
        QCOMPARE(problem().actionText, QStringLiteral("Usar JDownloader"));
        QSignalSpy setup(&view, &app::DownloadsView::jdownloaderRequested);
        view.fixProblem(QStringLiteral("a"), QStringLiteral("jdownloader"));
        QCOMPARE(setup.size(), 1);
        QCOMPARE(f.resolves(), 1);

        f.settings->setJdownloader(app::AppSettings::JDownloader::Local);
        view.retryWithJdownloader();
        QTRY_COMPARE(problem().action, QStringLiteral("servers"));
        QCOMPARE(problem().text, QStringLiteral("Solo está en 1Fichier, desactivado en Ajustes"));
        QCOMPARE(problem().actionText, QStringLiteral("Activar y reintentar"));
        const int asked = f.resolves();
        view.fixProblem(QStringLiteral("a"), QStringLiteral("retry")); // not its action
        QCOMPARE(f.manager->task(task->id)->state, downloads::TaskState::Failed);
        view.fixProblem(QStringLiteral("a"), QStringLiteral("servers"));
        QVERIFY(!f.settings->disabledProviders().contains(QStringLiteral("ONE_FICHIER")));
        QTRY_COMPARE(f.resolves(), asked + 1);
    }

    void aSeriesAndAnEpisodeMoveInLine() {
        Fixture f;
        QVERIFY(f.open());
        for (const auto* slug : {"a", "b", "c", "d"}) {
            const auto name = QString::fromLatin1(slug);
            library::AnimeRecord anime{.slug = name, .title = name.toUpper()};
            QVERIFY(f.repo->saveSnapshot(anime));
            QVERIFY(f.addFor(name, name.toUpper(), 1, downloads::TaskState::Queued));
        }
        QVERIFY(f.add(2, downloads::TaskState::Queued));
        QVERIFY(f.add(3, downloads::TaskState::Queued));
        QVERIFY(f.add(4, downloads::TaskState::Completed));
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const QAbstractItemModelTester tester(view.queue());
        const QAbstractItemModelTester episodes_tester(view.headerTasks());
        using Move = app::DownloadsView::Move;
        const auto line = [&view] {
            QString slugs = view.current()->rows().first().slug + QLatin1Char('|');
            for (const auto& row : view.queue()->rows()) {
                slugs += row.slug;
            }
            return slugs;
        };
        const auto slug = [](const char* name) { return QString::fromLatin1(name); };
        QCOMPARE(line(), QStringLiteral("a|bcd"));
        QVERIFY(view.current()->rows().first().first);
        QVERIFY(!view.current()->rows().first().last);
        QVERIFY(!view.queue()->rows().first().canMoveUp);
        QVERIFY(view.queue()->rows().first().canMoveDown);
        QVERIFY(view.queue()->rows().last().last);
        QVERIFY(!view.queue()->rows().last().canMoveDown);

        view.move(slug("b"), Move::Down);
        QCOMPARE(line(), QStringLiteral("a|cbd"));
        view.move(slug("d"), Move::Up);
        QCOMPARE(line(), QStringLiteral("a|cdb"));
        view.move(slug("c"), Move::Up); // the first of its section
        view.move(slug("b"), Move::Down);
        view.move(slug("a"), Move::Down); // alone in its own
        view.move(slug("nobody"), Move::First);
        QCOMPARE(line(), QStringLiteral("a|cdb"));
        QSignalSpy moved(view.queue(), &QAbstractItemModel::rowsMoved);
        view.move(slug("c"), Move::Last);
        QCOMPARE(line(), QStringLiteral("a|dbc"));
        QCOMPARE(moved.size(), 1); // one row went down, not the others up
        view.move(slug("a"), Move::Last);
        QCOMPARE(line(), QStringLiteral("d|bca"));
        view.move(slug("a"), Move::First);
        QCOMPARE(line(), QStringLiteral("a|dbc"));

        const auto episodes = [&view] {
            QList<double> numbers;
            for (const auto& row : view.headerTasks()->rows()) {
                numbers.append(row.number);
            }
            return numbers;
        };
        const auto id = [&view](double number) {
            const auto& rows = view.headerTasks()->rows();
            return std::ranges::find(rows, number, &app::DownloadEpisodeRow::number)->id;
        };
        QCOMPARE(episodes(), (QList<double>{1, 2, 3, 4}));
        QVERIFY(!view.headerTasks()->rows()[0].canMoveUp);
        QVERIFY(view.headerTasks()->rows()[0].canMoveDown);
        QVERIFY(!view.headerTasks()->rows()[2].canMoveDown); // the last still in line
        QVERIFY(!view.headerTasks()->rows()[3].canMoveUp);   // completed
        view.moveEpisode(id(3), Move::First);
        QCOMPARE(episodes(), (QList<double>{4, 3, 1, 2})); // what is done, then the order given
        view.moveEpisode(id(3), Move::Down);
        QCOMPARE(episodes(), (QList<double>{4, 1, 3, 2}));
        view.moveEpisode(id(2), Move::Up);
        QCOMPARE(episodes(), (QList<double>{1, 2, 3, 4}));
        view.moveEpisode(id(1), Move::Last);
        QCOMPARE(episodes(), (QList<double>{4, 2, 3, 1}));
        view.moveEpisode(id(4), Move::First); // completed: it has no place in line
        view.moveEpisode(id(2), Move::Up);
        QCOMPARE(episodes(), (QList<double>{4, 2, 3, 1}));
        QCOMPARE(line(), QStringLiteral("a|dbc"));
    }

    // An episode moves among those in line: what was left for later has no place there.
    void whatIsForLaterDoesNotMoveInLine() {
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(f.add(1, downloads::TaskState::Queued));
        QVERIFY(f.add(2, downloads::TaskState::Queued));
        QVERIFY(f.add(3, downloads::TaskState::Queued));
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto id = [&](double number) {
            return f.manager->activeTaskFor(QStringLiteral("a"), number)->id;
        };
        f.manager->moveToLater({id(2)});
        QVERIFY(f.manager->task(id(2))->held);
        QList<double> moved; // each turn of the button moves it past one that is seen
        view.moveEpisode(id(3), app::DownloadsView::Move::Up);
        for (const auto& task : f.manager->tasks()) {
            if (!task.held) {
                moved.append(task.number);
            }
        }
        QCOMPARE(moved, (QList<double>{3, 1}));
        const auto before = f.manager->tasks();
        view.moveEpisode(id(2), app::DownloadsView::Move::First);
        QCOMPARE(f.manager->tasks(), before);
    }

    // It is in no figure of the page, the foot or the tray, nor in any list of the queue: all of
    // them say the same with it and without it.
    void whatIsForLaterIsInNoTotal() {
        using State = downloads::TaskState;
        constexpr qint64 kMb = 1'000'000;
        Fixture f;
        QVERIFY(f.open());
        const auto add = [&f](const char* slug, double number, qint64 done, State state,
                              bool held = false) {
            const auto name = QString::fromLatin1(slug);
            auto task = f.addFor(name, name.toUpper(), number, state);
            task->bytesDone = done;
            task->bytesTotal = 400 * kMb;
            task->held = held;
            return f.queue->save(*task);
        };
        const auto figures = [](const app::DownloadsView& view) {
            QStringList figures;
            const auto* meta = view.metaObject();
            for (int index = meta->propertyOffset(); index < meta->propertyCount(); ++index) {
                const auto property = meta->property(index);
                if (!property.metaType().flags().testFlag(QMetaType::PointerToQObject) &&
                    property.name() != QByteArrayView("speedHistory")) {
                    const auto value = property.read(&view);
                    figures.append(QString::fromLatin1(property.name()) + u'=' +
                                   (property.isEnumType() ? QString::number(value.toInt())
                                                          : value.toString()));
                }
            }
            return figures;
        };
        const auto lists = [](app::DownloadsView& view) {
            return QList{view.current()->rows(), view.active()->rows(), view.queue()->rows(),
                         view.completed()->rows()};
        };
        QVERIFY(add("a", 1, 100 * kMb, State::Queued));
        QVERIFY(add("a", 2, 0, State::Queued));
        QVERIFY(add("b", 1, 0, State::Queued));
        QVERIFY(add("b", 2, 400 * kMb, State::Completed));
        QVERIFY(add("d", 1, 0, State::Failed));
        QList<std::pair<QStringList, QList<QList<app::DownloadSeriesRow>>>> without;
        for (const bool running : {true, false}) {
            f.reloadManager(false, running);
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
            without.append({figures(view), lists(view)});
        }
        QVERIFY(without[0].first.contains(QStringLiteral("lineLeftText=Quedan en total 1,1 GB")));
        QVERIFY(without[1].first.contains(QStringLiteral("barText=Cola en pausa · 3 en cola")));

        QVERIFY(add("a", 3, 200 * kMb, State::Paused, true));
        QVERIFY(add("c", 1, 0, State::Paused, true));
        for (const bool running : {true, false}) {
            f.reloadManager(false, running);
            app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
            QCOMPARE(f.manager->heldCount(), 2);
            QCOMPARE(figures(view), without[running ? 0 : 1].first);
            QCOMPARE(lists(view), without[running ? 0 : 1].second);
        }

        // Nor once it is moved there, with the page open.
        QVERIFY(add("a", 4, 50 * kMb, State::Queued));
        QVERIFY(add("e", 1, 0, State::Queued));
        f.reloadManager(true, false);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QVERIFY(figures(view) != without[1].first);
        f.manager->moveToLater({f.manager->activeTaskFor(QStringLiteral("a"), 4)->id,
                                f.manager->activeTaskFor(QStringLiteral("e"), 1)->id});
        QCOMPARE(f.manager->heldCount(), 4);
        QTRY_COMPARE(figures(view), without[1].first);
        QCOMPARE(lists(view), without[1].second);
    }

    // «Volver a descargar» for later is held, with the queue as it was: the list and the actions of
    // the queue leave it where it is.
    void whatIsDownloadedAgainForLaterIsHeld() {
        Fixture f;
        QVERIFY(f.open());
        QVERIFY(f.add(1, downloads::TaskState::Completed));
        QVERIFY(f.add(2, downloads::TaskState::Completed));
        f.directory = f.root.filePath(QStringLiteral("Anime"));
        f.starts = false;
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        view.downloadAgain(QStringLiteral("a"));
        QCOMPARE(f.manager->heldCount(), 2);
        QVERIFY(f.manager->queueRunning());
        QVERIFY(f.settings->queueRunning());
        QTRY_COMPARE(view.completed()->rowCount(), 0);
        QCOMPARE(view.queue()->rowCount() + view.active()->rowCount(), 0);
        QVERIFY(!view.barVisible());
        QVERIFY(!view.canResumeAll());
        QCOMPARE(view.queueActionText(), QStringLiteral("Pausar cola"));
        view.toggleQueueRunning();
        QCOMPARE(view.queueActionText(), QStringLiteral("Reanudar cola"));
        view.toggleQueueRunning();
        view.resumeAll();
        view.retryAllFailed();
        view.resumeSeries(QStringLiteral("a"));
        view.cancelSeries(QStringLiteral("a"));
        QCOMPARE(f.manager->heldCount(), 2);
        QVERIFY(f.manager->queueRunning());
    }

    // As the page calls them, in JavaScript.
    void severalLeaveFromThePageWithOneNoticeAndItsUndo() {
        Fixture f;
        QVERIFY(f.open());
        QList<qint64> ids;
        for (const double number : {1, 2, 3}) {
            ids.append(f.add(number, downloads::TaskState::Queued)->id);
        }
        const auto kept = f.addOnDisk(4, 10);
        QVERIFY(kept);
        auto failed = f.add(5, downloads::TaskState::Failed);
        QVERIFY(failed);
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QQmlEngine engine;
        QQmlEngine::setObjectOwnership(&view, QQmlEngine::CppOwnership);
        engine.rootContext()->setContextProperty(QStringLiteral("downloads"), &view);
        const auto run = [&](const QString& code) {
            QQmlExpression expression(engine.rootContext(), nullptr, code);
            expression.evaluate();
            QVERIFY2(!expression.hasError(), qPrintable(expression.error().toString()));
        };
        QSignalSpy undoable(&view, &app::DownloadsView::undoable);
        QSignalSpy messages(&view, &app::DownloadsView::message);
        // The queue may note when it last wrote a row.
        const auto everything = [&f] {
            return testing::everythingIn(*f.db, {QStringLiteral("updated_at")});
        };
        const auto before = everything();
        run(QStringLiteral("downloads.cancelSeries('a')"));
        QCOMPARE(undoable.size(), 1);
        QCOMPARE(undoable.last().first().toString(), QStringLiteral("4 descargas quitadas"));
        QCOMPARE(f.manager->tasks().size(), 1);
        run(QStringLiteral("downloads.undo()"));
        QCOMPARE(f.manager->tasks().size(), 5);
        QCOMPARE(f.manager->task(failed->id)->state, downloads::TaskState::Failed);
        COMPARE_LIBRARY(everything(), before);

        run(QStringLiteral("downloads.forgetSeries('a')"));
        QCOMPARE(undoable.size(), 2);
        QCOMPARE(undoable.last().first().toString(), QStringLiteral("2 descargas quitadas"));
        QCOMPARE(f.manager->tasks().size(), 3);
        QVERIFY(QFile::exists(kept->targetPath)); // the video stays
        run(QStringLiteral("downloads.undo()"));
        QCOMPARE(f.manager->tasks().size(), 5);
        COMPARE_LIBRARY(everything(), before);

        run(QStringLiteral("downloads.cancel(%1)").arg(ids[1]));
        view.undo();
        COMPARE_LIBRARY(everything(), before);

        run(QStringLiteral("downloads.cancel(%1)").arg(ids[1]));
        QCOMPARE(undoable.last().first().toString(), QStringLiteral("Descarga quitada"));
        view.cancelSeries(QStringLiteral("a"));
        QCOMPARE(undoable.last().first().toString(), QStringLiteral("3 descargas quitadas"));
        QCOMPARE(f.manager->tasks().size(), 1); // the finished one is not in line
        view.undo();
        QCOMPARE(f.manager->tasks().size(), 4);
        view.cancelSeries(QStringLiteral("nobody"));
        view.forgetSeries(QStringLiteral("nobody"));
        QCOMPARE(undoable.size(), 5);

        // With something else changed since, that stays: a favourite, and an episode out of it.
        view.undo();
        const auto whole = everything();
        view.cancelSeries(QStringLiteral("a"));
        QVERIFY(f.repo->setFlag(QStringLiteral("a"), library::Flag::Favorite, true));
        f.manager->removeAll({kept->id});
        view.undo();
        auto expected = whole;
        expected.removeIf([&](const QString& row) {
            return row.startsWith(QStringLiteral("download id=%1 ").arg(kept->id));
        });
        expected.replaceInStrings(QStringLiteral("favorite=0"), QStringLiteral("favorite=1"));
        COMPARE_LIBRARY(everything(), expected);
        QCOMPARE(messages.size(), 0);
    }

    void theVideosOfASeriesInTheBinComeBackWithItsRow() {
        Fixture f;
        QVERIFY(f.open());
        const auto bin = f.root.filePath(QStringLiteral("bin.mp4"));
        f.library = std::make_unique<library::LibraryService>(
            *f.repo, *f.api, nullptr,
            [&bin](const QString& path,
                   qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                if (!QFile::rename(path, bin)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return bin;
            },
            [](const QString& from, const QString& path) { return QFile::rename(from, path); });
        const auto task = f.addOnDisk(1, 5);
        QVERIFY(task);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        QSignalSpy undoable(&view, &app::DownloadsView::undoable);
        // The queue may note when it last wrote a row.
        const auto everything = [&f] {
            return testing::everythingIn(*f.db, {QStringLiteral("updated_at")});
        };
        const auto before = everything();
        view.trashSeries(QStringLiteral("a"));
        QCOMPARE(undoable.size(), 1);
        QVERIFY(!QFile::exists(task->targetPath));
        QVERIFY(f.manager->tasks().isEmpty());
        view.undo();
        QVERIFY(QFile::exists(task->targetPath));
        QCOMPARE(f.manager->tasks().size(), 1);
        QTRY_COMPARE(view.completed()->rows().size(), 1);
        QCOMPARE(view.completed()->rows().first().filesOnDisk, 1);
        COMPARE_LIBRARY(everything(), before);
    }

    // The notice waits for the person to look, also if AnimeHub closes meanwhile, and one tells of
    // all that went.
    void whatTheWindowOfEpisodesBinnedIsToldOnceSeen_data() {
        QTest::addColumn<bool>("restarted");
        QTest::newRow("in the same session") << false;
        QTest::newRow("at the next start") << true;
    }
    void whatTheWindowOfEpisodesBinnedIsToldOnceSeen() {
        QFETCH(bool, restarted);
        Fixture f;
        QVERIFY(f.open());
        const auto slug = f.anime.slug;
        QVERIFY(f.repo->setInLibrary(slug, true));
        QDir().mkpath(f.root.filePath(QStringLiteral("bin")));
        f.library = std::make_unique<library::LibraryService>(
            *f.repo, *f.api, nullptr,
            [&f](const QString& path,
                 qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                const auto to =
                    f.root.filePath(QStringLiteral("bin/") + QFileInfo(path).fileName());
                if (!QFile::rename(path, to)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return to;
            },
            [](const QString& from, const QString& path) { return QFile::rename(from, path); });
        QList<QString> paths;
        for (const double number : {1, 2, 3}) {
            paths.append(f.addOnDisk(number, 5)->targetPath);
        }
        f.manager->start(true);
        // The files and their downloads; watching the episodes is not what is undone.
        // The number each file has comes back in the same session: it is not written down.
        const auto files = [&f, restarted] {
            return testing::everythingIn(*f.db, restarted ? QStringList{QStringLiteral("id"),
                                                                        QStringLiteral("file_id")}
                                                          : QStringList())
                .filter(QRegularExpression(QStringLiteral("^(media_file|episode_file|download) ")));
        };
        const auto before = files();
        std::unique_ptr<downloads::KeepAhead> keep;
        std::unique_ptr<app::DownloadsView> view;
        QStringList told;
        const auto open = [&] {
            view.reset();
            keep = std::make_unique<downloads::KeepAhead>(downloads::KeepAhead::Services{
                .database = *f.db,
                .library = *f.library,
                .downloads = *f.manager,
                .settings =
                    [&f] {
                        return downloads::DownloadSettings{
                            .directory = f.root.filePath(QStringLiteral("Anime"))};
                    },
                .inUse = [](const QString&) { return false; }});
            view = std::make_unique<app::DownloadsView>(*f.manager, *f.library, *f.player,
                                                        *f.settings);
            view->setKeepAhead(*keep);
            connect(view.get(), &app::DownloadsView::undoable, view.get(),
                    [&told](const QString& text) { told.append(text); });
            keep->start();
        };
        open();
        QSignalSpy binned(keep.get(), &downloads::KeepAhead::binned);
        QVERIFY(keep->setRule(slug, {.episodes = 1, .binWatched = true}));
        for (const double number : {1, 2, 3}) {
            QVERIFY(f.library->markWatched(slug, number));
            QTRY_COMPARE(binned.size(), int(number) - 1);
        }
        if (restarted) {
            open();
        }
        QCOMPARE(told.size(), 0); // hidden, behind the player
        view->setWindowShown(true);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.first(),
                 QStringLiteral("2 episodios vistos de A movidos a la Papelera · 0 KB"));
        QVERIFY(!QFile::exists(paths[0]) && !QFile::exists(paths[1]) && QFile::exists(paths[2]));
        // Without its disk, it waits for it.
        f.library->setWhereabouts({.of = [](const QString&) { return library::FileState::Away; }});
        view->undo();
        QCOMPARE(f.library->undos().last(),
                 (library::WaitingUndos::Waiting{.text = told.first(),
                                                 .why = library::FileState::Away}));
        QVERIFY(!QFile::exists(paths[0]) && !QFile::exists(paths[1]));
        f.library->setWhereabouts({});
        f.library->undos().lookAgain();
        QVERIFY(!f.library->undos().last());
        QVERIFY(QFile::exists(paths[0]) && QFile::exists(paths[1]));
        COMPARE_LIBRARY(files(), before);
        view->setWindowShown(false);
        view->setWindowShown(true);
        QCOMPARE(told.size(), 1);
    }

    // A view keeps the delegates of the rows that stay, whatever leaves, arrives or moves.
    void theModelsFollowAnyChange() {
        app::DownloadSeriesModel model;
        const QAbstractItemModelTester tester(
            &model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        // A view of its own, that only knows what the signals say.
        QStringList view;
        connect(&model, &QAbstractItemModel::rowsInserted, &model,
                [&](const QModelIndex&, int first, int last) {
                    for (int row = first; row <= last; ++row) {
                        view.insert(row, model.rows()[row].slug);
                    }
                });
        connect(&model, &QAbstractItemModel::rowsRemoved, &model,
                [&view](const QModelIndex&, int first, int last) {
                    view.remove(first, last - first + 1);
                });
        connect(&model, &QAbstractItemModel::rowsMoved, &model,
                [&view](const QModelIndex&, int from, int, const QModelIndex&, int to) {
                    view.move(from, to > from ? to - 1 : to);
                });
        QRandomGenerator random(20261223);
        for (int step = 0; step < 400; ++step) {
            QList<int> names(12);
            std::iota(names.begin(), names.end(), 0);
            std::shuffle(names.begin(), names.end(), random);
            QList<app::DownloadSeriesRow> rows;
            QStringList slugs;
            for (const int name : names.first(random.bounded(13))) {
                slugs.append(QString::number(name));
                rows.append({.slug = slugs.last(), .failed = int(random.bounded(3))});
            }
            model.setRows(rows);
            QCOMPARE(view, slugs);
            QVERIFY(model.rows() == rows);
        }
        QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
        model.setRows({});
        QList<app::DownloadSeriesRow> many;
        for (int name = 0; name < 100; ++name) {
            many.append({.slug = QString::number(name)});
        }
        inserted.clear();
        model.setRows(many);
        QCOMPARE(inserted.size(), 1);
        removed.clear();
        many.remove(10, 50);
        model.setRows(many);
        QCOMPARE(removed.size(), 1);
    }

    // Only what changes is worded again: after anything, the page says what a new one would.
    void wordingOnlyWhatChangedSaysTheSame() {
        Fixture f;
        QVERIFY(f.open());
        for (const auto* slug : {"a", "b", "c"}) {
            const auto name = QString::fromLatin1(slug);
            QVERIFY(
                f.repo->saveSnapshot(library::AnimeRecord{.slug = name, .title = name.toUpper()}));
            for (const double number : {1, 2, 3, 4}) {
                QVERIFY(f.addFor(name, name.toUpper(), number, downloads::TaskState::Queued));
            }
        }
        QVERIFY(f.addOnDisk(5, 100));
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        app::DownloadsView view(*f.manager, *f.library, *f.player, *f.settings);
        const auto same = [&] {
            app::DownloadsView fresh(*f.manager, *f.library, *f.player, *f.settings);
            QTRY_COMPARE(view.queue()->rows().size(), fresh.queue()->rows().size());
            QTRY_VERIFY(view.queue()->rows() == fresh.queue()->rows());
            QTRY_VERIFY(view.current()->rows() == fresh.current()->rows());
            QTRY_VERIFY(view.completed()->rows() == fresh.completed()->rows());
            QTRY_VERIFY(view.headerTasks()->rows() == fresh.headerTasks()->rows());
        };
        const auto id = [&f](const char* slug, double number) {
            for (const auto& task : f.manager->tasks()) {
                if (task.slug == QLatin1StringView(slug) && task.number == number) {
                    return task.id;
                }
            }
            return qint64{0};
        };
        using Move = app::DownloadsView::Move;
        const auto slug = [](const char* name) { return QString::fromLatin1(name); };
        same();
        const QList<std::function<void()>> steps{
            [&] { view.pause(id("b", 2)); },
            [&] { view.moveEpisode(id("b", 4), Move::First); },
            [&] { view.moveEpisode(id("a", 3), Move::Up); },
            [&] { view.move(slug("c"), Move::First); },
            [&] { view.cancel(id("a", 1)); },
            [&] { view.undo(); },
            [&] { view.toggleQueueRunning(); },
            [&] { view.pauseQueue(); },
            [&] {
                QVERIFY(f.repo->clearEpisodeFile(f.anime.slug, 5));
                f.library->announce(slug("a"));
            },
            [&] { view.cancelSeries(slug("b")); },
            [&] { view.undo(); },
            [&] { view.resumeSeries(slug("b")); },
            [&] { view.pauseSeries(slug("a")); },
        };
        for (qsizetype step = 0; step < steps.size(); ++step) {
            steps[step]();
            same();
            if (QTest::currentTestFailed()) {
                qWarning("after step %lld", static_cast<long long>(step));
                return;
            }
        }
    }
};
QTEST_GUILESS_MAIN(DownloadsViewTest)
#include "downloads_view_test.moc"
