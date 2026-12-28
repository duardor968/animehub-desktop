#include "app/catalog_view.h"
#include "cache_clock.h"
#include "downloads/aria2.h"
#include "http_test_server.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>

#include <algorithm>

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

int pageOf(const HttpTestServer::Request& request) {
    return QUrlQuery(QString::fromLatin1(request.query))
        .queryItemValue(QStringLiteral("page"))
        .toInt();
}

// A page of the catalog with `count` anime, numbered from `first`.
HttpTestServer::Response catalogPage(int page, int pages, int first, int count) {
    QJsonArray data;
    for (int number = first; number < first + count; ++number) {
        const auto slug = QStringLiteral("anime-%1").arg(number);
        data.append(QJsonObject{{QStringLiteral("id"), slug},
                                {QStringLiteral("slug"), slug},
                                {QStringLiteral("title"), slug},
                                {QStringLiteral("status"), QStringLiteral("AIRING")},
                                {QStringLiteral("mature"), false}});
    }
    auto body = QJsonDocument::fromJson(fixture("catalog.json")).object();
    auto meta = body.value(QStringLiteral("meta")).toObject();
    meta.insert(QStringLiteral("page"), page);
    meta.insert(QStringLiteral("totalPages"), pages);
    meta.insert(QStringLiteral("totalRecords"), pages * 20);
    body.insert(QStringLiteral("data"), data);
    body.insert(QStringLiteral("meta"), meta);
    return {.body = QJsonDocument(body).toJson(),
            .headers = {{"Content-Type", "application/json"}}};
}

// The catalog page over a local API and an in-memory library with one anime of the catalog.
struct Fixture {
    HttpTestServer server;
    QTemporaryDir cache;
    std::unique_ptr<storage::Database> db;
    std::unique_ptr<library::LibraryRepository> repo;
    std::unique_ptr<downloads::DownloadRepository> queue;
    QNetworkAccessManager network;
    std::unique_ptr<api::ApiClient> api;
    std::unique_ptr<library::LibraryService> service;
    std::unique_ptr<downloads::Aria2> aria;
    std::unique_ptr<downloads::mega::Api> mega;
    std::unique_ptr<downloads::pixeldrain::Api> pixeldrain;
    std::unique_ptr<downloads::DownloadManager> manager;
    std::unique_ptr<app::LibraryModel> library;

    bool open(const QString& owned) {
        if (!server.listen()) {
            return false;
        }
        server.json("/api/v1/home", fixture("home.json"));
        server.json("/api/v1/catalog", fixture("catalog.json"));
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        if (!opened) {
            return false;
        }
        db = std::move(*opened);
        repo = std::make_unique<library::LibraryRepository>(*db);
        queue = std::make_unique<downloads::DownloadRepository>(*db);
        api = std::make_unique<api::ApiClient>(
            network, api::ApiClient::Options{.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                             .cacheDirectory = cache.path()});
        service = std::make_unique<library::LibraryService>(*repo, *api);
        aria = std::make_unique<downloads::Aria2>(network, QString(), QByteArray("test"));
        mega = std::make_unique<downloads::mega::Api>(network);
        pixeldrain = std::make_unique<downloads::pixeldrain::Api>(network);
        manager = std::make_unique<downloads::DownloadManager>(
            downloads::DownloadManager::Services{*api, *aria, *mega, *pixeldrain, *queue, *repo},
            [] { return downloads::DownloadSettings{}; });
        library::AnimeRecord record;
        record.slug = owned;
        record.title = owned;
        if (!repo->saveSnapshot(record) || !repo->setInLibrary(owned, true)) {
            return false;
        }
        library = std::make_unique<app::LibraryModel>(*service, *manager, *api);
        return true;
    }
};

} // namespace

class CatalogViewTest final : public QObject {
    Q_OBJECT

private slots:
    void agoIsCutDown_data() {
        QTest::addColumn<QDateTime>("when");
        QTest::addColumn<QString>("expected");
        const QDateTime now(QDate(2026, 10, 24), QTime(12, 0));
        QTest::newRow("seconds") << now.addSecs(-30) << QStringLiteral("ahora");
        QTest::newRow("minutes") << now.addSecs(-29 * 60 - 59) << QStringLiteral("hace 29 min");
        QTest::newRow("hours") << now.addSecs(-(3 * 3600 + 59 * 60)) << QStringLiteral("hace 3 h");
        QTest::newRow("last night")
            << QDateTime(QDate(2026, 10, 23), QTime(20, 0)) << QStringLiteral("hace 16 h");
        QTest::newRow("yesterday")
            << QDateTime(QDate(2026, 10, 23), QTime(8, 0)) << QStringLiteral("ayer");
        QTest::newRow("days") << QDateTime(QDate(2026, 10, 20), QTime(12, 0))
                              << QStringLiteral("hace 4 días");
        QTest::newRow("this year")
            << QDateTime(QDate(2026, 10, 2), QTime(12, 0)) << QStringLiteral("2 oct");
        QTest::newRow("last year")
            << QDateTime(QDate(2025, 12, 1), QTime(12, 0)) << QStringLiteral("1 dic 2025");
    }
    void agoIsCutDown() {
        QFETCH(QDateTime, when);
        QFETCH(QString, expected);
        QCOMPARE(app::CatalogView::ago(when, QDateTime(QDate(2026, 10, 24), QTime(12, 0))),
                 expected);
    }

    // "TV · 2026" for a card; a recent episode, "Ep. 4 · hace 3 h"; never the library in words.
    void captionsAreOneLineOfTheSameShape() {
        api::AnimeSummary anime;
        anime.category = api::Category{.id = QStringLiteral("1"),
                                       .name = QStringLiteral("TV Anime"),
                                       .slug = QStringLiteral("tv-anime")};
        anime.startDate = QDate(2026, 10, 6);
        QCOMPARE(app::CatalogView::captionOf(anime), QStringLiteral("TV · 2026"));
        anime.category->name = QStringLiteral("ONA");
        QCOMPARE(app::CatalogView::captionOf(anime), QStringLiteral("ONA · 2026"));

        const auto now = QDateTime::currentDateTimeUtc();
        api::Episode episode;
        episode.number = 4;
        QCOMPARE(app::CatalogView::captionOf(episode, now), QStringLiteral("Ep. 4"));
        episode.publishedAt = now.addSecs(-3 * 3600 - 10);
        QCOMPARE(app::CatalogView::captionOf(episode, now), QStringLiteral("Ep. 4 · hace 3 h"));
    }

    // How long ago an episode came out ages by the minute, only while someone can see it.
    void theWordsThatAgeWaitWhileNobodySeesThem() {
        Fixture f;
        QVERIFY(f.open(QStringLiteral("battle-spirits-re-zekkai-no-kuu")));
        app::CatalogView view(*f.api, *f.library);
        view.setWindowShown(false);
        view.start();
        QTRY_VERIFY(view.recentEpisodes()->rowCount() > 0);
        QVERIFY(!view.clockActive());
        view.setWindowShown(true);
        QVERIFY(view.clockActive());
        view.setWindowShown(false);
        QVERIFY(!view.clockActive());
    }

    // The order is the whole catalog's: it keeps the recent episodes. The library shows as a
    // mark on the poster, not in the caption.
    void orderKeepsTheRecentEpisodesAndOwnedIsARole() {
        Fixture f;
        const auto owned = QStringLiteral("battle-spirits-re-zekkai-no-kuu");
        QVERIFY(f.open(owned));
        app::CatalogView view(*f.api, *f.library);
        view.start();
        QTRY_VERIFY(view.results()->rowCount() > 0);
        QTRY_VERIFY(view.recentEpisodes()->rowCount() > 0);
        QVERIFY(!view.homeLoading());
        QVERIFY(view.recentEpisodes()->cards().first().caption.startsWith(QStringLiteral("Ep. ")));

        auto* results = view.results();
        const auto role = results->roleNames().key("owned");
        QVERIFY(role > 0);
        int marked = 0;
        for (int row = 0; row < results->rowCount(); ++row) {
            const auto index = results->index(row);
            const auto slug = results->data(index, app::CardModel::SlugRole).toString();
            QCOMPARE(results->data(index, role).toBool(), slug == owned);
            QVERIFY(!results->data(index, app::CardModel::CaptionRole)
                         .toString()
                         .contains(QStringLiteral("biblioteca")));
            marked += slug == owned ? 1 : 0;
        }
        QCOMPARE(marked, 1);

        view.setOrder(static_cast<int>(api::CatalogOrder::Score));
        QVERIFY(!view.browsing());
        view.setGenre(QStringLiteral("accion"));
        QVERIFY(view.browsing());
    }

    // A refresh that fails leaves what was on view, dimmed, with the reason above it.
    void aFailedRefreshKeepsTheGrid() {
        Fixture f;
        QVERIFY(f.open(QStringLiteral("someone")));
        app::CatalogView view(*f.api, *f.library);
        view.start();
        QTRY_VERIFY(!view.loading() && view.results()->rowCount() > 0);
        const auto before = view.results()->rowCount();
        f.server.route("GET", "/api/v1/catalog", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 500, .body = "{}"};
        });
        view.setGenre(QStringLiteral("drama"));
        QVERIFY(view.refreshing());
        QTRY_VERIFY(!view.loading());
        QVERIFY(!view.problem().isEmpty());
        QVERIFY(!view.problemBelow());
        QVERIFY(view.refreshing());
        QCOMPARE(view.results()->rowCount(), before);
        QCOMPARE(view.problem(),
                 QStringLiteral("El servidor de AnimeHub no responde bien. Prueba en unos "
                                "minutos."));
        // Nothing follows the results of another question.
        const auto asked = f.server.count("/api/v1/catalog");
        view.loadMore();
        QCOMPARE(f.server.count("/api/v1/catalog"), asked);
        QVERIFY(!view.loading());
    }

    // The whole catalog, walked to its end while the page asks for more at every change: each page
    // is asked for once, and an anime that comes in two of them shows once.
    void everyPageIsAskedOnce() {
        Fixture f;
        QVERIFY(f.open(QStringLiteral("someone")));
        constexpr int kPages = 12;
        f.server.route("GET", "/api/v1/catalog", [](const HttpTestServer::Request& request) {
            const int page = pageOf(request);
            // The first of each page is the last of the one before.
            return catalogPage(page, kPages, page == 1 ? 1 : (page - 1) * 20, 20 + (page > 1));
        });
        app::CatalogView view(*f.api, *f.library);
        connect(&view, &app::CatalogView::stateChanged, &view, [&] { view.loadMore(); });
        connect(view.results(), &QAbstractItemModel::rowsInserted, &view, [&] { view.loadMore(); });
        view.start();
        QTRY_COMPARE(view.results()->rowCount(), kPages * 20);
        QTRY_VERIFY(!view.loading());
        view.loadMore();
        QVERIFY(!view.loading());
        QHash<int, int> asked;
        for (const auto& request : f.server.requests()) {
            if (request.path == "/api/v1/catalog") {
                ++asked[pageOf(request)];
            }
        }
        QCOMPARE(asked.size(), kPages);
        QVERIFY(std::ranges::all_of(asked, [](int times) { return times == 1; }));
        QSet<QString> slugs;
        for (const auto& card : view.results()->cards()) {
            slugs.insert(card.slug);
        }
        QCOMPARE(slugs.size(), kPages * 20);
    }

    // The answer of an earlier search that takes its time never shows, not even while the later one
    // is still being typed; and going back to what is on view asks for nothing.
    void aSlowSearchNeverReplacesALaterOne() {
        Fixture f;
        QVERIFY(f.open(QStringLiteral("someone")));
        f.server.route("GET", "/api/v1/catalog", [](const HttpTestServer::Request& request) {
            const auto search = QUrlQuery(QString::fromLatin1(request.query))
                                    .queryItemValue(QStringLiteral("search"));
            auto response = catalogPage(1, 1, 1, search.isEmpty() ? 20 : int(search.size()));
            response.delayMs = search == u"slow" ? 700 : 0;
            return response;
        });
        app::CatalogView view(*f.api, *f.library);
        view.start();
        QTRY_COMPARE(view.results()->rowCount(), 20);

        QList<int> seen;
        connect(view.results(), &app::CardModel::countChanged, &view,
                [&] { seen.append(view.results()->rowCount()); });
        view.setSearch(QStringLiteral("slow"));
        QTRY_COMPARE(f.server.count("/api/v1/catalog"), 2);
        view.setSearch(QStringLiteral("slower"));
        QVERIFY(view.refreshing());
        // Typing: the next page of what is on view does not come under the new search.
        view.loadMore();
        QTRY_COMPARE(view.results()->rowCount(), 6);
        QVERIFY(!view.refreshing());
        QTest::qWait(500); // past the slow answer
        QCOMPARE(view.results()->rowCount(), 6);
        QCOMPARE(seen, QList<int>{6});
        QCOMPARE(f.server.count("/api/v1/catalog"), 3);

        view.setSearch(QStringLiteral("slowe"));
        view.setSearch(QStringLiteral("slower "));
        QVERIFY(view.refreshing());
        QTRY_VERIFY(!view.refreshing());
        QVERIFY(!view.loading());
        QCOMPARE(f.server.count("/api/v1/catalog"), 3);
    }

    // Without connection, what was saved says since when; the network takes the notice away.
    void savedResultsSayWhenTheyAreFrom() {
        Fixture f;
        QVERIFY(f.open(QStringLiteral("someone")));
        bool down = false;
        int status = 200;
        f.server.route("GET", "/api/v1/catalog", [&](const HttpTestServer::Request&) {
            auto response = catalogPage(1, 1, 1, 5);
            response.drop = down;
            response.status = status;
            return response;
        });
        app::CatalogView view(*f.api, *f.library);
        view.start();
        QTRY_COMPARE(view.results()->rowCount(), 5);
        QCOMPARE(view.since(), QString());
        QVERIFY(!view.stale());
        // A server that answers badly is not a lost connection.
        for (const int refused : {500, 503, 429}) {
            status = refused;
            view.reload();
            QTRY_VERIFY(!view.loading());
            QCOMPARE(view.since(), QString());
            QVERIFY(view.stale());
            QVERIFY(view.problem().isEmpty());
            QCOMPARE(view.results()->rowCount(), 5);
        }
        QDateTime saved;
        testing::stampCache(f.cache.path(), saved);
        status = 200;
        down = true;
        view.reload();
        QTRY_VERIFY(!view.loading());
        QVERIFY2(testing::isRecentSince(view.since(), saved), qPrintable(view.since()));
        QVERIFY(!view.stale());
        QVERIFY(view.problem().isEmpty());
        QCOMPARE(view.results()->rowCount(), 5);
        view.setGenre(QStringLiteral("drama"));
        QTRY_VERIFY(!view.loading());
        QCOMPARE(view.problem(), QStringLiteral("Revisa la conexión."));
        down = false;
        view.reload();
        QTRY_VERIFY(!view.loading());
        QCOMPARE(view.since(), QString());
        QVERIFY(!view.stale());
        QVERIFY(view.problem().isEmpty());
    }
};

QTEST_GUILESS_MAIN(CatalogViewTest)
#include "catalog_view_test.moc"
