#include "api/api_client.h"
#include "http_test_server.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>

using namespace animehub::api;
using animehub::testing::HttpTestServer;

namespace {

QByteArray fixture(const char* name) {
    QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/") + QLatin1StringView(name));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("missing fixture %s", name);
    }
    return file.readAll();
}

template <class T> struct Collected {
    QList<Result<T>> results;
    [[nodiscard]] ApiClient::Callback<T> callback() {
        return [this](const Result<T>& result) { results.append(result); };
    }
};

} // namespace

class ApiClientTest final : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<HttpTestServer> server_;
    std::unique_ptr<QTemporaryDir> cache_dir_;
    std::unique_ptr<QNetworkAccessManager> network_;
    std::unique_ptr<ApiClient> client_;

    void makeClient(std::chrono::milliseconds timeout = std::chrono::seconds(5)) {
        client_ = std::make_unique<ApiClient>(
            *network_, ApiClient::Options{.baseUrl = server_->url(QStringLiteral("/api/v1/")),
                                          .cacheDirectory = cache_dir_->path(),
                                          .timeout = timeout});
    }

private slots:
    void init() {
        server_ = std::make_unique<HttpTestServer>();
        QVERIFY(server_->listen());
        cache_dir_ = std::make_unique<QTemporaryDir>();
        network_ = std::make_unique<QNetworkAccessManager>();
        makeClient();
    }

    void cleanup() {
        client_.reset();
        network_.reset();
        server_.reset();
        cache_dir_.reset();
    }

    void deliversCacheThenNetwork() {
        server_->json("/api/v1/anime/sousou-no-frieren", fixture("anime.json"));
        Collected<AnimeDetail> first;
        client_->anime(QStringLiteral("sousou-no-frieren"), this, first.callback());
        QTRY_COMPARE(first.results.size(), 1);
        QVERIFY(first.results[0]);
        QCOMPARE(first.results[0]->origin, Origin::Network);

        Collected<AnimeDetail> second;
        client_->anime(QStringLiteral("sousou-no-frieren"), this, second.callback());
        QCOMPARE(second.results.size(), 1); // the saved copy arrives synchronously
        QCOMPARE(second.results[0]->origin, Origin::Cache);
        QTRY_COMPARE(second.results.size(), 2);
        QCOMPARE(second.results[1]->origin, Origin::Network);
        QCOMPARE(second.results[1]->value.title, QStringLiteral("Sousou no Frieren"));
    }

    void fallsBackToTheSavedCopyWhenTheServerFails() {
        server_->json("/api/v1/schedule", fixture("schedule.json"));
        Collected<Schedule> warm;
        client_->schedule(this, warm.callback());
        QTRY_COMPARE(warm.results.size(), 1);
        QVERIFY(warm.results[0]);
        QVERIFY(!warm.results[0]->value.entries.isEmpty());
        QVERIFY(!warm.results[0]->value.stale);

        server_->json("/api/v1/schedule", "{\"title\":\"Down\"}", 500);
        Collected<Schedule> cold;
        client_->schedule(this, cold.callback());
        QTRY_COMPARE(cold.results.size(), 1);
        QVERIFY(cold.results[0]);
        QCOMPARE(cold.results[0]->origin, Origin::Cache);
        QVERIFY(cold.results[0]->savedAt.isValid());
        QVERIFY(!cold.results[0]->value.entries.isEmpty());
    }

    void deliversScheduleStaleFlag() {
        server_->json("/api/v1/schedule", R"({"data":[],"meta":{"stale":true}})");
        Collected<Schedule> stale;
        client_->schedule(this, stale.callback(), CachePolicy::NetworkOnly);
        QTRY_COMPARE(stale.results.size(), 1);
        QVERIFY(stale.results[0]);
        QVERIFY(stale.results[0]->value.entries.isEmpty());
        QVERIFY(stale.results[0]->value.stale);
    }

    void reportsOfflineWhenNothingIsSaved() {
        const auto base = server_->url(QStringLiteral("/api/v1/"));
        server_.reset(); // nothing listens on that port any more
        client_ = std::make_unique<ApiClient>(
            *network_, ApiClient::Options{.baseUrl = base,
                                          .cacheDirectory = cache_dir_->path(),
                                          .timeout = std::chrono::seconds(5)});
        Collected<Home> home;
        client_->home(this, home.callback());
        QTRY_COMPARE(home.results.size(), 1);
        QVERIFY(!home.results[0]);
        QCOMPARE(home.results[0].error().kind, ApiError::Kind::Offline);
    }

    void mapsHttpFailures() {
        server_->json("/api/v1/anime/missing", fixture("notfound.json"), 404);
        Collected<AnimeDetail> missing;
        client_->anime(QStringLiteral("missing"), this, missing.callback(),
                       CachePolicy::NetworkOnly);
        QTRY_COMPARE(missing.results.size(), 1);
        QCOMPARE(missing.results[0].error().kind, ApiError::Kind::NotFound);
        QCOMPARE(missing.results[0].error().message, QStringLiteral("Anime not found."));

        server_->route("GET", "/api/v1/home", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 429,
                                            .body = "{\"title\":\"Too Many Requests\"}",
                                            .headers = {{"Retry-After", "12"}}};
        });
        Collected<Home> limited;
        client_->home(this, limited.callback(), CachePolicy::NetworkOnly);
        QTRY_COMPARE(limited.results.size(), 1);
        QCOMPARE(limited.results[0].error().kind, ApiError::Kind::RateLimited);
        QCOMPARE(limited.results[0].error().retryAfter, std::chrono::seconds(12));
    }

    // Each answer of the API over the network says its time, whatever else it says; what it does
    // not say itself, or a saved copy, says nothing.
    void tellsTheTimeOfTheServer() {
        QByteArray date = "Thu, 24 Dec 2026 23:00:00 GMT";
        int status = 200;
        QByteArray body = R"({"data":[],"meta":{"stale":false}})";
        server_->route("GET", "/api/v1/schedule", [&](const HttpTestServer::Request&) {
            return HttpTestServer::Response{
                .status = status, .body = body, .headers = {{"Date", date}, {"Age", "120"}}};
        });
        QList<QDateTime> told;
        connect(client_.get(), &ApiClient::answered, this,
                [&](const QDateTime& at) { told.append(at); });
        const auto ask = [&](CachePolicy policy = CachePolicy::NetworkElseCache) {
            Collected<Schedule> schedule;
            client_->schedule(this, schedule.callback(), policy);
            QTRY_COMPARE(schedule.results.size(), policy == CachePolicy::CacheThenNetwork ? 2 : 1);
        };
        ask();
        const QDateTime first(QDate(2026, 12, 24), QTime(23, 0), QTimeZone::UTC);
        QCOMPARE(told, QList{first});
        date = "Thu, 24 Dec 2026 23:00:07 GMT";
        ask(CachePolicy::CacheThenNetwork); // the copy, and then the answer
        QCOMPARE(told, (QList{first, first.addSecs(7)}));
        status = 404;
        body = R"({"title":"Not Found"})";
        ask();
        QCOMPARE(told.size(), 3);
        status = 502;
        body = "<html>Bad gateway</html>";
        ask(); // the saved copy
        QCOMPARE(told.size(), 3);
        status = 200;
        body = "<html>Sign in to the Wi-Fi</html>"; // a portal on the way, with a clock of its own
        ask(CachePolicy::NetworkOnly);
        QCOMPARE(told.size(), 3);
        status = 200;
        body = R"({"data":[],"meta":{"stale":false}})";
        for (const auto* unknown :
             {"", "soon", "Thu, 01 Jan 1970 00:00:00 GMT", "Thu, 01 Jan 1970 00:10:00 GMT",
              "Wed, 31 Dec 2025 23:59:59 GMT", "Fri, 01 Jan 2100 00:00:00 GMT"}) {
            date = unknown;
            ask();
            QCOMPARE(told.size(), 3);
        }
        // Whoever gets the answer already knows the time it said.
        date = "Thu, 24 Dec 2026 23:00:09 GMT";
        qsizetype known = 0;
        client_->schedule(
            this, [&](const Result<Schedule>&) { known = told.size(); }, CachePolicy::NetworkOnly);
        QTRY_COMPARE(known, 4);
    }

    // The page of a portal on the way, or whatever is not of the API, is never kept as if it were:
    // once out of it, what is asked for is what the API says, and a copy of before stays.
    void aPortalLeavesNothingInTheCache_data() {
        QTest::addColumn<CachePolicy>("policy");
        QTest::newRow("cache and network") << CachePolicy::CacheThenNetwork;
        QTest::newRow("network or cache") << CachePolicy::NetworkElseCache;
    }
    void aPortalLeavesNothingInTheCache() {
        QFETCH(const CachePolicy, policy);
        const QByteArray portal = "<html>Sign in to the Wi-Fi</html>";
        const auto ask = [&] {
            Collected<Schedule> schedule;
            client_->schedule(this, schedule.callback(), policy);
            const auto done = [&] {
                return !schedule.results.isEmpty() &&
                       (policy == CachePolicy::NetworkElseCache || !schedule.results.last() ||
                        schedule.results.last()->origin == Origin::Network);
            };
            [&] { QTRY_VERIFY(done()); }();
            return schedule.results;
        };
        server_->json("/api/v1/schedule", portal);
        auto results = ask();
        QCOMPARE(results.size(), 1);
        QCOMPARE(results[0].error().kind, ApiError::Kind::Contract);

        server_->json("/api/v1/schedule", fixture("schedule.json"));
        results = ask();
        QCOMPARE(results.size(), 1); // no copy of the portal comes before it
        QVERIFY(results[0] && !results[0]->value.entries.isEmpty());

        // Again in it, with a copy that is good.
        server_->json("/api/v1/schedule", portal);
        results = ask();
        QCOMPARE(results.size(), policy == CachePolicy::CacheThenNetwork ? 2 : 1);
        QVERIFY(results[0]);
        QCOMPARE(results[0]->origin, Origin::Cache);
        QVERIFY(!results[0]->value.entries.isEmpty());
        server_->json("/api/v1/schedule", "{}", 500);
        results = ask();
        QVERIFY(results[0]);
        QCOMPARE(results[0]->origin, Origin::Cache);
    }

    // One that an AnimeHub of before kept: it is dropped, and nobody hears of it.
    void aCopyThatIsNotOfTheApiIsDropped() {
        const ResponseCache cache(cache_dir_->path());
        const auto url = server_->url(QStringLiteral("/api/v1/schedule"));
        cache.write(url, "<html>Sign in to the Wi-Fi</html>");
        server_->json("/api/v1/schedule", "{}", 500);
        for (const auto policy : {CachePolicy::NetworkElseCache, CachePolicy::CacheThenNetwork}) {
            cache.write(url, "<html>Sign in to the Wi-Fi</html>");
            Collected<Schedule> schedule;
            client_->schedule(this, schedule.callback(), policy);
            QTRY_COMPARE(schedule.results.size(), 1);
            QCOMPARE(schedule.results[0].error().kind, ApiError::Kind::Server);
            QVERIFY(!cache.read(url));
        }
    }

    // Both forms of the header; a moment is measured with the clock of the server that says it.
    void waitsWhatTheServerSays_data() {
        using Headers = QList<std::pair<QByteArray, QByteArray>>;
        QTest::addColumn<Headers>("headers");
        QTest::addColumn<int>("seconds");
        const QByteArray now = "Thu, 24 Dec 2015 23:00:00 GMT";
        const auto until = [&now](const QByteArray& moment) {
            return Headers{{"Date", now}, {"Retry-After", moment}};
        };
        QTest::newRow("seconds") << Headers{{"Retry-After", " 90 "}} << 90;
        QTest::newRow("too many seconds") << Headers{{"Retry-After", "86400"}} << 3600;
        QTest::newRow("a moment") << until("Thu, 24 Dec 2015 23:02:00 GMT") << 120;
        QTest::newRow("a moment too far") << until("Fri, 25 Dec 2015 23:00:00 GMT") << 3600;
        QTest::newRow("a moment gone by") << until("Thu, 24 Dec 2015 22:00:00 GMT") << 30;
        QTest::newRow("a moment without a clock")
            << Headers{{"Retry-After", "Fri, 01 Jan 2125 00:00:00 GMT"}} << 3600;
        QTest::newRow("no seconds") << Headers{{"Retry-After", "0"}} << 30;
        QTest::newRow("neither") << Headers{{"Retry-After", "soon"}} << 30;
        QTest::newRow("nothing") << Headers{} << 30;
    }
    void waitsWhatTheServerSays() {
        using Headers = QList<std::pair<QByteArray, QByteArray>>;
        QFETCH(const Headers, headers);
        QFETCH(const int, seconds);
        server_->route("GET", "/api/v1/home", [&headers](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 429, .headers = headers};
        });
        Collected<Home> limited;
        client_->home(this, limited.callback(), CachePolicy::NetworkOnly);
        QTRY_COMPARE(limited.results.size(), 1);
        QCOMPARE(limited.results[0].error().retryAfter, std::chrono::seconds(seconds));
    }

    void reportsContractViolations() {
        server_->json("/api/v1/home", "{\"data\":{}}");
        Collected<Home> home;
        client_->home(this, home.callback(), CachePolicy::NetworkOnly);
        QTRY_COMPARE(home.results.size(), 1);
        QCOMPARE(home.results[0].error().kind, ApiError::Kind::Contract);
        QVERIFY(home.results[0].error().message.startsWith(u"data.featured"));
    }

    void timesOut() {
        makeClient(std::chrono::milliseconds(300));
        server_->route("GET", "/api/v1/home", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "{}", .delayMs = 3000};
        });
        Collected<Home> home;
        client_->home(this, home.callback(), CachePolicy::NetworkOnly);
        QTRY_COMPARE_WITH_TIMEOUT(home.results.size(), 1, 2000);
        QCOMPARE(home.results[0].error().kind, ApiError::Kind::Timeout);
    }

    void postsResolveRequests() {
        server_->route("POST", "/api/v1/anime/frieren/downloads/resolve",
                       [](const HttpTestServer::Request&) {
                           return HttpTestServer::Response{
                               .body = R"({"data":{"packageName":"Frieren","episodes":[]}})"};
                       });
        Collected<Resolution> resolution;
        client_->resolve(QStringLiteral("frieren"),
                         {.episodeNumbers = {3}, .providers = {Provider::Mega}}, this,
                         resolution.callback());
        QTRY_COMPARE(resolution.results.size(), 1);
        QVERIFY(resolution.results[0]);
        const auto& sent = server_->requests().last();
        QCOMPARE(sent.headers.value("content-type"), QByteArray("application/json"));
        const auto body = QJsonDocument::fromJson(sent.body).object();
        QCOMPARE(body[u"providers"].toArray().at(0).toString(), QStringLiteral("MEGA"));
    }

    void refusesUnsafeSlugsWithoutTouchingTheNetwork() {
        Collected<AnimeDetail> anime;
        client_->anime(QStringLiteral("../../admin"), this, anime.callback());
        QCOMPARE(anime.results.size(), 1);
        QCOMPARE(anime.results[0].error().kind, ApiError::Kind::NotFound);
        QCOMPARE(server_->requests().size(), 0);
    }

    void dropsCallbacksOfADeadContext() {
        server_->route("GET", "/api/v1/home", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "{}", .delayMs = 200};
        });
        int calls = 0;
        {
            QObject context;
            client_->home(
                &context, [&](const Result<Home>&) { ++calls; }, CachePolicy::NetworkOnly);
        }
        QTest::qWait(600);
        QCOMPARE(calls, 0);
    }

    // A search nobody waits for any more frees its connection at once, not when it is answered.
    void cancelsTheRequestOfADeadContext() {
        server_->route("GET", "/api/v1/catalog/suggestions", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = fixture("suggestions.json"), .delayMs = 4000};
        });
        QSignalSpy finished(network_.get(), &QNetworkAccessManager::finished);
        auto context = std::make_unique<QObject>();
        Collected<QList<AnimeSummary>> collected;
        client_->suggestions(QStringLiteral("frieren"), context.get(), collected.callback());
        QTRY_COMPARE(server_->count("/api/v1/catalog/suggestions"), 1);
        QCOMPARE(finished.size(), 0);
        context.reset();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 1000);
        QVERIFY(collected.results.isEmpty());
    }

    // The time goes back as it came, and what is saved of a work is one copy whatever it was
    // asked with.
    void asksWhatChangedAndForACopyAsOfThen() {
        QStringList queries;
        const auto answer = [&](const QByteArray& body) {
            return [&queries, body](const HttpTestServer::Request& request) {
                queries.append(QString::fromLatin1(request.query));
                return HttpTestServer::Response{.body = body};
            };
        };
        server_->route("GET", "/api/v1/anime/changes",
                       answer(R"({"data":[],"meta":{"until":"2026-12-24T14:30:00.000Z",)"
                              R"("complete":true}})"));
        Collected<AnimeChanges> changes;
        client_->changes(QStringLiteral("2026-12-24T14:30:00.000+00:00"), this, changes.callback());
        QTRY_COMPARE(changes.results.size(), 1);
        QVERIFY(changes.results[0]);
        QCOMPARE(queries.takeFirst(), QStringLiteral("since=2026-12-24T14:30:00.000%2B00:00"));

        server_->route("GET", "/api/v1/anime/sousou-no-frieren", answer(fixture("anime.json")));
        Collected<AnimeDetail> refreshed;
        client_->anime(QStringLiteral("sousou-no-frieren"), this, refreshed.callback(),
                       CachePolicy::CacheThenNetwork, QStringLiteral("2026-12-24T14:31:07.482Z"));
        QTRY_COMPARE(refreshed.results.size(), 1);
        QVERIFY(refreshed.results[0]);
        QCOMPARE(queries.takeFirst(), QStringLiteral("asOf=2026-12-24T14:31:07.482Z"));

        Collected<AnimeDetail> page;
        client_->anime(QStringLiteral("sousou-no-frieren"), this, page.callback());
        QCOMPARE(page.results.size(), 1);
        QCOMPARE(page.results[0]->origin, Origin::Cache);
        QTRY_COMPARE(page.results.size(), 2);
        QCOMPARE(queries.takeFirst(), QString());
    }

    // A 404 of a proxy while the API restarts says nothing of the work.
    void tellsTheApisAnswerFromAProxys() {
        server_->json("/api/v1/anime/gone", fixture("notfound.json"), 404);
        server_->json("/api/v1/anime/restarting", "404 page not found", 404);
        Collected<AnimeDetail> gone;
        Collected<AnimeDetail> restarting;
        client_->anime(QStringLiteral("gone"), this, gone.callback());
        client_->anime(QStringLiteral("restarting"), this, restarting.callback());
        QTRY_VERIFY(gone.results.size() == 1 && restarting.results.size() == 1);
        QVERIFY(gone.results[0].error().byApi);
        QVERIFY(!restarting.results[0].error().byApi);
        QCOMPARE(restarting.results[0].error().kind, ApiError::Kind::NotFound);
    }

    void buildsCatalogQueries() {
        const auto url =
            ApiClient::catalogUrl(QUrl(QStringLiteral("https://api.test/api/v1/")),
                                  {.search = QStringLiteral("  frieren   beyond "),
                                   .genres = {QStringLiteral("drama"), QStringLiteral("fantasia")},
                                   .status = AnimeStatus::Airing,
                                   .minYear = 2020,
                                   .order = CatalogOrder::Score,
                                   .page = 900});
        QCOMPARE(url.path(), QStringLiteral("/api/v1/catalog"));
        const QUrlQuery query(url);
        QCOMPARE(query.queryItemValue(QStringLiteral("search")), QStringLiteral("frieren beyond"));
        QCOMPARE(query.allQueryItemValues(QStringLiteral("genre")).size(), 2);
        QCOMPARE(query.queryItemValue(QStringLiteral("status")), QStringLiteral("emision"));
        QCOMPARE(query.queryItemValue(QStringLiteral("order")), QStringLiteral("score"));
        QCOMPARE(query.queryItemValue(QStringLiteral("page")), QStringLiteral("500"));
        QVERIFY(!query.hasQueryItem(QStringLiteral("maxYear")));
    }
};

QTEST_GUILESS_MAIN(ApiClientTest)
#include "api_client_test.moc"
