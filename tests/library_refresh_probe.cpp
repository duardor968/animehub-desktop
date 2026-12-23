// What one background refresh of a finished work (a tick of the library's drip) costs on a real
// library: SQL statements, list-model signals and requests. Not a test: it is run by hand on a
// copy of a library, before and after a change to that path.
//   .\scripts\run.ps1 out\build\windows-debug\library-refresh-probe.exe <library.sqlite3> [ticks]
//       [service|full|dump]
// `dump` prints the list's rows (every franchise open) instead, to compare two builds.
// The library is copied first; the copy is what changes. The API is a local server that answers
// with what the copy already holds, so every tick is a refresh that finds nothing new.

#include "app/app_settings.h"
#include "app/downloads_view.h"
#include "app/library_model.h"
#include "downloads/aria2.h"
#include "http_test_server.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QUrlQuery>

#include <cstdio>

using namespace animehub;

namespace {

constexpr int kPerPage = 50;

QJsonValue textOrNull(const QString& text) {
    return text.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(text);
}

QJsonObject summaryOf(storage::Database& db, const QString& slug) {
    auto row = db.run(QStringLiteral("SELECT title, status FROM anime WHERE slug = ?"), {slug});
    QString title = slug;
    QString status = QStringLiteral("UNKNOWN");
    if (row && row->next()) {
        title = row->value(0).toString();
        status = row->value(1).toString();
    }
    return {{QStringLiteral("id"), slug},
            {QStringLiteral("slug"), slug},
            {QStringLiteral("title"), title},
            {QStringLiteral("synopsis"), QJsonValue::Null},
            {QStringLiteral("posterUrl"), QJsonValue::Null},
            {QStringLiteral("backdropUrl"), QJsonValue::Null},
            {QStringLiteral("status"), status},
            {QStringLiteral("mature"), false}};
}

QByteArray detailOf(storage::Database& db, const QString& slug) {
    auto row =
        db.run(QStringLiteral("SELECT title, alternative_title, synopsis, poster_url, "
                              "backdrop_url, status, episode_count FROM anime WHERE slug = ?"),
               {slug});
    if (!row || !row->next()) {
        return {};
    }
    const auto relations = [&](const QString& sql) {
        QJsonArray list;
        auto edges = db.run(sql, {slug});
        int position = 0;
        while (edges && edges->next()) {
            list.append(
                QJsonObject{{QStringLiteral("kind"), QStringLiteral("SEQUEL")},
                            {QStringLiteral("position"), position++},
                            {QStringLiteral("anime"), summaryOf(db, edges->value(0).toString())}});
        }
        return list;
    };
    const QJsonObject data{
        {QStringLiteral("id"), slug},
        {QStringLiteral("slug"), slug},
        {QStringLiteral("title"), row->value(0).toString()},
        {QStringLiteral("alternativeTitle"), textOrNull(row->value(1).toString())},
        {QStringLiteral("synopsis"), textOrNull(row->value(2).toString())},
        {QStringLiteral("posterUrl"), textOrNull(row->value(3).toString())},
        {QStringLiteral("backdropUrl"), textOrNull(row->value(4).toString())},
        {QStringLiteral("status"), row->value(5).toString()},
        {QStringLiteral("episodeCount"),
         row->value(6).isNull() ? QJsonValue(QJsonValue::Null) : QJsonValue(row->value(6).toInt())},
        {QStringLiteral("mature"), false},
        {QStringLiteral("sourceUrl"), QStringLiteral("https://animeav1.com/media/") + slug},
        {QStringLiteral("genres"), QJsonArray{}},
        {QStringLiteral("relations"),
         relations(QStringLiteral(
             "SELECT target_slug FROM anime_relation WHERE source_slug = ? ORDER BY target_slug"))},
        {QStringLiteral("incomingRelations"),
         relations(QStringLiteral(
             "SELECT source_slug FROM anime_relation WHERE target_slug = ? ORDER BY source_slug"))},
    };
    return QJsonDocument(QJsonObject{{QStringLiteral("data"), data}})
        .toJson(QJsonDocument::Compact);
}

QList<QJsonObject> episodesOf(storage::Database& db, const QString& slug) {
    QList<QJsonObject> list;
    auto rows = db.run(QStringLiteral("SELECT number, title, image_url, published_at, "
                                      "source_episode_id FROM episode WHERE slug = ? ORDER BY "
                                      "number"),
                       {slug});
    while (rows && rows->next()) {
        const auto published = rows->value(3);
        list.append({{QStringLiteral("id"), rows->value(4).toString()},
                     {QStringLiteral("number"), rows->value(0).toDouble()},
                     {QStringLiteral("title"), textOrNull(rows->value(1).toString())},
                     {QStringLiteral("imageUrl"), textOrNull(rows->value(2).toString())},
                     {QStringLiteral("publishedAt"),
                      published.isNull() ? QJsonValue(QJsonValue::Null)
                                         : QJsonValue(QDateTime::fromMSecsSinceEpoch(
                                                          published.toLongLong(), QTimeZone::UTC)
                                                          .toString(Qt::ISODateWithMs))}});
    }
    return list;
}

QByteArray pageOf(const QList<QJsonObject>& episodes, int page) {
    const int total_pages =
        std::max(1, static_cast<int>((episodes.size() + kPerPage - 1) / kPerPage));
    QJsonArray items;
    for (qsizetype i = static_cast<qsizetype>(page - 1) * kPerPage;
         i < std::min<qsizetype>(episodes.size(), static_cast<qsizetype>(page) * kPerPage); ++i) {
        items.append(episodes[i]);
    }
    const QJsonObject meta{{QStringLiteral("page"), page},
                           {QStringLiteral("perPage"), kPerPage},
                           {QStringLiteral("totalPages"), total_pages},
                           {QStringLiteral("totalRecords"), static_cast<int>(episodes.size())}};
    return QJsonDocument(
               QJsonObject{{QStringLiteral("data"), items}, {QStringLiteral("meta"), meta}})
        .toJson(QJsonDocument::Compact);
}

} // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    const auto arguments = QCoreApplication::arguments();
    if (arguments.size() < 2 || !QFileInfo(arguments.at(1)).isFile()) {
        std::fprintf(
            stderr, "usage: library-refresh-probe <library.sqlite3> [ticks] [service|full|dump]\n");
        return 2;
    }
    const int ticks = arguments.size() > 2 ? std::max(1, arguments.at(2).toInt()) : 10;
    const bool full = arguments.size() <= 3 || arguments.at(3) != u"service";
    const bool dump = arguments.size() > 3 && arguments.at(3) == u"dump";

    QTemporaryDir root;
    const auto copy = root.filePath(QStringLiteral("library.sqlite3"));
    if (!QFile::copy(arguments.at(1), copy)) {
        std::fprintf(stderr, "cannot copy the library\n");
        return 1;
    }
    QFile(copy).setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    auto opened = storage::Database::open(copy);
    if (!opened) {
        std::fprintf(stderr, "cannot open: %s\n", qPrintable(opened.error().message));
        return 1;
    }
    auto& db = **opened;
    library::LibraryRepository repository(db);
    downloads::DownloadRepository queue(db);

    // The drip's order: finished works, oldest refresh first.
    QStringList slugs;
    auto picked = db.run(QStringLiteral("SELECT slug FROM anime WHERE in_library = 1 AND status = "
                                        "'FINISHED' AND refreshed_at > 0 "
                                        "ORDER BY archived, refreshed_at, slug LIMIT ?"),
                         {ticks});
    while (picked && picked->next()) {
        slugs.append(picked->value(0).toString());
    }

    testing::HttpTestServer server;
    if (!server.listen()) {
        return 1;
    }
    for (const auto& slug : slugs) {
        server.json("/api/v1/anime/" + slug.toUtf8(), detailOf(db, slug));
        const auto episodes = episodesOf(db, slug);
        server.route("GET", "/api/v1/anime/" + slug.toUtf8() + "/episodes",
                     [episodes](const testing::HttpTestServer::Request& request) {
                         const int page = std::max(1, QUrlQuery(QString::fromUtf8(request.query))
                                                          .queryItemValue(QStringLiteral("page"))
                                                          .toInt());
                         return testing::HttpTestServer::Response{
                             .body = pageOf(episodes, page),
                             .headers = {{"Content-Type", "application/json"}}};
                     });
    }

    QNetworkAccessManager network;
    api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                 .cacheDirectory = root.filePath(QStringLiteral("cache"))});
    library::LibraryService service(repository, api);
    downloads::Aria2 aria(network, root.filePath(QStringLiteral("missing/aria2c.exe")),
                          QByteArray("probe"));
    downloads::mega::Api mega(network);
    downloads::pixeldrain::Api pixeldrain(network);
    downloads::DownloadManager manager({api, aria, mega, pixeldrain, queue, repository}, [&root] {
        return downloads::DownloadSettings{.directory = root.filePath(QStringLiteral("Anime"))};
    });
    playback::Player player(
        repository, [] { return playback::PlayerSettings{}; },
        [](const QString&) { return false; });
    app::AppSettings settings(root.filePath(QStringLiteral("settings.ini")),
                              root.filePath(QStringLiteral("Anime")));
    std::unique_ptr<app::LibraryModel> model;
    std::unique_ptr<app::DownloadsView> downloads;
    if (full) {
        model = std::make_unique<app::LibraryModel>(service, manager, api);
        downloads = std::make_unique<app::DownloadsView>(manager, service, player, settings);
    }
    QSignalSpy changed(&service, &library::LibraryService::animeChanged);
    QSignalSpy listed(&service, &library::LibraryService::listChanged);
    QTest::qWait(500);

    if (dump) {
        model->expandAll();
        for (int row = 0; row < model->rowCount(); ++row) {
            const auto index = model->index(row);
            std::printf("%d\t%s\t%lld\t%d\t%s\t%s\n", row, qPrintable(model->slugAt(row)),
                        static_cast<long long>(model->groupAt(row)),
                        model->data(index, app::LibraryModel::DepthRole).toInt(),
                        qPrintable(model->data(index, app::LibraryModel::TitleRole).toString()),
                        qPrintable(model->data(index, app::LibraryModel::CaptionRole).toString()));
        }
        return 0;
    }

    std::printf("slug\tstatements\tanimeChanged\tlistChanged\trequests\tms\n");
    quint64 total = 0;
    int ok = 0;
    for (const auto& slug : slugs) {
        const auto record = repository.anime(slug);
        const bool flag_new = record && *record && ((*record)->notify || (*record)->autoDownload);
        changed.clear();
        listed.clear();
        const auto requests = server.requests().size();
        const auto before = db.statementCount();
        QElapsedTimer clock;
        clock.start();
        service.refresh(slug, flag_new);
        if (!QTest::qWaitFor([&] { return !service.isRefreshing(slug); }, 10'000)) {
            std::printf("%s\ttimeout\n", qPrintable(slug));
            continue;
        }
        const auto elapsed = clock.elapsed();
        QTest::qWait(300); // the list's and the downloads page's debounced reactions
        const auto cost = db.statementCount() - before;
        total += cost;
        ++ok;
        std::printf("%s\t%llu\t%lld\t%lld\t%lld\t%lld\n", qPrintable(slug),
                    static_cast<unsigned long long>(cost), static_cast<long long>(changed.size()),
                    static_cast<long long>(listed.size()),
                    static_cast<long long>(server.requests().size() - requests),
                    static_cast<long long>(elapsed));
    }
    std::printf("mode\t%s\tticks\t%d\tstatements\t%llu\tper-tick\t%.1f\n",
                full ? "full" : "service", ok, static_cast<unsigned long long>(total),
                ok > 0 ? static_cast<double>(total) / ok : 0.0);
    return ok == static_cast<int>(slugs.size()) ? 0 : 1;
}
