#include "app/anime_view.h"
#include "app/library_model.h"

#include "api/response_cache.h"
#include "cache_clock.h"
#include "download_test_support.h"
#include "downloads/aria2.h"
#include "http_test_server.h"
#include "library_dump.h"
#include "patient.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <array>
#include <functional>

using namespace animehub;
using app::AnimeView;
using app::DownloadRequests;
using downloads::TaskState;
using Action = app::AnimeView::PrimaryAction;
using testing::everythingIn;

namespace {

constexpr qint64 kGigabyte = 1'000'000'000;
constexpr auto kFrieren = "/api/v1/anime/sousou-no-frieren";
constexpr auto kFrierenEpisodes = "/api/v1/anime/sousou-no-frieren/episodes";
constexpr auto kTwoEpisodes =
    R"({"data":[{"id":"1","number":1,"title":null,"imageUrl":null,"publishedAt":null},)"
    R"({"id":"2","number":2,"title":null,"imageUrl":null,"publishedAt":null}],)"
    R"("meta":{"page":1,"perPage":50,"totalPages":1,"totalRecords":2,"firstNumber":1,)"
    R"("lastNumber":2}})";

QByteArray frierenDetail() {
    QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/anime.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("missing fixture anime.json");
    }
    return file.readAll();
}

// `body` after `delay_ms`.
void serve(testing::HttpTestServer& server, const QByteArray& path, const QByteArray& body,
           int delay_ms) {
    server.route("GET", path, [body, delay_ms](const testing::HttpTestServer::Request&) {
        return testing::HttpTestServer::Response{
            .body = body, .headers = {{"Content-Type", "application/json"}}, .delayMs = delay_ms};
    });
}

// An anime of three episodes and its page, with nothing that reaches the network: the API points
// at a closed port (or a local server), aria2 does not exist and no transfer starts.
struct Fixture {
    QTemporaryDir root;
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
    std::unique_ptr<AnimeView> view;
    // Where downloads go once transfers are on.
    QString downloads;
    bool starts = true; // whether what is added goes in line at once
    QUrl apiUrl{QStringLiteral("http://127.0.0.1:1/")};

    // Episodes `first` on, `count` of them; a film is one episode of a "Película".
    bool open(api::AnimeStatus status, int first = 1, int count = 3,
              const QString& category = QStringLiteral("TV Anime")) {
        auto opened = storage::Database::open(root.filePath(QStringLiteral("library.sqlite3")));
        if (!opened) {
            return false;
        }
        db = std::move(*opened);
        repo = std::make_unique<library::LibraryRepository>(*db);
        queue = std::make_unique<downloads::DownloadRepository>(*db);
        api = std::make_unique<api::ApiClient>(
            network, api::ApiClient::Options{.baseUrl = apiUrl, .cacheDirectory = root.path()});
        library = std::make_unique<library::LibraryService>(*repo, *api);
        aria = std::make_unique<downloads::Aria2>(
            network, root.filePath(QStringLiteral("missing/aria2c.exe")), QByteArray("test"));
        mega = std::make_unique<downloads::mega::Api>(network);
        pixeldrain = std::make_unique<downloads::pixeldrain::Api>(network);
        manager = std::make_unique<downloads::DownloadManager>(
            downloads::DownloadManager::Services{.api = *api,
                                                 .transfer = *aria,
                                                 .mega = *mega,
                                                 .pixeldrain = *pixeldrain,
                                                 .repository = *queue,
                                                 .library = *repo,
                                                 .diskPatience = testing::untilAnswered()},
            [this] {
                return downloads::DownloadSettings{.directory = downloads,
                                                   .enqueueStartsQueue = starts};
            });
        player = std::make_unique<playback::Player>(
            *repo, [] { return playback::PlayerSettings{}; }, [](const QString&) { return false; });
        settings = std::make_unique<app::AppSettings>(root.filePath(QStringLiteral("settings.ini")),
                                                      root.filePath(QStringLiteral("Anime")));

        library::AnimeRecord anime;
        anime.slug = QStringLiteral("a");
        anime.title = QStringLiteral("Anime");
        anime.alternativeTitle = QStringLiteral("ANIME!");
        anime.category = category;
        anime.status = status;
        anime.episodeCount = count;
        if (!repo->saveSnapshot(anime) || !repo->setInLibrary(anime.slug, true)) {
            return false;
        }
        QList<api::Episode> episodes;
        for (int number = first; number < first + count; ++number) {
            api::Episode episode;
            episode.id = QStringLiteral("a%1").arg(number);
            episode.number = number;
            episodes.append(episode);
        }
        return static_cast<bool>(repo->syncEpisodes(anime.slug, episodes, false));
    }

    bool watch(double number) {
        return static_cast<bool>(
            repo->setWatchState(QStringLiteral("a"), number, library::WatchState::Watched));
    }

    bool keep(double number) {
        return static_cast<bool>(
            repo->setEpisodeFile(QStringLiteral("a"), number,
                                 root.filePath(QStringLiteral("a%1.mkv").arg(number)), kGigabyte));
    }

    // With its file there, `path` of the folder or one of its own.
    bool store(double number, const QString& name = {}, qint64 size = kGigabyte) {
        const auto path =
            root.filePath(name.isEmpty() ? QStringLiteral("a%1.mkv").arg(number) : name);
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(QByteArray(2048, 'v')) > 0 &&
               repo->setEpisodeFile(QStringLiteral("a"), number, path, size);
    }

    // A bin that is a folder: nothing goes to the system's.
    void binIn(const QString& folder) {
        library = std::make_unique<library::LibraryService>(
            *repo, *api, nullptr,
            [folder](const QString& path,
                     qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                const auto to = QDir(folder).filePath(QFileInfo(path).fileName());
                return QFile::rename(path, to) ? std::expected<QString, platform::TrashProblem>(to)
                                               : std::unexpected(platform::TrashProblem::Refused);
            },
            [](const QString& from, const QString& path) { return QFile::rename(from, path); });
    }

    bool add(double number, TaskState state, qint64 done = 0, qint64 total = 0) {
        auto task = queue->create(QStringLiteral("a"), number, QStringLiteral("Anime"),
                                  api::Audio::Sub, downloads::TaskOrigin::Manual,
                                  root.filePath(QStringLiteral("Anime/a%1").arg(number)));
        if (!task) {
            return false;
        }
        task->state = state;
        task->bytesDone = done;
        task->bytesTotal = total;
        if (state == TaskState::Failed) {
            task->issue = downloads::TaskIssue::NoSource;
        }
        return static_cast<bool>(queue->save(*task));
    }

    // Without transfers there is no aria2, API or JDownloader traffic, and the queue refuses
    // new downloads as a test profile does. With them, aria2 is missing and the API a closed
    // port: a download is queued and then fails, without leaving the machine.
    void show(const QString& slug = QStringLiteral("a"), bool transfers = false,
              const app::LibraryModel* schedule = nullptr) {
        manager->start(transfers);
        view = std::make_unique<AnimeView>(
            app::Services{*api, *library, *manager, *player, *settings, {}, schedule});
        view->open(slug);
    }

    ~Fixture() {
        view.reset();
        if (manager) {
            manager->shutdown([] {});
        }
    }
};

QString value(const QVariantList& figures, const QString& caption) {
    for (const auto& figure : figures) {
        const auto map = figure.toMap();
        if (map.value(QStringLiteral("caption")).toString() == caption) {
            return map.value(QStringLiteral("value")).toString();
        }
    }
    return {};
}

// What a span shows, by its numbers; the place of the cards, as a dash.
QString shown(const app::EpisodeSpan& span) {
    QStringList rows;
    for (int row = 0; row < span.rowCount(); ++row) {
        const auto index = span.index(row);
        rows.append(
            span.data(index, app::EpisodeModel::CardsRole).toBool()
                ? QStringLiteral("-")
                : QString::number(span.data(index, app::EpisodeModel::NumberRole).toDouble()));
    }
    return rows.join(u' ');
}

qsizetype watchedIn(AnimeView& view) {
    return std::ranges::count(view.episodes()->episodes(), library::WatchState::Watched,
                              &library::EpisodeRecord::state);
}

} // namespace

class AnimeViewTest : public QObject {
    Q_OBJECT
private slots:
    // The main button follows the episode to watch next, through its download, to the end.
    void mainButtonFollowsTheNextEpisode_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<QList<double>>("watched");
        QTest::addColumn<QList<double>>("files");
        QTest::addColumn<int>("taskState"); // of episode 2; < 0: none
        QTest::addColumn<int>("action");
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("hint");
        // Where its download is, beside the button.
        QTest::addColumn<QString>("state");

        const int airing = int(api::AnimeStatus::Airing);
        const int finished = int(api::AnimeStatus::Finished);
        // Not begun, nothing on disk or on its way: the whole series.
        QTest::newRow("nothing yet")
            << finished << QList<double>{} << QList<double>{} << -1 << int(Action::DownloadAll)
            << QStringLiteral("Descargar todo (3)") << QString() << QString();
        QTest::newRow("on disk") << finished << QList<double>{} << QList<double>{1} << -1
                                 << int(Action::Play) << QStringLiteral("Ver ep. 1") << QString()
                                 << QString();
        QTest::newRow("started, next on disk")
            << finished << QList<double>{1} << QList<double>{2} << -1 << int(Action::Play)
            << QStringLiteral("Continuar ep. 2") << QString() << QString();
        QTest::newRow("a gap") << finished << QList<double>{1, 3} << QList<double>{1, 3} << -1
                               << int(Action::DownloadAll) << QStringLiteral("Descargar ep. 2")
                               << QString() << QString();
        QTest::newRow("queued") << finished << QList<double>{1} << QList<double>{1, 3}
                                << int(TaskState::Queued) << int(Action::PauseAll)
                                << QStringLiteral("Pausar descargas")
                                << QStringLiteral("Pausar la descarga del episodio 2")
                                << QStringLiteral("En cola (1.º)");
        QTest::newRow("downloading")
            << finished << QList<double>{1} << QList<double>{1, 3} << int(TaskState::Downloading)
            << int(Action::PauseAll) << QStringLiteral("Pausar · 45 %")
            << QStringLiteral("Pausar la descarga del episodio 2") << QString();
        QTest::newRow("paused") << finished << QList<double>{1} << QList<double>{1, 3}
                                << int(TaskState::Paused) << int(Action::ResumeAll)
                                << QStringLiteral("Reanudar descargas")
                                << QStringLiteral("Reanudar la descarga del episodio 2")
                                << QStringLiteral("En pausa · 45 %");
        QTest::newRow("failed") << finished << QList<double>{1} << QList<double>{1, 3}
                                << int(TaskState::Failed) << int(Action::Failed)
                                << QStringLiteral("Reintentar fallidos")
                                << QStringLiteral("Reintentar la descarga del episodio 2")
                                << QStringLiteral("Sin servidores disponibles.");
        QTest::newRow("all seen") << finished << QList<double>{1, 2, 3} << QList<double>{1} << -1
                                  << int(Action::Rewatch) << QStringLiteral("Volver a ver")
                                  << QString() << QString();
        QTest::newRow("all seen, the first not on disk")
            << finished << QList<double>{1, 2, 3} << QList<double>{3} << -1 << int(Action::Download)
            << QStringLiteral("Descargar ep. 1") << QString() << QString();
        QTest::newRow("all seen, one on its way again")
            << finished << QList<double>{1, 2, 3} << QList<double>{} << int(TaskState::Downloading)
            << int(Action::PauseAll) << QStringLiteral("Pausar · 45 %")
            << QStringLiteral("Pausar la descarga del episodio 2") << QString();
        // Up to date with an airing series: what is seen is not offered for download.
        QTest::newRow("up to date, missing on disk")
            << airing << QList<double>{1, 2, 3} << QList<double>{} << -1 << int(Action::Upcoming)
            << QString() << QString() << QString();
        // Up to date with an airing series and all episodes on disk: Upcoming (no button).
        QTest::newRow("up to date")
            << airing << QList<double>{1, 2, 3} << QList<double>{1, 2, 3} << -1
            << int(Action::Upcoming) << QString() << QString() << QString();
        // Paused between seasons, it still gets new episodes: as an airing one.
        QTest::newRow("up to date, between seasons")
            << int(api::AnimeStatus::Paused) << QList<double>{1, 2, 3} << QList<double>{1, 2, 3}
            << -1 << int(Action::Upcoming) << QString() << QString() << QString();
    }
    void mainButtonFollowsTheNextEpisode() {
        QFETCH(int, status);
        QFETCH(QList<double>, watched);
        QFETCH(QList<double>, files);
        QFETCH(int, taskState);
        QFETCH(int, action);
        QFETCH(QString, text);
        QFETCH(QString, hint);
        QFETCH(QString, state);
        Fixture f;
        QVERIFY(f.open(static_cast<api::AnimeStatus>(status)));
        for (const auto number : watched) {
            QVERIFY(f.watch(number));
        }
        for (const auto number : files) {
            QVERIFY(f.keep(number));
        }
        if (taskState >= 0) {
            QVERIFY(f.add(2, static_cast<TaskState>(taskState), 45, 100));
        }
        f.show();
        QCOMPARE(int(f.view->primaryAction()), action);
        QCOMPARE(f.view->primaryText(), text);
        QCOMPARE(f.view->primaryHint(), hint);
        QCOMPARE(f.view->primaryEnabled(), action != int(Action::Upcoming));
        QCOMPARE(value(f.view->figures(), QStringLiteral("Descarga")), state);
        if (taskState == int(TaskState::Paused)) {
            QCOMPARE(f.view->primaryProgress(), 0.45);
        }
    }

    // Everything watched and nothing on disk or on its way: nothing waits here, and the button
    // steps back to bringing the first one again, and says so. What is seen is never "Descargar
    // todo".
    void everythingWatchedWithNothingOnDisk_data() {
        QTest::addColumn<int>("first");
        QTest::addColumn<int>("count");
        QTest::addColumn<QString>("category");
        QTest::addColumn<QString>("text");
        QTest::newRow("from episode 1")
            << 1 << 3 << QStringLiteral("TV Anime") << QStringLiteral("Descargar ep. 1");
        QTest::newRow("with an episode 0")
            << 0 << 23 << QStringLiteral("TV Anime") << QStringLiteral("Descargar ep. 0");
        QTest::newRow("a film") << 1 << 1 << QStringLiteral("Película")
                                << QStringLiteral("Descargar película");
        QTest::newRow("a single episode")
            << 1 << 1 << QStringLiteral("OVA") << QStringLiteral("Descargar");
    }
    void everythingWatchedWithNothingOnDisk() {
        QFETCH(int, first);
        QFETCH(int, count);
        QFETCH(QString, category);
        QFETCH(QString, text);
        Fixture f;
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        QVERIFY(f.open(api::AnimeStatus::Finished, first, count, category));
        for (int number = first; number < first + count; ++number) {
            QVERIFY(f.watch(number));
        }
        f.show(QStringLiteral("a"), true);
        QCOMPARE(f.view->primaryAction(), Action::Download);
        QCOMPARE(f.view->primaryText(), text);
        QCOMPARE(f.view->primaryHint(), QString()); // the text says it all
        QVERIFY(f.view->primaryEnabled());
        QVERIFY(f.view->primaryQuiet());
        QVERIFY(!f.view->showSecondaryDownload());
        QCOMPARE(f.view->batchDownloadText(), QString());
        QCOMPARE(f.view->missingCount(), count); // the menu still brings them all back
        f.view->primary(); // no longer on disk: that one episode, and no other
        QCOMPARE(f.manager->tasks().size(), 1);
        QCOMPARE(f.manager->tasks().first().number, double(first));
    }

    // A series between seasons says so as the web does, and its header shows only the semantic
    // status chip alongside plain metadata.
    void aPausedSeriesIsBetweenSeasons() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Paused));
        f.show();
        QCOMPARE(f.view->statusText(), QStringLiteral("En pausa"));
        QCOMPARE(f.view->metaLine(), QStringLiteral("TV · 3 episodios"));
        QVERIFY(f.view->airing());
        // The side column repeats nothing of it.
        QVERIFY(f.view->details().isEmpty());

        Fixture unknown;
        QVERIFY(unknown.open(api::AnimeStatus::Unknown, 1, 1, QStringLiteral("Película")));
        unknown.show();
        QCOMPARE(unknown.view->statusText(), QString());
        QCOMPARE(unknown.view->metaLine(), QStringLiteral("Película"));

        Fixture finished;
        QVERIFY(finished.open(api::AnimeStatus::Finished));
        if (auto stored = finished.repo->anime(QStringLiteral("a")); stored && *stored) {
            auto record = **stored;
            record.startYear = 2026;
            QVERIFY(finished.repo->saveSnapshot(record));
        }
        finished.show();
        QCOMPARE(finished.view->statusText(), QStringLiteral("Finalizado"));
        QCOMPARE(finished.view->metaLine(), QStringLiteral("TV · 2026 · 3 episodios"));
        QVERIFY(finished.view->details().isEmpty()); // the year alone is in the header too
    }

    // A download that only waits to try again offers to try now, beside where it says so.
    void aWaitingDownloadCanTryNow() {
        const auto action = [](const QVariantList& figures) {
            for (const auto& figure : figures) {
                const auto map = figure.toMap();
                if (map.value(QStringLiteral("caption")).toString() == u"Descarga") {
                    return map.value(QStringLiteral("action")).toString();
                }
            }
            return QString();
        };
        const auto wait = [](Fixture& f, double number) {
            auto task = f.queue->create(QStringLiteral("a"), number, QStringLiteral("Anime"),
                                        api::Audio::Sub, downloads::TaskOrigin::Manual,
                                        f.root.filePath(QStringLiteral("Anime/a%1").arg(number)));
            if (!task) {
                return false;
            }
            task->state = TaskState::Waiting;
            task->issue = downloads::TaskIssue::Network;
            task->retryAt = QDateTime::currentDateTimeUtc().addSecs(600);
            return static_cast<bool>(f.queue->save(*task));
        };
        Fixture one;
        QVERIFY(one.open(api::AnimeStatus::Finished));
        QVERIFY(wait(one, 1));
        one.show();
        QCOMPARE(action(one.view->figures()), QStringLiteral("Reintentar ahora"));

        Fixture batch;
        QVERIFY(batch.open(api::AnimeStatus::Finished));
        QVERIFY(wait(batch, 1));
        QVERIFY(wait(batch, 2));
        batch.show();
        QCOMPARE(value(batch.view->figures(), QStringLiteral("Descarga")),
                 QStringLiteral("En espera · 0/2"));
        QCOMPARE(action(batch.view->figures()), QStringLiteral("Reintentar ahora"));

        // In line, it has nothing to retry.
        Fixture queued;
        QVERIFY(queued.open(api::AnimeStatus::Finished));
        QVERIFY(queued.add(1, TaskState::Queued));
        queued.show();
        QCOMPARE(action(queued.view->figures()), QString());
    }

    // A queued episode says how many wait their turn before it, other series' included.
    void queuedEpisodeKnowsItsPlace() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.keep(2));
        QVERIFY(f.keep(3));
        auto other = f.queue->create(QStringLiteral("b"), 1, QStringLiteral("Otro"),
                                     api::Audio::Sub, downloads::TaskOrigin::Manual,
                                     f.root.filePath(QStringLiteral("Anime/b1")));
        QVERIFY(other);
        QVERIFY(f.add(1, TaskState::Queued));
        f.show();
        QCOMPARE(f.view->primaryAction(), Action::PauseAll);
        QCOMPARE(f.view->primaryText(), QStringLiteral("Pausar descargas"));
        QCOMPARE(value(f.view->figures(), QStringLiteral("Descarga")),
                 QStringLiteral("En cola (2.º)"));
        QCOMPARE(f.view->statusText(), QStringLiteral("Finalizado"));
        QCOMPARE(f.view->metaLine(), QStringLiteral("TV · 3 episodios"));
    }

    // When every missing episode is already in the queue, the button pauses, resumes, or retries
    // the series; paused and failed tasks are never double-counted in missingCount.
    void mainButtonActsOnTheBatch() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        for (int number = 1; number <= 3; ++number) {
            QVERIFY(f.add(number, TaskState::Paused));
        }
        f.show();
        QCOMPARE(f.view->missingCount(), 0);
        QCOMPARE(f.view->primaryAction(), Action::ResumeAll);
        QCOMPARE(f.view->primaryText(), QStringLiteral("Reanudar descargas"));
        QCOMPARE(f.view->primaryHint(), QStringLiteral("Reanudar la descarga de 3 episodios"));
        const auto figures = f.view->figures();
        QCOMPARE(figures.size(), 1);
        QCOMPARE(value(figures, QStringLiteral("Descarga")), QStringLiteral("En pausa · 0/3"));

        Fixture queued;
        QVERIFY(queued.open(api::AnimeStatus::Finished));
        QVERIFY(queued.keep(3));
        QVERIFY(queued.add(1, TaskState::Queued));
        QVERIFY(queued.add(2, TaskState::Paused));
        queued.show();
        QCOMPARE(queued.view->missingCount(), 0);
        QCOMPARE(queued.view->primaryAction(), Action::PauseAll);
        QCOMPARE(queued.view->primaryText(), QStringLiteral("Pausar descargas"));
        QCOMPARE(value(queued.view->figures(), QStringLiteral("Descarga")),
                 QStringLiteral("En cola · 0/2"));

        Fixture failed;
        QVERIFY(failed.open(api::AnimeStatus::Finished));
        for (int number = 1; number <= 3; ++number) {
            QVERIFY(failed.add(number, TaskState::Failed));
        }
        failed.show();
        QCOMPARE(failed.view->missingCount(), 0);
        QCOMPARE(failed.view->primaryAction(), Action::Failed);
        QCOMPARE(failed.view->primaryText(), QStringLiteral("Reintentar fallidos"));
        QCOMPARE(value(failed.view->figures(), QStringLiteral("Con error")),
                 QStringLiteral("3 episodios"));
    }

    // Dual-Role ActionBar (Round 3): global DownloadAll stays stable when an individual episode
    // starts downloading/pausing/failing; switches to Play + secondary button once the next
    // episode is on disk; uses singular "Descargar ep. X" for 1 left; never hides downloads behind
    // Upcoming when caught up.
    void dualRoleActionBar() {
        // 1) 8 episodes, 0 on disk, idle -> "Descargar todo (8)".
        Fixture idle;
        QVERIFY(idle.open(api::AnimeStatus::Airing, 1, 8));
        idle.show();
        QCOMPARE(idle.view->primaryAction(), Action::DownloadAll);
        QCOMPARE(idle.view->primaryText(), QStringLiteral("Descargar todo (8)"));
        QCOMPARE(idle.view->batchDownloadText(), QStringLiteral("Descargar todo (8)"));
        QVERIFY(!idle.view->showSecondaryDownload());
        QCOMPARE(idle.view->missingCount(), 8);

        // 2) User clicks download on individual ep. 1 (23%) with 7 left -> stays DownloadAll
        //    "Descargar restantes (7)", NEVER mutating into "Pausar · 23 %".
        Fixture one_downloading;
        QVERIFY(one_downloading.open(api::AnimeStatus::Airing, 1, 8));
        QVERIFY(one_downloading.add(1, TaskState::Downloading, 23, 100));
        one_downloading.show();
        QCOMPARE(one_downloading.view->primaryAction(), Action::DownloadAll);
        QCOMPARE(one_downloading.view->primaryText(), QStringLiteral("Descargar restantes (7)"));
        QCOMPARE(one_downloading.view->batchDownloadText(),
                 QStringLiteral("Descargar restantes (7)"));
        QVERIFY(!one_downloading.view->showSecondaryDownload());
        QCOMPARE(one_downloading.view->missingCount(), 7);
        QVERIFY(one_downloading.view->hasDownloads());
        QCOMPARE(value(one_downloading.view->figures(), QStringLiteral("Descarga")),
                 QStringLiteral("Ep. 1 · 23 %"));

        // 3) Paused and failed individual tasks are NOT double-counted in missingCount.
        Fixture paused_and_failed;
        QVERIFY(paused_and_failed.open(api::AnimeStatus::Airing, 1, 8));
        QVERIFY(paused_and_failed.add(1, TaskState::Paused, 23, 100));
        QVERIFY(paused_and_failed.add(2, TaskState::Failed));
        paused_and_failed.show();
        QCOMPARE(paused_and_failed.view->missingCount(), 6);
        QCOMPARE(paused_and_failed.view->primaryAction(), Action::DownloadAll);
        QCOMPARE(paused_and_failed.view->primaryText(), QStringLiteral("Descargar restantes (6)"));
        paused_and_failed.view->episodes()->toggle(1, false);
        paused_and_failed.view->episodes()->toggle(2, false);
        QCOMPARE(paused_and_failed.view->episodes()->selectedMissing(), 0);

        // 4) Cancelled task counts as unqueued missing again.
        Fixture cancelled;
        QVERIFY(cancelled.open(api::AnimeStatus::Airing, 1, 8));
        QVERIFY(cancelled.add(1, TaskState::Cancelled));
        cancelled.show();
        QCOMPARE(cancelled.view->missingCount(), 8);
        QCOMPARE(cancelled.view->primaryText(), QStringLiteral("Descargar todo (8)"));

        // 5) 1 on disk + 7 missing -> Play "Ver ep. 1" + showSecondaryDownload=true.
        Fixture partial;
        QVERIFY(partial.open(api::AnimeStatus::Airing, 1, 8));
        QVERIFY(partial.keep(1));
        partial.show();
        QCOMPARE(partial.view->primaryAction(), Action::Play);
        QCOMPARE(partial.view->primaryText(), QStringLiteral("Ver ep. 1"));
        QVERIFY(partial.view->showSecondaryDownload());
        QCOMPARE(partial.view->batchDownloadText(), QStringLiteral("Descargar restantes (7)"));

        // 6) Singular phrasing: 1 missing episode -> "Descargar ep. 8", NEVER "Descargar todo (1)".
        Fixture one_left;
        QVERIFY(one_left.open(api::AnimeStatus::Airing, 1, 8));
        for (int n = 1; n <= 7; ++n) {
            QVERIFY(one_left.keep(n));
        }
        QVERIFY(one_left.watch(1));
        QVERIFY(one_left.repo->setWatchState(QStringLiteral("a"), 2, library::WatchState::Watching,
                                             60'000, 1'440'000));
        one_left.show();
        QCOMPARE(one_left.view->primaryAction(), Action::Play);
        QCOMPARE(one_left.view->primaryText(), QStringLiteral("Continuar ep. 2"));
        QVERIFY(one_left.view->showSecondaryDownload());
        QCOMPARE(one_left.view->batchDownloadText(), QStringLiteral("Descargar ep. 8"));
        // Left for the next one and back to it: it goes on at its minute.
        QVERIFY(one_left.repo->setWatchState(QStringLiteral("a"), 3, library::WatchState::Watching,
                                             5'000, 1'440'000));
        QVERIFY(
            one_left.repo->setWatchState(QStringLiteral("a"), 3, library::WatchState::Unwatched));
        one_left.show();
        QCOMPARE(one_left.view->primaryText(), QStringLiteral("Continuar ep. 2"));

        // 7) Caught-up airing (8/8 watched) with missing files -> Upcoming: all of it is seen.
        Fixture caught_up_airing;
        QVERIFY(caught_up_airing.open(api::AnimeStatus::Airing, 1, 8));
        for (int n = 1; n <= 8; ++n) {
            QVERIFY(caught_up_airing.watch(n));
        }
        caught_up_airing.show();
        QCOMPARE(caught_up_airing.view->primaryAction(), Action::Upcoming);
        QCOMPARE(caught_up_airing.view->primaryText(), QString());
        QVERIFY(!caught_up_airing.view->showSecondaryDownload());

        // 8) Single-episode film preserves direct Download / Downloading / Paused / Failed / Play.
        Fixture film;
        QVERIFY(film.open(api::AnimeStatus::Finished, 1, 1, QStringLiteral("Película")));
        QVERIFY(film.add(1, TaskState::Downloading, 45, 100));
        film.show();
        QCOMPARE(film.view->primaryAction(), Action::Downloading);
        QCOMPARE(film.view->primaryText(), QStringLiteral("Pausar · 45 %"));
        QVERIFY(!film.view->showSecondaryDownload());
    }

    // A refused download leaves the anime out of the library; a queued one brings it in, once.
    void onlyAQueuedDownloadJoinsTheLibrary() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.repo->setInLibrary(QStringLiteral("a"), false));
        f.show();
        QVERIFY(!f.view->inLibrary());
        QSignalSpy told(f.view->requests(), &DownloadRequests::told);
        QSignalSpy added(f.view.get(), &AnimeView::addedToLibrary);
        f.view->download(1); // "Las descargas están desactivadas en este perfil."
        QCOMPARE(told.size(), 1);
        QVERIFY(told.first().at(3).toBool());
        QCOMPARE(told.first().at(2).toString(), QString()); // nothing to undo
        QVERIFY(!f.view->inLibrary());
        QCOMPARE(added.size(), 0);

        Fixture g;
        QVERIFY(g.open(api::AnimeStatus::Finished));
        QVERIFY(g.repo->setInLibrary(QStringLiteral("a"), false));
        g.downloads = g.root.filePath(QStringLiteral("Anime"));
        g.show(QStringLiteral("a"), true);
        QSignalSpy joined(g.view.get(), &AnimeView::addedToLibrary);
        g.view->download(1);
        QVERIFY(g.view->inLibrary());
        QCOMPARE(joined.size(), 1);
        QCOMPARE(joined.first().at(0).toString(), QStringLiteral("a"));
        g.view->download(2); // already there: nothing more to say
        QCOMPARE(joined.size(), 1);
    }

    // Going back several episodes: from the one chosen on, none is watched nor under way, the page
    // offers that one, and one undo brings all of them back.
    void goesBackSeveralEpisodes() {
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 12));
        QVERIFY(f.repo->setWatchedThrough(slug, 9));
        QVERIFY(f.repo->setWatchState(slug, 10, library::WatchState::Watching, 600'000, 1'440'000));
        QVERIFY(f.keep(7) && f.keep(10));
        f.show();
        QTRY_VERIFY(!f.view->refreshing());
        QCOMPARE(f.view->primaryText(), QStringLiteral("Continuar ep. 10"));
        QVERIFY(!f.view->unwatchedBefore(7) && f.view->startedAfter(7));
        QVERIFY(f.view->startedAfter(9) && !f.view->startedAfter(10));
        QVERIFY(f.view->unwatchedBefore(12));
        const auto before = everythingIn(*f.db);

        QSignalSpy offers(f.view.get(), &AnimeView::undoable);
        f.view->markUnwatchedFrom(7);
        QCOMPARE(offers.size(), 1);
        QCOMPARE(offers.first().first().toString(),
                 QStringLiteral("Episodios 7–10 marcados como no vistos"));
        QCOMPARE(watchedIn(*f.view), 6);
        QCOMPARE(f.repo->episode(slug, 10)->value().positionMs, 0);
        QCOMPARE(f.view->primaryText(), QStringLiteral("Continuar ep. 7"));
        f.view->undo();
        COMPARE_LIBRARY(everythingIn(*f.db), before);
        QCOMPARE(f.view->primaryText(), QStringLiteral("Continuar ep. 10"));

        f.view->markUnwatchedFrom(10); // that one alone
        QCOMPARE(offers.last().first().toString(),
                 QStringLiteral("Episodio 10 marcado como no visto"));
        offers.clear();
        f.view->markUnwatchedFrom(11); // nothing there to go back over
        QCOMPARE(offers.size(), 0);

        // Not watched, though left at a minute: that minute goes, and comes back.
        QVERIFY(f.repo->setWatchState(slug, 12, library::WatchState::Unwatched, 60'000, 1'440'000));
        f.library->announce(slug);
        const auto left = everythingIn(*f.db);
        f.view->markUnwatchedFrom(12);
        QCOMPARE(f.repo->episode(slug, 12)->value().positionMs, 0);
        QCOMPARE(offers.size(), 1);
        f.view->undo();
        COMPARE_LIBRARY(everythingIn(*f.db), left);
    }

    // Marks by hand and their undo: the history says each one once, and undone, all of it is as
    // it was, the day an episode was watched included.
    void marksAndTheirUndoLeaveTheHistoryCoherent() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 6));
        QVERIFY(f.watch(1));
        QVERIFY(f.repo->setWatchState(QStringLiteral("a"), 3, library::WatchState::Watching,
                                      600'000, 1'440'000));
        QVERIFY(f.db->run(QStringLiteral(
            "INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, "
            "finished) VALUES ('a', 1, 'player', 1000, 1441000, 1440000, 1)")));
        QVERIFY(f.db->run(QStringLiteral("UPDATE episode SET state_at = number * 1000")));
        const auto rows = [&f](const QString& sql) {
            QStringList rows;
            auto query = f.db->run(sql);
            while (query && query->next()) {
                rows.append(query->value(0).toString());
            }
            return rows;
        };
        const auto history = [&rows] {
            return rows(QStringLiteral("SELECT source || ' ' || CAST(number AS INTEGER) FROM "
                                       "viewing ORDER BY source, number"));
        };
        const auto everything = [&rows] {
            return rows(QStringLiteral("SELECT id || source || number || ended_at FROM viewing "
                                       "ORDER BY id")) +
                   rows(QStringLiteral("SELECT number || '/' || state || '/' || position_ms || "
                                       "'/' || duration_ms || '/' || COALESCE(state_at, '') FROM "
                                       "episode ORDER BY number"));
        };
        f.show();
        const QStringList played{QStringLiteral("player 1")};
        const auto start = everything();
        f.view->markWatchedThrough(4);
        f.view->undo();
        QCOMPARE(everything(), start);

        f.view->markWatchedThrough(4);
        QCOMPARE(history(), (QStringList{QStringLiteral("marked 2"), QStringLiteral("marked 3"),
                                         QStringLiteral("marked 4"), QStringLiteral("player 1")}));
        f.view->markWatchedThrough(4); // again: nothing new to say
        QCOMPARE(history().size(), 4);
        const auto four = everything();
        f.view->markAllWatched();
        QCOMPARE(history().size(), 6);
        f.view->undo();
        QCOMPARE(everything(), four);
        f.view->markAllUnwatched();
        QCOMPARE(history(), played); // what was really played stays
        f.view->undo();
        QCOMPARE(everything(), four);
        f.view->episodes()->toggle(2, false);
        f.view->episodes()->toggle(3, false);
        f.view->markSelection(false);
        QCOMPARE(history(), (QStringList{QStringLiteral("marked 4"), QStringLiteral("player 1")}));
        f.view->undo();
        QCOMPARE(everything(), four);
    }

    void scoreAndNoteAreThePersons() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.repo->setInLibrary(QStringLiteral("a"), false));
        f.show();
        QCOMPARE(f.view->ownScore(), 0);
        QCOMPARE(f.view->ownScoreText(), QStringLiteral("Sin puntuar"));
        QSignalSpy record(f.view.get(), &AnimeView::recordChanged);
        QSignalSpy header(f.view.get(), &AnimeView::headerChanged);
        QSignalSpy joined(f.view.get(), &AnimeView::addedToLibrary);
        f.view->setNote(QStringLiteral("  \n")); // nothing to keep
        f.view->setOwnScore(11);
        f.view->setOwnScore(-1);
        QTest::qWait(20);
        QCOMPARE(record.size(), 0);
        QVERIFY(!f.view->inLibrary());

        f.view->setOwnScore(8); // scoring it is a way of keeping it
        QVERIFY(f.view->inLibrary());
        QCOMPARE(joined.size(), 1);
        QCOMPARE(f.view->ownScore(), 8);
        QCOMPARE(f.view->ownScoreText(), QStringLiteral("8 de 10"));
        QTRY_COMPARE(record.size(), 1);
        header.clear();
        f.view->setNote(QStringLiteral("  Hasta el arco 2.\nVolver en verano. "));
        QCOMPARE(f.view->note(), QStringLiteral("Hasta el arco 2.\nVolver en verano."));
        QTRY_COMPARE(record.size(), 2);
        QCOMPARE(header.size(), 0);
        QCOMPARE(joined.size(), 1);

        // It is there the next time, and it goes with the work.
        AnimeView again(
            app::Services{*f.api, *f.library, *f.manager, *f.player, *f.settings, {}, nullptr});
        again.open(QStringLiteral("a"));
        QCOMPARE(again.ownScore(), 8);
        QCOMPARE(again.note(), f.view->note());
        f.view->setOwnScore(0);
        QCOMPARE(f.view->ownScoreText(), QStringLiteral("Sin puntuar"));
        f.view->setOwnScore(6);
        QVERIFY(f.library->remove(QStringLiteral("a")));
        QCOMPARE(f.view->ownScore(), 0);
        QCOMPARE(f.view->note(), QString());
    }

    // The page's own history: that of the anime it shows, with the page's undo.
    void itsHistoryFollowsThePage() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show();
        auto* history = f.view->history();
        history->setActive(true);
        QVERIFY(history->empty());
        f.view->markWatchedThrough(3);
        QTRY_COMPARE(history->rowCount(), 1);
        QCOMPARE(history->data(history->index(0), app::HistoryView::TextRole).toString(),
                 QStringLiteral("3 episodios marcados como vistos"));
        QSignalSpy undoable(f.view.get(), &AnimeView::undoable);
        history->remove(0);
        QCOMPARE(undoable.size(), 1);
        QVERIFY(history->empty());
        QVERIFY(f.view->watchedProgress() == 1); // it only tells
        f.view->undo();
        QTRY_COMPARE(history->rowCount(), 1);
        f.view->open(QStringLiteral("b"));
        QVERIFY(history->empty());
    }

    // Opened with neither a saved record nor a card, the page still adds what the API told it.
    void addsFromTheLoadedDetail() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QFile fixture(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/anime.json"));
        QVERIFY(fixture.open(QIODevice::ReadOnly));
        api::ResponseCache(f.root.path())
            .write(QUrl(QStringLiteral("http://127.0.0.1:1/anime/sousou-no-frieren")),
                   fixture.readAll());
        f.show(QStringLiteral("sousou-no-frieren"));
        QVERIFY(!f.view->loaded()); // no record: only the API's answer, from its saved copy
        QCOMPARE(f.view->title(), QString());
        QSignalSpy added(f.view.get(), &AnimeView::addedToLibrary);
        f.view->joinLibrary();
        QVERIFY(f.view->inLibrary());
        QCOMPARE(added.size(), 1);
        QCOMPARE(f.view->title(), QStringLiteral("Sousou no Frieren"));
    }

    // The detail and the episodes are asked for at once and either may answer first: an anime
    // never seen before shows both, its episodes waiting for the detail that saves it.
    void loadsTheDetailAndTheEpisodesAtOnce_data() {
        QTest::addColumn<int>("detailDelay");
        QTest::addColumn<int>("episodesDelay");
        QTest::newRow("episodes first") << 600 << 0;
        QTest::newRow("detail first") << 0 << 600;
    }

    void loadsTheDetailAndTheEpisodesAtOnce() {
        QFETCH(int, detailDelay);
        QFETCH(int, episodesDelay);
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kFrieren, frierenDetail(), detailDelay);
        serve(server, kFrierenEpisodes, kTwoEpisodes, episodesDelay);
        Fixture f;
        f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show(QStringLiteral("sousou-no-frieren"));
        QTRY_COMPARE(server.count(kFrierenEpisodes), 1);
        QCOMPARE(server.count(kFrieren), 1);
        if (detailDelay > 0) {
            // Asked for before the detail answered; they wait for it.
            QVERIFY(!f.view->loaded());
            QVERIFY(f.view->refreshing());
            QCOMPARE(f.view->primaryAction(), Action::None);
        }
        QTRY_VERIFY(!f.view->refreshing());
        QVERIFY(f.view->loaded());
        QCOMPARE(f.view->title(), QStringLiteral("Sousou no Frieren"));
        QVERIFY(!f.view->scoreText().isEmpty());
        QCOMPARE(f.view->episodes()->total(), 2);
        QCOMPARE(f.view->primaryAction(), Action::DownloadAll);
        QVERIFY(f.view->problem().isEmpty());
        QVERIFY(!f.view->inLibrary());
        QCOMPARE(server.count(kFrierenEpisodes), 1);
    }

    // Another anime opened while one loads: the page shows only the new one, and the first
    // one's answers are still saved for when it is opened again.
    void anotherAnimeOpenedMidLoad() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kFrieren, frierenDetail(), 300);
        serve(server, kFrierenEpisodes, kTwoEpisodes, 300);
        Fixture f;
        f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show(QStringLiteral("sousou-no-frieren"));
        QTRY_COMPARE(server.count(kFrierenEpisodes), 1);
        f.view->open(QStringLiteral("a"));
        QTRY_VERIFY(!f.library->isRefreshing(QStringLiteral("sousou-no-frieren")));
        QTRY_COMPARE(f.repo->episodes(QStringLiteral("sousou-no-frieren"))->size(), 2);
        QTRY_VERIFY(!f.view->refreshing());
        QCOMPARE(f.view->slug(), QStringLiteral("a"));
        QCOMPARE(f.view->title(), QStringLiteral("Anime"));
        QCOMPARE(f.view->episodes()->total(), 3);
        QVERIFY(f.view->scoreText().isEmpty());
        QCOMPARE(f.view->related()->rowCount(), 0);
        QVERIFY(f.view->problem().isEmpty()); // its own detail failed, but its episodes are here
    }

    // Downloads go to the anime's own folder: named by its title, or the one its files are in.
    void folderIsTheWorks() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show();
        QCOMPARE(f.view->downloadFolder(),
                 QDir::toNativeSeparators(f.root.filePath(QStringLiteral("Anime/Anime"))));
        QVERIFY(!f.view->hasFolder());
        const auto kept = f.root.filePath(QStringLiteral("Anime/a"));
        QVERIFY(QDir().mkpath(kept));
        QVERIFY(f.repo->setEpisodeFile(QStringLiteral("a"), 1, kept + QStringLiteral("/1.mkv"), 1));
        // As a finished download is announced (AppController on taskCompleted).
        f.library->announce(QStringLiteral("a"));
        QCOMPARE(f.view->downloadFolder(), QDir::toNativeSeparators(kept));
        QVERIFY(f.view->hasFolder());
    }

    // Told as the library has it, and again once its disk says that the folder is gone from it.
    // What another anime was asked for says nothing of this one.
    void folderIsToldAgainWhenItsDiskAnswers() {
        testing::SleepingDisk disk;
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        const auto gone = f.root.filePath(QStringLiteral("Anime/a"));
        QVERIFY(f.repo->setEpisodeFile(QStringLiteral("a"), 1, gone + QStringLiteral("/1.mkv"), 1));
        f.library->setWhereabouts(disk.whereabouts());
        disk.sleep();
        f.show();
        QCOMPARE(f.view->downloadFolder(), QDir::toNativeSeparators(gone));
        QVERIFY(!f.view->hasFolder());
        QTest::qWait(20);
        QSignalSpy folder_spy(f.view.get(), &AnimeView::downloadFolderChanged);
        disk.wake();
        QTRY_COMPARE(folder_spy.size(), 1);
        const auto now = f.root.filePath(QStringLiteral("Anime/Anime"));
        QCOMPARE(f.view->downloadFolder(), QDir::toNativeSeparators(now));
        QVERIFY(!f.view->hasFolder());
        QVERIFY(QDir().mkpath(gone));
        QVERIFY(f.view->hasFolder()); // the first time it is asked

        disk.sleep();
        QVERIFY(f.view->hasFolder()); // as it was
        f.view->open(QStringLiteral("b"));
        QVERIFY(!f.view->hasFolder());
        disk.wake();
        util::pool().waitForDone();
        QTest::qWait(20);
        QVERIFY(!f.view->hasFolder());
    }

    // One episode is named, several are counted; the bar's figures say only what applies, and a
    // failed task is not double-counted as unqueued missing.
    void textsAndFigures() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 4));
        QVERIFY(f.watch(1));
        QVERIFY(f.keep(1));
        QVERIFY(f.keep(2));
        QVERIFY(f.add(3, TaskState::Failed));
        f.show();
        QCOMPARE(f.view->alternativeTitle(), QString()); // only punctuation and case differ
        QCOMPARE(f.view->primaryText(), QStringLiteral("Continuar ep. 2"));
        QVERIFY(f.view->showSecondaryDownload());
        QCOMPARE(f.view->batchDownloadText(), QStringLiteral("Descargar ep. 4"));
        QCOMPARE(f.view->missingCount(), 1);
        const auto figures = f.view->figures();
        QCOMPARE(value(figures, QStringLiteral("Vistos")), QStringLiteral("1/4"));
        QCOMPARE(value(figures, QStringLiteral("En disco")), QStringLiteral("2/4 · 2,0 GB"));
        QCOMPARE(value(figures, QStringLiteral("Con error")), QStringLiteral("1 episodio"));
        QVERIFY(value(figures, QStringLiteral("Descargando")).isEmpty());

        auto* episodes = f.view->episodes();
        episodes->toggle(3, false); // failed task is already in queue, not unqueued missing
        QCOMPARE(episodes->selectedMissing(), 0);
        QCOMPARE(episodes->downloadText(), QStringLiteral("Descargar"));
        episodes->toggle(4, false);
        QCOMPARE(episodes->selectedMissing(), 1);
        QCOMPARE(episodes->downloadText(), QStringLiteral("Descargar ep. 4"));
        episodes->clearSelection();
        QCOMPARE(app::EpisodeModel::countText({4, 5, 6, 7, 8, 9, 10}),
                 QStringLiteral("7 episodios"));
    }

    // Watched to its end and still on disk, what it takes can go from its page: that and no
    // other's.
    void offersToCleanWhatWasWatchedWhole() {
        const auto on_disk = QStringLiteral("En disco");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 3));
        QVERIFY(f.repo->setWatchedThrough(QStringLiteral("a"), 2));
        QVERIFY(f.store(1) && f.store(3));
        f.show();
        const auto action = [&on_disk](const Fixture& of) {
            for (const auto& figure : of.view->figures()) {
                const auto map = figure.toMap();
                if (map.value(QStringLiteral("caption")).toString() == on_disk) {
                    return map.value(QStringLiteral("action")).toString();
                }
            }
            return QString();
        };
        QCOMPARE(action(f), QString()); // the third is still to be watched
        f.view->markWatched(3);
        QCOMPARE(value(f.view->figures(), on_disk), QStringLiteral("2/3"));
        QCOMPARE(action(f), QStringLiteral("Mover a la Papelera · 2,0 GB"));

        // One on its way back is not cleaned, so nothing is offered as if all of them went.
        Fixture q;
        QVERIFY(q.open(api::AnimeStatus::Finished, 1, 3));
        QVERIFY(q.repo->setWatchedThrough(QStringLiteral("a"), 3));
        QVERIFY(q.store(1) && q.store(3) && q.add(2, TaskState::Paused));
        q.show();
        QCOMPARE(action(q), QString());
        QCOMPARE(value(q.view->figures(), on_disk), QStringLiteral("2/3 · 2,0 GB"));

        // Of one that still airs, all there is is not all there will be; nor is it when as many as
        // it will have are watched, as a special may be one of them.
        Fixture g;
        QVERIFY(g.open(api::AnimeStatus::Airing, 0, 2));
        QVERIFY(g.repo->setWatchedThrough(QStringLiteral("a"), 2));
        QVERIFY(g.store(2));
        auto anime = g.repo->anime(QStringLiteral("a"))->value();
        QVERIFY(g.db->run(QStringLiteral("UPDATE anime SET episode_count = NULL"))); // nor known
        g.show();
        QCOMPARE(value(g.view->figures(), on_disk), QStringLiteral("1/3 · 1,0 GB"));
        anime.episodeCount = 4;
        QVERIFY(g.repo->saveSnapshot(anime));
        g.library->announce(QStringLiteral("a"));
        QCOMPARE(value(g.view->figures(), on_disk), QStringLiteral("1/4 · 1,0 GB"));
        anime.episodeCount = 3;
        QVERIFY(g.repo->saveSnapshot(anime));
        g.library->announce(QStringLiteral("a"));
        QCOMPARE(value(g.view->figures(), on_disk), QStringLiteral("1/3 · 1,0 GB"));
        QCOMPARE(action(g), QString());
        anime.status = api::AnimeStatus::Finished;
        QVERIFY(g.repo->saveSnapshot(anime));
        g.library->announce(QStringLiteral("a"));
        QCOMPARE(action(g), QStringLiteral("Mover a la Papelera · 1,0 GB"));

        // A special that nobody announced and is yet to be seen, though it is not on the disk.
        Fixture s;
        QVERIFY(s.open(api::AnimeStatus::Finished, 0, 3));
        anime = s.repo->anime(QStringLiteral("a"))->value();
        anime.episodeCount = 2;
        QVERIFY(s.repo->saveSnapshot(anime) && s.watch(1) && s.watch(2) && s.store(1) &&
                s.store(2));
        s.show();
        QCOMPARE(action(s), QString());
        QCOMPARE(value(s.view->figures(), on_disk), QStringLiteral("2/3 · 2,0 GB"));
        QVERIFY(s.watch(0));
        s.library->announce(QStringLiteral("a"));
        QCOMPARE(action(s), QStringLiteral("Mover a la Papelera · 2,0 GB"));

        // What is not there cannot be moved: a disk that is out, for one.
        g.library->setWhereabouts({.of = [](const QString&) { return library::FileState::Away; }});
        g.library->verifyFiles();
        QCOMPARE(action(g), QString());
        QCOMPARE(value(g.view->figures(), on_disk),
                 QStringLiteral("1/3 · 1,0 GB · El disco no está conectado"));
    }

    // One file with several episodes is one file: once in what it takes, and back once. While
    // another anime has it too, it stays.
    void cleansAFileOfSeveralEpisodesOnce() {
        const auto slug = QStringLiteral("a");
        const auto on_disk = QStringLiteral("En disco");
        const auto one = QStringLiteral("1-2.mkv");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 2));
        const auto bin = f.root.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(bin));
        f.binIn(bin);
        QVERIFY(f.repo->setWatchedThrough(slug, 2));
        QVERIFY(f.store(1, one, 2048) && f.store(2, one, 2048));
        const auto whole = everythingIn(*f.db);
        f.show();
        const auto action = [&] {
            for (const auto& figure : f.view->figures()) {
                if (figure.toMap().value(QStringLiteral("caption")).toString() == on_disk) {
                    return figure.toMap().value(QStringLiteral("action")).toString();
                }
            }
            return QString();
        };
        QCOMPARE(action(), QStringLiteral("Mover a la Papelera · 2 KB"));
        QSignalSpy offers(f.view.get(), &AnimeView::undoable);
        QSignalSpy said(f.view.get(), &AnimeView::message);
        f.view->trashWatched();
        QVERIFY(offers.size() == 1 && offers.first().first().toString().startsWith(
                                          QStringLiteral("2 episodios en la Papelera · ")));
        f.view->undo();
        QCOMPARE(said.size(), 0);
        COMPARE_LIBRARY(everythingIn(*f.db), whole);
        QCOMPARE(action(), QStringLiteral("Mover a la Papelera · 2 KB"));

        library::AnimeRecord other;
        other.slug = QStringLiteral("b");
        other.title = QStringLiteral("Other");
        QVERIFY(f.repo->saveSnapshot(other) && f.repo->setInLibrary(other.slug, true));
        api::Episode episode;
        episode.number = 1;
        QVERIFY(f.repo->syncEpisodes(other.slug, {episode}, false));
        QVERIFY(f.repo->setEpisodeFile(other.slug, 1, f.root.filePath(one), 2048));
        f.library->announce(slug);
        QCOMPARE(action(), QString());
        QCOMPARE(value(f.view->figures(), on_disk), QStringLiteral("2/2 · 2 KB"));
        // From the menu, which offers the watched ones of any anime: it says why it stays.
        f.view->trashWatched();
        QCOMPARE(said.size(), 1);
        QCOMPARE(said.first().first().toString(),
                 QStringLiteral("Un archivo sigue en el disco: contiene otros episodios."));
        QVERIFY(QFile::exists(f.root.filePath(one)));
    }

    // It counts on what the anime will have, as the cards of the library: not whole while some are
    // to come, and with nothing to mark as watched.
    void countsOnWhatItWillHave() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Airing, 1, 10));
        auto anime = f.repo->anime(QStringLiteral("a"))->value();
        anime.episodeCount = 12;
        QVERIFY(f.repo->saveSnapshot(anime));
        QVERIFY(f.repo->setWatchedThrough(QStringLiteral("a"), 9));
        QVERIFY(f.keep(9) && f.keep(10));
        f.show();
        QCOMPARE(value(f.view->figures(), QStringLiteral("Vistos")), QStringLiteral("9/12"));
        QCOMPARE(value(f.view->figures(), QStringLiteral("En disco")),
                 QStringLiteral("2/12 · 2,0 GB"));
        QCOMPARE(f.view->watchedProgress(), 0.75);
        QVERIFY(f.view->unwatchedLeft());
        f.view->markWatched(10);
        QCOMPARE(value(f.view->figures(), QStringLiteral("Vistos")), QStringLiteral("10/12"));
        QVERIFY(!f.view->unwatchedLeft());

        // One more than it was said to have: those there are.
        anime.episodeCount = 8;
        QVERIFY(f.repo->saveSnapshot(anime));
        f.library->announce(QStringLiteral("a"));
        QCOMPARE(value(f.view->figures(), QStringLiteral("Vistos")), QStringLiteral("10/10"));
        QCOMPARE(f.view->watchedProgress(), 1.0);
    }

    // Rich Catalog detail properties: genreChips ({name, slug}), sourceUrl, mature, scoreText,
    // Emisión date formatting, and what the header does not say in details(), with
    // offline fallback.
    void richCatalogDetailsAndAttribution() {
        const auto detailValue = [](const QVariantList& rows, const QString& label) {
            for (const auto& item : rows) {
                const auto map = item.toMap();
                if (map.value(QStringLiteral("label")).toString() == label) {
                    return map.value(QStringLiteral("value")).toString();
                }
            }
            return QString();
        };

        // 1) Full online detail from the Frieren fixture.
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kFrieren, frierenDetail(), 0);
        serve(server, kFrierenEpisodes, kTwoEpisodes, 0);
        Fixture online;
        online.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(online.open(api::AnimeStatus::Finished));
        online.show(QStringLiteral("sousou-no-frieren"));
        QTRY_VERIFY(!online.view->refreshing());

        QCOMPARE(online.view->scoreText(), QStringLiteral("9,25"));
        QCOMPARE(online.view->sourceUrl(),
                 QStringLiteral("https://animeav1.com/media/sousou-no-frieren"));
        QVERIFY(!online.view->mature());

        const auto chips = online.view->genreChips();
        QCOMPARE(chips.size(), 4);
        QCOMPARE(chips.at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Aventura"));
        QCOMPARE(chips.at(0).toMap().value(QStringLiteral("slug")).toString(),
                 QStringLiteral("aventura"));
        QCOMPARE(chips.at(2).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Fantasía"));
        QCOMPARE(chips.at(2).toMap().value(QStringLiteral("slug")).toString(),
                 QStringLiteral("fantasia"));

        const auto rows = online.view->details();
        QCOMPARE(rows.size(), 2); // type, state, episodes and score are in the header
        QCOMPARE(detailValue(rows, QStringLiteral("Emisión")),
                 QStringLiteral("Sep 2023 – Mar 2024"));
        QCOMPARE(detailValue(rows, QStringLiteral("Votos")), QStringLiteral("917.992 en AnimeAV1"));

        // 2) Mature anime with same-year range, 4-digit vote grouping ("1.842"), and 7,4.
        constexpr auto kMatureBody =
            R"({"data":{"id":"42","slug":"mature-show","title":"Mature Show",)"
            R"("synopsis":"Sinopsis.","posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,)"
            R"("category":{"id":"1","name":"TV Anime","slug":"tv-anime"},"status":"AIRING",)"
            R"("startDate":"2026-10-01T00:00:00.000Z","endDate":"2026-12-24T00:00:00.000Z",)"
            R"("mature":true,"alternativeTitle":null,"trailerUrl":null,"nextEpisodeAt":null,)"
            R"("episodeCount":8,"score":7.4,"votes":1842,)"
            R"("sourceUrl":"https://animeav1.com/media/mature-show",)"
            R"("genres":[{"id":"1","name":"Acción","slug":"accion"}],"relations":[]}})";
        serve(server, "/api/v1/anime/mature-show", kMatureBody, 0);
        serve(server, "/api/v1/anime/mature-show/episodes", kTwoEpisodes, 0);
        online.view->open(QStringLiteral("mature-show"));
        QTRY_VERIFY(!online.view->refreshing());
        QVERIFY(online.view->mature());
        QCOMPARE(online.view->scoreText(), QStringLiteral("7,4"));
        QCOMPARE(online.view->sourceUrl(),
                 QStringLiteral("https://animeav1.com/media/mature-show"));
        const auto mature_rows = online.view->details();
        QCOMPARE(detailValue(mature_rows, QStringLiteral("Emisión")),
                 QStringLiteral("Oct – Dic 2026"));
        QCOMPARE(online.view->metaLine(), QStringLiteral("TV · 2026 · 8 episodios"));
        QCOMPARE(detailValue(mature_rows, QStringLiteral("Votos")),
                 QStringLiteral("1.842 en AnimeAV1"));

        // 3) A single vote and startDate-only ("Oct 2026").
        constexpr auto kSingleVoteBody =
            R"({"data":{"id":"43","slug":"single-vote","title":"Single Vote",)"
            R"("synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,)"
            R"("category":{"id":"2","name":"ONA","slug":"ona"},"status":"UPCOMING",)"
            R"("startDate":"2026-10-05T00:00:00.000Z","endDate":null,)"
            R"("mature":false,"alternativeTitle":null,"trailerUrl":null,"nextEpisodeAt":null,)"
            R"("episodeCount":null,"score":7.4,"votes":1,)"
            R"("sourceUrl":"https://animeav1.com/media/single-vote",)"
            R"("genres":[],"relations":[]}})";
        serve(server, "/api/v1/anime/single-vote", kSingleVoteBody, 0);
        serve(server, "/api/v1/anime/single-vote/episodes",
              R"({"data":[],"meta":{"page":1,"perPage":50,"totalPages":0,"totalRecords":0,)"
              R"("firstNumber":null,"lastNumber":null}})",
              0);
        online.view->open(QStringLiteral("single-vote"));
        QTRY_VERIFY(!online.view->refreshing());
        const auto single_rows = online.view->details();
        QCOMPARE(online.view->metaLine(), QStringLiteral("ONA · 2026"));
        QCOMPARE(online.view->statusText(), QStringLiteral("Próximamente"));
        QCOMPARE(detailValue(single_rows, QStringLiteral("Emisión")), QStringLiteral("Oct 2026"));
        QCOMPARE(detailValue(single_rows, QStringLiteral("Votos")),
                 QStringLiteral("1 en AnimeAV1"));

        // 4) A score with no votes: the header says it all ("8").
        constexpr auto kScoreOnlyBody =
            R"({"data":{"id":"44","slug":"score-only","title":"Score Only",)"
            R"("synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,)"
            R"("category":{"id":"1","name":"TV Anime","slug":"tv-anime"},"status":"AIRING",)"
            R"("startDate":"2026-04-01T00:00:00.000Z","endDate":"2026-04-01T00:00:00.000Z",)"
            R"("mature":false,"alternativeTitle":null,"trailerUrl":null,"nextEpisodeAt":null,)"
            R"("episodeCount":null,"score":8.0,"votes":null,)"
            R"("sourceUrl":"https://animeav1.com/media/score-only",)"
            R"("genres":[],"relations":[]}})";
        serve(server, "/api/v1/anime/score-only", kScoreOnlyBody, 0);
        serve(server, "/api/v1/anime/score-only/episodes",
              R"({"data":[],"meta":{"page":1,"perPage":50,"totalPages":0,"totalRecords":0,)"
              R"("firstNumber":null,"lastNumber":null}})",
              0);
        online.view->open(QStringLiteral("score-only"));
        QTRY_VERIFY(!online.view->refreshing());
        QCOMPARE(online.view->scoreText(), QStringLiteral("8"));
        const auto score_only_rows = online.view->details();
        QCOMPARE(detailValue(score_only_rows, QStringLiteral("Emisión")),
                 QStringLiteral("Abr 2026"));
        QCOMPARE(detailValue(score_only_rows, QStringLiteral("Votos")), QString());

        // 5) Offline fallback: stored genres split & slugified, the year in the header, no row
        // that repeats it.
        Fixture offline;
        QVERIFY(offline.open(api::AnimeStatus::Finished, 1, 12));
        if (auto stored = offline.repo->anime(QStringLiteral("a")); stored && *stored) {
            auto record = **stored;
            record.genres = QStringLiteral("Acción, Ciencia Ficción");
            record.startYear = 2025;
            QVERIFY(offline.repo->saveSnapshot(record));
        }
        offline.show();
        QCOMPARE(offline.view->scoreText(), QString());
        QCOMPARE(offline.view->sourceUrl(), QString());
        QVERIFY(!offline.view->mature());
        const auto offline_chips = offline.view->genreChips();
        QCOMPARE(offline_chips.size(), 2);
        QCOMPARE(offline_chips.at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Acción"));
        QCOMPARE(offline_chips.at(0).toMap().value(QStringLiteral("slug")).toString(),
                 QStringLiteral("accion"));
        QCOMPARE(offline_chips.at(1).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Ciencia Ficción"));
        QCOMPARE(offline_chips.at(1).toMap().value(QStringLiteral("slug")).toString(),
                 QStringLiteral("ciencia-ficcion"));
        QCOMPARE(offline.view->metaLine(), QStringLiteral("TV · 2025 · 12 episodios"));
        QVERIFY(offline.view->details().isEmpty());
    }

    void singleEpisodeFilmCopyAndIsolatedShellGuards() {
        // Single-episode film uses singular watched/unwatched phrasing rather than "Todo marcado".
        Fixture film;
        QVERIFY(film.open(api::AnimeStatus::Finished, 1, 1, QStringLiteral("Película")));
        film.show();
        QSignalSpy undo_spy(film.view.get(), &AnimeView::undoable);
        film.view->markAllWatched();
        QCOMPARE(undo_spy.size(), 1);
        QCOMPARE(undo_spy.last().first().toString(), QStringLiteral("Marcado como visto"));
        film.view->markAllUnwatched();
        QCOMPARE(undo_spy.size(), 2);
        QCOMPARE(undo_spy.last().first().toString(), QStringLiteral("Marcado como no visto"));

        // Isolated profile blocks openFolder, showFile, openTrailer and openSource.
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        constexpr auto kWithLinks =
            R"({"data":{"id":"1","slug":"a","title":"Anime",)"
            R"("synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,)"
            R"("category":{"id":"1","name":"TV Anime","slug":"tv-anime"},"status":"FINISHED",)"
            R"("startDate":null,"endDate":null,"mature":false,"alternativeTitle":null,)"
            R"("trailerUrl":"https://youtube.com/watch?v=test","nextEpisodeAt":null,)"
            R"("episodeCount":1,"score":null,"votes":null,)"
            R"("sourceUrl":"https://animeav1.com/media/a","genres":[],"relations":[]}})";
        serve(server, "/api/v1/anime/a", kWithLinks, 0);
        serve(server, "/api/v1/anime/a/episodes", kTwoEpisodes, 0);

        Fixture guarded;
        guarded.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(guarded.open(api::AnimeStatus::Finished, 1, 2));
        QVERIFY(guarded.keep(1));
        QFile video(guarded.root.filePath(QStringLiteral("a1.mkv")));
        QVERIFY(video.open(QIODevice::WriteOnly)); // only what is there is shown in its folder
        video.close();
        const auto folder = guarded.root.filePath(QStringLiteral("Anime/Anime"));
        QVERIFY(QDir().mkpath(folder));
        guarded.manager->start(false);

        QStringList opened_folders;
        QStringList revealed_files;
        QList<QUrl> opened_urls;
        app::Services services{
            *guarded.api,
            *guarded.library,
            *guarded.manager,
            *guarded.player,
            *guarded.settings,
            app::Services::Shell{
                .open = [&](const QString& path) { opened_folders.append(path); },
                .reveal = [&](const QString& path) { revealed_files.append(path); },
                .openUrl = [&](const QUrl& url) { opened_urls.append(url); }}};
        guarded.view = std::make_unique<AnimeView>(std::move(services));
        guarded.view->open(QStringLiteral("a"));
        QTRY_VERIFY(!guarded.view->refreshing());
        QVERIFY(!guarded.view->downloadFolder().isEmpty());
        QVERIFY(QDir().mkpath(guarded.view->downloadFolder()));

        guarded.settings->setIsolated(true);
        guarded.view->openFolder();
        guarded.view->showFile(1);
        guarded.view->openTrailer();
        guarded.view->openSource();
        QVERIFY(opened_folders.isEmpty());
        QVERIFY(revealed_files.isEmpty());
        QVERIFY(opened_urls.isEmpty());

        guarded.settings->setIsolated(false);
        guarded.view->openFolder();
        guarded.view->showFile(1);
        guarded.view->openTrailer();
        guarded.view->openSource();
        QCOMPARE(opened_folders.size(), 1);
        QCOMPARE(revealed_files.size(), 1);
        QCOMPARE(opened_urls.size(), 2);
    }

    // Related cards merge outgoing and incoming relations in position order, invert incoming
    // labels to this anime's perspective, deduplicate by slug (keeping outgoing first), drop
    // self-links, date the works with a known year, and remember incoming snapshots for instant
    // navigation.
    void relatedMergesOutgoingAndIncomingWithoutDuplicates() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        constexpr auto kSeason2Detail =
            R"({"data":{"id":"20","slug":"season-2","title":"Show Season 2",)"
            R"("synopsis":"Second season.","posterUrl":null,"backdropUrl":null,)"
            R"("backdropSrcSet":null,"category":{"id":"1","name":"TV Anime","slug":"tv-anime"},)"
            R"("status":"FINISHED","startDate":"2025-01-10T00:00:00.000Z","endDate":null,)"
            R"("mature":false,"alternativeTitle":null,"trailerUrl":null,"nextEpisodeAt":null,)"
            R"("episodeCount":12,"score":8.5,"votes":1200,)"
            R"("sourceUrl":"https://animeav1.com/media/season-2","genres":[],)"
            R"("relations":[)"
            R"({"kind":"SIDE_STORY","position":1,"anime":{"id":"21","slug":"ova-1","title":"OVA 1","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"SEQUEL","position":0,"anime":{"id":"22","slug":"season-3","title":"Season 3","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"UPCOMING","startDate":null,"mature":false}},)"
            R"({"kind":"OTHER","position":2,"anime":{"id":"20","slug":"season-2","title":"Self","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}})"
            R"(],)"
            R"("incomingRelations":[)"
            R"({"kind":"SIDE_STORY","position":1,"anime":{"id":"23","slug":"main-parent","title":"Main Parent","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"SEQUEL","position":0,"anime":{"id":"10","slug":"season-1","title":"Show Season 1","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":"2024-01-08T00:00:00.000Z","mature":false}},)"
            R"({"kind":"PREQUEL","position":2,"anime":{"id":"22","slug":"season-3","title":"Season 3 Duplicate","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"UPCOMING","startDate":null,"mature":false}},)"
            R"({"kind":"PREQUEL","position":3,"anime":{"id":"24","slug":"season-4","title":"Season 4","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"UPCOMING","startDate":null,"mature":false}},)"
            R"({"kind":"MAIN_STORY","position":4,"anime":{"id":"25","slug":"spin-child","title":"Spin Child","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"SUMMARY","position":5,"anime":{"id":"26","slug":"full-work","title":"Full Work","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"FULL_STORY","position":6,"anime":{"id":"27","slug":"recap-film","title":"Recap Film","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"SPIN_OFF","position":7,"anime":{"id":"28","slug":"origin-work","title":"Origin Work","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"ALTERNATIVE","position":8,"anime":{"id":"29","slug":"alt-ver","title":"Alt Ver","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"ALTERNATIVE_SETTING","position":9,"anime":{"id":"30","slug":"alt-set","title":"Alt Set","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}},)"
            R"({"kind":"OTHER","position":10,"anime":{"id":"31","slug":"other-rel","title":"Other Rel","synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,"category":null,"status":"FINISHED","startDate":null,"mature":false}})"
            R"(]}})";
        serve(server, "/api/v1/anime/season-2", kSeason2Detail, 0);
        serve(server, "/api/v1/anime/season-2/episodes", kTwoEpisodes, 0);

        Fixture f;
        f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show(QStringLiteral("season-2"));
        QTRY_VERIFY(!f.view->refreshing());

        const auto& cards = f.view->related()->cards();
        QCOMPARE(cards.size(), 12);
        const QList<std::pair<QString, QString>> expected{
            {QStringLiteral("season-3"), QStringLiteral("Secuela")},
            {QStringLiteral("ova-1"), QStringLiteral("Historia paralela")},
            {QStringLiteral("season-1"), QStringLiteral("Precuela · 2024")},
            {QStringLiteral("main-parent"), QStringLiteral("Historia principal")},
            {QStringLiteral("season-4"), QStringLiteral("Secuela")},
            {QStringLiteral("spin-child"), QStringLiteral("Historia paralela")},
            {QStringLiteral("full-work"), QStringLiteral("Historia completa")},
            {QStringLiteral("recap-film"), QStringLiteral("Resumen")},
            {QStringLiteral("origin-work"), QStringLiteral("Historia principal")},
            {QStringLiteral("alt-ver"), QStringLiteral("Versión alternativa")},
            {QStringLiteral("alt-set"), QStringLiteral("Ambientación alternativa")},
            {QStringLiteral("other-rel"), QStringLiteral("Relacionado")},
        };
        for (qsizetype i = 0; i < expected.size(); ++i) {
            QCOMPARE(cards[i].slug, expected[i].first);
            QCOMPARE(cards[i].caption, expected[i].second);
        }
        // Outgoing entry wins on duplicate slugs: title stays "Season 3", not "Season 3 Duplicate".
        QCOMPARE(cards[0].title, QStringLiteral("Season 3"));
        // Incoming relation snapshots are remembered so opening them paints immediately.
        const auto remembered = f.repo->anime(QStringLiteral("season-1"));
        QVERIFY(remembered && *remembered);
        QCOMPARE((*remembered)->title, QStringLiteral("Show Season 1"));
    }

    // Download/flag refreshes notify their own groups without emitting `synopsisChanged()`, so an
    // expanded synopsis never collapses spontaneously; real synopsis changes still notify.
    void synopsisSignalStaysQuietAcrossUnrelatedUpdates() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        if (auto stored = f.repo->anime(QStringLiteral("a")); stored && *stored) {
            auto record = **stored;
            record.synopsis = QStringLiteral("Párrafo uno.\n\nPárrafo dos.");
            QVERIFY(f.repo->saveSnapshot(record));
        }
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.show(QStringLiteral("a"), true);
        QCOMPARE(f.view->synopsis(), QStringLiteral("Párrafo uno.\n\nPárrafo dos."));

        QSignalSpy synopsis_spy(f.view.get(), &AnimeView::synopsisChanged);
        QSignalSpy flags_spy(f.view.get(), &AnimeView::flagsChanged);
        QSignalSpy action_spy(f.view.get(), &AnimeView::actionChanged);

        f.view->setFavorite(true);
        f.view->download(1);
        QTRY_VERIFY(flags_spy.size() > 0);
        QTRY_VERIFY(action_spy.size() > 0);
        QCOMPARE(synopsis_spy.size(), 0);

        if (auto stored = f.repo->anime(QStringLiteral("a")); stored && *stored) {
            auto record = **stored;
            record.synopsis = QStringLiteral("Sinopsis actualizada.");
            QVERIFY(f.repo->saveSnapshot(record));
        }
        f.library->announce(QStringLiteral("a"));
        QCOMPARE(synopsis_spy.size(), 1);
        QCOMPARE(f.view->synopsis(), QStringLiteral("Sinopsis actualizada."));
    }

    // A download's progress ticks several times a second: only what it changed is announced.
    void progressTicksNotifyOnlyWhatChanged() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.add(2, TaskState::Downloading, 450, 1000));
        f.show();
        QTest::qWait(20);
        QSignalSpy synopsis_spy(f.view.get(), &AnimeView::synopsisChanged);
        QSignalSpy header_spy(f.view.get(), &AnimeView::headerChanged);
        QSignalSpy flags_spy(f.view.get(), &AnimeView::flagsChanged);
        QSignalSpy action_spy(f.view.get(), &AnimeView::actionChanged);
        QSignalSpy loading_spy(f.view.get(), &AnimeView::loadingChanged);
        QSignalSpy folder_spy(f.view.get(), &AnimeView::downloadFolderChanged);
        const auto tasks = f.manager->tasks();
        QCOMPARE(tasks.size(), 1);
        const auto header_reads = f.view->groupReads(&AnimeView::headerChanged);
        const auto flags_reads = f.view->groupReads(&AnimeView::flagsChanged);
        const auto folder_reads = f.view->folderReads();
        const auto statements = f.db->statementCount();
        constexpr int kTicks = 5;
        for (int tick = 0; tick < kTicks; ++tick) {
            const auto action_reads = f.view->groupReads(&AnimeView::actionChanged);
            emit f.manager->taskChanged(tasks.first().id);
            // One turn each, as the ticks of a real transfer: the main action is read again.
            QTRY_VERIFY(f.view->groupReads(&AnimeView::actionChanged) > action_reads);
        }
        QCOMPARE(synopsis_spy.size(), 0);
        QCOMPARE(header_spy.size(), 0);
        QCOMPARE(flags_spy.size(), 0);
        QCOMPARE(action_spy.size(), 0);
        QCOMPARE(loading_spy.size(), 0);
        QCOMPARE(folder_spy.size(), 0);
        // Nothing else is: no folder lookup, details or genres rebuilt.
        QCOMPARE(f.view->groupReads(&AnimeView::headerChanged), header_reads);
        QCOMPARE(f.view->groupReads(&AnimeView::flagsChanged), flags_reads);
        QCOMPARE(f.view->folderReads(), folder_reads);
        QCOMPARE(f.db->statementCount(), statements);

        f.view->setFavorite(true);
        QTRY_COMPARE(flags_spy.size(), 1);
        QCOMPARE(header_spy.size(), 0);
        QCOMPARE(synopsis_spy.size(), 0);
        // A stored change reads every group once; a flag or a watched episode cannot move the
        // folder, a file can.
        QCOMPARE(f.view->groupReads(&AnimeView::headerChanged), header_reads + 1);
        f.view->markWatched(1);
        QTRY_COMPARE(f.view->groupReads(&AnimeView::headerChanged), header_reads + 2);
        QCOMPARE(f.view->folderReads(), folder_reads);
        QVERIFY(f.keep(3));
        f.library->announce(QStringLiteral("a"));
        QTRY_COMPARE(f.view->folderReads(), folder_reads + 1);
    }

    // The folder is looked for again when something can move it, once per turn however many
    // events came: tasks queued (of any series), the download directory, a stored change.
    void folderIsLookedForOnlyWhenItCanMove() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.add(1, TaskState::Queued));
        QVERIFY(f.add(2, TaskState::Queued));
        f.show();
        QTest::qWait(20);
        QSignalSpy folder_spy(f.view.get(), &AnimeView::downloadFolderChanged);
        const auto tasks = f.manager->tasks();
        QCOMPARE(tasks.size(), 2);
        auto reads = f.view->folderReads();

        for (const auto& task : tasks) {
            emit f.manager->taskAdded(task.id); // a batch queued in one turn
        }
        QTest::qWait(20);
        QCOMPARE(f.view->folderReads(), reads + 1);
        QCOMPARE(folder_spy.size(), 0); // the same folder

        reads = f.view->folderReads();
        const auto moved = f.root.filePath(QStringLiteral("Elsewhere"));
        f.settings->setDownloadDirectory(moved);
        QTRY_COMPARE(folder_spy.size(), 1);
        QCOMPARE(f.view->folderReads(), reads + 1);
        QCOMPARE(f.view->downloadFolder(),
                 QDir::toNativeSeparators(QDir(moved).filePath(QStringLiteral("Anime"))));

        // A new title names a new folder while nothing is in the old one.
        const auto stored = f.repo->anime(QStringLiteral("a"));
        QVERIFY(stored && *stored);
        auto renamed = **stored;
        renamed.title = QStringLiteral("Otro");
        QVERIFY(f.repo->saveSnapshot(renamed));
        f.library->announce(QStringLiteral("a"));
        QTRY_COMPARE(f.view->downloadFolder(),
                     QDir::toNativeSeparators(QDir(moved).filePath(QStringLiteral("Otro"))));

        // With that name taken on disk, the year tells them apart.
        QVERIFY(QDir().mkpath(QDir(moved).filePath(QStringLiteral("Otro"))));
        renamed.startYear = 2031;
        QVERIFY(f.repo->saveSnapshot(renamed));
        f.library->announce(QStringLiteral("a"));
        QTRY_COMPARE(f.view->downloadFolder(),
                     QDir::toNativeSeparators(QDir(moved).filePath(QStringLiteral("Otro (2031)"))));
    }

    // A background refresh that changes the open anime announces it once: one read of the page,
    // as one that changes nothing.
    void refreshReadsThePageOnce() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        const auto episodes = [](int count) {
            QByteArray data;
            for (int number = 1; number <= count; ++number) {
                data += (number > 1 ? "," : "") +
                        QStringLiteral(R"({"id":"a%1","number":%1,"title":null,"imageUrl":null,)"
                                       R"("publishedAt":null})")
                            .arg(number)
                            .toUtf8();
            }
            return QByteArray(R"({"data":[)") + data +
                   QStringLiteral(R"(],"meta":{"page":1,"perPage":50,"totalPages":1,)"
                                  R"("totalRecords":%1,"firstNumber":1,"lastNumber":%1}})")
                       .arg(count)
                       .toUtf8();
        };
        constexpr auto kDetail =
            R"({"data":{"id":"1","slug":"a","title":"Anime",)"
            R"("synopsis":null,"posterUrl":null,"backdropUrl":null,"backdropSrcSet":null,)"
            R"("category":{"id":"1","name":"TV Anime","slug":"tv-anime"},"status":"FINISHED",)"
            R"("startDate":null,"endDate":null,"mature":false,"alternativeTitle":null,)"
            R"("trailerUrl":"https://youtube.com/watch?v=test","nextEpisodeAt":null,)"
            R"("episodeCount":3,"score":null,"votes":null,)"
            R"("sourceUrl":"https://animeav1.com/media/a","genres":[],"relations":[]}})";
        serve(server, "/api/v1/anime/a", kDetail, 0);
        serve(server, "/api/v1/anime/a/episodes", episodes(3), 0);
        Fixture f;
        f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(f.open(api::AnimeStatus::Finished));
        // Of one he does not follow: an episode counted as new is read again, once seen (below).
        QVERIFY(f.repo->setFlag(QStringLiteral("a"), library::Flag::Notify, false));
        f.show();
        QTRY_VERIFY_WITH_TIMEOUT(!f.view->refreshing(), 3000);
        QCOMPARE(f.view->sourceUrl(), QStringLiteral("https://animeav1.com/media/a")); // read
        QTest::qWait(20);
        QSignalSpy reads(f.view->episodes(), &app::EpisodeModel::selectionChanged);
        QSignalSpy changed(f.library.get(), &library::LibraryService::animeChanged);
        QSignalSpy refreshed(f.library.get(), &library::LibraryService::refreshed);
        QSignalSpy failed(f.library.get(), &library::LibraryService::refreshFailed);
        const auto refresh = [&f] {
            f.library->refresh(QStringLiteral("a"));
            QVERIFY(f.library->isRefreshing(QStringLiteral("a")));
            QTRY_VERIFY_WITH_TIMEOUT(!f.library->isRefreshing(QStringLiteral("a")), 3000);
            QTest::qWait(20);
        };

        refresh(); // nothing new
        QCOMPARE(failed.size(), 0);
        QCOMPARE(server.count("/api/v1/anime/a/episodes"), 2);
        QCOMPARE(changed.size(), 0);
        QCOMPARE(refreshed.size(), 1);
        QCOMPARE(reads.size(), 1);

        serve(server, "/api/v1/anime/a/episodes", episodes(4), 0);
        refresh(); // one episode more
        QCOMPARE(failed.size(), 0);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(refreshed.size(), 1);
        QCOMPARE(reads.size(), 2);
        QCOMPARE(f.view->episodes()->episodes().size(), 4);
    }

    // The page reads the anime once when it is announced, also when it clears the new episodes
    // it shows (which announces the anime again).
    void newEpisodesAreSeenWithOneRead() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Airing));
        f.show();
        QTest::qWait(20);
        const auto announce_cost = [&f] {
            const auto before = f.db->statementCount();
            f.library->announce(QStringLiteral("a"));
            return f.db->statementCount() - before;
        };
        const auto plain = announce_cost();
        QVERIFY(f.repo->syncEpisodes(QStringLiteral("a"),
                                     {{.id = QStringLiteral("a4"), .number = 4}}, true));
        QCOMPARE((*f.repo->entry(QStringLiteral("a")))->newEpisodes, 1);
        QSignalSpy reads(f.view->episodes(), &app::EpisodeModel::selectionChanged);
        // Its own read, one more episode in it, and the update that clears it: nothing again.
        QCOMPARE(announce_cost(), plain + 1);
        QCOMPARE(reads.size(), 1);
        QCOMPARE((*f.repo->entry(QStringLiteral("a")))->newEpisodes, 0);
        QCOMPARE(f.view->episodes()->episodes().size(), 4);
        QVERIFY(
            std::ranges::none_of(f.view->episodes()->episodes(), &library::EpisodeRecord::isNew));
    }

    // The episode the page itself finds is told as any other, and shown as one already seen.
    void anEpisodeThePageFindsIsToldAndSeen() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        QJsonArray episodes;
        for (int number = 1; number <= 4; ++number) {
            episodes.append(QJsonObject{{QStringLiteral("id"), QString::number(number)},
                                        {QStringLiteral("number"), number}});
        }
        server.json("/api/v1/anime/a/episodes",
                    QJsonDocument(QJsonObject{{QStringLiteral("data"), episodes},
                                              {QStringLiteral("meta"),
                                               QJsonObject{{QStringLiteral("page"), 1},
                                                           {QStringLiteral("perPage"), 50},
                                                           {QStringLiteral("totalPages"), 1},
                                                           {QStringLiteral("totalRecords"), 4}}}})
                        .toJson());
        Fixture f;
        f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(f.open(api::AnimeStatus::Airing));
        QCOMPARE(f.repo->episodes(QStringLiteral("a"))->size(), 3);
        QSignalSpy told(f.library.get(), &library::LibraryService::newEpisodes);
        f.show();
        QTRY_COMPARE(told.size(), 1);
        QCOMPARE(told.first().at(1).value<QList<double>>(), QList<double>{4});
        QTRY_COMPARE(f.view->episodes()->episodes().size(), 4);
        QCOMPARE((*f.repo->entry(QStringLiteral("a")))->newEpisodes, 0);
        QVERIFY(
            std::ranges::none_of(f.view->episodes()->episodes(), &library::EpisodeRecord::isNew));
    }

    // The page takes the next airing from the home's schedule: opening it asks for none.
    void openingAPageReusesTheHomesSchedule() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        QFile schedule(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/schedule.json"));
        QVERIFY(schedule.open(QIODevice::ReadOnly));
        server.json("/api/v1/schedule", schedule.readAll());
        Fixture f;
        f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(f.open(api::AnimeStatus::Airing));
        app::LibraryModel home(*f.library, *f.manager, *f.api);
        home.start();
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/schedule"), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(home.scheduleLoaded(), 3000);
        f.show(QStringLiteral("a"), false, &home);
        f.view->open(QStringLiteral("b"));
        f.view->open(QStringLiteral("a"));
        f.view->reload();
        QTRY_VERIFY_WITH_TIMEOUT(server.count("/api/v1/anime/a") >= 2, 3000);
        QTest::qWait(50);
        QCOMPARE(server.count("/api/v1/schedule"), 1);
    }

    void theNextEpisodesAreKeptOnDiskWhenAskedFor() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Airing));
        QVERIFY(f.repo->setInLibrary(QStringLiteral("a"), false));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        downloads::KeepAhead keep(
            {.database = *f.db, .library = *f.library, .downloads = *f.manager, .settings = [&f] {
                 return downloads::DownloadSettings{.directory = f.downloads};
             }});
        keep.start();
        app::Services services{*f.api, *f.library, *f.manager, *f.player, *f.settings};
        services.keepAhead = &keep;
        f.view = std::make_unique<AnimeView>(services);
        f.view->open(QStringLiteral("a"));
        QCOMPARE(f.view->keepAhead(), 0);
        QVERIFY(!f.view->binWatched());
        QCOMPARE(f.view->keepAheadTexts().size(), downloads::KeepAhead::kMostEpisodes + 1);
        QSignalSpy changed(f.view.get(), &AnimeView::keepAheadChanged);

        f.view->setKeepAhead(2); // brings it into the library
        QVERIFY(f.view->inLibrary());
        QCOMPARE(f.view->keepAhead(), 2);
        QCOMPARE(changed.size(), 1);
        QTRY_COMPARE(f.manager->tasks().size(), 2);
        f.view->setBinWatched(true);
        QVERIFY(f.view->binWatched());
        f.view->setKeepAhead(0);
        QCOMPARE(f.view->keepAhead(), 0);
        QVERIFY(!f.view->binWatched());
        QCOMPARE(changed.size(), 3);
        QCOMPARE(f.manager->tasks().size(), 2); // what is queued stays

        // Another page of the same anime follows.
        AnimeView other(services);
        other.open(QStringLiteral("a"));
        QSignalSpy followed(&other, &AnimeView::keepAheadChanged);
        f.view->setKeepAhead(1);
        QCOMPARE(followed.size(), 1);
        QCOMPARE(other.keepAhead(), 1);
        f.view.reset();
    }

    // With the watched ones going to the bin by themselves, a mark by hand gives one notice and
    // its undo brings back both.
    void whatKeepingTheNextOnesDoesIsUndoneWithItsCause() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Airing, 1, 4));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        const auto bin = f.root.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(bin) && QDir().mkpath(f.downloads));
        f.binIn(bin);
        const auto slug = QStringLiteral("a");
        const auto path = [&f](int number) {
            return QDir(f.downloads).filePath(QStringLiteral("a%1.mkv").arg(number));
        };
        for (int number = 1; number <= 4; ++number) {
            QFile file(path(number));
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(QByteArray(2048, 'v')) > 0);
            file.close();
            QVERIFY(f.repo->setEpisodeFile(slug, number, path(number), 2048));
        }
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        QTRY_VERIFY(f.manager->disks().ready());
        downloads::KeepAhead keep(
            {.database = *f.db,
             .library = *f.library,
             .downloads = *f.manager,
             .settings = [&f] { return downloads::DownloadSettings{.directory = f.downloads}; },
             .inUse = [](const QString&) { return false; }});
        keep.start();
        app::Services services{*f.api, *f.library, *f.manager, *f.player, *f.settings};
        services.keepAhead = &keep;
        f.view = std::make_unique<AnimeView>(services);
        f.view->open(slug);
        QSignalSpy undoable(f.view.get(), &AnimeView::undoable);

        // To the bin by hand, one or the watched ones, also of an episode with two copies: the
        // library is as it was, with the same one of them opening.
        const auto copy = QDir(f.downloads).filePath(QStringLiteral("copy.mkv"));
        QVERIFY(QFile::copy(path(1), copy));
        const auto elsewhere = f.root.filePath(QStringLiteral("elsewhere.mkv"));
        QVERIFY(QFile::copy(path(2), elsewhere));
        QVERIFY(f.repo->setEpisodeFile(slug, 1, copy, 2048));
        QVERIFY(f.library->markEpisodes(slug, {1, 2}, true));
        const auto whole = everythingIn(*f.db);
        const std::array<std::function<void()>, 2> bins{[&f] { f.view->trashFile(1); },
                                                        [&f] { f.view->trashWatched(); }};
        for (const auto& go : bins) {
            QCoreApplication::processEvents();
            go();
            QVERIFY(!QFile::exists(path(1)) && !QFile::exists(copy));
            QCoreApplication::processEvents();
            f.view->undo();
            QVERIFY(QFile::exists(path(1)) && QFile::exists(copy));
            COMPARE_LIBRARY(everythingIn(*f.db), whole);
        }
        // With another copy found since, the one there was opens again.
        QCoreApplication::processEvents();
        f.view->trashFile(2);
        QVERIFY(f.repo->setEpisodeFile(slug, 2, elsewhere, 2048));
        QCoreApplication::processEvents();
        f.view->undo();
        QCOMPARE(f.repo->episode(slug, 2)->value().filePath, path(2));
        QVERIFY(f.repo->removeEpisodeFile(slug, 2, elsewhere));
        COMPARE_LIBRARY(everythingIn(*f.db), whole);
        QVERIFY(f.repo->removeEpisodeFile(slug, 1, copy));
        QVERIFY(f.library->markEpisodes(slug, {1, 2}, false));
        undoable.clear();

        f.view->setKeepAhead(1);
        QSignalSpy binned(&keep, &downloads::KeepAhead::binned);
        QCoreApplication::processEvents();
        f.view->markWatched(1);
        QCOMPARE(undoable.last().first().toString(),
                 QStringLiteral("Episodio 1 marcado como visto"));
        f.view->setBinWatched(true);

        QCoreApplication::processEvents();
        f.view->markWatched(2);
        QCOMPARE(undoable.size(), 2);
        QCOMPARE(undoable.last().first().toString(),
                 QStringLiteral("Episodio 2 marcado como visto. 1 movido a la Papelera · 2 KB"));
        QVERIFY(!QFile::exists(path(1)));
        QCoreApplication::processEvents();
        f.view->undo();
        QVERIFY(QFile::exists(path(1)));
        const auto state = [&f, &slug](int number) {
            return f.repo->episodes(slug)->at(number - 1).state;
        };
        QCOMPARE(state(1), library::WatchState::Watched);
        QCOMPARE(state(2), library::WatchState::Unwatched);

        QCoreApplication::processEvents();
        f.view->markWatchedThrough(3);
        QCOMPARE(undoable.last().first().toString(),
                 QStringLiteral("Episodios 1–3 marcados como vistos. 2 movidos a la Papelera · "
                                "4 KB"));
        QCoreApplication::processEvents();
        f.view->undo();
        QVERIFY(QFile::exists(path(1)) && QFile::exists(path(2)));
        QCOMPARE(state(2), library::WatchState::Unwatched);
        QCOMPARE(binned.size(), 0);
        f.view.reset();
    }

    // With the next episodes downloaded by themselves, a mark queues some and may send others to
    // the bin: undone, the whole library and the queue are as they were.
    void undoingAMarkTakesBackWhatItQueued_data() {
        QTest::addColumn<QString>("change");
        QTest::addColumn<bool>("bin");
        QTest::addColumn<QString>("queued");
        for (const bool bin : {false, true}) {
            const auto* with = bin ? "with the bin" : "without the bin";
            QTest::addRow("one, %s", with) << QStringLiteral("one") << bin << QStringLiteral("5");
            QTest::addRow("a range, %s", with)
                << QStringLiteral("range") << bin << QStringLiteral("5 6 7");
            QTest::addRow("a selection, %s", with)
                << QStringLiteral("selection") << bin << QStringLiteral("5 6");
            QTest::addRow("a position, %s", with) << QStringLiteral("position") << bin << QString();
        }
    }
    void undoingAMarkTakesBackWhatItQueued() {
        QFETCH(const QString, change);
        QFETCH(const bool, bin);
        QFETCH(const QString, queued);
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 12));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        const auto trash = f.root.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(trash) && QDir().mkpath(f.downloads));
        f.library = std::make_unique<library::LibraryService>(
            *f.repo, *f.api, nullptr,
            [&trash](const QString& path,
                     qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                const auto to = QDir(trash).filePath(QFileInfo(path).fileName());
                return QFile::rename(path, to) ? std::expected<QString, platform::TrashProblem>(to)
                                               : std::unexpected(platform::TrashProblem::Refused);
            },
            [](const QString& from, const QString& path) { return QFile::rename(from, path); });
        for (int number = 1; number <= 4; ++number) {
            const auto path = QDir(f.downloads).filePath(QStringLiteral("a%1.mkv").arg(number));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(QByteArray(2048, 'v')) > 0);
            file.close();
            QVERIFY(f.repo->setEpisodeFile(slug, number, path, 2048));
        }
        QVERIFY(f.repo->markEpisodes(slug, {1}, true));
        f.manager->setQueueRunning(false);
        f.manager->start(true);
        QTRY_VERIFY(f.manager->disks().ready());
        downloads::KeepAhead keep(
            {.database = *f.db,
             .library = *f.library,
             .downloads = *f.manager,
             .settings = [&f] { return downloads::DownloadSettings{.directory = f.downloads}; },
             .inUse = [](const QString&) { return false; }});
        keep.start();
        QVERIFY(keep.setRule(slug, {.episodes = 3, .binWatched = bin}));
        app::Services services{*f.api, *f.library, *f.manager, *f.player, *f.settings};
        services.keepAhead = &keep;
        f.view = std::make_unique<AnimeView>(services);
        f.view->open(slug);
        const auto settled = [] {
            for (int turn = 0; turn < 4; ++turn) {
                bool done = false;
                QTimer::singleShot(0, [&done] { done = true; });
                QTRY_VERIFY(done);
            }
        };
        QTRY_VERIFY(!f.view->refreshing());
        settled();
        // A file that comes back from the bin is another row of the same episode.
        const QStringList numbers{QStringLiteral("id"), QStringLiteral("file_id")};
        const auto rows = [&] { return everythingIn(*f.db, bin ? numbers : QStringList{}); };
        const auto before = rows();
        const auto in_line = [&f] {
            QList<double> episodes;
            for (const auto& task : f.manager->tasks()) {
                episodes.append(task.number);
            }
            std::ranges::sort(episodes);
            QStringList names;
            for (const auto episode : episodes) {
                names.append(QString::number(episode));
            }
            return names.join(u' ');
        };
        QCOMPARE(in_line(), QString());

        if (change == u"one") {
            f.view->markWatched(2);
        } else if (change == u"range") {
            f.view->markWatchedThrough(4);
        } else if (change == u"selection") {
            f.view->episodes()->toggle(2, false);
            f.view->episodes()->toggle(3, false);
            f.view->markSelection(true);
        } else {
            f.view->continueFrom(2, QStringLiteral("12:30"));
        }
        QCOMPARE(in_line(), queued);
        settled();
        f.view->undo();
        QCOMPARE(in_line(), QString());
        COMPARE_LIBRARY(rows(), before);
        settled(); // and nothing asks for them again
        QCOMPARE(in_line(), QString());
        COMPARE_LIBRARY(rows(), before);
        f.view.reset();
    }

    // The page's own order: the watched ones folded away, the next ones as cards, then the rest.
    void episodesAsThePageListsThem() {
        QList<library::EpisodeRecord> episodes;
        for (const double number : {1.0, 2.0, 3.0, 4.0, 4.5, 5.0, 6.0}) {
            episodes.append({.number = number,
                             .state = number < 4 && number != 2.0
                                          ? library::WatchState::Watched
                                          : library::WatchState::Unwatched});
        }
        app::EpisodeModel model;
        model.setCardCount(2);
        model.load(episodes, 4);
        // The second was skipped: it is not one of the watched, so it stays in sight.
        QCOMPARE(shown(*model.rows()), QStringLiteral("2 - 5 6"));
        QCOMPARE(shown(*model.next()), QStringLiteral("4 4.5"));
        QCOMPARE(model.watchedBefore(), 2);

        model.setShowWatched(true);
        QCOMPARE(shown(*model.rows()), QStringLiteral("1 2 3 - 5 6"));
        model.setShowWatched(false);
        model.setCardCount(3);
        QCOMPARE(shown(*model.rows()), QStringLiteral("2 - 6"));

        // Watching one moves the cards on without making the other rows again.
        QSignalSpy resets(model.rows(), &QAbstractItemModel::modelReset);
        QSignalSpy card_resets(model.next(), &QAbstractItemModel::modelReset);
        episodes[3].state = library::WatchState::Watched;
        model.setEpisodes(episodes);
        model.setNext(4.5);
        QCOMPARE(shown(*model.rows()), QStringLiteral("2 -"));
        QCOMPARE(shown(*model.next()), QStringLiteral("4.5 5 6"));
        QCOMPARE(model.watchedBefore(), 3);
        QCOMPARE(resets.size(), 0);
        QCOMPARE(card_resets.size(), 0);

        // Everything watched, there is nothing to go on with and nothing to fold.
        for (auto& episode : episodes) {
            episode.state = library::WatchState::Watched;
        }
        model.setEpisodes(episodes);
        model.setNext(std::nullopt);
        QCOMPARE(shown(*model.rows()), QStringLiteral("1 2 3 4 4.5 5 6"));
        QCOMPARE(model.next()->rowCount(), 0);
        QCOMPARE(model.watchedBefore(), 0);
    }

    // One episode brought into view wherever it is: another page, folded away or on a card.
    void bringsAnEpisodeIntoView() {
        QList<library::EpisodeRecord> episodes;
        for (int number = 1; number <= 131; ++number) {
            episodes.append({.number = double(number),
                             .state = number < 60 ? library::WatchState::Watched
                                                  : library::WatchState::Unwatched});
        }
        app::EpisodeModel model;
        model.setCardCount(3);
        model.load(episodes, 60);
        QCOMPARE(model.page(), 1);
        QVERIFY(model.reveal(61)); // one of the cards
        QCOMPARE(model.next()->rowOf(61), 1);
        QCOMPARE(model.rows()->rowOf(61), -1);
        QCOMPARE(model.rows()->rowOfCards(), 0);
        QVERIFY(!model.showWatched());

        QVERIFY(model.reveal(55)); // folded away, on the same page
        QVERIFY(model.showWatched());
        QCOMPARE(model.rows()->rowOf(55), 4);

        QVERIFY(model.reveal(131));
        QCOMPARE(model.page(), 2);
        QCOMPARE(model.rows()->rowOf(131), 30);
        QCOMPARE(model.rows()->rowOfCards(), -1);
        QVERIFY(!model.reveal(132));
        QCOMPARE(model.page(), 2);
    }

    // What leaves with a drag: the episode's own file, or those of the whole selection from
    // any of its episodes.
    void draggingTakesTheFilesOfTheSelection() {
        QList<library::EpisodeRecord> episodes;
        for (int number = 1; number <= 4; ++number) {
            library::EpisodeRecord episode{.number = double(number)};
            if (number != 3) {
                episode.filePath = QStringLiteral("/tmp/a%1 #.mkv").arg(number);
            }
            episodes.append(episode);
        }
        const auto file = [&episodes](int number) {
            return QUrl::fromLocalFile(episodes[number - 1].filePath);
        };
        app::EpisodeModel model;
        model.load(episodes, 1);
        QCOMPARE(model.files(1), QList<QUrl>{file(1)});
        QVERIFY(model.files(3).isEmpty());
        for (const double number : {1.0, 2.0, 3.0}) {
            model.toggle(number, false);
        }
        QCOMPARE(model.files(2), (QList<QUrl>{file(1), file(2)}));
        QCOMPARE(model.files(4), QList<QUrl>{file(4)});
        model.selectAll();
        QCOMPARE(model.selectedCount(), 4);
    }

    // A download asked for by mistake is taken back whole: the queue and the library as before.
    void aDownloadIsTakenBack() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.repo->setInLibrary(QStringLiteral("a"), false));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.show(QStringLiteral("a"), true);
        auto& requests = *f.view->requests();
        QSignalSpy told(&requests, &DownloadRequests::told);
        f.view->download(2);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.last().first().toString(), QStringLiteral("Episodio 2 de Anime en cola"));
        QCOMPARE(told.last().at(2).toString(), QStringLiteral("Episodio 2 de Anime en cola"));
        QVERIFY(f.view->inLibrary());
        requests.undo();
        QVERIFY(f.manager->tasks().isEmpty());
        QVERIFY(!f.view->inLibrary());
        requests.undo(); // once
        QVERIFY(f.manager->tasks().isEmpty());

        f.view->joinLibrary();
        f.view->setWatchLater(true);
        QTRY_COMPARE(f.view->missingBetween(1, 3), 3);
        f.view->downloadMissing();
        QCOMPARE(told.last().first().toString(), QStringLiteral("3 episodios de Anime en cola"));
        QCOMPARE(f.manager->tasks().size(), 3);
        requests.undo();
        QVERIFY(f.manager->tasks().isEmpty());
        QVERIFY(f.view->inLibrary());
        QVERIFY(f.view->watchLater());
    }

    // Downloaded for later, what waited goes on waiting its turn in a queue that runs.
    void aDownloadForLaterLeavesTheQueueAsItWas() {
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.show(slug, true);
        f.view->download(1);
        f.starts = false;
        emit f.manager->addingChanged();
        QTRY_VERIFY(f.view->missingLater());
        QCOMPARE(f.view->batchDownloadText(), QStringLiteral("Añadir restantes a descargas (2)"));
        QSignalSpy told(f.view->requests(), &DownloadRequests::told);
        QSignalSpy queue(f.manager.get(), &downloads::DownloadManager::queueStateChanged);
        f.view->downloadRange(2, 3);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.first().at(0).toString(),
                 QStringLiteral("2 episodios de Anime en Descargas, para más tarde"));
        QCOMPARE(told.first().at(1).toString(), QStringLiteral("Descargar"));
        QCOMPARE(queue.size(), 0);
        QVERIFY(f.manager->queueRunning());
        QCOMPARE(f.manager->activeTaskFor(slug, 1)->state, TaskState::Queued);
        QVERIFY(f.manager->activeTaskFor(slug, 2)->held && f.manager->activeTaskFor(slug, 3)->held);
        told.clear();
        f.view->cancelDownload(3, true); // asked about while it was in line
        QCOMPARE(f.manager->heldCount(), 2);
        QCOMPARE(told.size(), 0);
        f.view->cancelDownload(3); // taken out as everywhere else, with its way back
        QCOMPARE(f.manager->heldCount(), 1);
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.first().at(0).toString(), QStringLiteral("Quitado de Más tarde"));
        f.view->requests()->undo();
        QCOMPARE(f.manager->heldCount(), 2);
        f.view->resumeDownload(2);
        QCOMPARE(f.manager->heldCount(), 1);
        f.manager->forceSeries(slug); // the ones in line: what was left for later stays
        QCOMPARE(f.manager->heldCount(), 1);
        f.view->download(3);
        QCOMPARE(f.manager->heldCount(), 0);
    }

    // The button is for what is left to see, those for later too; the watched ones are said apart.
    void theWatchedOnesAreOfferedApart() {
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.show(slug, true);
        QTRY_COMPARE(f.view->missingText(), QStringLiteral("Descargar todo (3)"));
        f.view->markWatched(1);
        QCOMPARE(f.view->batchDownloadText(), QStringLiteral("Descargar restantes (2)"));
        QCOMPARE(f.view->missingText(), QStringLiteral("Descargar también los vistos (3)"));
        f.starts = false;
        emit f.manager->addingChanged();
        QTRY_COMPARE(f.view->missingText(),
                     QStringLiteral("Añadir también los vistos a descargas (3)"));
        f.view->downloadRange(2, 3);
        QCOMPARE(f.manager->heldCount(), 2);
        QTRY_COMPARE(f.view->batchDownloadText(), QStringLiteral("Descargar restantes (2)"));
        QCOMPARE(f.view->missingText(), QStringLiteral("Añadir vistos a descargas (1)"));
    }

    // An episode downloaded once and without its file since: its finished download, which the new
    // one takes the place of, is back when that one is taken back.
    void aDownloadTakenBackBringsTheFinishedOne_data() {
        QTest::addColumn<QString>("since");
        for (const auto* since : {"nothing", "another downloaded", "out of the list"}) {
            QTest::newRow(since) << QString::fromLatin1(since);
        }
    }
    void aDownloadTakenBackBringsTheFinishedOne() {
        QFETCH(QString, since);
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.add(1, TaskState::Completed, 100, 100));
        QVERIFY(f.add(2, TaskState::Completed, 200, 200));
        QVERIFY(f.db->run(QStringLiteral("UPDATE download SET provider = 'MEGA', source_id = 's', "
                                         "attempts = 2, finished_at = 1500 + number")));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.manager->setQueueRunning(false);
        f.show(slug, true);
        f.manager->setQueueRunning(true);
        QTRY_VERIFY(!f.view->refreshing());
        // The queue notes when it last wrote a row.
        const auto everything = [&f] {
            return everythingIn(*f.db, {QStringLiteral("updated_at")});
        };
        const auto before = everything();
        QSignalSpy told(f.view->requests(), &DownloadRequests::told);
        f.view->downloadRange(2, 3);
        QCOMPARE(told.size(), 1);
        const auto again = f.manager->activeTaskFor(slug, 2);
        QVERIFY(again);
        QCOMPARE(f.manager->tasks().size(), 3);
        if (since == u"another downloaded") {
            QVERIFY(f.manager->enqueue(slug, 1, QStringLiteral("Anime"),
                                       downloads::TaskOrigin::Manual));
        } else if (since == u"out of the list") {
            f.manager->removeAll({again->id});
        }
        f.view->requests()->undo();
        QVERIFY(!f.manager->activeTaskFor(slug, 3));
        QVERIFY(!f.manager->activeTaskFor(slug, 2));
        if (since == u"another downloaded") {
            const auto first = f.manager->activeTaskFor(slug, 1);
            QVERIFY(first);
            f.manager->removeAll({first->id});
            f.view->requests()->undo(); // once
            QStringList left = before;
            left.removeIf([](const QString& row) { return row.contains(u"finished_at=1501"); });
            COMPARE_LIBRARY(everything(), left);
        } else {
            COMPARE_LIBRARY(everything(), before);
        }
    }

    // Taken back once it had ended, the new video and what the queue says of it stay.
    void aDownloadThatEndedIsNotTakenBack() {
        testing::FakeDownloadFixture f;
        f.init();
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        f.serveMegaApi();
        f.resolveTo(testing::resolution({{"MEGA", testing::megaUrl()}}));
        const auto slug = testing::kFrieren;
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(
            slug,
            {{.id = QStringLiteral("1"), .number = 1}, {.id = QStringLiteral("2"), .number = 2}},
            false));
        const auto ended = [&f, &slug] {
            const auto task = f.taskFor(slug, 1);
            return task && task->state == TaskState::Completed;
        };
        QVERIFY(f.enqueueMany(slug, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(ended(), testing::kDownloadTestTimeout);
        const auto first = f.taskFor(slug, 1)->id;
        const auto video = f.library->episode(slug, 1)->value().filePath;
        QVERIFY(QFile::remove(video));
        QVERIFY(f.library->clearEpisodeFile(slug, 1));

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);
        view.download(1);
        const auto second = f.taskFor(slug, 1)->id;
        QVERIFY(second != first);
        QTRY_VERIFY_WITH_TIMEOUT(ended(), testing::kDownloadTestTimeout);
        const auto file = f.library->episode(slug, 1)->value().filePath;
        QVERIFY(QFile::exists(file));
        const auto before = everythingIn(*f.database);
        view.requests()->undo();
        COMPARE_LIBRARY(everythingIn(*f.database), before);
        QCOMPARE(f.taskFor(slug, 1)->id, second);
        QTest::qWait(3 * static_cast<int>(f.undoTime.count())); // when what is left over goes
        QVERIFY(QFile::exists(file));
    }

    // While it is asked about, the queue goes on: only that download is cancelled, and only if it
    // is still there.
    void onlyTheDownloadAskedAboutIsCancelled_data() {
        QTest::addColumn<QString>("since");
        for (const auto* since : {"nothing", "started", "left for later", "ended", "taken out",
                                  "taken out and added again"}) {
            QTest::newRow(since) << QString::fromLatin1(since);
        }
    }
    void onlyTheDownloadAskedAboutIsCancelled() {
        QFETCH(QString, since);
        testing::FakeDownloadFixture f;
        f.init();
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        f.serveMegaApi();
        f.resolveTo(testing::resolution({{"MEGA", testing::megaUrl()}}));
        const auto slug = testing::kFrieren;
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(
            slug,
            {{.id = QStringLiteral("1"), .number = 1}, {.id = QStringLiteral("2"), .number = 2}},
            false));
        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);
        f.engine->setAutoHold(64 * 1024, testing::megaEncrypted().size());
        QVERIFY(f.enqueueMany(slug, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(f.taskFor(slug, 1)->bytesDone > 0, testing::kDownloadTestTimeout);
        const auto id = f.taskFor(slug, 1)->id;
        if (since == u"started") {
            f.manager->pause(id);
            QTRY_COMPARE(f.manager->task(id)->state, TaskState::Paused);
        }

        QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
        QSignalSpy for_good(&view, &AnimeView::doneForGood);
        view.cancelDownload(1);
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 0);
        QVERIFY(f.manager->activeTaskFor(slug, 1));
        if (since == u"started") {
            f.manager->resume(id);
        } else if (since == u"left for later") {
            f.manager->moveToLater({id});
        } else if (since == u"ended") {
            f.engine->complete(f.engine->activeGids().first(), testing::megaEncrypted());
            QTRY_COMPARE_WITH_TIMEOUT(f.manager->task(id)->state, TaskState::Completed,
                                      testing::kDownloadTestTimeout);
        } else if (since.startsWith(u"taken out")) {
            f.manager->cancel(id);
            QTRY_VERIFY(!f.manager->activeTaskFor(slug, 1));
            if (since.endsWith(u"again")) {
                QVERIFY(f.enqueueMany(slug, {1}));
            }
        }
        view.cancelDownload(1, true);

        const bool same = since == u"nothing" || since == u"started";
        QCOMPARE(for_good.size(), same ? 1 : 0); // nothing before it is taken back any more
        const auto left = f.manager->activeTaskFor(slug, 1);
        if (since == u"left for later") {
            QVERIFY(left && left->id == id && left->held);
        } else if (since.endsWith(u"again")) {
            QVERIFY(left && left->id != id);
        } else {
            QTRY_VERIFY(!f.manager->activeTaskFor(slug, 1));
        }
        if (since == u"ended") {
            QCOMPARE(f.manager->task(id)->state, TaskState::Completed);
            QVERIFY(QFile::exists(f.library->episode(slug, 1)->value().filePath));
        }
    }

    // While cancelling the series is asked about, only the downloads in that question are
    // cancelled, and only if they are still in line.
    void onlyTheSeriesDownloadsAskedAboutAreCancelled_data() {
        QTest::addColumn<QString>("since");
        for (const auto* since :
             {"nothing", "added", "released from later", "started", "one left for later",
              "all left for later", "one ended", "all ended", "all cancelled meanwhile",
              "taken out and added again", "single episode", "single episode confirmed",
              "opened another anime", "unprompted confirmed", "zero bytes cancels immediately"}) {
            QTest::newRow(since) << QString::fromLatin1(since);
        }
    }
    void onlyTheSeriesDownloadsAskedAboutAreCancelled() {
        QFETCH(QString, since);
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        f.maxConcurrent = 1;
        f.serveMegaApi();
        const auto slug = testing::kFrieren;
        f.resolveTo(testing::resolution({{"MEGA", testing::megaUrl()}}), slug);
        f.resolveTo(testing::resolution({{"MEGA", testing::megaUrl()}}), testing::kBebop);
        const bool single_work = since.startsWith(u"single episode");
        if (single_work) {
            library::AnimeRecord film;
            film.slug = slug;
            film.title = testing::titleOf(slug);
            film.episodeCount = 1;
            QVERIFY(f.library->saveSnapshot(film));
        }
        QVERIFY(f.library->setInLibrary(slug, true));
        QList<api::Episode> eps;
        for (int n = 1; n <= (single_work ? 1 : 4); ++n) {
            eps.append({.id = QString::number(n), .number = static_cast<double>(n)});
        }
        QVERIFY(f.library->syncEpisodes(slug, eps, false));
        QVERIFY(f.library->setInLibrary(testing::kBebop, true));
        QVERIFY(f.library->syncEpisodes(testing::kBebop, {{.id = QStringLiteral("1"), .number = 1}},
                                        false));

        const bool with_failed = since == u"nothing" || since == u"added" ||
                                 since == u"released from later" ||
                                 since == u"zero bytes cancels immediately";
        qint64 failed_id = 0;
        if (with_failed) {
            auto failed =
                f.repository->create(slug, 3, testing::titleOf(slug), api::Audio::Sub,
                                     downloads::TaskOrigin::Manual, f.episodePath(slug, 3));
            QVERIFY(failed);
            failed->state = TaskState::Failed;
            failed->issue = downloads::TaskIssue::NoSource;
            QVERIFY(f.repository->save(*failed));
            failed_id = failed->id;
        }
        f.makeManager();

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);
        if (single_work) {
            QVERIFY(view.single());
        }

        if (since == u"zero bytes cancels immediately") {
            f.manager->setQueueRunning(false);
            QVERIFY(f.enqueueMany(slug, {2}));
            QVERIFY(f.manager->enqueueMany(slug, {4}, testing::titleOf(slug),
                                           downloads::TaskOrigin::Manual, {}, std::nullopt,
                                           downloads::EnqueuePolicy::EnqueueOnly));
            const auto id2 = f.taskFor(slug, 2)->id;
            const auto id4 = f.taskFor(slug, 4)->id;
            QVERIFY(f.manager->task(id4)->held);
            QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
            QSignalSpy for_good(&view, &AnimeView::doneForGood);
            view.cancelSeries();
            QCOMPARE(asked.size(), 0);
            QCOMPARE(for_good.size(), 1);
            QCOMPARE(f.manager->task(id2)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(failed_id)->state, TaskState::Cancelled);
            QVERIFY(f.manager->task(id4)->held);
            view.cancelSeries(); // only the held one remains: nothing cancelled
            QCOMPARE(asked.size(), 0);
            QCOMPARE(for_good.size(), 1);
            QVERIFY(f.manager->task(id4)->held);
            return;
        }

        f.engine->setAutoHold(64 * 1024, testing::megaEncrypted().size());
        const bool with_second =
            !single_work && since != u"all ended" && since != u"taken out and added again" &&
            since != u"opened another anime" && since != u"unprompted confirmed";
        QList<double> initial{1};
        if (with_second) {
            initial.append(2);
        }
        QVERIFY(f.enqueueMany(slug, initial));
        QTRY_VERIFY_WITH_TIMEOUT(f.taskFor(slug, 1) && f.taskFor(slug, 1)->bytesDone > 0,
                                 testing::kDownloadTestTimeout);
        const auto id1 = f.taskFor(slug, 1)->id;
        const auto id2 = with_second ? f.taskFor(slug, 2)->id : 0;
        qint64 held_id = 0;
        if (since == u"nothing" || since == u"released from later") {
            QVERIFY(f.manager->enqueueMany(slug, {4}, testing::titleOf(slug),
                                           downloads::TaskOrigin::Manual, {}, std::nullopt,
                                           downloads::EnqueuePolicy::EnqueueOnly));
            held_id = f.taskFor(slug, 4)->id;
            QVERIFY(f.manager->task(held_id)->held);
        }
        qint64 bebop_id = 0;
        if (since == u"opened another anime") {
            QVERIFY(f.enqueueMany(testing::kBebop, {1}));
            bebop_id = f.taskFor(testing::kBebop, 1)->id;
        }
        if (since == u"started") {
            f.manager->pause(id1);
            QTRY_COMPARE(f.manager->task(id1)->state, TaskState::Paused);
        }

        QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
        QSignalSpy for_good(&view, &AnimeView::doneForGood);
        int count_when_asked = -1;
        connect(&view, &AnimeView::cancelConfirmationNeeded, this,
                [&](double, const QString&, const QString&) {
                    count_when_asked = view.unfinishedCount();
                });

        if (since == u"unprompted confirmed") {
            view.cancelSeries(true);
            QCOMPARE(asked.size(), 0);
            QCOMPARE(for_good.size(), 0);
            const auto left = f.manager->activeTaskFor(slug, 1);
            QVERIFY(left && left->id == id1 && left->inQueue());
            return;
        }

        view.cancelSeries();
        QCOMPARE(asked.size(), 1);
        QCOMPARE(asked.first().at(0).toDouble(), -1.0);
        QCOMPARE(for_good.size(), 0);
        QCOMPARE(count_when_asked, 1 + (with_second ? 1 : 0) + (with_failed ? 1 : 0));

        qint64 added_id = 0;
        if (since == u"added") {
            QVERIFY(f.enqueueMany(slug, {4}));
            added_id = f.taskFor(slug, 4)->id;
            QVERIFY(added_id > 0);
        } else if (since == u"released from later") {
            f.manager->release({held_id});
            QVERIFY(!f.manager->task(held_id)->held);
        } else if (since == u"started") {
            f.manager->resume(id1);
        } else if (since == u"one left for later") {
            f.manager->moveToLater({id2});
        } else if (since == u"all left for later") {
            f.manager->moveToLater({id1, id2});
        } else if (since == u"one ended" || since == u"all ended") {
            f.engine->complete(f.engine->activeGids().first(), testing::megaEncrypted());
            QTRY_COMPARE_WITH_TIMEOUT(f.manager->task(id1)->state, TaskState::Completed,
                                      testing::kDownloadTestTimeout);
        } else if (since == u"all cancelled meanwhile") {
            f.manager->removeAll({id1, id2});
        } else if (since == u"taken out and added again" || since == u"single episode") {
            f.manager->cancel(id1);
            QTRY_VERIFY(!f.manager->activeTaskFor(slug, 1));
            QVERIFY(f.enqueueMany(slug, {1}));
        } else if (since == u"opened another anime") {
            view.open(testing::kBebop);
        }

        view.cancelSeries(true);

        const bool cancels_anything = since == u"nothing" || since == u"added" ||
                                      since == u"released from later" || since == u"started" ||
                                      since == u"one left for later" || since == u"one ended" ||
                                      since == u"single episode confirmed";
        QCOMPARE(for_good.size(), cancels_anything ? 1 : 0);

        if (since == u"nothing") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(id2)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(failed_id)->state, TaskState::Cancelled);
            QVERIFY(f.manager->task(held_id)->held);
            view.cancelSeries(true); // second confirm is a no-op
            QCOMPARE(for_good.size(), 1);
        } else if (since == u"added") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(id2)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(failed_id)->state, TaskState::Cancelled);
            const auto survivor = f.manager->task(added_id);
            QVERIFY(survivor && survivor->inQueue());
        } else if (since == u"released from later") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(id2)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(failed_id)->state, TaskState::Cancelled);
            const auto survivor = f.manager->task(held_id);
            QVERIFY(survivor && survivor->inQueue());
        } else if (since == u"started") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Cancelled);
            QCOMPARE(f.manager->task(id2)->state, TaskState::Cancelled);
        } else if (since == u"one left for later") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Cancelled);
            const auto kept = f.manager->task(id2);
            QVERIFY(kept && kept->held);
        } else if (since == u"all left for later") {
            QVERIFY(f.manager->task(id1)->held);
            QVERIFY(f.manager->task(id2)->held);
        } else if (since == u"one ended") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Completed);
            QVERIFY(QFile::exists(f.library->episode(slug, 1)->value().filePath));
            QCOMPARE(f.manager->task(id2)->state, TaskState::Cancelled);
        } else if (since == u"all ended") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Completed);
            QVERIFY(QFile::exists(f.library->episode(slug, 1)->value().filePath));
        } else if (since == u"all cancelled meanwhile") {
            QVERIFY(!f.manager->task(id1));
            QVERIFY(!f.manager->task(id2));
        } else if (since == u"taken out and added again" || since == u"single episode") {
            const auto left = f.manager->activeTaskFor(slug, 1);
            QVERIFY(left && left->id != id1 && left->inQueue());
        } else if (since == u"single episode confirmed") {
            QCOMPARE(f.manager->task(id1)->state, TaskState::Cancelled);
        } else if (since == u"opened another anime") {
            QVERIFY(f.manager->task(id1)->inQueue());
            QVERIFY(f.manager->task(bebop_id)->inQueue());
        }
    }

    // A JDownloader task already being cancelled (or asked for again on the same id while
    // JDownloader lets go) is neither re-prompted nor cancelled by a stale confirmation.
    void jdownloaderCancellingAndAskedAgainAreSpared_data() {
        QTest::addColumn<QString>("kind");
        for (const auto* kind : {"series: asked again", "download: asked again",
                                 "series: already cancelling", "download: already cancelling"}) {
            QTest::newRow(kind) << QString::fromLatin1(kind);
        }
    }
    void jdownloaderCancellingAndAskedAgainAreSpared() {
        QFETCH(QString, kind);
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        f.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
        auto& jd = f.jds.emplace_back();
        jd.install(*f.server);
        f.server->route("GET", "/linkgrabberv2/abort", [](const auto&) {
            return testing::HttpTestServer::Response{.status = 503};
        });
        const auto slug = testing::kFrieren;
        f.resolveTo(
            testing::resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}),
            slug);
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(slug, {{.id = QStringLiteral("1"), .number = 1}}, false));
        f.makeManager();

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);

        QVERIFY(f.enqueueMany(slug, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(f.taskFor(slug, 1) && f.taskFor(slug, 1)->bytesDone > 0,
                                 testing::kDownloadTestTimeout);
        const auto id = f.taskFor(slug, 1)->id;
        QVERIFY(f.taskOf(id)->handedOver());

        QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
        QSignalSpy for_good(&view, &AnimeView::doneForGood);
        const bool series = kind.startsWith(u"series:");
        if (series) {
            view.cancelSeries();
        } else {
            view.cancelDownload(1);
        }
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 0);

        f.manager->cancel(id);
        QVERIFY(f.taskOf(id)->beingCancelled());
        const bool again = kind.endsWith(u"asked again");
        if (again) {
            QVERIFY(f.enqueueMany(slug, {1}));
            QCOMPARE(f.taskOf(id)->id, id);
            QCOMPARE(f.taskOf(id)->again, downloads::Again::InLine);
        }

        if (series) {
            view.cancelSeries(true);
        } else {
            view.cancelDownload(1, true);
        }
        QCOMPARE(for_good.size(), 0);
        QVERIFY(f.taskOf(id)->beingCancelled());
        if (again) {
            QCOMPARE(f.taskOf(id)->again, downloads::Again::InLine);
        } else {
            // Already cancelling with no new request: asking again neither prompts nor wipes undo.
            if (series) {
                view.cancelSeries();
            } else {
                view.cancelDownload(1);
            }
            QCOMPARE(asked.size(), 1);
            QCOMPARE(for_good.size(), 0);
        }
    }

    // Cancelling a failed episode cancels it for real, and any unconfirmed cancel drops stale asks.
    void cancellingFailedDownloadWorksAndClearsStalePrompts() {
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        const auto slug = testing::kFrieren;
        QVERIFY(f.library->setInLibrary(slug, true));
        QList<api::Episode> eps;
        for (int n = 1; n <= 4; ++n) {
            eps.append({.id = QString::number(n), .number = static_cast<double>(n)});
        }
        QVERIFY(f.library->syncEpisodes(slug, eps, false));

        const auto seed = [&](double number, TaskState state, qint64 done) -> qint64 {
            auto task =
                f.repository->create(slug, number, testing::titleOf(slug), api::Audio::Sub,
                                     downloads::TaskOrigin::Manual, f.episodePath(slug, number));
            if (!task) {
                return 0;
            }
            task->state = state;
            task->bytesDone = done;
            task->bytesTotal = done > 0 ? done * 2 : 0;
            if (state == TaskState::Failed) {
                task->issue = downloads::TaskIssue::NoSource;
            }
            return f.repository->save(*task) ? task->id : 0;
        };
        const auto id1 = seed(1, TaskState::Failed, 64 * 1024);
        const auto id2 = seed(2, TaskState::Failed, 0);
        const auto id3 = seed(3, TaskState::Paused, 64 * 1024);
        const auto id4 = seed(4, TaskState::Paused, 0);
        QVERIFY(id1 > 0 && id2 > 0 && id3 > 0 && id4 > 0);
        f.makeManager();

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);

        QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
        QSignalSpy for_good(&view, &AnimeView::doneForGood);

        // Failed with partial bytes: prompts, then cancels cleanly.
        view.cancelDownload(1);
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 0);
        view.cancelDownload(1, true);
        QCOMPARE(for_good.size(), 1);
        QCOMPARE(f.manager->task(id1)->state, TaskState::Cancelled);

        // Failed with 0 bytes: cancels immediately without prompting.
        view.cancelDownload(2);
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 2);
        QCOMPARE(f.manager->task(id2)->state, TaskState::Cancelled);

        // Unconfirmed cancelDownload(4) clears a pending cancelSeries prompt unconditionally.
        view.cancelSeries();
        QCOMPARE(asked.size(), 2);
        view.cancelDownload(4); // 0 bytes, cancels ep 4 and drops series prompt
        QCOMPARE(for_good.size(), 3);
        QCOMPARE(f.manager->task(id4)->state, TaskState::Cancelled);
        view.cancelSeries(true); // must not cancel ep 3
        QCOMPARE(for_good.size(), 3);
        QCOMPARE(f.manager->task(id3)->state, TaskState::Paused);

        // Unconfirmed cancelSeries() clears a pending cancelDownload prompt unconditionally.
        view.cancelDownload(3);
        QCOMPARE(asked.size(), 3);
        f.manager->moveToLater({id3});
        view.cancelSeries(); // nothing in line, still drops cancelDownload prompt
        f.manager->release({id3});
        f.manager->pause(id3);
        view.cancelDownload(3, true); // stale prompt must not cancel ep 3
        QCOMPARE(for_good.size(), 3);
        QCOMPARE(f.manager->task(id3)->state, TaskState::Paused);
    }

    // Normal JDownloader abort (no 503): cancel + askAgain finishes before the user confirms,
    // reusing the same task id with a new submission UUID. Confirming must spare the new download.
    void normalJdAbortAndAskAgainSparesNewDownload_data() {
        QTest::addColumn<bool>("series");
        QTest::newRow("download") << false;
        QTest::newRow("series") << true;
    }
    void normalJdAbortAndAskAgainSparesNewDownload() {
        QFETCH(bool, series);
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        f.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
        auto& jd = f.jds.emplace_back();
        jd.install(*f.server);
        const auto slug = testing::kFrieren;
        f.resolveTo(
            testing::resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}),
            slug);
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(slug, {{.id = QStringLiteral("1"), .number = 1}}, false));
        f.makeManager();

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);

        QVERIFY(f.enqueueMany(slug, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(f.taskFor(slug, 1) && f.taskFor(slug, 1)->bytesDone > 0,
                                 testing::kDownloadTestTimeout);
        const auto id = f.taskFor(slug, 1)->id;
        const auto old_submission = f.taskOf(id)->engineSubmission;
        QVERIFY(!old_submission.isEmpty());

        QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
        QSignalSpy for_good(&view, &AnimeView::doneForGood);
        if (series) {
            view.cancelSeries();
        } else {
            view.cancelDownload(1);
        }
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 0);

        // Cancel and immediately re-request; let JDownloader complete the abort normally.
        f.manager->cancel(id);
        QVERIFY(f.taskOf(id)->beingCancelled());
        QVERIFY(f.enqueueMany(slug, {1}));
        QCOMPARE(f.taskOf(id)->again, downloads::Again::InLine);
        jd.moved = false;
        QTRY_VERIFY_WITH_TIMEOUT(jd.submissions == 2 && jd.moved && !f.taskOf(id)->beingCancelled(),
                                 testing::kDownloadTestTimeout);
        const auto new_submission = f.taskOf(id)->engineSubmission;
        QVERIFY(!new_submission.isEmpty() && new_submission != old_submission);

        if (series) {
            view.cancelSeries(true);
        } else {
            view.cancelDownload(1, true);
        }
        QCOMPARE(for_good.size(), 0);
        const auto current = f.taskOf(id);
        QVERIFY(current && !current->beingCancelled() && current->inQueue());
        QCOMPARE(current->engineSubmission, new_submission);
    }

    // Mixed active + JD beingCancelled(Again::InLine) cancels both on confirm; Again::Later is
    // spared by cancelSeries() just like held tasks.
    void cancelSeriesHandlesMixedActiveAndJdAgain() {
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        f.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
        auto& jd = f.jds.emplace_back();
        jd.install(*f.server);
        f.server->route("GET", "/linkgrabberv2/abort", [](const auto&) {
            return testing::HttpTestServer::Response{.status = 503};
        });
        const auto slug = testing::kFrieren;
        f.resolveTo(
            testing::resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}),
            slug);
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(slug,
                                        {{.id = QStringLiteral("1"), .number = 1},
                                         {.id = QStringLiteral("2"), .number = 2},
                                         {.id = QStringLiteral("3"), .number = 3}},
                                        false));
        auto paused = f.repository->create(slug, 1, testing::titleOf(slug), api::Audio::Sub,
                                           downloads::TaskOrigin::Manual, f.episodePath(slug, 1));
        QVERIFY(paused);
        paused->state = TaskState::Paused;
        paused->bytesDone = 64 * 1024;
        paused->bytesTotal = 128 * 1024;
        QVERIFY(f.repository->save(*paused));
        const auto id1 = paused->id;
        f.makeManager();

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);

        // Ep 2 handed over to JD, cancelled, then re-requested in line (Again::InLine).
        QVERIFY(f.enqueueMany(slug, {2}));
        QTRY_VERIFY_WITH_TIMEOUT(f.taskFor(slug, 2) && f.taskFor(slug, 2)->bytesDone > 0,
                                 testing::kDownloadTestTimeout);
        const auto id2 = f.taskFor(slug, 2)->id;
        f.manager->cancel(id2);
        QVERIFY(f.taskOf(id2)->beingCancelled());
        QVERIFY(f.enqueueMany(slug, {2}));
        QCOMPARE(f.taskOf(id2)->again, downloads::Again::InLine);

        // Ep 3 handed over to JD, cancelled, then re-requested for Later (Again::Later).
        jd.moved = false;
        QVERIFY(f.enqueueMany(slug, {3}));
        QTRY_VERIFY_WITH_TIMEOUT(f.taskFor(slug, 3) && f.taskFor(slug, 3)->bytesDone > 0,
                                 testing::kDownloadTestTimeout);
        const auto id3 = f.taskFor(slug, 3)->id;
        f.manager->cancel(id3);
        QVERIFY(f.taskOf(id3)->beingCancelled());
        QVERIFY(f.manager->enqueueMany(slug, {3}, testing::titleOf(slug),
                                       downloads::TaskOrigin::Manual, {}, std::nullopt,
                                       downloads::EnqueuePolicy::EnqueueOnly));
        QCOMPARE(f.taskOf(id3)->again, downloads::Again::Later);

        QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
        QSignalSpy for_good(&view, &AnimeView::doneForGood);
        view.cancelSeries();
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 0);
        view.cancelSeries(true);
        QCOMPARE(for_good.size(), 1);
        QCOMPARE(f.taskOf(id1)->state, TaskState::Cancelled);
        QCOMPARE(f.taskOf(id2)->again, downloads::Again::No);
        QCOMPARE(f.taskOf(id3)->again, downloads::Again::Later);

        // With only Again::Later remaining, cancelSeries() spares it and does not emit doneForGood.
        view.cancelSeries();
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 1);
        QCOMPARE(f.taskOf(id3)->again, downloads::Again::Later);
    }

    // A JD task that was Queued when the prompt opened and hands over to JD before confirm is
    // still the same asked download and must be cancelled.
    void jdQueuedHandedOverWhileConfirmOpenIsStillCancelled() {
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });
        f.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
        auto& jd = f.jds.emplace_back();
        jd.install(*f.server);
        const auto slug = testing::kFrieren;
        f.resolveTo(
            testing::resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}),
            slug);
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(
            slug,
            {{.id = QStringLiteral("1"), .number = 1}, {.id = QStringLiteral("2"), .number = 2}},
            false));
        auto paused = f.repository->create(slug, 1, testing::titleOf(slug), api::Audio::Sub,
                                           downloads::TaskOrigin::Manual, f.episodePath(slug, 1));
        QVERIFY(paused);
        paused->state = TaskState::Paused;
        paused->bytesDone = 64 * 1024;
        paused->bytesTotal = 128 * 1024;
        QVERIFY(f.repository->save(*paused));
        const auto id1 = paused->id;
        f.makeManager();
        f.manager->setQueueRunning(false);

        library::LibraryService service(*f.library, *f.api);
        playback::Player player(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        app::AppSettings settings(f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
        AnimeView view(app::Services{*f.api, service, *f.manager, player, settings});
        view.open(slug);

        QVERIFY(f.enqueueMany(slug, {2}));
        const auto id2 = f.taskFor(slug, 2)->id;
        QCOMPARE(f.taskOf(id2)->state, TaskState::Queued);
        QVERIFY(f.taskOf(id2)->engineSubmission.isEmpty());

        QSignalSpy asked(&view, &AnimeView::cancelConfirmationNeeded);
        QSignalSpy for_good(&view, &AnimeView::doneForGood);
        view.cancelSeries();
        QCOMPARE(asked.size(), 1);
        QCOMPARE(for_good.size(), 0);

        // Hand over ep 2 to JDownloader while the confirmation dialog is open.
        f.manager->setQueueRunning(true);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved && f.taskOf(id2)->handedOver() &&
                                     !f.taskOf(id2)->engineSubmission.isEmpty(),
                                 testing::kDownloadTestTimeout);

        view.cancelSeries(true);
        QCOMPARE(for_good.size(), 1);
        QCOMPARE(f.taskOf(id1)->state, TaskState::Cancelled);
        QTRY_COMPARE_WITH_TIMEOUT(f.taskOf(id2)->state, TaskState::Cancelled,
                                  testing::kDownloadTestTimeout);
    }

    // The button that names how many downloads those; the watched ones are asked for apart.
    void theButtonDownloadsWhatItSays() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        QVERIFY(f.watch(1));
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.show(QStringLiteral("a"), true);
        QCOMPARE(f.view->primaryAction(), Action::DownloadAll);
        QCOMPARE(f.view->primaryText(), QStringLiteral("Descargar restantes (2)"));
        f.view->primary();
        QCOMPARE(f.manager->tasks().size(), 2);
        QVERIFY(!f.view->episodes()->task(1));
        f.view->downloadMissing();
        QCOMPARE(f.manager->tasks().size(), 3);
    }

    // One mark by hand can be taken back too, and says which it was.
    void oneMarkIsTakenBack() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show();
        QSignalSpy offers(f.view.get(), &AnimeView::undoable);
        const auto watched = [&f](double number) {
            return f.view->episodes()->episode(number)->state == library::WatchState::Watched;
        };
        f.view->markWatched(2);
        QCOMPARE(offers.last().first().toString(), QStringLiteral("Episodio 2 marcado como visto"));
        QVERIFY(watched(2));
        f.view->undo();
        QVERIFY(!watched(2));
        f.view->markWatched(2);
        f.view->markUnwatched(2);
        QCOMPARE(offers.last().first().toString(),
                 QStringLiteral("Episodio 2 marcado como no visto"));
        f.view->undo();
        QVERIFY(watched(2));
        QCOMPARE(f.view->titleOf(QStringLiteral("a")), QStringLiteral("Anime"));
        QCOMPARE(f.view->titleOf(QStringLiteral("nobody")), QString());
    }

    // Whatever Deshacer takes back, the library is left as it was, row by row: an anime outside it
    // is outside again, one taken out by hand is so too, and one saved for later goes on waiting.
    void undoLeavesTheLibraryAsItWas_data() {
        QTest::addColumn<QString>("place");
        QTest::addColumn<QString>("change");
        for (const auto* place :
             {"outside", "taken out", "in the library", "for later", "archived"}) {
            for (const auto* change : {"mark", "unmark", "range", "back", "all", "none",
                                       "selection", "selection unmarked", "position", "score",
                                       "no score", "note", "no note", "for later", "download"}) {
                QTest::addRow("%s: %s", place, change)
                    << QString::fromLatin1(place) << QString::fromLatin1(change);
            }
            const bool inside =
                QByteArrayView(place) != "outside" && QByteArrayView(place) != "taken out";
            for (const auto* change : {inside ? "news" : "join", "favourite"}) {
                QTest::addRow("%s: %s", place, change)
                    << QString::fromLatin1(place) << QString::fromLatin1(change);
            }
        }
    }
    void undoLeavesTheLibraryAsItWas() {
        QFETCH(QString, place);
        QFETCH(QString, change);
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 6));
        // Some of it seen before: one played, one marked and one half way.
        QVERIFY(f.repo->markEpisodes(slug, {1, 2}, true));
        QVERIFY(f.repo->setWatchState(slug, 3, library::WatchState::Watching, 600'000, 1'440'000));
        QVERIFY(f.repo->setScore(slug, 7));
        QVERIFY(f.repo->setNote(slug, QStringLiteral("Hasta el arco 2.")));
        QVERIFY(f.db->run(QStringLiteral(
            "INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, "
            "finished) VALUES ('a', 1, 'player', 1000, 1441000, 1440000, 1)")));
        QVERIFY(f.db->run(QStringLiteral("UPDATE episode SET state_at = number * 1000 WHERE "
                                         "state <> 0")));
        QVERIFY(
            f.db->run(QStringLiteral("UPDATE anime SET added_at = 500, last_activity_at = 900")));
        if (place == u"outside" || place == u"taken out") {
            QVERIFY(f.repo->setInLibrary(slug, false));
        }
        if (place == u"taken out") {
            QVERIFY(f.db->run(QStringLiteral("INSERT INTO personal_exclusion VALUES ('a')")));
        } else if (place == u"for later") {
            QVERIFY(f.repo->setWatchLater(slug, true));
        } else if (place == u"archived") {
            QVERIFY(f.repo->setArchived(slug, true));
        }
        f.downloads = f.root.filePath(QStringLiteral("Anime"));
        f.show(slug, change == u"download");
        QTRY_VERIFY(!f.view->refreshing());
        // News, which the page of one in the library has already taken by showing it.
        if (!f.view->inLibrary()) {
            QVERIFY(f.db->run(QStringLiteral("UPDATE episode SET is_new = 1 WHERE number = 4")));
        }
        const auto before = everythingIn(*f.db);
        const auto choose = [&f](const QList<double>& numbers) {
            for (const auto number : numbers) {
                f.view->episodes()->toggle(number, false);
            }
        };
        const QHash<QString, std::function<void()>> changes{
            {QStringLiteral("mark"), [&] { f.view->markWatched(4); }},
            {QStringLiteral("unmark"), [&] { f.view->markUnwatched(2); }},
            {QStringLiteral("range"), [&] { f.view->markWatchedThrough(5); }},
            {QStringLiteral("back"), [&] { f.view->markUnwatchedFrom(2); }},
            {QStringLiteral("all"), [&] { f.view->markAllWatched(); }},
            {QStringLiteral("none"), [&] { f.view->markAllUnwatched(); }},
            {QStringLiteral("selection"),
             [&] {
                 choose({2, 3, 5});
                 f.view->markSelection(true);
             }},
            {QStringLiteral("selection unmarked"),
             [&] {
                 choose({1, 2, 3});
                 f.view->markSelection(false);
             }},
            {QStringLiteral("position"), [&] { f.view->continueFrom(4, QStringLiteral("12:30")); }},
            {QStringLiteral("score"), [&] { f.view->setOwnScore(9); }},
            {QStringLiteral("no score"), [&] { f.view->setOwnScore(0); }},
            {QStringLiteral("note"), [&] { f.view->setNote(QStringLiteral("Otra cosa.")); }},
            {QStringLiteral("no note"), [&] { f.view->setNote(QString()); }},
            {QStringLiteral("for later"), [&] { f.view->setWatchLater(!f.view->watchLater()); }},
            {QStringLiteral("download"), [&] { f.view->download(5); }},
            {QStringLiteral("join"), [&] { f.view->joinLibrary(); }},
            {QStringLiteral("favourite"), [&] { f.view->setFavorite(true); }},
            {QStringLiteral("news"), [&] { f.view->setNews(false, true); }}};
        // What the page shows by itself is taken back too, without a notice.
        const bool quiet = f.view->inLibrary() && (change == u"favourite" || change == u"news");
        QSignalSpy offers(f.view.get(), &AnimeView::undoable);
        QSignalSpy quietly(f.view.get(), &AnimeView::quietlyUndoable);
        QSignalSpy asked(f.view->requests(), &DownloadRequests::told);
        const auto undo = [&] {
            change == u"download" ? f.view->requests()->undo() : f.view->undo();
        };
        changes.value(change)();
        QVERIFY(everythingIn(*f.db) != before);
        QCOMPARE(offers.size() + asked.size(), quiet ? 0 : 1);
        QCOMPARE(quietly.size(), quiet ? 1 : 0);
        undo();
        COMPARE_LIBRARY(everythingIn(*f.db), before);
        // And the page says so.
        QCOMPARE(f.view->inLibrary(), place != u"outside" && place != u"taken out");
        QCOMPARE(f.view->watchLater(), place == u"for later");
        QCOMPARE(f.view->ownScore(), 7);
        QCOMPARE(watchedIn(*f.view), 2);
        undo(); // once
        COMPARE_LIBRARY(everythingIn(*f.db), before);
    }

    // Joining brings the rest of the franchise once its detail arrives; taken back, they go too,
    // but for what the person has already made theirs.
    void undoTakesBackWhatTheAnimeBrought_data() {
        QTest::addColumn<QString>("place");
        QTest::addColumn<bool>("kept");
        QTest::newRow("outside") << QStringLiteral("outside") << false;
        QTest::newRow("taken out") << QStringLiteral("taken out") << false;
        QTest::newRow("for later") << QStringLiteral("for later") << false;
        QTest::newRow("beside its franchise") << QStringLiteral("beside") << false;
        QTest::newRow("one of them kept") << QStringLiteral("outside") << true;
    }
    void undoTakesBackWhatTheAnimeBrought() {
        QFETCH(QString, place);
        QFETCH(bool, kept);
        const auto slug = QStringLiteral("sousou-no-frieren");
        const auto second = QStringLiteral("frieren-2");
        const auto before_it = QStringLiteral("frieren-0");
        // Its detail, with a sequel and an earlier part.
        auto answer = QJsonDocument::fromJson(frierenDetail()).object();
        auto detail = answer[QStringLiteral("data")].toObject();
        QJsonArray relations;
        const std::array<std::tuple<QString, QString, QString>, 2> others{
            {{QStringLiteral("SEQUEL"), second, QStringLiteral("2026-01-16T00:00:00.000Z")},
             {QStringLiteral("PREQUEL"), before_it, QStringLiteral("2020-01-16T00:00:00.000Z")}}};
        for (const auto& [kind, other, date] : others) {
            const QJsonObject anime{
                {QStringLiteral("id"), other},
                {QStringLiteral("slug"), other},
                {QStringLiteral("title"), other},
                {QStringLiteral("synopsis"), QJsonValue::Null},
                {QStringLiteral("posterUrl"), QJsonValue::Null},
                {QStringLiteral("backdropUrl"), QJsonValue::Null},
                {QStringLiteral("backdropSrcSet"), QJsonValue::Null},
                {QStringLiteral("category"), detail[QStringLiteral("category")]},
                {QStringLiteral("status"), QStringLiteral("FINISHED")},
                {QStringLiteral("startDate"), date},
                {QStringLiteral("mature"), false}};
            relations.append(QJsonObject{{QStringLiteral("kind"), kind},
                                         {QStringLiteral("position"), relations.size()},
                                         {QStringLiteral("anime"), anime}});
        }
        detail[QStringLiteral("relations")] = relations;
        answer[QStringLiteral("data")] = detail;
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kFrieren, QJsonDocument(answer).toJson(), 0);
        serve(server, kFrierenEpisodes, kTwoEpisodes, 0);

        Fixture f;
        f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show(slug);
        QTRY_VERIFY(f.view->loaded() && !f.view->refreshing());
        QTRY_VERIFY(f.repo->anime(second)->has_value());
        if (place == u"taken out") {
            QVERIFY(f.db->run(QStringLiteral("INSERT INTO personal_exclusion VALUES (?)"), {slug}));
        } else if (place == u"for later") {
            f.view->setWatchLater(true);
            QTRY_VERIFY(!f.library->isRefreshing(slug));
        } else if (place == u"beside") {
            // The sequel was there, alone in a franchise of the app's.
            QVERIFY(f.repo->setInLibrary(second, true));
            const auto franchise = f.repo->createFranchise(second);
            QVERIFY(franchise);
            QVERIFY(f.db->run(QStringLiteral("INSERT INTO franchise_member (franchise_id, slug) "
                                             "VALUES (?, ?)"),
                              {*franchise, second}));
        }
        QTest::qWait(0);
        const auto before = everythingIn(*f.db, testing::kFetched);
        f.view->markAllWatched();
        QTRY_VERIFY(!f.library->isRefreshing(slug));
        const auto grouped = f.repo->franchiseForSlug(slug);
        QVERIFY(grouped && grouped->has_value());
        if (place == u"beside") { // the earlier part would come later, with its own detail
            QCOMPARE((*grouped)->title, f.view->title());
            QCOMPARE((*grouped)->members.size(), 2);
        } else {
            QCOMPARE((*grouped)->title, before_it); // its earliest part names it
            QCOMPARE((*grouped)->members.size(), 3);
            QVERIFY(f.repo->anime(before_it)->value().inLibrary);
        }
        if (kept) {
            QVERIFY(f.library->setFlag(second, library::Flag::Favorite, true));
        }
        QSignalSpy lists(f.library.get(), &library::LibraryService::listChanged);
        f.view->undo();
        QCOMPARE(lists.size(), 1);
        QVERIFY(!f.repo->anime(before_it)->value().inLibrary);
        QCOMPARE(f.view->inLibrary(), place == u"for later");
        if (kept) {
            QVERIFY(f.repo->anime(second)->value().inLibrary);
            // With the franchise it came with, for who made it theirs.
            QCOMPARE(f.repo->franchiseMembers(second).value(), QStringList{second});
            QVERIFY(f.repo->franchiseForSlug(second)->has_value());
        } else {
            COMPARE_LIBRARY(everythingIn(*f.db, testing::kFetched), before);
        }
    }

    // What the person did after a change is theirs: taking the change back leaves it alone.
    void undoRespectsWhatCameAfter() {
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 6));
        QVERIFY(f.repo->setInLibrary(slug, false));
        f.show();
        f.view->markWatched(1);
        QVERIFY(f.library->setFlag(slug, library::Flag::Favorite, true)); // from its card
        f.view->undo();
        QVERIFY(f.view->inLibrary()); // a favourite of the library
        QVERIFY(f.view->favorite());
        QCOMPARE(watchedIn(*f.view), 0);

        // Half way one, it was marked; then another was started: that one goes on.
        QVERIFY(f.repo->setWatchState(slug, 2, library::WatchState::Watching, 60'000, 1'440'000));
        f.library->announce(slug);
        f.view->markWatched(2);
        QVERIFY(f.repo->setWatchState(slug, 3, library::WatchState::Watching, 90'000, 1'440'000));
        f.view->undo();
        const auto episodes = f.repo->episodes(slug);
        QCOMPARE(episodes->at(1).state, library::WatchState::Unwatched);
        QCOMPARE(episodes->at(1).positionMs, 60'000);
        QCOMPARE(episodes->at(2).state, library::WatchState::Watching);

        // Marked, and then played: it stays as the player left it.
        f.view->markWatched(5);
        QVERIFY(f.repo->setWatchState(slug, 5, library::WatchState::Watching, 30'000, 1'440'000));
        f.view->undo();
        QCOMPARE(f.repo->episodes(slug)->at(4).positionMs, 30'000);

        // Taken out by hand, kept for later and made a favourite since: it stays, and nothing says
        // it was taken out.
        QVERIFY(f.repo->setFlag(slug, library::Flag::Favorite, false));
        QVERIFY(f.repo->setInLibrary(slug, false));
        QVERIFY(f.db->run(QStringLiteral("INSERT INTO personal_exclusion VALUES ('a')")));
        f.library->announce(slug);
        f.view->setWatchLater(true);
        QVERIFY(f.library->setFlag(slug, library::Flag::Favorite, true));
        f.view->undo();
        QVERIFY(f.view->inLibrary() && f.view->watchLater() && f.view->favorite());
        QVERIFY(!f.db->run(QStringLiteral("SELECT slug FROM personal_exclusion"))->next());
    }

    // The minute of one kept by hand and another one started since: this one has again the minute
    // it had, and the one in progress is the other.
    void aPositionIsTakenBackWithAnotherStarted_data() {
        QTest::addColumn<bool>("finished");
        QTest::newRow("under way") << false;
        QTest::newRow("seen to its end") << true;
    }
    void aPositionIsTakenBackWithAnotherStarted() {
        QFETCH(bool, finished);
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 6));
        QVERIFY(f.repo->setWatchState(slug, 3, library::WatchState::Watching, 600'000, 1'440'000));
        f.show(slug);
        QTRY_VERIFY(!f.view->refreshing());
        // All of it but the other episode, and when the work was last touched.
        const auto everything = [&f] {
            auto rows = everythingIn(*f.db, {QStringLiteral("last_activity_at")});
            rows.removeIf([](const QString& row) { return row.contains(u"number=5 "); });
            return rows;
        };
        auto expected = everything();
        for (auto& row : expected) {
            if (row.startsWith(u"episode ")) { // the other one is it now
                row.replace(QStringLiteral(" state=1 "), QStringLiteral(" state=0 "));
            }
        }
        expected.sort();
        for (const double number : {4.0, 3.0}) {
            f.view->continueFrom(number, QStringLiteral("12:30"));
            QCOMPARE(f.repo->episode(slug, number)->value().positionMs, 750'000);
            QVERIFY(
                f.repo->setWatchState(slug, 5, library::WatchState::Watching, 90'000, 1'440'000));
            if (finished) {
                QVERIFY(f.repo->setWatchState(slug, 5, library::WatchState::Watched));
            }
            f.view->undo();
            auto rows = everything();
            rows.sort();
            COMPARE_LIBRARY(rows, expected);
            QCOMPARE(f.repo->episode(slug, 5)->value().state,
                     finished ? library::WatchState::Watched : library::WatchState::Watching);
        }
    }

    // «¿Dónde te quedaste?» opens on the minute it has, as it is typed: kept again, nothing
    // changes.
    void aPositionIsSaidAsItIsTyped() {
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 6));
        f.show(slug);
        for (const qint64 at : {9'000, 750'000, 3'723'000}) {
            QVERIFY(f.repo->setWatchState(slug, 3, library::WatchState::Watching, at, 7'200'000));
            f.library->announce(slug);
            const auto text = f.view->positionText(3);
            QVERIFY(f.view->clockValid(3, text));
            f.view->continueFrom(3, text);
            QCOMPARE(f.repo->episode(slug, 3)->value().positionMs, at);
        }
        QCOMPARE(f.view->positionText(3), QStringLiteral("1:02:03"));
        QCOMPARE(f.view->positionText(4), QString());
        f.view->markWatched(3);
        QCOMPARE(f.view->positionText(3), QString());
    }

    // Marked from here and again from another place, it stays watched, and the history goes on
    // saying it once.
    void markedAgainSinceItKeepsItsMark() {
        const auto slug = QStringLiteral("a");
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished, 1, 6));
        f.show(slug);
        QTRY_VERIFY(!f.view->refreshing());
        const auto besides = [&f](QLatin1StringView number) {
            auto rows = everythingIn(*f.db, {QStringLiteral("last_activity_at")});
            rows.removeIf([&](const QString& row) { return row.contains(number); });
            return rows;
        };
        const auto history = [&f] {
            QStringList rows;
            auto query = f.db->run(QStringLiteral(
                "SELECT source || ' ' || CAST(number AS INTEGER) FROM viewing ORDER BY id"));
            while (query && query->next()) {
                rows.append(query->value(0).toString());
            }
            return rows;
        };
        const auto watched = [&f, &slug](double number) {
            return f.repo->episode(slug, number)->value().state == library::WatchState::Watched;
        };
        const auto before = besides(QLatin1StringView("number=4 "));
        f.view->markWatchedThrough(4);
        testing::aMomentLater();
        QVERIFY(f.library->markWatched(slug, 4));
        QCOMPARE(history().size(), 4);
        f.view->undo();
        QVERIFY(watched(4));
        QCOMPARE(history(), QStringList{QStringLiteral("marked 4")});
        COMPARE_LIBRARY(besides(QLatin1StringView("number=4 ")), before);

        // Taken out and marked again: once too.
        f.view->markUnwatched(4);
        QCOMPARE(history(), QStringList());
        testing::aMomentLater();
        QVERIFY(f.library->markWatched(slug, 4));
        f.view->undo();
        QVERIFY(watched(4));
        QCOMPARE(history(), QStringList{QStringLiteral("marked 4")});

        // Seen since, what was played says it.
        f.view->markWatched(5);
        testing::aMomentLater();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(f.db->run(QStringLiteral("INSERT INTO viewing (slug, number, source, started_at, "
                                         "ended_at, watched_ms, finished) VALUES ('a', 5, "
                                         "'player', ?, ?, 1440000, 1)"),
                          {now - 1'440'000, now}));
        QVERIFY(f.watch(5));
        f.view->undo();
        QVERIFY(watched(5));
        QCOMPARE(history(), (QStringList{QStringLiteral("marked 4"), QStringLiteral("player 5")}));
    }

    // One that does not load says why, by what failed, under what its card said of it.
    void saysWhyItDoesNotLoad_data() {
        QTest::addColumn<int>("status"); // 0: nobody answers
        QTest::addColumn<QString>("reason");
        QTest::newRow("offline") << 0 << QStringLiteral("Revisa la conexión.");
        QTest::newRow("too many") << 429
                                  << QStringLiteral(
                                         "Demasiadas peticiones seguidas. Espera un momento.");
        QTest::newRow("gone") << 404 << QStringLiteral("Ya no está en el catálogo.");
        QTest::newRow("the server")
            << 503
            << QStringLiteral("El servidor de AnimeHub no responde bien. Prueba en unos minutos.");
    }
    void saysWhyItDoesNotLoad() {
        QFETCH(int, status);
        QFETCH(QString, reason);
        testing::HttpTestServer server;
        Fixture f;
        if (status > 0) {
            QVERIFY(server.listen());
            for (const auto* path : {kFrieren, kFrierenEpisodes}) {
                server.route("GET", path, [status](const testing::HttpTestServer::Request&) {
                    return testing::HttpTestServer::Response{.status = status};
                });
            }
            f.apiUrl = server.url(QStringLiteral("/api/v1/"));
        }
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show();
        library::AnimeRecord card;
        card.slug = QStringLiteral("sousou-no-frieren");
        card.title = QStringLiteral("Sousou no Frieren");
        card.posterUrl = QUrl(QStringLiteral("https://example.org/poster.jpg"));
        f.view->open(card.slug, card);
        QTRY_COMPARE(f.view->problem(), QStringLiteral("No se pudo cargar este anime. ") + reason);
        QCOMPARE(f.view->title(), card.title);
        QCOMPARE(f.view->posterUrl(), card.posterUrl);
    }

    // Without a connection the page says so, and since when is what it shows.
    void saysWhatItShowsWithoutAConnection() {
        Fixture f;
        QVERIFY(f.open(api::AnimeStatus::Finished));
        f.show();
        QTRY_VERIFY(!f.view->refreshing());
        QTRY_VERIFY(f.view->offline());
        QVERIFY(f.view->problem().isEmpty());
        QCOMPARE(f.view->savedSince(), QString()); // nothing of it was ever answered

        auto server = std::make_unique<testing::HttpTestServer>();
        QVERIFY(server->listen());
        serve(*server, kFrieren, frierenDetail(), 0);
        serve(*server, kFrierenEpisodes, kTwoEpisodes, 0);
        Fixture g;
        g.apiUrl = server->url(QStringLiteral("/api/v1/"));
        QVERIFY(g.open(api::AnimeStatus::Finished));
        g.show(QStringLiteral("sousou-no-frieren"));
        QTRY_VERIFY(!g.view->refreshing());
        QVERIFY(!g.view->offline());
        QDateTime saved;
        testing::stampCache(g.root.path(), saved);
        server.reset();
        g.view->reload();
        QTRY_VERIFY(g.view->offline());
        QVERIFY2(testing::isRecentSince(g.view->savedSince(), saved),
                 qPrintable(g.view->savedSince()));
    }

    // Series-level Play CTA uses "Continuar ep. X" once started, "Ver ep. 1" when unstarted;
    // single-episode films use "Ver" when unstarted and "Continuar" when mid-way.
    void singleAndStartedSeriesPlayText() {
        Fixture film;
        QVERIFY(film.open(api::AnimeStatus::Finished, 1, 1, QStringLiteral("Película")));
        QVERIFY(film.keep(1));
        film.show();
        QCOMPARE(film.view->primaryAction(), Action::Play);
        QCOMPARE(film.view->primaryText(), QStringLiteral("Ver"));

        QVERIFY(film.repo->setWatchState(QStringLiteral("a"), 1, library::WatchState::Watching,
                                         120'000, 5'400'000));
        film.library->announce(QStringLiteral("a"));
        QTRY_COMPARE(film.view->primaryText(), QStringLiteral("Continuar"));
    }
};

QTEST_GUILESS_MAIN(AnimeViewTest)
#include "anime_view_test.moc"
