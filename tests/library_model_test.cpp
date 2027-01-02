#include "app/display.h"
#include "app/library_model.h"
#include "app/schedule.h"
#include "app/title_search.h"
#include "cache_clock.h"
#include "download_test_support.h"
#include "downloads/aria2.h"
#include "http_test_server.h"
#include "library_dump.h"
#include "library_test_support.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <algorithm>
#include <functional>
#include <memory>

using namespace animehub;
using animehub::testing::HttpTestServer;
using animehub::testing::LibraryFixture;
using app::DownloadRequests;
using app::LibraryModel;

namespace {

// A library that knows, from the server, how its works are related. «saga-1» and «side-1» wait in
// Ver más tarde, and what follows them is not there; «duo-1» is followed, and «duo-2», its second
// part, waits; «solo» is a favourite, and «old» is in the Archivo.
struct RelatedLibrary {
    HttpTestServer server;
    std::unique_ptr<LibraryFixture> world;
    std::unique_ptr<LibraryModel> model;

    void open() {
        QVERIFY(server.listen());
        const QList<std::pair<QString, QString>> sequels{
            {QStringLiteral("saga-1"), QStringLiteral("saga-2")},
            {QStringLiteral("saga-2"), QStringLiteral("saga-3")},
            {QStringLiteral("side-1"), QStringLiteral("saga-2")},
            {QStringLiteral("duo-1"), QStringLiteral("duo-2")}};
        const QStringList works{QStringLiteral("saga-1"), QStringLiteral("saga-2"),
                                QStringLiteral("saga-3"), QStringLiteral("side-1"),
                                QStringLiteral("duo-1"),  QStringLiteral("duo-2"),
                                QStringLiteral("solo"),   QStringLiteral("old")};
        for (const auto& slug : works) {
            QJsonArray relations;
            QJsonArray incoming;
            for (const auto& [from, to] : sequels) {
                if (from == slug || to == slug) {
                    auto& links = from == slug ? relations : incoming;
                    links.append(
                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("SEQUEL")},
                                    {QStringLiteral("position"), links.size()},
                                    {QStringLiteral("anime"), summary(from == slug ? to : from)}});
                }
            }
            auto detail = summary(slug);
            detail.insert(QStringLiteral("sourceUrl"), QStringLiteral("https://animeav1.com/"));
            detail.insert(QStringLiteral("genres"), QJsonArray{});
            detail.insert(QStringLiteral("relations"), relations);
            detail.insert(QStringLiteral("incomingRelations"), incoming);
            const auto path = "/api/v1/anime/" + slug.toUtf8();
            server.json(path, QJsonDocument(QJsonObject{{QStringLiteral("data"), detail}})
                                  .toJson(QJsonDocument::Compact));
            server.json(path + "/episodes",
                        R"({"data":[{"id":"1","number":1,"title":null,"imageUrl":null,)"
                        R"("publishedAt":null},{"id":"2","number":2,"title":null,)"
                        R"("imageUrl":null,"publishedAt":null}],"meta":{"page":1,"perPage":50,)"
                        R"("totalPages":1,"totalRecords":2,"firstNumber":1,"lastNumber":2}})");
        }
        world = std::make_unique<LibraryFixture>(server.url(QStringLiteral("/api/v1/")));
        library::LibraryService::MaintenancePolicy policy;
        policy.franchiseExpansionSpacing = std::chrono::milliseconds(0);
        world->service->setMaintenancePolicy(policy);
        for (const auto& slug : works) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug;
            QVERIFY(world->repo->saveSnapshot(record));
            if (slug != u"saga-2" && slug != u"saga-3") {
                QVERIFY(world->repo->setInLibrary(slug, true));
                QVERIFY(world->repo->markByHand(slug));
            }
        }
        for (const auto& slug :
             {QStringLiteral("saga-1"), QStringLiteral("side-1"), QStringLiteral("duo-2")}) {
            QVERIFY(world->repo->setWatchLater(slug, true));
        }
        QVERIFY(world->repo->setFlag(QStringLiteral("solo"), library::Flag::Favorite, true));
        QVERIFY(world->repo->setArchived(QStringLiteral("old"), true));
        for (const auto& slug : works) {
            world->service->refresh(slug);
        }
        settle();
        QVERIFY(world->db->run(QStringLiteral("UPDATE anime SET added_at = 500 WHERE in_library")));
        // Something of the person's in each, which no undo takes away.
        QVERIFY(world->repo->setNote(QStringLiteral("saga-1"), QStringLiteral("Con calma.")));
        QVERIFY(world->repo->setScore(QStringLiteral("old"), 8));
        QVERIFY(world->repo->markEpisodes(QStringLiteral("old"), {1, 2}, true));
        QVERIFY(world->repo->markEpisodes(QStringLiteral("duo-1"), {1}, true));
        QVERIFY(!world->keep(QStringLiteral("duo-1"), 2).isEmpty());
        model = std::make_unique<LibraryModel>(*world->service, *world->manager, *world->api);
    }

    // Until every answer is in, and what those bring too.
    void settle() const {
        qsizetype asked = -1;
        QTRY_VERIFY_WITH_TIMEOUT(quiet(asked), 10'000);
    }

    [[nodiscard]] QStringList everything() const {
        return testing::everythingIn(*world->db, testing::kFetched);
    }
    [[nodiscard]] library::AnimeRecord of(const QString& slug) const {
        return world->repo->anime(slug)->value();
    }

private:
    static QJsonObject summary(const QString& slug) {
        return {{QStringLiteral("id"), slug},
                {QStringLiteral("slug"), slug},
                {QStringLiteral("title"), slug},
                {QStringLiteral("synopsis"), QJsonValue::Null},
                {QStringLiteral("posterUrl"), QJsonValue::Null},
                {QStringLiteral("backdropUrl"), QJsonValue::Null},
                {QStringLiteral("status"), QStringLiteral("FINISHED")},
                {QStringLiteral("startDate"), QStringLiteral("2020-01-16T00:00:00.000Z")},
                {QStringLiteral("mature"), false}};
    }

    // Nothing on its way, and nothing asked since the last look, a while ago.
    bool quiet(qsizetype& asked) const {
        QTest::qWait(30);
        const auto before = std::exchange(asked, server.requests().size());
        return before == asked &&
               std::ranges::none_of(
                   QStringList{QStringLiteral("saga-1"), QStringLiteral("saga-2"),
                               QStringLiteral("saga-3"), QStringLiteral("side-1"),
                               QStringLiteral("duo-1"), QStringLiteral("duo-2"),
                               QStringLiteral("solo"), QStringLiteral("old")},
                   [this](const QString& slug) { return world->service->isRefreshing(slug); });
    }
};

} // namespace

class LibraryModelTest : public QObject {
    Q_OBJECT
private slots:
    void viewsArchiveAndExplicitMembership() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        for (const auto& slug : {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug.toUpper();
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
        }
        auto group = repo.createFranchise(QStringLiteral("Series"));
        QVERIFY(group);
        QVERIFY(repo.setFranchiseMember(*group, QStringLiteral("a"), true));
        QVERIFY(repo.setFranchiseMember(*group, QStringLiteral("b"), true));
        LibraryModel model(service, downloads, api);
        QCOMPARE(model.rowCount(), 2); // a real group and an independent anime
        QCOMPARE(model.total(), 3);
        model.setGrouped(false);
        QCOMPARE(model.rowCount(), 3);
        QSet<QString> unique;
        for (int row = 0; row < model.rowCount(); ++row) {
            QVERIFY(model.groupAt(row) == 0);
            unique.insert(model.slugAt(row));
        }
        QCOMPARE(unique.size(), 3);
        model.setGrouped(true);
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(model.indexOfGroup(*group) >= 0); // the group and C, by title
        QVERIFY(model.setFranchiseMember(*group, QStringLiteral("b"), false));
        QCOMPARE(model.rowCount(), 3); // one work is still a personal franchise; b stands alone
        model.toggleGroup(*group);
        QCOMPARE(model.rowCount(), 4);
        model.openFranchise(*group);
        QCOMPARE(model.franchise().value(QStringLiteral("works")).toList().size(), 1);
        QVERIFY(model.archive({QStringLiteral("a")}, true));
        QCOMPARE(model.archivedCount(), 1);
        QCOMPARE(model.total(), 2);
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(model.contains(QStringLiteral("a"))); // archived is a retained personal record
        model.setArchivedOnly(true);
        QCOMPARE(model.total(), 1);
        QCOMPARE(model.rowCount(), 2); // group plus its expanded archived member
        // Opened with the library narrowed, the Archivo is whole all the same.
        model.setArchivedOnly(false);
        model.setFilter(LibraryModel::Filter::WatchLater);
        model.setOnDiskOnly(true);
        QCOMPARE(model.rowCount(), 0);
        QSignalSpy narrowed(&model, &LibraryModel::filterChanged);
        model.setArchivedOnly(true);
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.filter(), LibraryModel::Filter::All);
        QVERIFY(!model.onDiskOnly());
        QCOMPARE(narrowed.size(), 1);
        model.setFilter(LibraryModel::Filter::Watched); // and may be narrowed there
        model.setArchivedOnly(true);
        QCOMPARE(model.filter(), LibraryModel::Filter::Watched);
        model.setFilter(LibraryModel::Filter::All);
        model.setGrouped(false);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.slugAt(0), QStringLiteral("a"));
        QVERIFY(model.archive({QStringLiteral("a")}, false));
        QCOMPARE(model.rowCount(), 0);
        // Left, the library is as it was narrowed.
        model.setArchivedOnly(false);
        QCOMPARE(model.filter(), LibraryModel::Filter::WatchLater);
        QVERIFY(model.onDiskOnly());
        QCOMPARE(model.rowCount(), 0);
        model.setFilter(LibraryModel::Filter::All);
        model.setOnDiskOnly(false);
        QCOMPARE(model.rowCount(), 3);
        model.setSearch(QStringLiteral("B"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.slugAt(0), QStringLiteral("b"));
        model.setSearch(QString());
        QVERIFY(model.removePersonal({QStringLiteral("c")}));
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(!model.contains(QStringLiteral("c")));
        const auto before = repo.franchises();
        QVERIFY(before);
        QVERIFY(!model.createFranchise(QStringLiteral("   "), {QStringLiteral("a")}));
        QVERIFY(!model.createFranchise(QStringLiteral("Unknown"), {QStringLiteral("missing")}));
        QCOMPARE(repo.franchises()->size(), before->size());
        QVERIFY(model.createFranchise(QStringLiteral("Custom"), {QStringLiteral("b")}));
        const auto personal = model.franchise().value(QStringLiteral("id")).toLongLong();
        QVERIFY(personal != *group);
        QCOMPARE(model.memberChoices(personal).size(), 1);
        QCOMPARE(
            model.memberChoices(personal).first().toMap().value(QStringLiteral("slug")).toString(),
            QStringLiteral("a"));
        QVERIFY(model.setFranchiseMember(personal, QStringLiteral("a"), true));
        model.openFranchise(*group);
        QVERIFY(model.franchise().value(QStringLiteral("works")).toList().isEmpty());
        model.openFranchise(personal);
        QCOMPARE(model.franchise().value(QStringLiteral("works")).toList().size(), 2);
        model.setGrouped(true);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.groupAt(0), personal);
        model.setSearch(QStringLiteral("A"));
        QCOMPARE(model.rowCount(), 2); // search opens the matching member under its personal group
        QCOMPARE(model.groupAt(0), personal);
        QCOMPARE(model.slugAt(1), QStringLiteral("a"));
    }

    // What is followed splits by what it waits for: the next episode on disk, or episodes to
    // download. A series seen up to a skipped episode goes on at it.
    void tasksSplitWhatIsOnDiskFromWhatIsMissing() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        // ready: 1 seen, 2 on disk, 3 missing. hole: finished, 1 and 3 seen, 2 missing.
        // done: finished and seen.
        const auto add = [&](const QString& slug, api::AnimeStatus status, int count) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug;
            record.status = status;
            record.episodeCount = count;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            QList<api::Episode> episodes;
            for (int number = 1; number <= count; ++number) {
                api::Episode episode;
                episode.id = slug + QString::number(number);
                episode.number = number;
                episodes.append(episode);
            }
            QVERIFY(repo.syncEpisodes(slug, episodes, false));
        };
        add(QStringLiteral("ready"), api::AnimeStatus::Airing, 3);
        add(QStringLiteral("hole"), api::AnimeStatus::Finished, 3);
        add(QStringLiteral("done"), api::AnimeStatus::Finished, 2);
        QVERIFY(repo.setWatchState(QStringLiteral("ready"), 1, library::WatchState::Watched));
        QVERIFY(repo.setEpisodeFile(QStringLiteral("ready"), 2,
                                    cache.filePath(QStringLiteral("r2.mkv")), 1));
        QVERIFY(repo.setWatchState(QStringLiteral("hole"), 1, library::WatchState::Watched));
        QVERIFY(repo.setWatchState(QStringLiteral("hole"), 3, library::WatchState::Watched));
        QVERIFY(repo.setWatchedThrough(QStringLiteral("done"), 2));

        const auto hole = repo.entry(QStringLiteral("hole"));
        QVERIFY(hole && *hole);
        QCOMPARE((*hole)->resumeNumber, std::optional<double>(2));

        LibraryModel model(service, downloads, api);
        QCOMPARE(model.readyCount(), 1);
        // The first to watch leads the shelf, featured; its line reads as the cards' beside it.
        QCOMPARE(model.featured().value(QStringLiteral("slug")).toString(),
                 QStringLiteral("ready"));
        QCOMPARE(model.featured().value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Ep. 2 de 3"));
        QCOMPARE(model.featured().value(QStringLiteral("actionText")).toString(),
                 QStringLiteral("Continuar ep. 2"));
        QVERIFY(model.readyShelf()->cards().isEmpty());
        QCOMPARE(model.downloadCount(), 2);
        QCOMPARE(model.pendingCount(), 2); // ready's 3 and hole's 2
        for (const auto& card : model.downloadShelf()->cards()) {
            QCOMPARE(card.caption,
                     card.slug == u"ready" ? QStringLiteral("Ep. 3") : QStringLiteral("Ep. 2"));
        }

        // "Para ver" as a filter lets through what the home's shelf holds, and counts the same.
        model.setFilter(LibraryModel::Filter::ToWatch);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.slugAt(0), QStringLiteral("ready"));
        QCOMPARE(model.filterCounts().at(static_cast<int>(LibraryModel::Filter::ToWatch)),
                 model.readyCount());
        QCOMPARE(model.shownCount(), 1);

        model.setFilter(LibraryModel::Filter::Watched);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.slugAt(0), QStringLiteral("done"));
        // Under "Vistos" a card says what the work is, not "Visto" again.
        QCOMPARE(model.index(0).data(LibraryModel::LineRole).toString(), QStringLiteral("2 ep."));
        QCOMPARE(model.index(0).data(LibraryModel::CaptionRole).toString(),
                 QStringLiteral("Visto"));
        // A search looks through the whole library, whatever the filter.
        // Its rows come and go one run at a time; whoever shows them hears when they are all done.
        QByteArray heard;
        const auto hears = [&heard](const char* what) {
            return [&heard, what] { heard.append(what); };
        };
        connect(&model, &LibraryModel::rowsAboutToChange, &model, hears("before"));
        connect(&model, &QAbstractItemModel::rowsRemoved, &model, hears(" rows"));
        connect(&model, &QAbstractItemModel::rowsInserted, &model, hears(" rows"));
        connect(&model, &LibraryModel::rowsChanged, &model, hears(" after"));
        model.setSearch(QStringLiteral("REÁ"));
        QCOMPARE(heard, QByteArray("before rows rows after"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.slugAt(0), QStringLiteral("ready"));
        model.setSearch(QString());
        QCOMPARE(model.slugAt(0), QStringLiteral("done"));
        model.setFilter(LibraryModel::Filter::All);
        model.setOnDiskOnly(true);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.slugAt(0), QStringLiteral("ready"));
        QCOMPARE(model.filterCounts().at(static_cast<int>(LibraryModel::Filter::All)), 1);
    }

    // What a person types without its accents, its case or its signs finds the title that has them.
    void aSearchReadsLettersNotAccents_data() {
        QTest::addColumn<QString>("asked");
        QTest::addColumn<QString>("title");
        QTest::addColumn<bool>("found");
        const auto add = [](const char* asked, const char* title, bool found) {
            QTest::addRow("%s in %s", asked, title)
                << QString::fromUtf8(asked) << QString::fromUtf8(title) << found;
        };
        add("ryu", "Ryū wa Kayōbi ni Tobanai", true);
        add("Ryū", "Ryu ga Gotoku", true);
        add("KAYOBI ni", "Ryū wa Kayōbi ni Tobanai", true);
        add("travesia", "Segunda travesía", true);
        add("no sh", "Kagami no Naka no Shōnen", true); // letters as typed, inside words too
        add("re zero", "Re:Zero kara Hajimeru", true);
        add("rezero", "Re:Zero kara Hajimeru", true);
        add("ｒｅ", "Re:Zero kara Hajimeru", true); // typed in full width
        add("進撃", "進撃の巨人", true);
        add("!!", "K-On!!", true);
        add("!!", "K-On", false);
        add("noa", "Kumo no Akari", false); // two words are not one, but at the start
        add("yuki", "Tatami to Uchūsen", false);
        add("", "Ō", false);
        add("o", "Ō", true);
    }
    void aSearchReadsLettersNotAccents() {
        QFETCH(QString, asked);
        QFETCH(QString, title);
        QTEST(app::TitleSearch(asked).finds(title), "found");
    }

    // Cancelled from the anime's page, whose row stays in the queue: the episode is missing again.
    void cancellingADownloadPutsItBackToDownload() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        library::AnimeRecord record;
        record.slug = QStringLiteral("a");
        record.title = QStringLiteral("A");
        record.status = api::AnimeStatus::Airing;
        QVERIFY(repo.saveSnapshot(record));
        QVERIFY(repo.setInLibrary(record.slug, true));
        QVERIFY(repo.syncEpisodes(record.slug, {{.id = QStringLiteral("a1"), .number = 1}}, false));
        auto task =
            queue.create(record.slug, 1, record.title, api::Audio::Sub,
                         downloads::TaskOrigin::Manual, cache.filePath(QStringLiteral("a")));
        QVERIFY(task);
        task->state = downloads::TaskState::Paused;
        QVERIFY(queue.save(*task));
        LibraryModel model(service, downloads, api);
        downloads.start(true);
        QTRY_COMPARE(model.pendingCount(), 0); // on its way
        const auto row = model.index(0);
        QTRY_COMPARE(row.data(LibraryModel::LineRole).toString(),
                     QStringLiteral("En pausa · Ep. 1"));
        QCOMPARE(row.data(LibraryModel::ActionRole).toString(), QString());

        downloads.cancel(task->id);
        QVERIFY(downloads.task(task->id));
        QTRY_COMPARE(model.pendingCount(), 1);
        QCOMPARE(model.downloadCount(), 1);
        QCOMPARE(row.data(LibraryModel::LineRole).toString(),
                 QStringLiteral("Para descargar · Ep. 1"));
        QCOMPARE(row.data(LibraryModel::ActionRole).toString(), QStringLiteral("download"));
        QCOMPARE(row.data(LibraryModel::ActionTextRole).toString(),
                 QStringLiteral("Descargar ep. 1"));
        downloads.shutdown([] {});
    }

    // A failed download shows in the list, for as long as it lasts and in the folded franchise too.
    void failedDownloadShowsInTheList() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        library::AnimeRecord record;
        record.slug = QStringLiteral("a");
        record.title = QStringLiteral("A");
        QVERIFY(repo.saveSnapshot(record));
        QVERIFY(repo.setInLibrary(record.slug, true));
        QVERIFY(repo.syncEpisodes(
            record.slug,
            {{.id = QStringLiteral("a1"), .number = 1}, {.id = QStringLiteral("a2"), .number = 2}},
            false));
        QList<qint64> ids;
        for (const double number : {1.0, 2.0}) {
            auto task = queue.create(record.slug, number, record.title, api::Audio::Sub,
                                     downloads::TaskOrigin::Manual,
                                     cache.filePath(QStringLiteral("a%1").arg(number)));
            QVERIFY(task);
            task->state = downloads::TaskState::Failed;
            QVERIFY(queue.save(*task));
            ids.append(task->id);
        }
        LibraryModel model(service, downloads, api);
        model.setGrouped(false);
        const auto problem = [&model](int row) {
            return model.data(model.index(row, 0), LibraryModel::ProblemRole).toString();
        };
        downloads.start(true);
        QTRY_COMPARE(problem(0), QStringLiteral("Con error · Ep. 1 a 2"));

        downloads.removeAll({ids.first()});
        QTRY_COMPARE(problem(0), QStringLiteral("Con error · Ep. 2"));
        const auto poster = [&model](int role) { return model.posters()->index(0, 0).data(role); };
        QCOMPARE(poster(LibraryModel::LineRole).toString(), QStringLiteral("Con error · Ep. 2"));
        QVERIFY(poster(LibraryModel::BadRole).toBool());
        QCOMPARE(poster(LibraryModel::ActionTextRole).toString(), QStringLiteral("Reintentar"));

        QVERIFY(model.createFranchise(QStringLiteral("Franquicia"), {record.slug}));
        model.setGrouped(true);
        model.collapseAll();
        QTRY_COMPARE(model.groupAt(0), model.franchise().value(QStringLiteral("id")).toLongLong());
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(problem(0), QStringLiteral("Con error · Ep. 2"));
        model.expandAll();
        QTRY_COMPARE(model.rowCount(), 2);
        QCOMPARE(problem(0), QString());
        QCOMPARE(problem(1), QStringLiteral("Con error · Ep. 2"));
        // Its franchise's poster says it whether its works are listed or not.
        QCOMPARE(poster(LibraryModel::LineRole).toString(), QStringLiteral("Con error · Ep. 2"));

        downloads.setQueueRunning(false);
        model.retryDownloads(record.slug); // queued again, with the queue held
        QTRY_COMPARE(model.index(1).data(LibraryModel::LineRole).toString(),
                     QStringLiteral("En cola · Ep. 2"));
        QVERIFY(!model.index(1).data(LibraryModel::BadRole).toBool());
        QTRY_COMPARE(problem(1), QString());
        downloads.shutdown([] {});
    }

    // A span that begins in a work of a franchise that is folded.
    void spanFromInsideAFranchise() {
        testing::LibraryFixture fixture;
        const auto a = QStringLiteral("a");
        const auto b = QStringLiteral("b");
        const auto c = QStringLiteral("c");
        const auto d = QStringLiteral("d");
        const auto z = QStringLiteral("z");
        QVERIFY(fixture.add(a, QStringLiteral("Alpha"), 1));
        QVERIFY(fixture.add(b, QStringLiteral("Beta"), 1));
        QVERIFY(fixture.add(c, QStringLiteral("Gamma"), 1));
        QVERIFY(fixture.add(d, QStringLiteral("Delta"), 1));
        QVERIFY(fixture.add(z, QStringLiteral("Zeta"), 1));
        LibraryModel model(*fixture.service, *fixture.manager, *fixture.api);
        QVERIFY(model.createFranchise(QStringLiteral("Middle"), {b, c, d}));
        // By title, as none has a year: b, d, c.
        QCOMPARE(model.worksBetween(QStringLiteral("a:d"), QStringLiteral("a:z")),
                 (QStringList{d, c, z}));
        QCOMPARE(model.worksBetween(QStringLiteral("a:d"), QStringLiteral("a:a")),
                 (QStringList{a, b, d}));
        QCOMPARE(model.worksBetween(QStringLiteral("a:z"), QStringLiteral("a:d")),
                 (QStringList{d, c, z}));
        QCOMPARE(model.worksBetween(QStringLiteral("a:c"), QStringLiteral("a:d")),
                 (QStringList{d, c}));
        QCOMPARE(model.worksBetween(QStringLiteral("a:none"), QStringLiteral("a:a")),
                 QStringList());
    }

    // Several works at once: what can be done with them, done, said and undone.
    void severalWorksAtOnce() {
        testing::LibraryFixture fixture;
        using library::Flag;
        const auto a = QStringLiteral("a");
        const auto b = QStringLiteral("b");
        const auto c = QStringLiteral("c");
        QVERIFY(fixture.add(a, QStringLiteral("Alpha"), 3, 1));
        QVERIFY(fixture.add(b, QStringLiteral("Beta"), 2));
        QVERIFY(fixture.add(c, QStringLiteral("Gamma"), 1, 1));
        QVERIFY(fixture.repo->setFlag(b, Flag::Favorite, true));
        LibraryModel model(*fixture.service, *fixture.manager, *fixture.api);
        QSignalSpy undoable(&model, &LibraryModel::undoable);
        QSignalSpy message(&model, &LibraryModel::message);
        const auto favorites = [&fixture, &a, &b, &c] {
            QStringList slugs;
            for (const auto& slug : {a, b, c}) {
                if ((*fixture.repo->anime(slug))->favorite) {
                    slugs.append(slug);
                }
            }
            return slugs;
        };

        QCOMPARE(model.allWorks(), (QStringList{a, b, c}));
        QCOMPARE(model.worksBetween(QStringLiteral("a:c"), QStringLiteral("a:b")),
                 (QStringList{b, c}));
        QCOMPARE(model.worksBetween(QStringLiteral("a:c"), QStringLiteral("a:none")),
                 QStringList());
        auto selected = model.selection({a, b});
        QCOMPARE(selected.value(QStringLiteral("missing")).toInt(), 4);
        QVERIFY(!selected.value(QStringLiteral("favorite")).toBool());
        // By the names the page of an anime gives it; the watched ones apart.
        const auto text = [](const QVariantMap& facts, const char* key) {
            return facts.value(QLatin1StringView(key)).toString();
        };
        QCOMPARE(text(selected, "chosen"), QStringLiteral("2 animes"));
        QCOMPARE(text(selected, "downloadText"), QStringLiteral("Descargar restantes (4)"));
        QCOMPARE(text(selected, "wholeText"), QStringLiteral("Descargar también los vistos (5)"));
        QCOMPARE(text(model.selection({b}), "downloadText"), QStringLiteral("Descargar todo (2)"));
        QCOMPARE(text(model.selection({b}), "chosen"), QStringLiteral("1 anime"));
        QCOMPARE(model.selection({c}).value(QStringLiteral("missing")).toInt(), 0);

        // What was already one stays one when it is undone.
        model.setFavorite({a, b}, true);
        QCOMPARE(favorites(), (QStringList{a, b}));
        QCOMPARE(undoable.takeLast().first().toString(), QStringLiteral("Añadido a favoritos"));
        model.undo();
        QCOMPARE(favorites(), QStringList{b});
        model.undo(); // once
        QCOMPARE(favorites(), QStringList{b});

        model.setWatchLater({a, b}, true);
        QTRY_VERIFY(model.selection({a, b}).value(QStringLiteral("watchLater")).toBool());
        model.undo();
        QTRY_VERIFY(!model.selection({a}).value(QStringLiteral("watchLater")).toBool());

        QVERIFY(model.archive({a, b}, true));
        QCOMPARE(undoable.takeLast().first().toString(),
                 QStringLiteral("2 animes movidos a Archivo"));
        QCOMPARE(model.allWorks(), QStringList{c});
        model.undo();
        QCOMPARE(model.allWorks(), (QStringList{a, b, c}));

        // The last watched first, and those never touched by title.
        model.setOrder(LibraryModel::Order::Activity);
        QCOMPARE(model.allWorks().size(), 3);
        QVERIFY(fixture.service->markWatched(b, 1));
        QTRY_COMPARE(model.slugAt(0), b);
        model.setOrder(LibraryModel::Order::Title);

        QVERIFY(model.createFranchise(QStringLiteral("Greek"), {a, b}));
        QCOMPARE(model.franchise().value(QStringLiteral("works")).toList().size(), 2);
        const auto id = model.franchise().value(QStringLiteral("id")).toLongLong();
        // What is chosen, as the page shows it: a franchise once all of it is.
        QCOMPARE(text(model.selection({a, b}), "chosen"),
                 QStringLiteral("1 franquicia · 2 animes"));
        QCOMPARE(text(model.selection({a, b, c}), "chosen"),
                 QStringLiteral("1 franquicia · 3 animes"));
        QCOMPARE(text(model.selection({a, c}), "chosen"), QStringLiteral("2 animes"));
        QCOMPARE(model.workState(a, -1).value(QStringLiteral("franchise")).toLongLong(), id);
        QCOMPARE(model.workState(c, -1).value(QStringLiteral("franchise")).toLongLong(), 0);

        // One kept for later is followed again once its episodes are asked for.
        model.setWatchLater({a}, true);
        QTRY_VERIFY(model.selection({a}).value(QStringLiteral("watchLater")).toBool());
        fixture.manager->setQueueRunning(false);
        fixture.manager->start(true);
        QSignalSpy told(model.requests(), &DownloadRequests::told);
        model.downloadWorks({a, b, c});
        QCOMPARE(told.takeLast().first().toString(),
                 QStringLiteral("3 episodios de 2 animes en cola. La cola está en pausa"));
        QTRY_VERIFY(!model.selection({a}).value(QStringLiteral("watchLater")).toBool());
        QTRY_COMPARE(model.selection({a, b}).value(QStringLiteral("missing")).toInt(), 0);
        // The watched ones, which that left out.
        QCOMPARE(text(model.selection({a, b, c}), "wholeText"),
                 QStringLiteral("Descargar vistos (3)"));
        model.downloadWorks({a, b, c}, true);
        QCOMPARE(told.takeLast().first().toString(),
                 QStringLiteral("3 episodios de 3 animes en cola. La cola está en pausa"));
        QTRY_COMPARE(text(model.selection({a, b, c}), "wholeText"), QString());

        QVERIFY(model.removePersonal({c}));
        QCOMPARE(message.takeLast().first().toString(),
                 QStringLiteral("Eliminado de la biblioteca"));
        QVERIFY(!model.contains(c));
        fixture.manager->shutdown([] {});
    }

    // A franchise's page: its works by what sets them apart, where the user is with each, and
    // the main button going on with the one under way.
    void franchiseGoesOnWithTheWorkUnderWay() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        const auto add = [&](const QString& slug, const QString& title, int year,
                             api::AnimeStatus status, int count) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.category = QStringLiteral("TV Anime");
            record.startYear = year;
            record.status = status;
            record.episodeCount = count;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            QList<api::Episode> episodes;
            for (int number = 1; number <= count; ++number) {
                api::Episode episode;
                episode.id = slug + QString::number(number);
                episode.number = number;
                episodes.append(episode);
            }
            QVERIFY(repo.syncEpisodes(slug, episodes, false));
        };
        add(QStringLiteral("first"), QStringLiteral("Series"), 2012, api::AnimeStatus::Finished, 2);
        add(QStringLiteral("second"), QStringLiteral("Series: Part 2"), 2014,
            api::AnimeStatus::Airing, 3);
        QVERIFY(repo.setWatchedThrough(QStringLiteral("first"), 2));
        QVERIFY(repo.setWatchState(QStringLiteral("second"), 1, library::WatchState::Watched));
        QVERIFY(repo.setEpisodeFile(QStringLiteral("second"), 2,
                                    cache.filePath(QStringLiteral("s2.mkv")), 2'000'000'000));
        auto group = repo.createFranchise(QStringLiteral("Series"));
        QVERIFY(group);
        QVERIFY(repo.setFranchiseMember(*group, QStringLiteral("first"), true));
        QVERIFY(repo.setFranchiseMember(*group, QStringLiteral("second"), true));

        LibraryModel model(service, downloads, api);
        // Between the library and a work: its franchise, unless it carries the work's own
        // name, which the page's title already says.
        QCOMPARE(model.franchiseStep(QStringLiteral("second")).value(QStringLiteral("title")),
                 QVariant(QStringLiteral("Series")));
        QVERIFY(model.franchiseStep(QStringLiteral("first")).isEmpty());
        QVERIFY(model.franchiseStep(QStringLiteral("missing")).isEmpty());
        model.openFranchise(*group);
        const auto franchise = model.franchise();
        const auto works = franchise.value(QStringLiteral("works")).toList();
        QCOMPARE(works.size(), 2);
        const auto first = works.at(0).toMap();
        const auto second = works.at(1).toMap();
        QCOMPARE(first.value(QStringLiteral("shortTitle")).toString(), QStringLiteral("Series"));
        QCOMPARE(second.value(QStringLiteral("shortTitle")).toString(), QStringLiteral("Part 2"));
        QCOMPARE(first.value(QStringLiteral("facts")).toString(),
                 QStringLiteral("TV · 2012 · 2 ep."));
        // In order, by year, and where the user is with each.
        QCOMPARE(first.value(QStringLiteral("caption")).toString(), QStringLiteral("Visto"));
        QCOMPARE(second.value(QStringLiteral("caption")).toString(),
                 QStringLiteral("Siguiente · Ep. 2"));
        QCOMPARE(second.value(QStringLiteral("action")).toString(), QStringLiteral("play"));
        QCOMPARE(franchise.value(QStringLiteral("facts")).toString(),
                 QStringLiteral("2 animes · 2012–2014"));
        QCOMPARE(franchise.value(QStringLiteral("nextSlug")).toString(), QStringLiteral("second"));
        QCOMPARE(franchise.value(QStringLiteral("nextText")).toString(),
                 QStringLiteral("Continuar ep. 2"));
        QCOMPARE(franchise.value(QStringLiteral("nextAction")).toString(), QStringLiteral("play"));
        QCOMPARE(franchise.value(QStringLiteral("nextLine")).toString(),
                 QStringLiteral("Part 2 · Ep. 2 de 3"));
        // Episodes, as an anime's page counts them: 2 of the first and 1 of the second.
        QCOMPARE(franchise.value(QStringLiteral("figures")).toString(),
                 QStringLiteral("3/5 vistos · 1 en disco · 2,0 GB"));
        // The list adds its works up the same way.
        const auto row = model.index(model.indexOfGroup(*group));
        QCOMPARE(row.data(LibraryModel::LineRole).toString(), QStringLiteral("2 animes"));
        QCOMPARE(row.data(LibraryModel::SeenTextRole).toString(), QStringLiteral("3/5"));
        QCOMPARE(row.data(LibraryModel::SeenRole).toDouble(), 0.6);
        QCOMPARE(row.data(LibraryModel::DiskTextRole).toString(), QStringLiteral("1 · 2,0 GB"));
        QCOMPARE(row.data(LibraryModel::StatusRole).toString(), QStringLiteral("En emisión"));
        QCOMPARE(row.data(LibraryModel::WorksRole).toStringList().size(), 2);
        // And offers what its page does.
        QCOMPARE(row.data(LibraryModel::ActionRole).toString(), QStringLiteral("play"));
        QCOMPARE(row.data(LibraryModel::ActionTextRole).toString(),
                 QStringLiteral("Continuar ep. 2"));
        const QVariantMap step{{QStringLiteral("slug"), QStringLiteral("second")},
                               {QStringLiteral("action"), QStringLiteral("play")},
                               {QStringLiteral("text"), QStringLiteral("Continuar ep. 2")}};
        QCOMPARE(model.franchiseNext(*group), step);
        QVERIFY(model.franchiseNext(*group + 1).isEmpty());
        // The posters are its rows without what is under a franchise, folded or not.
        QCOMPARE(model.posters()->rowCount(), 1);
        model.toggleGroup(*group);
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.posters()->rowCount(), 1);

        // Its next episode not on disk: the button brings it.
        QVERIFY(repo.setWatchState(QStringLiteral("second"), 2, library::WatchState::Watched));
        LibraryModel later(service, downloads, api);
        later.openFranchise(*group);
        QCOMPARE(later.franchise().value(QStringLiteral("nextText")).toString(),
                 QStringLiteral("Descargar ep. 3"));
        QCOMPARE(later.franchise().value(QStringLiteral("nextAction")).toString(),
                 QStringLiteral("download"));

        // All seen that has aired: nothing to go on with.
        QVERIFY(repo.setWatchState(QStringLiteral("second"), 3, library::WatchState::Watched));
        LibraryModel done(service, downloads, api);
        done.openFranchise(*group);
        QVERIFY(done.franchise().value(QStringLiteral("nextSlug")).toString().isEmpty());
        QVERIFY(done.franchise().value(QStringLiteral("nextText")).toString().isEmpty());
        QVERIFY(done.franchiseNext(*group).isEmpty());
        QVERIFY(done.index(done.indexOfGroup(*group))
                    .data(LibraryModel::ActionRole)
                    .toString()
                    .isEmpty());
        // The one that airs is up to date, not seen: each card still says where it is.
        const auto captions = [](const LibraryModel& of) {
            QStringList lines;
            for (const auto& work : of.franchise().value(QStringLiteral("works")).toList()) {
                lines.append(work.toMap().value(QStringLiteral("caption")).toString());
            }
            return lines;
        };
        QCOMPARE(captions(done), (QStringList{QStringLiteral("Visto"), QStringLiteral("Al día")}));
        // With every one of them seen, "Visto" on each would say nothing.
        auto over = **repo.anime(QStringLiteral("second"));
        over.status = api::AnimeStatus::Finished;
        QVERIFY(repo.saveSnapshot(over));
        LibraryModel all(service, downloads, api);
        all.openFranchise(*group);
        QCOMPARE(captions(all), (QStringList{QStringLiteral("TV · 2012 · 2 ep."),
                                             QStringLiteral("TV · 2014 · 3 ep.")}));
    }

    // What leads the home; the agenda's days with what happened in each;
    // setWindowShown(false) pauses the minute clock timer.
    void featuredDetailsUpcomingAgendaAndWindowShown() {
        HttpTestServer server;
        QVERIFY(server.listen());
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });

        const auto add_anime = [&](const QString& slug, const QString& title,
                                   api::AnimeStatus status, int count, const QString& genres = {},
                                   const QUrl& backdrop = {}) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.status = status;
            record.episodeCount = count;
            record.genres = genres;
            record.backdropUrl = backdrop;
            record.posterUrl =
                QUrl(QStringLiteral("https://img.test/") + slug + QStringLiteral(".webp"));
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            QList<api::Episode> episodes;
            for (int number = 1; number <= count; ++number) {
                api::Episode episode;
                episode.id = slug + QString::number(number);
                episode.number = number;
                episodes.append(episode);
            }
            QVERIFY(repo.syncEpisodes(slug, episodes, false));
        };

        add_anime(QStringLiteral("hero-show"), QStringLiteral("Hero Show"),
                  api::AnimeStatus::Airing, 12, QStringLiteral("Acción, Aventura, Fantasía, Drama"),
                  QUrl(QStringLiteral("https://img.test/hero-bg.webp")));
        add_anime(QStringLiteral("finale-show"), QStringLiteral("Finale Show"),
                  api::AnimeStatus::Finished, 12);
        add_anime(QStringLiteral("future-show"), QStringLiteral("Future Show"),
                  api::AnimeStatus::Airing, 12);
        add_anime(QStringLiteral("late-show"), QStringLiteral("Late Show"),
                  api::AnimeStatus::Airing, 12);

        QVERIFY(repo.setWatchState(QStringLiteral("hero-show"), 1, library::WatchState::Watched));
        QVERIFY(repo.setWatchState(QStringLiteral("hero-show"), 2, library::WatchState::Watching,
                                   600'000, 1'440'000));
        QVERIFY(repo.setEpisodeFile(QStringLiteral("hero-show"), 2,
                                    cache.filePath(QStringLiteral("h2.mkv")), 10));
        QVERIFY(repo.setEpisodeFile(QStringLiteral("hero-show"), 3,
                                    cache.filePath(QStringLiteral("h3.mkv")), 10));

        const auto now = QDateTime::currentDateTimeUtc();
        const auto local_now = now.toLocalTime();
        const auto aired_today =
            local_now.time() > QTime(0, 1)
                ? QDateTime(local_now.date(), QTime(0, 0, 30), local_now.timeZone()).toUTC()
                : now;
        const auto future_basis = now.addDays(-5); // +7 days => 2 days ahead
        const auto late_basis = now.addDays(-8);   // +7 days => yesterday

        const auto make_entry = [](const QString& slug, const QString& title, const QString& status,
                                   int number, const QDateTime& basis, bool is_final) {
            const auto iso = basis.toUTC().toString(Qt::ISODateWithMs);
            return QJsonObject{
                {QStringLiteral("anime"), QJsonObject{{QStringLiteral("id"), slug},
                                                      {QStringLiteral("slug"), slug},
                                                      {QStringLiteral("title"), title},
                                                      {QStringLiteral("status"), status},
                                                      {QStringLiteral("mature"), false}}},
                {QStringLiteral("latestEpisode"),
                 QJsonObject{{QStringLiteral("id"), slug + QString::number(number)},
                             {QStringLiteral("number"), number},
                             {QStringLiteral("publishedAt"), iso}}},
                {QStringLiteral("basisPublishedAt"), iso},
                {QStringLiteral("isFinalEpisode"), is_final},
            };
        };

        bool serve_stale = false;
        server.route("GET", "/api/v1/schedule", [&](const HttpTestServer::Request&) {
            const QJsonArray data{
                make_entry(QStringLiteral("finale-show"), QStringLiteral("Finale Show"),
                           QStringLiteral("FINISHED"), 12, aired_today, true),
                make_entry(QStringLiteral("hero-show"), QStringLiteral("Hero Show"),
                           QStringLiteral("AIRING"), 3, aired_today, false),
                make_entry(QStringLiteral("future-show"), QStringLiteral("Future Show"),
                           QStringLiteral("AIRING"), 3, future_basis, false),
                make_entry(QStringLiteral("late-show"), QStringLiteral("Late Show"),
                           QStringLiteral("AIRING"), 3, late_basis, false),
            };
            const auto iso_now = now.toString(Qt::ISODateWithMs);
            const QJsonObject body{
                {QStringLiteral("data"), data},
                {QStringLiteral("meta"), QJsonObject{{QStringLiteral("fetchedAt"), iso_now},
                                                     {QStringLiteral("nextRefreshAt"), iso_now},
                                                     {QStringLiteral("stale"), serve_stale}}},
            };
            return HttpTestServer::Response{.body =
                                                QJsonDocument(body).toJson(QJsonDocument::Compact)};
        });

        LibraryModel model(service, downloads, api);

        const auto featured = model.featured();
        QCOMPARE(featured.value(QStringLiteral("slug")).toString(), QStringLiteral("hero-show"));
        QCOMPARE(featured.value(QStringLiteral("backdropUrl")).toUrl(),
                 QUrl(QStringLiteral("https://img.test/hero-bg.webp")));
        QCOMPARE(featured.value(QStringLiteral("action")).toString(), QStringLiteral("play"));
        QCOMPARE(featured.value(QStringLiteral("actionText")).toString(),
                 QStringLiteral("Continuar ep. 2"));
        QCOMPARE(featured.value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Ep. 2 de 12 · quedan 14 min"));
        QCOMPARE(featured.value(QStringLiteral("progress")).toDouble(), 600.0 / 1440.0);

        // Window shown controls clock_timer_.
        QVERIFY(model.windowShown());
        QVERIFY(!model.clockActive());
        QVERIFY(!model.scheduleLoaded());
        QCOMPARE(model.todayWeekday(), local_now.date().dayOfWeek() - 1);
        QVERIFY(QRegularExpression(QStringLiteral("^\\d{2}:\\d{2}$"))
                    .match(model.localTimeText())
                    .hasMatch());
        model.start();
        QVERIFY(model.clockActive());
        QTRY_VERIFY(model.scheduleLoaded());
        QVERIFY(!model.scheduleStale());

        // Today, and the day that follows with something: nothing in between.
        const auto days = model.agenda();
        QCOMPARE(days.size(), 2);
        const auto today_group = days.at(0).toMap();
        QCOMPARE(today_group.value(QStringLiteral("name")).toString(), QStringLiteral("Hoy"));
        QVERIFY(today_group.value(QStringLiteral("isToday")).toBool());
        const auto today_items = today_group.value(QStringLiteral("items")).toList();
        QCOMPARE(today_items.size(), 3);
        // Due yesterday and not out: today's until it is, with its day.
        const auto late_item = today_items.at(0).toMap();
        QCOMPARE(late_item.value(QStringLiteral("slug")).toString(), QStringLiteral("late-show"));
        QCOMPARE(late_item.value(QStringLiteral("stateLabel")).toString(),
                 QStringLiteral("Retrasado"));
        QCOMPARE(
            late_item.value(QStringLiteral("since")).toString(),
            app::schedule::weekdayName(local_now.date().addDays(-1).dayOfWeek() - 1).toLower());
        const auto finale_item = today_items.at(1).toMap();
        const auto aired_item = today_items.at(2).toMap();
        QCOMPARE(finale_item.value(QStringLiteral("slug")).toString(),
                 QStringLiteral("finale-show"));
        QCOMPARE(finale_item.value(QStringLiteral("state")).toString(), QStringLiteral("finale"));
        QCOMPARE(finale_item.value(QStringLiteral("stateLabel")).toString(),
                 QStringLiteral("Final"));
        QCOMPARE(finale_item.value(QStringLiteral("episodeText")).toString(),
                 QStringLiteral("Ep. 12"));
        QVERIFY(!finale_item.value(QStringLiteral("time")).toString().isEmpty());
        QCOMPARE(aired_item.value(QStringLiteral("slug")).toString(), QStringLiteral("hero-show"));
        QCOMPARE(aired_item.value(QStringLiteral("state")).toString(), QStringLiteral("aired"));
        QCOMPARE(aired_item.value(QStringLiteral("stateLabel")).toString(),
                 QStringLiteral("Emitido"));
        const auto later = days.at(1).toMap();
        QVERIFY(!later.value(QStringLiteral("isToday")).toBool());
        QCOMPARE(later.value(QStringLiteral("name")).toString(),
                 app::display::day(future_basis.toLocalTime().addDays(7).date(), local_now.date()));
        const auto coming = later.value(QStringLiteral("items")).toList().first().toMap();
        QCOMPARE(coming.value(QStringLiteral("slug")).toString(), QStringLiteral("future-show"));
        QCOMPARE(coming.value(QStringLiteral("episodeText")).toString(), QStringLiteral("Ep. 4"));
        // Nothing has happened with it yet.
        QCOMPARE(coming.value(QStringLiteral("stateLabel")).toString(), QString());

        // How long until one, once that is near.
        QCOMPARE(LibraryModel::nearText(20 * 60, 18 * 60), QStringLiteral("en 2 h"));
        QCOMPARE(LibraryModel::nearText(18 * 60 + 28, 18 * 60), QStringLiteral("en 28 min"));
        QCOMPARE(LibraryModel::nearText(22 * 60, 9 * 60), QString());
        QCOMPARE(LibraryModel::nearText(18 * 60, 18 * 60), QString());

        // Pausing and resuming clock_timer_ via setWindowShown.
        QSignalSpy shown_spy(&model, &LibraryModel::windowShownChanged);
        model.setWindowShown(false);
        QCOMPARE(shown_spy.size(), 1);
        QVERIFY(!model.windowShown());
        QVERIFY(!model.clockActive());
        model.setWindowShown(true);
        QCOMPARE(shown_spy.size(), 2);
        QVERIFY(model.windowShown());
        QVERIFY(model.clockActive());

        // Server stale flag propagates to scheduleStale even from Origin::Network (no cache).
        serve_stale = true;
        QTemporaryDir stale_cache;
        api::ApiClient stale_api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                           .cacheDirectory = stale_cache.path()});
        LibraryModel stale_model(service, downloads, stale_api);
        stale_model.start();
        QTRY_COMPARE(server.count("/api/v1/schedule"), 2);
        QTRY_VERIFY(stale_model.scheduleStale());
    }

    // Franchises collapse and re-expand under active filters (Watching, search, onDiskOnly) and
    // respond to expandAll()/collapseAll() with accurate hasGroups/allExpanded notifications.
    // Folded, a franchise stands for its works: it carries their new episodes and is the row of
    // the one that is open. Unfolded, each work speaks for itself.
    void foldedFranchiseStandsForItsWorks() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        const auto episodes = [](const QString& slug, int count) {
            QList<api::Episode> list;
            for (int n = 1; n <= count; ++n) {
                api::Episode episode;
                episode.id = slug + QString::number(n);
                episode.number = n;
                list.append(episode);
            }
            return list;
        };
        const QString first = QStringLiteral("show-1");
        const QString second = QStringLiteral("show-2");
        const auto group = repo.createFranchise(QStringLiteral("Show"));
        QVERIFY(group);
        for (const auto& slug : {first, second}) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            QVERIFY(repo.syncEpisodes(slug, episodes(slug, 1), false));
            QVERIFY(repo.setFranchiseMember(*group, slug, true));
        }
        // What it says of them: with none, how many works it has; else the sum of theirs.
        const auto line = [&] {
            const LibraryModel now(service, downloads, api);
            return now.index(now.indexOfGroup(*group)).data(LibraryModel::LineRole).toString();
        };
        QCOMPARE(line(), QStringLiteral("2 animes"));
        QVERIFY(repo.syncEpisodes(second, episodes(second, 2), true));
        QCOMPARE(line(), QStringLiteral("1 episodio nuevo"));
        QVERIFY(repo.syncEpisodes(first, episodes(first, 3), true));
        QCOMPARE(line(), QStringLiteral("3 episodios nuevos"));
        QVERIFY(repo.clearNew(first));

        LibraryModel model(service, downloads, api);
        const auto fresh = [&](int row) {
            return model.data(model.index(row), LibraryModel::FreshRole).toBool();
        };
        const int row = model.indexOfGroup(*group);
        QVERIFY(fresh(row));
        QVERIFY(model.index(row).data(LibraryModel::NewsRole).toBool());
        QCOMPARE(model.indexOf(second), -1);
        QCOMPARE(model.rowFor(second), row);

        model.toggleGroup(*group);
        QVERIFY(!fresh(model.indexOfGroup(*group)));
        // Its poster has no works under it: it goes on saying so.
        QVERIFY(model.index(model.indexOfGroup(*group)).data(LibraryModel::NewsRole).toBool());
        QVERIFY(!fresh(model.indexOf(first)));
        QVERIFY(fresh(model.indexOf(second)));
        QCOMPARE(model.rowFor(second), model.indexOf(second));
        QCOMPARE(model.rowFor(QStringLiteral("elsewhere")), -1);
        QCOMPARE(model.rowFor(QString()), -1);
    }

    void franchiseCollapseUnderFiltersAndExpandCollapseAll() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });

        const auto add = [&](const QString& slug, const QString& title, bool watching,
                             bool on_disk) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.status = api::AnimeStatus::Airing;
            record.episodeCount = 12;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            QList<api::Episode> episodes;
            for (int n = 1; n <= 3; ++n) {
                api::Episode ep;
                ep.id = slug + QString::number(n);
                ep.number = n;
                episodes.append(ep);
            }
            QVERIFY(repo.syncEpisodes(slug, episodes, false));
            if (watching) {
                QVERIFY(repo.setWatchState(slug, 1, library::WatchState::Watched));
            }
            if (on_disk) {
                QVERIFY(repo.setEpisodeFile(slug, 2,
                                            cache.filePath(slug + QStringLiteral("-2.mkv")), 10));
            }
        };

        add(QStringLiteral("bc-tv"), QStringLiteral("Black Clover"), true, true);
        add(QStringLiteral("bc-movie"), QStringLiteral("Black Clover: Movie"), true, false);
        add(QStringLiteral("op-tv"), QStringLiteral("One Piece"), true, true);
        add(QStringLiteral("solo"), QStringLiteral("Solo Show"), true, false);

        auto bc_group = repo.createFranchise(QStringLiteral("Black Clover"));
        QVERIFY(bc_group);
        QVERIFY(repo.setFranchiseMember(*bc_group, QStringLiteral("bc-tv"), true));
        QVERIFY(repo.setFranchiseMember(*bc_group, QStringLiteral("bc-movie"), true));

        auto op_group = repo.createFranchise(QStringLiteral("One Piece"));
        QVERIFY(op_group);
        QVERIFY(repo.setFranchiseMember(*op_group, QStringLiteral("op-tv"), true));

        LibraryModel model(service, downloads, api);
        QSignalSpy groups_spy(&model, &LibraryModel::groupsChanged);

        // Under Filter::All, groups start folded; expandAll/collapseAll toggle all groups.
        QVERIFY(model.hasGroups());
        QVERIFY(!model.allExpanded());
        QCOMPARE(model.rowCount(), 3); // 2 folded franchises + 1 standalone
        model.expandAll();
        QVERIFY(model.allExpanded());
        QCOMPARE(model.rowCount(), 6); // 2 groups + 3 members + 1 standalone
        QVERIFY(groups_spy.size() >= 1);
        model.collapseAll();
        QVERIFY(!model.allExpanded());
        QCOMPARE(model.rowCount(), 3);

        // Remember explicit expansion of One Piece under Todos before switching filters.
        model.toggleGroup(*op_group);
        QCOMPARE(model.rowCount(), 4);
        QVERIFY(!model.allExpanded());

        // Under Filter::Watching, franchises start unfolded, and toggleGroup MUST collapse them.
        model.setFilter(LibraryModel::Filter::Watching);
        QVERIFY(model.hasGroups());
        QVERIFY(model.allExpanded());
        QCOMPARE(model.rowCount(), 6);

        const int bc_row = model.indexOfGroup(*bc_group);
        QVERIFY(bc_row >= 0);
        QVERIFY(model.data(model.index(bc_row), LibraryModel::ExpandedRole).toBool());

        // Clicking Black Clover's chevron collapses its 2 members under Watching.
        model.toggleGroup(*bc_group);
        QCOMPARE(model.rowCount(), 4);
        QVERIFY(!model.allExpanded());
        QVERIFY(!model.data(model.index(model.indexOfGroup(*bc_group)), LibraryModel::ExpandedRole)
                     .toBool());

        // Clicking it again re-expands Black Clover.
        model.toggleGroup(*bc_group);
        QCOMPARE(model.rowCount(), 6);
        QVERIFY(model.allExpanded());

        // collapseAll / expandAll under Watching.
        model.collapseAll();
        QCOMPARE(model.rowCount(), 3);
        QVERIFY(!model.allExpanded());
        model.expandAll();
        QCOMPARE(model.rowCount(), 6);
        QVERIFY(model.allExpanded());

        // Active search clears collapsed_filtered_ so matches unfold, yet chevron still folds.
        model.collapseAll();
        QCOMPARE(model.rowCount(), 3);
        model.setSearch(QStringLiteral("Black"));
        QCOMPARE(model.rowCount(), 3); // Black Clover group + 2 matching members
        QVERIFY(model.allExpanded());
        model.toggleGroup(*bc_group);
        QCOMPARE(model.rowCount(), 1); // collapsed down to just the franchise row
        QVERIFY(!model.allExpanded());
        model.toggleGroup(*bc_group);
        QCOMPARE(model.rowCount(), 3);
        QVERIFY(model.allExpanded());

        // Clearing search while still under Watching resets collapsed_filtered_.
        model.setSearch(QString());
        QCOMPARE(model.rowCount(), 6);
        QVERIFY(model.allExpanded());

        // Returning to Filter::All preserves the Todos expansion state (One Piece expanded only).
        model.setFilter(LibraryModel::Filter::All);
        QCOMPARE(model.rowCount(), 4);
        QVERIFY(!model.allExpanded());
        QVERIFY(!model.data(model.index(model.indexOfGroup(*bc_group)), LibraryModel::ExpandedRole)
                     .toBool());
        QVERIFY(model.data(model.index(model.indexOfGroup(*op_group)), LibraryModel::ExpandedRole)
                    .toBool());

        // Ungrouped mode clears hasGroups and allExpanded.
        model.setGrouped(false);
        QVERIFY(!model.hasGroups());
        QVERIFY(!model.allExpanded());
    }

    // Full catalog weekly schedule runs strictly Mon..Sun (0..6), derives the 4 decided states
    // with zero "Ahora", updates inLibrary immediately on archive/removal, handles stale, and
    // throttles refreshSchedule().
    void todayOnlyAgendaAndFullWeeklySchedule() {
        // 1) Pure weekly derivation on a fixed Wednesday 2026-11-25 15:00 Europe/Madrid clock:
        //    covers all 4 states, 3h grace boundary (zero "Ahora"), and stale suppression.
        const QTimeZone madrid(QByteArrayLiteral("Europe/Madrid"));
        QVERIFY(madrid.isValid());
        const QDateTime fixed_now(QDate(2026, 11, 25), QTime(15, 0), madrid); // Wednesday (2)

        const auto slot_at = [&](api::AnimeStatus status, double number, QDate date, QTime time,
                                 bool is_final = false) {
            api::ScheduleEntry entry;
            entry.anime.status = status;
            entry.latestEpisode.number = number;
            entry.basisPublishedAt = QDateTime(date, time, madrid);
            entry.isFinalEpisode = is_final;
            return entry;
        };

        // Monday this week (aired -> Emitido).
        const auto mon_aired = app::schedule::weekly(
            slot_at(api::AnimeStatus::Airing, 8, QDate(2026, 11, 23), QTime(11, 0)), fixed_now);
        QVERIFY(mon_aired);
        QCOMPARE(mon_aired->weekday, 0);
        QCOMPARE(mon_aired->number, 8.0);
        QCOMPARE(mon_aired->state, QStringLiteral("aired"));
        QCOMPARE(mon_aired->stateLabel, QStringLiteral("Emitido"));
        QVERIFY(!mon_aired->isToday);

        // Wednesday today (finale -> Final).
        const auto wed_finale = app::schedule::weekly(
            slot_at(api::AnimeStatus::Finished, 12, QDate(2026, 11, 25), QTime(9, 30), true),
            fixed_now);
        QVERIFY(wed_finale);
        QCOMPARE(wed_finale->weekday, 2);
        QCOMPARE(wed_finale->slotMinutes, 9 * 60 + 30);
        QCOMPARE(wed_finale->time, QStringLiteral("09:30"));
        QCOMPARE(wed_finale->state, QStringLiteral("finale"));
        QCOMPARE(wed_finale->stateLabel, QStringLiteral("Final"));
        QVERIFY(wed_finale->isToday);

        // Wednesday last week at 12:01 -> 2h59m past slot (within 3h grace -> Próximo, NOT Ahora).
        const auto grace_entry =
            slot_at(api::AnimeStatus::Airing, 4, QDate(2026, 11, 18), QTime(12, 1));
        const auto wed_grace = app::schedule::weekly(grace_entry, fixed_now);
        QVERIFY(wed_grace);
        QCOMPARE(wed_grace->weekday, 2);
        QCOMPARE(wed_grace->number, 5.0);
        QCOMPARE(wed_grace->state, QStringLiteral("upcoming"));
        QCOMPARE(wed_grace->stateLabel, QStringLiteral("Próximo"));
        QVERIFY(wed_grace->isToday);

        // Wednesday last week at 12:00 -> exactly +3h00m -> Retrasado.
        const auto late_entry =
            slot_at(api::AnimeStatus::Airing, 4, QDate(2026, 11, 18), QTime(12, 0));
        const auto wed_late = app::schedule::weekly(late_entry, fixed_now);
        QVERIFY(wed_late);
        QCOMPARE(wed_late->weekday, 2);
        QCOMPARE(wed_late->number, 5.0);
        QCOMPARE(wed_late->state, QStringLiteral("late"));
        QCOMPARE(wed_late->stateLabel, QStringLiteral("Retrasado"));

        // Sunday last week -> upcoming on Sunday (weekday 6).
        const auto sun_entry =
            slot_at(api::AnimeStatus::Airing, 6, QDate(2026, 11, 22), QTime(21, 15));
        const auto sun_upcoming = app::schedule::weekly(sun_entry, fixed_now);
        QVERIFY(sun_upcoming);
        QCOMPARE(sun_upcoming->weekday, 6);
        QCOMPARE(sun_upcoming->number, 7.0);
        QCOMPARE(sun_upcoming->state, QStringLiteral("upcoming"));
        QCOMPARE(sun_upcoming->stateLabel, QStringLiteral("Próximo"));

        // Stale suppresses predicted status on un-aired slots, while keeping aired/finale intact.
        const auto stale_late = app::schedule::weekly(late_entry, fixed_now, true);
        QVERIFY(stale_late);
        QCOMPARE(stale_late->state, QString());
        QCOMPARE(stale_late->stateLabel, QString());
        const auto stale_aired = app::schedule::weekly(
            slot_at(api::AnimeStatus::Airing, 8, QDate(2026, 11, 23), QTime(11, 0)), fixed_now,
            true);
        QVERIFY(stale_aired);
        QCOMPARE(stale_aired->state, QStringLiteral("aired"));
        QCOMPARE(stale_aired->stateLabel, QStringLiteral("Emitido"));

        // The saved copy says the episode the network will say, whenever it was saved: the slots
        // that went by since then brought one each, the ones before had not.
        const auto saved = [&](const api::ScheduleEntry& entry, QDate day) {
            return app::schedule::weekly(entry, fixed_now, true,
                                         QDateTime(day, QTime(20, 0), madrid));
        };
        QCOMPARE(saved(late_entry, QDate(2026, 11, 24))->number, 5.0);
        QCOMPARE(saved(sun_entry, QDate(2026, 11, 22))->number, 7.0);
        QCOMPARE(saved(sun_entry, QDate(2026, 11, 22))->state, QStringLiteral("upcoming"));
        const auto older = slot_at(api::AnimeStatus::Airing, 4, QDate(2026, 11, 13), QTime(18, 0));
        QCOMPARE(app::schedule::weekly(older, fixed_now)->number, 5.0); // last Friday had none
        QCOMPARE(saved(older, QDate(2026, 11, 24))->number, 5.0);
        QCOMPARE(saved(older, QDate(2026, 11, 14))->number, 6.0); // last Friday's was not known

        // What is left, only for today's still to come.
        const auto left = [&](QTime time) {
            return app::schedule::weekly(
                       slot_at(api::AnimeStatus::Airing, 4, QDate(2026, 11, 18), time), fixed_now)
                ->until;
        };
        QCOMPARE(left(QTime(15, 28)), QStringLiteral("en 28 min"));
        QCOMPARE(left(QTime(15, 1)), QStringLiteral("en 1 min"));
        QCOMPARE(left(QTime(15, 0)), QString());
        QCOMPARE(left(QTime(16, 19)), QStringLiteral("en 1 h"));
        QCOMPARE(left(QTime(23, 0)), QStringLiteral("en 8 h"));
        QCOMPARE(sun_upcoming->until, QString());

        // 2) Full LibraryModel integration: Hoy-only rail vs full Mon–Sun catalog weeklySchedule.
        HttpTestServer server;
        QVERIFY(server.listen());
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });

        const auto add_lib = [&](const QString& slug, const QString& title, bool archived) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.status = api::AnimeStatus::Airing;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            if (archived) {
                QVERIFY(repo.setArchived(slug, true));
            }
        };
        add_lib(QStringLiteral("followed-today"), QStringLiteral("Followed Today"), false);
        add_lib(QStringLiteral("followed-other"), QStringLiteral("Followed Other"), false);
        add_lib(QStringLiteral("archived-today"), QStringLiteral("Archived Today"), true);

        const auto now = QDateTime::currentDateTimeUtc();
        const auto local_now = now.toLocalTime();
        const int today_w = local_now.date().dayOfWeek() - 1;
        const QDate week_start = local_now.date().addDays(-today_w);
        const auto aired_today =
            local_now.time() > QTime(0, 1)
                ? QDateTime(local_now.date(), QTime(0, 0, 30), local_now.timeZone()).toUTC()
                : now;
        const auto last_week_day = [&](int w, QTime time) {
            return QDateTime(week_start.addDays(w - 7), time, local_now.timeZone()).toUTC();
        };
        const auto future_basis = now.addDays(-5); // +7d = 2 days ahead, never "Hoy"

        const auto make_entry = [](const QString& slug, const QString& title, const QString& status,
                                   int number, const QDateTime& basis, bool is_final = false) {
            const auto iso = basis.toUTC().toString(Qt::ISODateWithMs);
            return QJsonObject{
                {QStringLiteral("anime"),
                 QJsonObject{{QStringLiteral("id"), slug},
                             {QStringLiteral("slug"), slug},
                             {QStringLiteral("title"), title},
                             {QStringLiteral("posterUrl"),
                              QStringLiteral("https://img.test/") + slug + QStringLiteral(".webp")},
                             {QStringLiteral("backdropUrl"), QStringLiteral("https://img.test/") +
                                                                 slug + QStringLiteral("-bg.webp")},
                             {QStringLiteral("status"), status},
                             {QStringLiteral("mature"), false}}},
                {QStringLiteral("latestEpisode"),
                 QJsonObject{{QStringLiteral("id"), slug + QString::number(number)},
                             {QStringLiteral("number"), number},
                             {QStringLiteral("publishedAt"), iso}}},
                {QStringLiteral("basisPublishedAt"), iso},
                {QStringLiteral("isFinalEpisode"), is_final},
            };
        };

        // Intentionally shuffled Sun -> Fri -> Mon -> today so sorting is genuinely tested.
        server.route("GET", "/api/v1/schedule", [&](const HttpTestServer::Request&) {
            const QJsonArray data{
                make_entry(QStringLiteral("cat-sun"), QStringLiteral("Catalog Sunday"),
                           QStringLiteral("AIRING"), 6, last_week_day(6, QTime(20, 0))),
                make_entry(QStringLiteral("followed-other"), QStringLiteral("Followed Other"),
                           QStringLiteral("AIRING"), 3, future_basis),
                make_entry(QStringLiteral("cat-mon"), QStringLiteral("Catalog Monday"),
                           QStringLiteral("AIRING"), 2, last_week_day(0, QTime(10, 15))),
                make_entry(QStringLiteral("followed-today"), QStringLiteral("Followed Today"),
                           QStringLiteral("AIRING"), 9, aired_today),
                make_entry(QStringLiteral("archived-today"), QStringLiteral("Archived Today"),
                           QStringLiteral("AIRING"), 4, aired_today),
            };
            const auto iso_now = now.toString(Qt::ISODateWithMs);
            const QJsonObject body{
                {QStringLiteral("data"), data},
                {QStringLiteral("meta"), QJsonObject{{QStringLiteral("fetchedAt"), iso_now},
                                                     {QStringLiteral("nextRefreshAt"), iso_now},
                                                     {QStringLiteral("stale"), false}}},
            };
            return HttpTestServer::Response{.body =
                                                QJsonDocument(body).toJson(QJsonDocument::Compact)};
        });

        LibraryModel model(service, downloads, api);
        model.start();
        QTRY_VERIFY(model.scheduleLoaded());

        // Today holds ONLY followed, non-archived entries.
        const auto today = [&model] {
            return model.agenda().first().toMap().value(QStringLiteral("items")).toList();
        };
        QCOMPARE(today().size(), 1);
        const auto entry = today().first().toMap();
        QCOMPARE(entry.value(QStringLiteral("slug")).toString(), QStringLiteral("followed-today"));
        QCOMPARE(
            app::display::shortEpisode(entry.value(QStringLiteral("episodeNumber")).toDouble()),
            entry.value(QStringLiteral("episodeText")).toString());

        // Weekly schedule includes ALL 5 catalog entries in strict Mon..Sun (0..6) order.
        const auto weekly = model.weeklySchedule();
        QCOMPARE(weekly.size(), 5);
        int prev_weekday = -1;
        int prev_minutes = -1;
        QHash<QString, QVariantMap> by_slug;
        for (const auto& entry : weekly) {
            const auto map = entry.toMap();
            const int w = map.value(QStringLiteral("weekday")).toInt();
            const int m = map.value(QStringLiteral("slotMinutes")).toInt();
            QVERIFY(w >= 0 && w <= 6);
            QVERIFY(w > prev_weekday || (w == prev_weekday && m >= prev_minutes));
            prev_weekday = w;
            prev_minutes = m;
            QVERIFY(map.value(QStringLiteral("stateLabel")).toString() != u"Ahora");
            QCOMPARE(map.value(QStringLiteral("isToday")).toBool(), w == model.todayWeekday());
            by_slug.insert(map.value(QStringLiteral("slug")).toString(), map);
        }
        // Strict Mon..Sun: Monday (0) is before Sunday (6) regardless of which day Today is.
        QCOMPARE(weekly.first().toMap().value(QStringLiteral("weekday")).toInt(), 0);
        QCOMPARE(weekly.last().toMap().value(QStringLiteral("weekday")).toInt(), 6);

        QVERIFY(by_slug.value(QStringLiteral("followed-today"))
                    .value(QStringLiteral("inLibrary"))
                    .toBool());
        QVERIFY(by_slug.value(QStringLiteral("followed-other"))
                    .value(QStringLiteral("inLibrary"))
                    .toBool());
        QVERIFY(!by_slug.value(QStringLiteral("archived-today"))
                     .value(QStringLiteral("inLibrary"))
                     .toBool());
        QVERIFY(
            !by_slug.value(QStringLiteral("cat-mon")).value(QStringLiteral("inLibrary")).toBool());
        QVERIFY(
            !by_slug.value(QStringLiteral("cat-sun")).value(QStringLiteral("inLibrary")).toBool());
        QCOMPARE(by_slug.value(QStringLiteral("cat-mon")).value(QStringLiteral("time")).toString(),
                 QStringLiteral("10:15"));
        QCOMPARE(
            by_slug.value(QStringLiteral("cat-mon")).value(QStringLiteral("posterUrl")).toString(),
            QStringLiteral("https://img.test/cat-mon.webp"));
        QCOMPARE(by_slug.value(QStringLiteral("cat-mon"))
                     .value(QStringLiteral("backdropUrl"))
                     .toString(),
                 QStringLiteral("https://img.test/cat-mon-bg.webp"));

        // Archiving a library entry immediately flips inLibrary in weeklySchedule and drops Hoy.
        QSignalSpy schedule_spy(&model, &LibraryModel::scheduleChanged);
        QVERIFY(model.archive({QStringLiteral("followed-today")}, true));
        QVERIFY(schedule_spy.size() >= 1);
        QVERIFY(today().isEmpty()); // and still heads the agenda
        QCOMPARE(model.agenda().first().toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Hoy"));
        for (const auto& entry : model.weeklySchedule()) {
            const auto map = entry.toMap();
            if (map.value(QStringLiteral("slug")).toString() == u"followed-today") {
                QVERIFY(!map.value(QStringLiteral("inLibrary")).toBool());
            }
        }

        // refreshSchedule() throttles rapid tab switches within 30s.
        QCOMPARE(server.count("/api/v1/schedule"), 1);
        model.refreshSchedule();
        QTest::qWait(50);
        QCOMPARE(server.count("/api/v1/schedule"), 1);
    }

    void spanishPluralsSingleEpisodeFilmAndFeaturedRemaining() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });

        const auto add_anime = [&](const QString& slug, const QString& title, int count,
                                   const QString& category) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.category = category;
            record.status = api::AnimeStatus::Finished;
            record.episodeCount = count;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            QList<api::Episode> episodes;
            for (int number = 1; number <= count; ++number) {
                api::Episode episode;
                episode.id = slug + QString::number(number);
                episode.number = number;
                episodes.append(episode);
            }
            QVERIFY(repo.syncEpisodes(slug, episodes, false));
        };

        add_anime(QStringLiteral("one-disk"), QStringLiteral("Saga One"), 12,
                  QStringLiteral("TV Anime"));
        add_anime(QStringLiteral("two-disk"), QStringLiteral("Saga Two"), 12,
                  QStringLiteral("TV Anime"));
        add_anime(QStringLiteral("film"), QStringLiteral("Saga Film"), 1,
                  QStringLiteral("Película"));

        QVERIFY(repo.setEpisodeFile(QStringLiteral("one-disk"), 1,
                                    cache.filePath(QStringLiteral("o1.mkv")), 10));
        QVERIFY(repo.setWatchState(QStringLiteral("one-disk"), 1, library::WatchState::Watching,
                                   60'000, 120'000)); // 60 s left -> "Queda 1 min"

        QVERIFY(repo.setEpisodeFile(QStringLiteral("two-disk"), 1,
                                    cache.filePath(QStringLiteral("t1.mkv")), 10));
        QVERIFY(repo.setEpisodeFile(QStringLiteral("two-disk"), 2,
                                    cache.filePath(QStringLiteral("t2.mkv")), 10));

        QVERIFY(repo.setEpisodeFile(QStringLiteral("film"), 1,
                                    cache.filePath(QStringLiteral("f1.mkv")), 10));
        QVERIFY(repo.setWatchState(QStringLiteral("film"), 1, library::WatchState::Watching,
                                   100'000, 3'700'000)); // 3600 s left -> "Queda 1 h"

        const auto group = repo.createFranchise(QStringLiteral("Saga"), QStringLiteral("one-disk"));
        QVERIFY(group);
        QVERIFY(repo.setFranchiseMember(*group, QStringLiteral("two-disk"), true));
        QVERIFY(repo.setFranchiseMember(*group, QStringLiteral("film"), true));

        LibraryModel model(service, downloads, api);
        model.setGrouped(false);
        model.openFranchise(*group);

        QHash<QString, QVariantMap> by_slug;
        for (const auto& item : model.franchise().value(QStringLiteral("works")).toList()) {
            const auto map = item.toMap();
            by_slug.insert(map.value(QStringLiteral("slug")).toString(), map);
        }
        const auto work = [&by_slug](const char* slug, const char* key) {
            return by_slug.value(QLatin1StringView(slug)).value(QLatin1StringView(key)).toString();
        };
        QCOMPARE(work("one-disk", "diskText"), QStringLiteral("1 episodio en disco · 0 KB"));
        QCOMPARE(work("two-disk", "diskText"), QStringLiteral("2 episodios en disco · 0 KB"));
        QCOMPARE(work("film", "diskText"), QStringLiteral("En disco · 0 KB"));
        QCOMPARE(work("one-disk", "line"), QStringLiteral("Continuar ep. 1"));
        QCOMPARE(work("one-disk", "actionText"), QStringLiteral("Continuar ep. 1"));
        QCOMPARE(work("two-disk", "actionText"), QStringLiteral("Ver ep. 1"));
        QCOMPARE(work("film", "line"), QStringLiteral("Continuar"));
        QCOMPARE(work("film", "actionText"), QStringLiteral("Continuar"));

        // What is left handles singular "queda 1 min" and exact "Queda 1 h" (no "0 min").
        // Film was touched most recently (and sorts first by title) so it leads, without "Ep. 1".
        QCOMPARE(model.featured().value(QStringLiteral("slug")).toString(), QStringLiteral("film"));
        QCOMPARE(model.featured().value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Queda 1 h"));

        // Finish film so one-disk deterministically leads featured with 60 s left -> "Queda 1 min".
        QVERIFY(repo.setWatchState(QStringLiteral("film"), 1, library::WatchState::Watched));
        LibraryModel model_min(service, downloads, api);
        QCOMPARE(model_min.featured().value(QStringLiteral("slug")).toString(),
                 QStringLiteral("one-disk"));
        QCOMPARE(model_min.featured().value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Ep. 1 de 12 · queda 1 min"));

        // Update one-disk to 30 s left -> "Queda menos de un minuto".
        QVERIFY(repo.setWatchState(QStringLiteral("one-disk"), 1, library::WatchState::Watching,
                                   90'000, 120'000));
        LibraryModel model_sec(service, downloads, api);
        QCOMPARE(model_sec.featured().value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Ep. 1 de 12 · queda menos de un minuto"));
    }

    // Warm-cache boot and online refresh never flash scheduleStale=true while the API answers 200;
    // a request that fails marks the cached schedule stale, and since when only without connection.
    void warmCacheScheduleNeverFlashesStaleOnlineAndMarksStaleOffline() {
        QFile fixture(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/schedule.json"));
        QVERIFY(fixture.open(QIODevice::ReadOnly));
        const QByteArray body = fixture.readAll();

        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;

        animehub::testing::HttpTestServer server;
        QVERIFY(server.listen());
        bool fail_schedule = false;
        bool no_connection = false;
        server.route("GET", "/api/v1/schedule", [&, body](const auto&) {
            if (fail_schedule) {
                return animehub::testing::HttpTestServer::Response{
                    .status = 503, .body = "{\"error\":\"down\"}", .drop = no_connection};
            }
            return animehub::testing::HttpTestServer::Response{
                .status = 200, .body = body, .headers = {{"Content-Type", "application/json"}}};
        });

        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads(
            downloads::DownloadManager::Services{api, aria, mega, pixeldrain, queue, repo},
            [] { return downloads::DownloadSettings{}; });

        // Nothing saved and the first load fails: it says so, and a retry is not throttled.
        fail_schedule = true;
        LibraryModel first_model(service, downloads, api);
        first_model.start();
        QVERIFY(!first_model.scheduleFailed());
        QTRY_VERIFY(first_model.scheduleFailed());
        QVERIFY(!first_model.scheduleLoaded());
        fail_schedule = false;
        first_model.refreshSchedule();
        QVERIFY(!first_model.scheduleFailed());
        QTRY_VERIFY(first_model.scheduleLoaded());
        QVERIFY(!first_model.scheduleFailed());
        QVERIFY(QDir(cache.path()).removeRecursively());
        QVERIFY(QDir().mkpath(cache.path()));
        const int before = server.count("/api/v1/schedule");

        // Prime disk cache with a clean first fetch.
        LibraryModel primer(service, downloads, api);
        primer.start();
        QTRY_VERIFY(primer.scheduleLoaded());
        QVERIFY(!primer.scheduleStale());
        QCOMPARE(server.count("/api/v1/schedule"), before + 1);

        // Cold model boot with warm disk cache while server is online: scheduleStale must NEVER
        // flip true on any scheduleChanged emission.
        LibraryModel online_model(service, downloads, api);
        bool saw_stale_online = false;
        connect(&online_model, &LibraryModel::scheduleChanged, &online_model, [&] {
            if (online_model.scheduleStale()) {
                saw_stale_online = true;
            }
        });
        online_model.start();
        QTRY_COMPARE(server.count("/api/v1/schedule"), before + 2);
        QTRY_VERIFY(online_model.scheduleLoaded());
        QVERIFY(!saw_stale_online);
        QVERIFY(!online_model.scheduleStale());
        // What its card there says, for the page of one of them; nothing of any other.
        const auto first = QJsonDocument::fromJson(body)
                               .object()
                               .value(QStringLiteral("data"))
                               .toArray()
                               .first()
                               .toObject()
                               .value(QStringLiteral("anime"))
                               .toObject();
        QCOMPARE(online_model.hint(first.value(QStringLiteral("slug")).toString()).title,
                 first.value(QStringLiteral("title")).toString());
        QCOMPARE(online_model.hint(QStringLiteral("none")).slug, QString());

        // A boot with warm disk cache and a server that fails: paints cached schedule, then marks
        // stale once the network request actually fails. There is connection, so no since when.
        fail_schedule = true;
        LibraryModel offline_model(service, downloads, api);
        QSignalSpy refreshing(&offline_model, &LibraryModel::scheduleRefreshingChanged);
        offline_model.start();
        QTRY_VERIFY(offline_model.scheduleLoaded());
        const auto numbers = [](const LibraryModel& model) {
            QHash<QString, QString> found;
            for (const auto& entry : model.weeklySchedule()) {
                const auto map = entry.toMap();
                found.insert(map.value(QStringLiteral("slug")).toString(),
                             map.value(QStringLiteral("episode")).toString());
            }
            return found;
        };
        QCOMPARE(numbers(offline_model), numbers(online_model));
        QTRY_COMPARE(server.count("/api/v1/schedule"), before + 3);
        QTRY_VERIFY(offline_model.scheduleStale());
        QCOMPARE(numbers(offline_model), numbers(online_model));
        QCOMPARE(offline_model.scheduleSince(), QString());
        QVERIFY(!offline_model.scheduleRefreshing());
        QCOMPARE(refreshing.size(), 2);

        // The connection lost after that says since when, and so does opening the app without it.
        QDateTime saved;
        testing::stampCache(cache.path(), saved);
        no_connection = true;
        offline_model.retrySchedule();
        QTRY_VERIFY(!offline_model.scheduleRefreshing());
        QVERIFY(offline_model.scheduleStale());
        QVERIFY2(testing::isRecentSince(offline_model.scheduleSince(), saved),
                 qPrintable(offline_model.scheduleSince()));
        LibraryModel alone_model(service, downloads, api);
        alone_model.start();
        QTRY_VERIFY(alone_model.scheduleStale());
        QVERIFY2(testing::isRecentSince(alone_model.scheduleSince(), saved),
                 qPrintable(alone_model.scheduleSince()));
        QCOMPARE(numbers(alone_model), numbers(online_model));
        // The server is back, but answers badly.
        no_connection = false;
        alone_model.retrySchedule();
        QTRY_VERIFY(!alone_model.scheduleRefreshing());
        QVERIFY(alone_model.scheduleStale());
        QCOMPARE(alone_model.scheduleSince(), QString());

        // "Reintentar" asks at once, however recent the last request.
        fail_schedule = false;
        const int asked = server.count("/api/v1/schedule");
        offline_model.refreshSchedule();
        QCOMPARE(server.count("/api/v1/schedule"), asked);
        offline_model.retrySchedule();
        QVERIFY(offline_model.scheduleRefreshing());
        QTRY_VERIFY(!offline_model.scheduleStale());
        QCOMPARE(offline_model.scheduleSince(), QString());
        QVERIFY(!offline_model.scheduleRefreshing());
    }

    void savedCopiesSayTheirAge() {
        const QDateTime now(QDate(2026, 12, 23), QTime(12, 0));
        const auto since = [&now](QDate day, QTime time) {
            return LibraryModel::since(QDateTime(day, time), now);
        };
        QCOMPARE(since(QDate(2026, 12, 23), QTime(10, 41)), QStringLiteral("las 10:41"));
        QCOMPARE(since(QDate(2026, 12, 23), QTime(1, 5)), QStringLiteral("la 01:05"));
        QCOMPARE(since(QDate(2026, 12, 22), QTime(23, 59)), QStringLiteral("ayer"));
        QCOMPARE(since(QDate(2026, 12, 20), QTime(12, 0)), QStringLiteral("hace 3 días"));
    }

#ifdef Q_OS_UNIX
    // The clock's zone changes with the app open, and the local day with it: the week follows.
    void theWeekFollowsTheTimeZone() {
        const auto zone = qgetenv("TZ");
        const auto restore = qScopeGuard([&zone] {
            zone.isNull() ? qunsetenv("TZ") : qputenv("TZ", zone);
            tzset();
        });
        qputenv("TZ", "UTC0");
        tzset();
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        HttpTestServer server;
        QVERIFY(server.listen());
        // Out one minute before this moment, in any zone.
        const auto basis = QDateTime::currentDateTimeUtc().addSecs(-60);
        const auto iso = basis.toString(Qt::ISODateWithMs);
        const QJsonObject anime{{QStringLiteral("id"), QStringLiteral("1")},
                                {QStringLiteral("slug"), QStringLiteral("late-show")},
                                {QStringLiteral("title"), QStringLiteral("Late Show")},
                                {QStringLiteral("status"), QStringLiteral("AIRING")},
                                {QStringLiteral("mature"), false}};
        const QJsonObject slot{{QStringLiteral("anime"), anime},
                               {QStringLiteral("latestEpisode"),
                                QJsonObject{{QStringLiteral("id"), QStringLiteral("e")},
                                            {QStringLiteral("number"), 3},
                                            {QStringLiteral("publishedAt"), iso}}},
                               {QStringLiteral("basisPublishedAt"), iso},
                               {QStringLiteral("isFinalEpisode"), false}};
        server.json("/api/v1/schedule",
                    QJsonDocument(QJsonObject{{QStringLiteral("data"), QJsonArray{slot}},
                                              {QStringLiteral("meta"),
                                               QJsonObject{{QStringLiteral("fetchedAt"), iso},
                                                           {QStringLiteral("nextRefreshAt"), iso},
                                                           {QStringLiteral("stale"), false}}}})
                        .toJson());
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        LibraryModel model(service, downloads, api);
        model.start();
        QTRY_COMPARE(model.weeklySchedule().size(), 1);
        // A zone whose local time is 12 hours away lands on the other half of the day.
        for (const char* tz : {"UTC0", "XXX-12", "XXX+11"}) {
            qputenv("TZ", tz);
            tzset();
            model.refreshSchedule();
            const auto local = QDateTime::currentDateTime();
            const auto aired = basis.toLocalTime();
            QCOMPARE(model.todayWeekday(), local.date().dayOfWeek() - 1);
            QCOMPARE(model.weekDates().size(), 7);
            for (int day = 0; day < 7; ++day) {
                QCOMPARE(model.weekDates().at(day),
                         local.date().addDays(day - model.todayWeekday()).day());
            }
            QVERIFY(std::abs(model.nowMinutes() -
                             (local.time().hour() * 60 + local.time().minute())) <= 1);
            const auto item = model.weeklySchedule().first().toMap();
            QCOMPARE(item.value(QStringLiteral("weekday")).toInt(), aired.date().dayOfWeek() - 1);
            QCOMPARE(item.value(QStringLiteral("time")).toString(),
                     aired.time().toString(QStringLiteral("HH:mm")));
        }
    }
#endif

    // The right-click menu of a work, wherever its card is: what it offers and what it does.
    void theMenuOfAWork() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        auto settings = [&cache] {
            downloads::DownloadSettings chosen;
            chosen.directory = cache.path();
            return chosen;
        };
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo}, settings);
        LibraryModel model(service, downloads, api);
        downloads.start(true);
        const auto slug = QStringLiteral("new-one");
        const auto value = [&](const char* key, double episode = -1) {
            return model.workState(slug, episode).value(QLatin1StringView(key));
        };

        // Not in the library: its card's episode can be downloaded.
        QVERIFY(!value("inLibrary").toBool());
        QVERIFY(value("missing").toList().isEmpty());
        QCOMPARE(value("episode").toDouble(), -1.0);
        QCOMPARE(value("episode", 3).toDouble(), 3.0);
        QCOMPARE(value("next").toDouble(), -1.0);
        QCOMPARE(value("link").toString(),
                 QStringLiteral("https://animehub.duardo.dev/anime/") + slug);

        QSignalSpy added(&model, &LibraryModel::addedToLibrary);
        model.addWork(slug, QStringLiteral("New One"),
                      QUrl(QStringLiteral("https://i.test/p.webp")));
        QCOMPARE(added.size(), 1);
        QTRY_VERIFY(value("inLibrary").toBool());
        QCOMPARE(repo.anime(slug)->value().title, QStringLiteral("New One"));
        model.addWork(slug, QStringLiteral("New One"), {});
        QCOMPARE(added.size(), 1);

        QVERIFY(repo.syncEpisodes(slug,
                                  {{.id = QStringLiteral("n1"), .number = 1},
                                   {.id = QStringLiteral("n2"), .number = 2},
                                   {.id = QStringLiteral("n3"), .number = 3}},
                                  false));
        service.announce(slug);
        QTRY_COMPARE(value("missing").toList(), (QVariantList{1.0, 2.0, 3.0}));
        QCOMPARE(value("next").toDouble(), 1.0);

        // Queued, it is no longer offered; on disk, neither.
        model.downloadWork(slug, QStringLiteral("New One"), {}, {2});
        QVERIFY(downloads.activeTaskFor(slug, 2));
        QCOMPARE(value("missing").toList(), (QVariantList{1.0, 3.0}));
        QCOMPARE(value("episode", 2).toDouble(), -1.0);
        QVERIFY(repo.setEpisodeFile(slug, 3, cache.filePath(QStringLiteral("3.mkv")), 10));
        QCOMPARE(value("episode", 3).toDouble(), -1.0);
        QCOMPARE(value("episode", 1).toDouble(), 1.0);

        // Archived: only back to the library.
        QVERIFY(model.archive({slug}, true));
        QVERIFY(value("archived").toBool());
        QVERIFY(!value("inLibrary").toBool());
        QCOMPARE(value("episode", 1).toDouble(), -1.0);
        QCOMPARE(value("next").toDouble(), -1.0);
        QVERIFY(value("missing").toList().isEmpty());

        // A download of a work that was not there brings it in, and only the download is told.
        QSignalSpy told(model.requests(), &DownloadRequests::told);
        model.downloadWork(QStringLiteral("other"), QStringLiteral("Other"), {}, {7});
        QCOMPARE(told.size(), 1);
        QCOMPARE(added.size(), 1);
        QTRY_VERIFY(model.workState(QStringLiteral("other"), -1)
                        .value(QStringLiteral("inLibrary"))
                        .toBool());
        QVERIFY(downloads.activeTaskFor(QStringLiteral("other"), 7));

        // Saved from its card, it is in the library and not followed, until it is asked for.
        const auto later = QStringLiteral("later");
        const auto kept = [&](const char* key) {
            return model.workState(later, -1).value(QLatin1StringView(key)).toBool();
        };
        model.addForLater(later, QStringLiteral("Later"), {});
        QCOMPARE(added.size(), 2);
        QTRY_VERIFY(kept("inLibrary") && kept("watchLater"));
        model.setWatchLater({later}, false);
        QTRY_VERIFY(kept("inLibrary") && !kept("watchLater"));
        downloads.shutdown([] {});
    }

    // Expanding/collapsing franchises emits granular rowsInserted/rowsRemoved + header
    // dataChanged(ExpandedRole) and NEVER modelReset, preserving ListView scroll and selection.
    void toggleExpandCollapseAllEmitGranularRowUpdatesWithoutReset() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });

        const auto add = [&](const QString& slug, const QString& title, int year) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.startYear = year;
            record.status = api::AnimeStatus::Finished;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
        };

        add(QStringLiteral("a1"), QStringLiteral("Alpha: Season 1"), 2020);
        add(QStringLiteral("a2"), QStringLiteral("Alpha: Season 2"), 2021);
        add(QStringLiteral("beta"), QStringLiteral("Beta Standalone"), 2022);
        add(QStringLiteral("g1"), QStringLiteral("Gamma: Part 1"), 2019);
        add(QStringLiteral("g2"), QStringLiteral("Gamma: Part 2"), 2020);

        auto alpha = repo.createFranchise(QStringLiteral("Alpha"));
        QVERIFY(alpha);
        QVERIFY(repo.setFranchiseMember(*alpha, QStringLiteral("a1"), true));
        QVERIFY(repo.setFranchiseMember(*alpha, QStringLiteral("a2"), true));

        auto gamma = repo.createFranchise(QStringLiteral("Gamma"));
        QVERIFY(gamma);
        QVERIFY(repo.setFranchiseMember(*gamma, QStringLiteral("g1"), true));
        QVERIFY(repo.setFranchiseMember(*gamma, QStringLiteral("g2"), true));

        LibraryModel model(service, downloads, api);
        QCOMPARE(model.rowCount(), 3); // Alpha, Beta Standalone, Gamma

        QSignalSpy reset_spy(&model, &QAbstractItemModel::modelReset);
        QSignalSpy inserted_spy(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed_spy(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy data_spy(&model, &QAbstractItemModel::dataChanged);

        const auto saw_expanded_change = [&data_spy](int row) {
            for (const auto& args : data_spy) {
                const auto top = args.at(0).toModelIndex().row();
                const auto bottom = args.at(1).toModelIndex().row();
                const auto roles = args.at(2).value<QList<int>>();
                if (top <= row && row <= bottom && roles.contains(LibraryModel::ExpandedRole)) {
                    return true;
                }
            }
            return false;
        };

        // 1) Expand Alpha: inserts rows 1..2 in one batch, updates Alpha header's ExpandedRole.
        model.toggleGroup(*alpha);
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(removed_spy.size(), 0);
        QCOMPARE(inserted_spy.size(), 1);
        QCOMPARE(inserted_spy.at(0).at(1).toInt(), 1);
        QCOMPARE(inserted_spy.at(0).at(2).toInt(), 2);
        QVERIFY(saw_expanded_change(0));
        QCOMPARE(model.rowCount(), 5);
        QVERIFY(model.data(model.index(0), LibraryModel::ExpandedRole).toBool());
        QCOMPARE(model.slugAt(1), QStringLiteral("a1"));
        QCOMPARE(model.slugAt(2), QStringLiteral("a2"));

        // 2) Collapse Alpha: removes rows 1..2 in one batch, updates Alpha header's ExpandedRole.
        inserted_spy.clear();
        removed_spy.clear();
        data_spy.clear();
        model.toggleGroup(*alpha);
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(inserted_spy.size(), 0);
        QCOMPARE(removed_spy.size(), 1);
        QCOMPARE(removed_spy.at(0).at(1).toInt(), 1);
        QCOMPARE(removed_spy.at(0).at(2).toInt(), 2);
        QVERIFY(saw_expanded_change(0));
        QCOMPARE(model.rowCount(), 3);
        QVERIFY(!model.data(model.index(0), LibraryModel::ExpandedRole).toBool());

        // 3) expandAll(): inserts both groups' children without resetting the model.
        inserted_spy.clear();
        removed_spy.clear();
        data_spy.clear();
        model.expandAll();
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(removed_spy.size(), 0);
        QCOMPARE(inserted_spy.size(), 2);
        QCOMPARE(model.rowCount(), 7);
        QVERIFY(saw_expanded_change(0));
        QVERIFY(saw_expanded_change(model.indexOfGroup(*gamma)));

        // 4) collapseAll(): removes both groups' children without resetting the model.
        inserted_spy.clear();
        removed_spy.clear();
        data_spy.clear();
        model.collapseAll();
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(inserted_spy.size(), 0);
        QCOMPARE(removed_spy.size(), 2);
        QCOMPARE(model.rowCount(), 3);
        QVERIFY(saw_expanded_change(0));
        QVERIFY(saw_expanded_change(model.indexOfGroup(*gamma)));
    }

    // CardModel::setCards() reconciles incrementally (insert/remove/move/role-scoped dataChanged)
    // without emitting modelReset so horizontal shelves keep their page offset.
    void cardModelSetCardsReconcilesIncrementally() {
        app::CardModel cards;
        QSignalSpy reset_spy(&cards, &QAbstractItemModel::modelReset);
        QSignalSpy inserted_spy(&cards, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed_spy(&cards, &QAbstractItemModel::rowsRemoved);
        QSignalSpy moved_spy(&cards, &QAbstractItemModel::rowsMoved);
        QSignalSpy data_spy(&cards, &QAbstractItemModel::dataChanged);
        QSignalSpy count_spy(&cards, &app::CardModel::countChanged);

        const auto make_card = [](const QString& slug, const QString& caption, double ep = 1.0) {
            return app::Card{.slug = slug, .title = slug, .caption = caption, .episode = ep};
        };

        cards.setCards({make_card(QStringLiteral("a"), QStringLiteral("Ep. 1")),
                        make_card(QStringLiteral("b"), QStringLiteral("Ep. 2")),
                        make_card(QStringLiteral("c"), QStringLiteral("Ep. 3"))});
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(inserted_spy.size(), 1);
        QCOMPARE(count_spy.size(), 1);
        QCOMPARE(cards.rowCount(), 3);

        // In-place field update emits only the changed role for the changed row.
        inserted_spy.clear();
        data_spy.clear();
        count_spy.clear();
        cards.setCards({make_card(QStringLiteral("a"), QStringLiteral("Ep. 1")),
                        make_card(QStringLiteral("b"), QStringLiteral("Ep. 4")),
                        make_card(QStringLiteral("c"), QStringLiteral("Ep. 3"))});
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(inserted_spy.size(), 0);
        QCOMPARE(removed_spy.size(), 0);
        QCOMPARE(count_spy.size(), 0);
        QCOMPARE(data_spy.size(), 1);
        QCOMPARE(data_spy.at(0).at(0).toModelIndex().row(), 1);
        QCOMPARE(data_spy.at(0).at(1).toModelIndex().row(), 1);
        QCOMPARE(data_spy.at(0).at(2).value<QList<int>>(), QList<int>{app::CardModel::CaptionRole});

        // Removing one card emits rowsRemoved without resetting the shelf.
        data_spy.clear();
        cards.setCards({make_card(QStringLiteral("a"), QStringLiteral("Ep. 1")),
                        make_card(QStringLiteral("c"), QStringLiteral("Ep. 3"))});
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(removed_spy.size(), 1);
        QCOMPARE(removed_spy.at(0).at(1).toInt(), 1);
        QCOMPARE(removed_spy.at(0).at(2).toInt(), 1);
        QCOMPARE(count_spy.size(), 1);
        QCOMPARE(data_spy.size(), 0);

        // Reordering emits rowsMoved without reset or countChanged.
        count_spy.clear();
        cards.setCards({make_card(QStringLiteral("c"), QStringLiteral("Ep. 3")),
                        make_card(QStringLiteral("a"), QStringLiteral("Ep. 1"))});
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(moved_spy.size(), 1);
        QCOMPARE(count_spy.size(), 0);
        QCOMPARE(cards.data(cards.index(0), app::CardModel::SlugRole).toString(),
                 QStringLiteral("c"));

        // Duplicate slugs distinguished by episode number also reconcile incrementally.
        cards.setCards({make_card(QStringLiteral("dup"), QStringLiteral("hace 1 h"), 1.0),
                        make_card(QStringLiteral("dup"), QStringLiteral("hace 2 h"), 2.0)});
        inserted_spy.clear();
        removed_spy.clear();
        data_spy.clear();
        cards.setCards({make_card(QStringLiteral("dup"), QStringLiteral("hace 1 h"), 1.0),
                        make_card(QStringLiteral("dup"), QStringLiteral("hace 3 h"), 2.0),
                        make_card(QStringLiteral("dup"), QStringLiteral("ahora"), 3.0)});
        QCOMPARE(reset_spy.size(), 0);
        QCOMPARE(removed_spy.size(), 0);
        QCOMPARE(inserted_spy.size(), 1);
        QCOMPARE(data_spy.size(), 1);
        QCOMPARE(data_spy.at(0).at(0).toModelIndex().row(), 1);
        QCOMPARE(cards.rowCount(), 3);
    }

    // A background refresh or a playback tick updates the work's row in place: no reset, no rows
    // moved, inserted or removed, so the selection and the list's scroll stay where they were.
    // By score: the best first and those without one last, by title when tied; a franchise goes
    // by its best work on the list, and its works keep their own order.
    void ordersByThePersonsScore() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        const auto add = [&](const QString& title, std::optional<int> score) {
            library::AnimeRecord record;
            record.slug = title.toLower();
            record.title = title;
            record.status = api::AnimeStatus::Finished;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(record.slug, true));
            QVERIFY(repo.setScore(record.slug, score));
        };
        add(QStringLiteral("Akira"), std::nullopt);
        add(QStringLiteral("Bocchi"), 7);
        add(QStringLiteral("Clannad"), 7);
        add(QStringLiteral("Saga 1"), 4);
        add(QStringLiteral("Saga 2"), 9);
        add(QStringLiteral("Zeta"), 10);
        const auto saga = repo.createFranchise(QStringLiteral("Saga"));
        QVERIFY(saga);
        QVERIFY(repo.setFranchiseMember(*saga, QStringLiteral("saga 1"), true));
        QVERIFY(repo.setFranchiseMember(*saga, QStringLiteral("saga 2"), true));

        LibraryModel model(service, downloads, api);
        const auto titles = [&model] {
            QStringList titles;
            for (int row = 0; row < model.rowCount(); ++row) {
                titles.append(model.data(model.index(row), LibraryModel::TitleRole).toString());
            }
            return titles.join(QStringLiteral(", "));
        };
        model.expandAll();
        QCOMPARE(titles(), QStringLiteral("Akira, Bocchi, Clannad, Saga, Saga 1, Saga 2, Zeta"));
        QSignalSpy changed(&model, &LibraryModel::orderChanged);
        QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
        model.setOrder(LibraryModel::Order::Score);
        const auto by_score = QStringLiteral("Zeta, Saga, Saga 1, Saga 2, Bocchi, Clannad, Akira");
        QCOMPARE(titles(), by_score);
        QCOMPARE(reset.size(), 1); // at once, not row by row
        model.setOrder(LibraryModel::Order::Score);
        QCOMPARE(changed.size(), 1);

        // A new score moves its row, and only that.
        QVERIFY(service.setScore(QStringLiteral("clannad"), 8));
        QTRY_COMPARE(titles(),
                     QStringLiteral("Zeta, Saga, Saga 1, Saga 2, Clannad, Bocchi, Akira"));
        QCOMPARE(reset.size(), 1);
        // Its best work out of the list, the franchise goes by the other.
        model.setSearch(QStringLiteral("a"));
        QVERIFY(service.remove(QStringLiteral("saga 2")));
        QTRY_COMPARE(titles(), QStringLiteral("Zeta, Clannad, Saga, Saga 1, Akira"));
        model.setSearch({});
        // A choice saved by another version.
        model.setOrder(static_cast<LibraryModel::Order>(7));
        QCOMPARE(model.order(), LibraryModel::Order::Title);
        QCOMPARE(titles(), QStringLiteral("Akira, Bocchi, Clannad, Saga, Saga 1, Zeta"));
    }

    // By any column of the list, each in its own direction and the other; what has nothing in it
    // stays at the end in both, and a franchise adds its works up.
    void everyColumnSortsBothWays() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        const auto add = [&](const QString& title, api::AnimeStatus status, int count, int watched,
                             int on_disk, qint64 added) {
            library::AnimeRecord record;
            record.slug = title.toLower();
            record.title = title;
            record.status = status;
            record.startYear = 2020;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(record.slug, true));
            QList<api::Episode> episodes;
            for (int number = 1; number <= count; ++number) {
                api::Episode episode;
                episode.id = record.slug + QString::number(number);
                episode.number = number;
                episodes.append(episode);
            }
            QVERIFY(repo.syncEpisodes(record.slug, episodes, false));
            if (watched > 0) {
                QVERIFY(repo.setWatchedThrough(record.slug, watched));
            }
            for (int number = 1; number <= on_disk; ++number) {
                QVERIFY(repo.setEpisodeFile(
                    record.slug, number,
                    cache.filePath(QStringLiteral("%1-%2.mkv").arg(record.slug).arg(number)),
                    1000));
            }
            QVERIFY(db->run(QStringLiteral("UPDATE anime SET added_at = ? WHERE slug = ?"),
                            {added, record.slug}));
        };
        using Status = api::AnimeStatus;
        add(QStringLiteral("Akira"), Status::Finished, 0, 0, 0, 3000);
        add(QStringLiteral("Bocchi"), Status::Upcoming, 10, 5, 2, 1000);
        add(QStringLiteral("Clannad"), Status::Finished, 4, 4, 0, 5000);
        add(QStringLiteral("Dororo"), Status::Unknown, 0, 0, 0, 3500); // nothing is known of it
        add(QStringLiteral("Saga 1"), Status::Finished, 2, 2, 2, 2000);
        add(QStringLiteral("Saga 2"), Status::Airing, 2, 1, 1, 4000);
        add(QStringLiteral("Zeta"), Status::Paused, 10, 1, 9, 6000);
        const auto saga = repo.createFranchise(QStringLiteral("Saga"));
        QVERIFY(saga);
        QVERIFY(repo.setFranchiseMember(*saga, QStringLiteral("saga 1"), true));
        QVERIFY(repo.setFranchiseMember(*saga, QStringLiteral("saga 2"), true));

        LibraryModel model(service, downloads, api);
        const auto titles = [&model] {
            QStringList titles;
            for (int row = 0; row < model.rowCount(); ++row) {
                titles.append(model.data(model.index(row), LibraryModel::TitleRole).toString());
            }
            return titles.join(QStringLiteral(", "));
        };
        using Order = LibraryModel::Order;
        struct Case {
            Order order;
            bool ascending;
            QString own;
            QString other;
        };
        const QList<Case> cases{
            {Order::Seen, false, QStringLiteral("Clannad, Saga, Bocchi, Zeta, Akira, Dororo"),
             QStringLiteral("Zeta, Bocchi, Saga, Clannad, Akira, Dororo")},
            {Order::Disk, false, QStringLiteral("Zeta, Saga, Bocchi, Akira, Clannad, Dororo"),
             QStringLiteral("Bocchi, Saga, Zeta, Akira, Clannad, Dororo")},
            {Order::Status, true, QStringLiteral("Saga, Zeta, Bocchi, Akira, Clannad, Dororo"),
             QStringLiteral("Akira, Clannad, Bocchi, Zeta, Saga, Dororo")},
            {Order::Added, false, QStringLiteral("Zeta, Clannad, Saga, Dororo, Akira, Bocchi"),
             QStringLiteral("Bocchi, Akira, Dororo, Saga, Clannad, Zeta")},
            {Order::Title, true, QStringLiteral("Akira, Bocchi, Clannad, Dororo, Saga, Zeta"),
             QStringLiteral("Zeta, Saga, Dororo, Clannad, Bocchi, Akira")}};
        for (const auto& [order, ascending, own, other] : cases) {
            model.sortBy(order);
            QCOMPARE(titles(), own);
            QCOMPARE(model.ascending(), ascending);
            model.sortBy(order);
            QCOMPARE(titles(), other);
            QCOMPARE(model.ascending(), !ascending);
        }
        // Another column begins in its own direction, and the works under a franchise go by year
        // whatever the list goes by.
        QVERIFY(model.reversed());
        model.sortBy(Order::Seen);
        QVERIFY(!model.reversed());
        model.expandAll();
        model.sortBy(Order::Seen);
        QCOMPARE(titles(),
                 QStringLiteral("Zeta, Bocchi, Saga, Saga 1, Saga 2, Clannad, Akira, Dororo"));
    }

    void backgroundChangesUpdateOneRowInPlace() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        HttpTestServer server;
        QVERIFY(server.listen());
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        const auto episodes_json = [](int count) {
            QJsonArray items;
            for (int number = 1; number <= count; ++number) {
                items.append(QJsonObject{{QStringLiteral("id"), QString::number(number)},
                                         {QStringLiteral("number"), number},
                                         {QStringLiteral("title"), QJsonValue::Null},
                                         {QStringLiteral("imageUrl"), QJsonValue::Null},
                                         {QStringLiteral("publishedAt"), QJsonValue::Null}});
            }
            return QJsonDocument(QJsonObject{{QStringLiteral("data"), items},
                                             {QStringLiteral("meta"),
                                              QJsonObject{{QStringLiteral("page"), 1},
                                                          {QStringLiteral("perPage"), 50},
                                                          {QStringLiteral("totalPages"), 1},
                                                          {QStringLiteral("totalRecords"), count},
                                                          {QStringLiteral("firstNumber"), 1},
                                                          {QStringLiteral("lastNumber"), count}}}})
                .toJson(QJsonDocument::Compact);
        };
        for (const auto& slug : {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug.toUpper();
            record.status = api::AnimeStatus::Airing;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
            QVERIFY(repo.syncEpisodes(slug, {{.id = QStringLiteral("1"), .number = 1}}, false));
        }
        server.json("/api/v1/anime/b",
                    R"({"data":{"id":"b","slug":"b","title":"B","synopsis":"","posterUrl":null,)"
                    R"("backdropUrl":null,"status":"AIRING","mature":false,"genres":[],)"
                    R"("sourceUrl":"https://animeav1.com/media/b",)"
                    R"("relations":[],"incomingRelations":[]}})");
        server.json("/api/v1/anime/b/episodes", episodes_json(2));
        LibraryModel model(service, downloads, api);
        QCOMPARE(model.rowCount(), 3);
        const int row = model.rowFor(QStringLiteral("b"));
        QVERIFY(row >= 0);
        const QPersistentModelIndex selected(model.index(row));
        const auto caption = model.data(selected, LibraryModel::CaptionRole);

        QSignalSpy reset_spy(&model, &QAbstractItemModel::modelReset);
        QSignalSpy moved_spy(&model, &QAbstractItemModel::rowsMoved);
        QSignalSpy inserted_spy(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed_spy(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy data_spy(&model, &QAbstractItemModel::dataChanged);
        const auto row_updated = [&] {
            for (const auto& args : data_spy) {
                const auto top = args.at(0).toModelIndex().row();
                const auto bottom = args.at(1).toModelIndex().row();
                if (top <= row && row <= bottom && !args.at(2).value<QList<int>>().isEmpty()) {
                    return true;
                }
            }
            return false;
        };
        const auto stayed = [&] {
            QCOMPARE(reset_spy.size(), 0);
            QCOMPARE(moved_spy.size(), 0);
            QCOMPARE(inserted_spy.size(), 0);
            QCOMPARE(removed_spy.size(), 0);
            QVERIFY(selected.isValid());
            QCOMPARE(selected.row(), row);
            QCOMPARE(model.slugAt(row), QStringLiteral("b"));
        };

        // The library's refresh finds a new episode.
        service.refresh(QStringLiteral("b"));
        QTRY_VERIFY_WITH_TIMEOUT(row_updated(), 3000);
        stayed();
        QVERIFY(model.data(selected, LibraryModel::CaptionRole) != caption);

        // The player saves the position every few seconds. (Its news known: they are said before
        // where one is.)
        data_spy.clear();
        QVERIFY(repo.clearNew(QStringLiteral("b")));
        QVERIFY(repo.setWatchState(QStringLiteral("b"), 1, library::WatchState::Watching, 60'000,
                                   1'440'000));
        service.announce(QStringLiteral("b"));
        QTRY_VERIFY_WITH_TIMEOUT(row_updated(), 3000);
        stayed();
        for (const auto& args : data_spy) {
            QCOMPARE(args.at(0).toModelIndex().row(), row); // that row alone
        }

        // A refresh that brings nothing new touches nothing.
        data_spy.clear();
        service.refresh(QStringLiteral("b"));
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(QStringLiteral("b")), 3000);
        QTest::qWait(100);
        stayed();
        QCOMPARE(data_spy.size(), 0);
    }

    // The first season ends. The second one's refresh brings it, and the first one's own finds
    // nothing new after: the list must show it from the former.
    void relatedWorkUpdatedByAnothersRefreshShowsInTheList() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        auto db = std::move(*opened);
        library::LibraryRepository repo(*db);
        downloads::DownloadRepository queue(*db);
        HttpTestServer server;
        QVERIFY(server.listen());
        QNetworkAccessManager network;
        QTemporaryDir cache;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/")),
                                     .cacheDirectory = cache.path()});
        library::LibraryService service(repo, api);
        downloads::Aria2 aria(network, QString(), QByteArray("test"));
        downloads::mega::Api mega(network);
        downloads::pixeldrain::Api pixeldrain(network);
        downloads::DownloadManager downloads({api, aria, mega, pixeldrain, queue, repo},
                                             [] { return downloads::DownloadSettings{}; });
        const auto one = QStringLiteral("season-1");
        const auto two = QStringLiteral("season-2");
        QSignalSpy failed(&service, &library::LibraryService::refreshFailed);
        const auto refresh = [&](const QString& slug) {
            service.refresh(slug);
            QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(slug), 3000);
            QCOMPARE(failed.size(), 0);
            QTest::qWait(60); // the list's own wait
        };
        const auto answers = [&server](const QString& title, const QString& status) {
            const auto summary = [&](const QString& slug, const QString& name) {
                return QJsonObject{
                    {QStringLiteral("id"), slug},
                    {QStringLiteral("slug"), slug},
                    {QStringLiteral("title"), name},
                    {QStringLiteral("synopsis"), QJsonValue::Null},
                    {QStringLiteral("posterUrl"),
                     QStringLiteral("https://cdn.example/%1-%2.webp").arg(slug, status)},
                    {QStringLiteral("backdropUrl"), QJsonValue::Null},
                    {QStringLiteral("status"), status},
                    {QStringLiteral("mature"), false}};
            };
            const auto first = summary(QStringLiteral("season-1"), title);
            const auto second = summary(QStringLiteral("season-2"), QStringLiteral("Season 2"));
            const auto serve = [&server](QJsonObject anime, const char* links,
                                         const QJsonObject& other) {
                const auto path =
                    "/api/v1/anime/" + anime.value(QStringLiteral("slug")).toString().toUtf8();
                anime.insert(QStringLiteral("sourceUrl"), QStringLiteral("https://animeav1.com/"));
                anime.insert(QStringLiteral("genres"), QJsonArray{});
                anime.insert(QStringLiteral("relations"), QJsonArray{});
                anime.insert(
                    QLatin1StringView(links),
                    QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("SEQUEL")},
                                           {QStringLiteral("position"), 0},
                                           {QStringLiteral("anime"), other}}});
                server.json(path, QJsonDocument(QJsonObject{{QStringLiteral("data"), anime}})
                                      .toJson(QJsonDocument::Compact));
                server.json(path + "/episodes",
                            R"({"data":[],"meta":{"page":1,"perPage":50,"totalPages":1,)"
                            R"("totalRecords":0}})");
            };
            serve(first, "relations", second);
            serve(second, "incomingRelations", first);
        };
        answers(QStringLiteral("Season 1"), QStringLiteral("AIRING"));
        for (const auto& slug : {one, two}) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug;
            QVERIFY(repo.saveSnapshot(record));
            QVERIFY(repo.setInLibrary(slug, true));
        }
        // Named by hand: a new title of its first work does not rename it, which would have the
        // whole list read again.
        const auto group = repo.createFranchise(QStringLiteral("Saga"), one);
        QVERIFY(group && repo.setFranchiseMember(*group, two, true));
        LibraryModel model(service, downloads, api);
        model.setGrouped(false);
        refresh(one);
        refresh(two);
        const auto airing = [&model] {
            return model.filterCounts().at(static_cast<int>(LibraryModel::Filter::Airing));
        };
        QCOMPARE(airing(), 2);

        answers(QStringLiteral("The First Season"), QStringLiteral("FINISHED"));
        refresh(two);
        refresh(one);
        const auto row = model.index(model.indexOf(one));
        QCOMPARE(row.data(LibraryModel::TitleRole).toString(), QStringLiteral("The First Season"));
        QCOMPARE(row.data(LibraryModel::PosterRole).toUrl(),
                 QUrl(QStringLiteral("https://cdn.example/season-1-FINISHED.webp")));
        QCOMPARE(airing(), 0);
    }

    // The Archivo with every filter of the library on, and "solo en disco": it opens whole, counts
    // the same wherever it is counted, and gives the library back as it was.
    void theArchiveOpensWholeAndGivesTheFilterBack() {
        LibraryFixture world;
        QVERIFY(world.add(QStringLiteral("seen"), QStringLiteral("Seen"), 2, 2));
        QVERIFY(world.add(QStringLiteral("new"), QStringLiteral("New"), 2));
        QVERIFY(world.add(QStringLiteral("kept"), QStringLiteral("Kept"), 2, 1));
        QVERIFY(world.add(QStringLiteral("gone"), QStringLiteral("Gone"), 2));
        for (const auto& slug : {QStringLiteral("kept"), QStringLiteral("new")}) {
            QVERIFY(!world.keep(slug, 2).isEmpty());
        }
        for (const auto& slug : {QStringLiteral("kept"), QStringLiteral("gone")}) {
            QVERIFY(world.repo->setArchived(slug, true));
        }
        LibraryModel model(*world.service, *world.manager, *world.api);
        for (int filter = 0; filter <= static_cast<int>(LibraryModel::Filter::WatchLater);
             ++filter) {
            for (const bool on_disk : {false, true}) {
                model.setFilter(static_cast<LibraryModel::Filter>(filter));
                model.setOnDiskOnly(on_disk);
                const auto library = model.filterCounts();
                QCOMPARE(model.filteredCount(), library.at(filter));
                QCOMPARE(model.shownCount(), library.at(filter));

                model.setArchivedOnly(true);
                QCOMPARE(model.shownCount(), 2);
                QCOMPARE(model.filteredCount(), 2);
                QCOMPARE(model.archivedCount(), 2);
                // What the menu says each filter of the library would show.
                QCOMPARE(model.filterCounts(), library);
                model.setOnDiskOnly(true);
                QCOMPARE(model.shownCount(), 1);
                QCOMPARE(model.filteredCount(), 1);
                QCOMPARE(model.total(), 2); // there is more than it shows

                model.setArchivedOnly(false);
                QCOMPARE(static_cast<int>(model.filter()), filter);
                QCOMPARE(model.onDiskOnly(), on_disk);
                QCOMPARE(model.shownCount(), library.at(filter));
            }
        }
    }

    // A number in a title goes by what it is worth, in the list, under a franchise and among what
    // may join one.
    void titlesGoByTheirNumbers() {
        LibraryFixture world;
        for (const auto& title :
             {QStringLiteral("Aria 10"), QStringLiteral("Aria 2"), QStringLiteral("Aria 11"),
              QStringLiteral("Ñandú"), QStringLiteral("Oca"), QStringLiteral("Nube"),
              QStringLiteral("Saga 12"), QStringLiteral("Saga 3")}) {
            QVERIFY(world.add(title.toLower(), title));
        }
        const auto saga =
            world.repo->createFranchise(QStringLiteral("Saga"), QStringLiteral("saga 12"));
        QVERIFY(saga);
        QVERIFY(world.repo->setFranchiseMember(*saga, QStringLiteral("saga 3"), true));
        LibraryModel model(*world.service, *world.manager, *world.api);
        model.expandAll();
        QStringList titles;
        for (int row = 0; row < model.rowCount(); ++row) {
            titles.append(model.index(row).data(LibraryModel::TitleRole).toString());
        }
        QCOMPARE(titles.join(u','),
                 QStringLiteral("Aria 2,Aria 10,Aria 11,Nube,Ñandú,Oca,Saga,Saga 3,Saga 12"));
        QStringList choices;
        for (const auto& choice : model.memberChoices(*saga)) {
            choices.append(choice.toMap().value(QStringLiteral("title")).toString());
        }
        QCOMPARE(choices.join(u','), QStringLiteral("Aria 2,Aria 10,Aria 11,Nube,Ñandú,Oca"));
    }

    // Every way of downloading from a card or from several: held when it is for later, with the
    // queue as it was.
    void whatIsDownloadedForLaterIsHeld_data() {
        using Act = std::function<void(LibraryModel&)>;
        QTest::addColumn<Act>("act");
        QTest::addColumn<int>("held");
        const auto run = QStringLiteral("run");
        QTest::newRow("the menu of a card")
            << Act([=](LibraryModel& model) { model.downloadWork(run, run, {}, {2, 3}); }) << 2;
        QTest::newRow("a card") << Act([=](LibraryModel& model) { model.downloadPendingOf(run); })
                                << 2;
        QTest::newRow("all that is left")
            << Act([](LibraryModel& model) { model.downloadPending(); }) << 3;
        QTest::newRow("several") << Act([=](LibraryModel& model) {
            model.downloadWorks({run, QStringLiteral("one")}, false);
        }) << 3;
    }
    void whatIsDownloadedForLaterIsHeld() {
        QFETCH(std::function<void(LibraryModel&)>, act);
        QFETCH(int, held);
        LibraryFixture world;
        QVERIFY(world.add(QStringLiteral("run"), QStringLiteral("Run"), 3, 1));
        QVERIFY(world.add(QStringLiteral("one"), QStringLiteral("One"), 2, 1));
        QVERIFY(world.add(QStringLiteral("before"), QStringLiteral("Before"), 1));
        QVERIFY(world.manager->enqueue(QStringLiteral("before"), 1, QStringLiteral("Before"),
                                       downloads::TaskOrigin::Manual));
        world.starts = false;
        LibraryModel model(*world.service, *world.manager, *world.api);
        QSignalSpy told(model.requests(), &DownloadRequests::told);
        act(model);
        QCOMPARE(told.size(), 1);
        QVERIFY(!told.first().at(3).toBool());
        QCOMPARE(world.manager->heldCount(), held);
        QVERIFY(world.manager->queueRunning());
        QCOMPARE(world.manager->activeTaskFor(QStringLiteral("before"), 1)->state,
                 downloads::TaskState::Queued);
    }

    // What the bar of the chosen ones says is what it asks for: with the ones left for later, and
    // with the watched ones.
    void theChosenOnesDownloadWhatTheirBarSays_data() {
        QTest::addColumn<QList<double>>("held");
        QTest::addColumn<bool>("later"); // what is asked for is left for later
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("whole");
        using Held = QList<double>;
        const auto left = QStringLiteral("Añadir restantes a descargas (%1)");
        QTest::newRow("nothing held")
            << Held{} << true << left.arg(2)
            << QStringLiteral("Añadir también los vistos a descargas (4)");
        QTest::newRow("one held") << Held{3} << true << QStringLiteral("Añadir ep. 4 a descargas")
                                  << QStringLiteral("Añadir también los vistos a descargas (3)");
        QTest::newRow("all of them held")
            << Held{3, 4} << true << QStringLiteral("Descargar restantes (2)")
            << QStringLiteral("Añadir vistos a descargas (2)");
        QTest::newRow("the watched ones too")
            << Held{1, 2, 3, 4} << true << QStringLiteral("Descargar restantes (2)")
            << QStringLiteral("Descargar también los vistos (4)");
        QTest::newRow("the watched ones alone") << Held{1, 2} << true << left.arg(2) << QString();
        QTest::newRow("the watched ones alone, and nothing for later")
            << Held{1, 2} << false << QStringLiteral("Descargar restantes (2)")
            << QStringLiteral("Descargar también los vistos (4)");
        QTest::newRow("to start at once")
            << Held{3} << false << QStringLiteral("Descargar restantes (2)")
            << QStringLiteral("Descargar también los vistos (4)");
    }
    void theChosenOnesDownloadWhatTheirBarSays() {
        QFETCH(QList<double>, held);
        QFETCH(bool, later);
        QFETCH(QString, text);
        QFETCH(QString, whole);
        const auto run = QStringLiteral("run");
        for (const bool watched_too : {false, true}) {
            LibraryFixture world;
            QVERIFY(world.add(run, QStringLiteral("Run"), 4, 2));
            world.manager->setQueueRunning(false);
            world.starts = false;
            if (!held.isEmpty()) {
                QVERIFY(world.manager->enqueueMany(run, held, QStringLiteral("Run"),
                                                   downloads::TaskOrigin::Manual));
            }
            world.starts = !later;
            LibraryModel model(*world.service, *world.manager, *world.api);
            const auto facts = model.selection({run});
            QCOMPARE(facts.value(QStringLiteral("downloadText")).toString(), text);
            QCOMPARE(facts.value(QStringLiteral("wholeText")).toString(), whole);

            const auto said = watched_too ? whole : text;
            if (said.isEmpty()) {
                continue; // it is not offered
            }
            const bool adds = said.startsWith(QStringLiteral("Añadir"));
            static const QRegularExpression figure(QStringLiteral("\\((\\d+)\\)$"));
            const auto count = figure.match(said).captured(1);
            const auto before = world.manager->heldCount();
            const auto line = [&world] {
                return std::ranges::count_if(world.manager->tasks(), &downloads::Task::inQueue);
            };
            model.downloadWorks({run}, watched_too);
            const auto done = adds ? world.manager->heldCount() - before : line();
            QCOMPARE(done, count.isEmpty() ? 1 : count.toInt());
            QCOMPARE(adds ? line() : 0, 0);
        }
    }

    // Everything it lacks is watched: that is what the bar says, with no "also" behind it.
    void theChosenOnesAllWatchedSayIt() {
        const auto run = QStringLiteral("run");
        LibraryFixture world;
        QVERIFY(world.add(run, QStringLiteral("Run"), 3, 3));
        world.manager->setQueueRunning(false);
        LibraryModel model(*world.service, *world.manager, *world.api);
        const auto said = [&](const char* key) {
            return model.selection({run}).value(QLatin1StringView(key)).toString();
        };
        QCOMPARE(said("wholeText"), QStringLiteral("Descargar vistos (3)"));
        world.starts = false;
        QVERIFY(world.manager->enqueueMany(run, {1, 2, 3}, QStringLiteral("Run"),
                                           downloads::TaskOrigin::Manual));
        emit world.manager->addingChanged();
        QTRY_COMPARE(said("downloadText"), QStringLiteral("Descargar vistos (3)"));
        QCOMPARE(said("wholeText"), QString());
    }

    // The button of a franchise does what it says with the episode it goes on with, however its
    // download is; the queue does not move, nor anything else of the work.
    void theNextOfAFranchiseIsBroughtAsItsButtonSays_data() {
        QTest::addColumn<QString>("state");
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("then");
        const auto row = [](const char* state, const char* action, const char* text,
                            const char* then) {
            QTest::newRow(state) << QString::fromLatin1(state) << QString::fromLatin1(action)
                                 << QString::fromUtf8(text) << QString::fromLatin1(then);
        };
        row("nothing", "download", "Añadir ep. 1 a descargas", "held");
        row("held", "start", "Descargar ep. 1", "queued");
        row("paused", "resume", "Reanudar ep. 1", "queued");
        row("failed", "retry", "Reintentar ep. 1", "queued");
    }
    void theNextOfAFranchiseIsBroughtAsItsButtonSays() {
        QFETCH(QString, state);
        QFETCH(QString, action);
        QFETCH(QString, text);
        QFETCH(QString, then);
        const auto run = QStringLiteral("run");
        LibraryFixture world;
        QVERIFY(world.add(run, QStringLiteral("Run"), 3));
        QVERIFY(world.add(QStringLiteral("two"), QStringLiteral("Run 2"), 2));
        world.manager->setQueueRunning(false);
        const auto task = [&] { return world.manager->activeTaskFor(run, 1); };
        if (state != u"nothing") {
            auto stored = world.queue->create(run, 1, QStringLiteral("Run"), api::Audio::Sub,
                                              downloads::TaskOrigin::Manual, world.downloads);
            QVERIFY(stored);
            stored->state =
                state == u"failed" ? downloads::TaskState::Failed : downloads::TaskState::Paused;
            stored->held = state == u"held";
            QVERIFY(world.queue->save(*stored));
        }
        world.manager->start(true);
        world.starts = false;
        LibraryModel model(*world.service, *world.manager, *world.api);
        QVERIFY(model.createFranchise(QStringLiteral("Runs"), {run, QStringLiteral("two")}));
        QCOMPARE(model.franchise().value(QStringLiteral("nextAction")).toString(), action);
        QCOMPARE(model.franchise().value(QStringLiteral("nextText")).toString(), text);
        model.bring((*world.repo->entry(run)).value());
        QVERIFY(task());
        QCOMPARE(task()->held, then == u"held");
        QCOMPARE(task()->state == downloads::TaskState::Queued, then == u"queued");
        QCOMPARE(world.manager->tasks().size(), 1);
        QVERIFY(!world.manager->queueRunning());
    }

    // The button of a card asks for all it says, wherever the card is.
    void aCardDownloadsWhatItsButtonSays() {
        const auto run = QStringLiteral("run");
        LibraryFixture world;
        QVERIFY(world.add(run, QStringLiteral("Run"), 4, 1));
        world.manager->setQueueRunning(false);
        LibraryModel model(*world.service, *world.manager, *world.api);
        const auto text = [&] {
            for (int row = 0; row < model.rowCount(); ++row) {
                if (model.index(row).data(LibraryModel::SlugRole).toString() == run) {
                    return model.index(row).data(LibraryModel::ActionTextRole).toString();
                }
            }
            return QString();
        };
        QCOMPARE(text(), QStringLiteral("Descargar restantes (3)"));
        model.act(run);
        QCOMPARE(world.manager->tasks().size(), 3);
    }

    // The card and its menu ask for the same, with the ones left for later and without them.
    void aCardAndItsMenuSayTheSame_data() {
        QTest::addColumn<QList<double>>("held");
        QTest::addColumn<bool>("later");
        QTest::addColumn<bool>("follows");
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("line");
        QTest::addColumn<QList<double>>("starts");
        using Some = QList<double>;
        const auto missing = QStringLiteral("Para descargar · Ep. 2 a 4");
        QTest::newRow("one of them")
            << Some{2} << false << true << QStringLiteral("Descargar restantes (3)") << missing
            << Some{2, 3, 4};
        QTest::newRow("a watched one")
            << Some{1} << false << true << QStringLiteral("Descargar restantes (3)") << missing
            << Some{2, 3, 4};
        QTest::newRow("one of them, and the rest for later")
            << Some{2} << true << true << QStringLiteral("Añadir restantes a descargas (2)")
            << QStringLiteral("Para descargar · Ep. 3 a 4") << Some{};
        QTest::newRow("all of them")
            << Some{2, 3, 4} << true << true << QStringLiteral("Descargar restantes (3)")
            << QStringLiteral("En Descargas · Ep. 2 a 4") << Some{2, 3, 4};
        QTest::newRow("of one that is not followed")
            << Some{2} << false << false << QStringLiteral("Descargar restantes (3)")
            << QStringLiteral("En Descargas · Ep. 2") << Some{2, 3, 4};
    }
    void aCardAndItsMenuSayTheSame() {
        QFETCH(QList<double>, held);
        QFETCH(bool, later);
        QFETCH(bool, follows);
        QFETCH(QString, text);
        QFETCH(QString, line);
        QFETCH(QList<double>, starts);
        const auto run = QStringLiteral("run");
        LibraryFixture world;
        QVERIFY(world.add(run, QStringLiteral("Run"), 4, 1));
        world.manager->setQueueRunning(false);
        world.starts = false;
        QVERIFY(world.manager->enqueueMany(run, held, QStringLiteral("Run"),
                                           downloads::TaskOrigin::Manual));
        world.starts = !later;
        QVERIFY(world.repo->setWatchLater(run, !follows));
        LibraryModel model(*world.service, *world.manager, *world.api);
        const auto card = model.index(0);
        QCOMPARE(card.data(LibraryModel::SlugRole).toString(), run);
        QCOMPARE(card.data(LibraryModel::ActionTextRole).toString(), text);
        QCOMPARE(model.workState(run, -1).value(QStringLiteral("downloadText")).toString(), text);
        QCOMPARE(card.data(LibraryModel::LineRole).toString(), line);
        model.act(run);
        QList<double> queued;
        for (const auto& task : world.manager->tasks()) {
            if (task.inQueue()) {
                queued.append(task.number);
            }
        }
        std::ranges::sort(queued);
        QCOMPARE(queued, starts);
    }

    // The menu of a card says what it added and whether it waits.
    void aCardSaysWhatWaits() {
        const auto run = QStringLiteral("run");
        LibraryFixture world;
        QVERIFY(world.add(run, QStringLiteral("Run"), 3));
        LibraryModel model(*world.service, *world.manager, *world.api);
        QSignalSpy told(model.requests(), &DownloadRequests::told);
        const auto asked = [&](const QList<double>& numbers) {
            told.clear();
            model.downloadWork(run, run, {}, numbers);
            return told.size() == 1 ? told.first().first().toString() : QString();
        };
        QCOMPARE(asked({1}), QStringLiteral("Episodio 1 de Run en cola"));
        world.starts = false;
        emit world.manager->addingChanged();
        QCOMPARE(asked({2, 3}), QStringLiteral("2 episodios de Run en Descargas, para más tarde"));
        // One of before that waits from now on is told as well.
        world.manager->pause(world.manager->activeTaskFor(run, 1)->id);
        QCOMPARE(asked({1, 2}),
                 QStringLiteral("Episodio 1 de Run en Descargas, para más tarde. 1 ya estaba"));
        QCOMPARE(world.manager->heldCount(), 3);
        // Out of the library, asking for what is there already does not bring it back.
        QVERIFY(world.service->remove(run));
        model.readAgain();
        QCOMPARE(asked({2}), QStringLiteral("Episodio 2 de Run en cola"));
        QVERIFY(!(*world.repo->anime(run))->inLibrary);
    }

    // Out of its franchise and back leaves every table as it was, whether it was there by hand or
    // by its relations, and in no other franchise it joined meanwhile.
    void leavingAFranchiseCanBeUndone() {
        LibraryFixture world;
        for (const auto& slug : {QStringLiteral("one"), QStringLiteral("two")}) {
            QVERIFY(world.add(slug, slug.toUpper(), 3, 1));
        }
        const auto saga =
            world.repo->createFranchise(QStringLiteral("Saga"), QStringLiteral("one"));
        const auto other = world.repo->createFranchise(QStringLiteral("Other"));
        QVERIFY(saga && other);
        QVERIFY(world.repo->setFranchiseMember(*saga, QStringLiteral("two"), true));
        const auto everything = [&world] { return testing::everythingIn(*world.db); };
        LibraryModel model(*world.service, *world.manager, *world.api);
        QSignalSpy undoable(&model, &LibraryModel::undoable);
        for (const int by_hand : {1, 0}) {
            QVERIFY(world.db->run(QStringLiteral("UPDATE franchise_member SET manual = ? "
                                                 "WHERE franchise_id = ? AND slug = 'two'"),
                                  {by_hand, *saga}));
            const auto before = everything();
            QVERIFY(before.size() > 5);
            QVERIFY(model.setFranchiseMember(*saga, QStringLiteral("two"), false));
            QCOMPARE(undoable.takeFirst().first().toString(),
                     QStringLiteral("Quitado de la franquicia"));
            QVERIFY(before != everything());
            QCOMPARE(model.franchiseStep(QStringLiteral("two")), QVariantMap());
            model.undo();
            COMPARE_LIBRARY(everything(), before);
            QCOMPARE(model.workState(QStringLiteral("two"), -1)
                         .value(QStringLiteral("franchise"))
                         .toLongLong(),
                     *saga);
        }
        // Joining says nothing: there is no way back to offer.
        QVERIFY(model.setFranchiseMember(*saga, QStringLiteral("two"), true));
        QCOMPARE(undoable.size(), 0);

        QVERIFY(model.setFranchiseMember(*saga, QStringLiteral("two"), false));
        QVERIFY(world.repo->setFranchiseMember(*other, QStringLiteral("two"), true));
        model.undo();
        const auto groups = world.repo->franchises();
        QVERIFY(groups);
        for (const auto& group : *groups) {
            QCOMPARE(group.members.contains(QStringLiteral("two")), group.id == *saga);
        }

        // Out of the library since, and with it of every franchise.
        QVERIFY(model.setFranchiseMember(*saga, QStringLiteral("two"), false));
        QVERIFY(world.service->remove(QStringLiteral("two")));
        const auto without = everything();
        model.undo();
        COMPARE_LIBRARY(everything(), without);
    }

    // What comes in from a card goes out again, also with its downloads. In a franchise nothing
    // takes it back, and nor what was done before it.
    void whatIsAddedIsTheLastChange() {
        const auto card = QStringLiteral("card");
        const auto other = QStringLiteral("other");
        LibraryFixture world;
        QVERIFY(world.add(QStringLiteral("one"), QStringLiteral("One"), 3));
        QVERIFY(world.add(QStringLiteral("two"), QStringLiteral("Two"), 1));
        LibraryModel model(*world.service, *world.manager, *world.api);
        QStringList said; // what Ctrl+Z would take back, after each change
        connect(&model, &LibraryModel::undoable, this,
                [&said](const auto& text) { said = {text}; });
        connect(&model, &LibraryModel::quietlyUndoable, this,
                [&said](const auto& text) { said = {text}; });
        connect(&model, &LibraryModel::doneForGood, this, [&said] { said.clear(); });
        connect(model.requests(), &DownloadRequests::told, this,
                [&said](const auto&, const auto&, const QString& change) {
                    if (!change.isEmpty()) {
                        said = {change};
                    }
                });
        const auto inside = [&world](const QString& slug) {
            const auto work = world.repo->anime(slug);
            return work && *work && (*work)->inLibrary;
        };
        const QSignalSpy joined(&model, &LibraryModel::addedToLibrary);
        for (const bool later : {true, false}) { // the first one leaves nothing for the second
            if (later) {
                model.addForLater(card, card, {});
            } else {
                model.addWork(card, card, {});
            }
            QCOMPARE(said, QStringList(later ? QStringLiteral("Añadido a Ver más tarde")
                                             : QStringLiteral("Añadido a la biblioteca")));
            QCOMPARE(joined.last().at(1).toString(), said.first());
            QVERIFY(inside(card));
            QCOMPARE((*world.repo->anime(card))->watchLater, later);
            model.undo();
            QVERIFY(!inside(card));
        }
        auto star = [&model, &said, favorite = false]() mutable {
            model.setFavorite({QStringLiteral("one")}, favorite = !favorite);
            model.readAgain();
            return !said.isEmpty();
        };
        QVERIFY(star());
        model.downloadWork(other, other, {}, {1});
        QVERIFY(inside(other));
        QCOMPARE(said, QStringList(QStringLiteral("Episodio 1 de other en cola")));
        model.requests()->undo();
        QVERIFY(!inside(other) && !world.manager->activeTaskFor(other, 1));
        const auto kept = QStringLiteral("kept");
        model.addForLater(kept, kept, {});
        model.downloadWork(kept, kept, {}, {1}); // it starts here
        QVERIFY(!(*world.repo->anime(kept))->watchLater);
        QCOMPARE(said, QStringList(QStringLiteral("Episodio 1 de kept en cola")));
        model.requests()->undo();
        QVERIFY((*world.repo->anime(kept))->watchLater);
        // One that is asked for since is not taken from under its download.
        const auto asked = QStringLiteral("asked");
        model.addWork(asked, asked, {});
        QVERIFY(world.manager->enqueue(asked, 1, asked, downloads::TaskOrigin::Manual));
        const QSignalSpy declined(&model, &LibraryModel::undoDeclined);
        model.undo();
        QCOMPARE(declined.size(), 1);
        QVERIFY(inside(asked));
        // Nor from under another one, when the one that brought it in is taken back.
        const auto begun = QStringLiteral("begun");
        model.downloadWork(begun, begun, {}, {1});
        QVERIFY(world.manager->enqueue(begun, 2, begun, downloads::TaskOrigin::Automatic));
        model.requests()->undo();
        QVERIFY(!world.manager->activeTaskFor(begun, 1) && world.manager->activeTaskFor(begun, 2));
        QVERIFY(inside(begun));
        QVERIFY(star());
        model.downloadWorks({QStringLiteral("one")});
        QCOMPARE(said, QStringList(QStringLiteral("3 episodios de One en cola")));
        QVERIFY(star());
        const auto starred = said;
        model.downloadWorks({QStringLiteral("one")}); // there already
        QCOMPARE(said, starred);
        QVERIFY(model.createFranchise(QStringLiteral("Saga"), {QStringLiteral("one")}));
        QCOMPARE(said, QStringList());
        QVERIFY(star());
        QVERIFY(model.setFranchiseMember(model.franchise().value(QStringLiteral("id")).toLongLong(),
                                         QStringLiteral("two"), true));
        QCOMPARE(said, QStringList());
    }

    // Whatever Deshacer takes back, of one or of several at once, the library is left as it was,
    // table by table, with what came with the change gone too.
    void undoLeavesTheLibraryAsItWas_data() {
        using Act = std::function<void(LibraryModel&)>;
        QTest::addColumn<Act>("act");
        QTest::addColumn<QStringList>("brought"); // into the library, or into a franchise
        const auto later = [](const QStringList& slugs, bool value) {
            return Act([=](LibraryModel& model) { model.setWatchLater(slugs, value); });
        };
        const auto favorite = [](const QStringList& slugs, bool value) {
            return Act([=](LibraryModel& model) { model.setFavorite(slugs, value); });
        };
        const auto archive = [](const QStringList& slugs, bool value) {
            return Act([=](LibraryModel& model) { QVERIFY(model.archive(slugs, value)); });
        };
        const auto saga = QStringLiteral("saga-1");
        const auto side = QStringLiteral("side-1");
        const auto one = QStringLiteral("duo-1");
        const auto two = QStringLiteral("duo-2");
        const auto solo = QStringLiteral("solo");
        const auto old = QStringLiteral("old");
        const QStringList rest{QStringLiteral("saga-2"), QStringLiteral("saga-3")};
        QTest::newRow("out of later") << later({saga}, false) << rest;
        QTest::newRow("out of later, beside a followed one")
            << later({two}, false) << QStringList{};
        QTest::newRow("out of later, several") << later({saga, side, two}, false) << rest;
        QTest::newRow("to later") << later({one}, true) << QStringList{};
        QTest::newRow("to later, several") << later({one, solo, saga}, true) << QStringList{};
        QTest::newRow("favourite") << favorite({saga}, true) << QStringList{};
        QTest::newRow("favourites") << favorite({saga, one, solo}, true) << QStringList{};
        QTest::newRow("no favourite") << favorite({solo}, false) << QStringList{};
        QTest::newRow("to the archive") << archive({one}, true) << QStringList{};
        QTest::newRow("to the archive, several")
            << archive({saga, one, solo}, true) << QStringList{};
        QTest::newRow("out of the archive") << archive({old}, false) << QStringList{};
    }
    void undoLeavesTheLibraryAsItWas() {
        QFETCH(std::function<void(LibraryModel&)>, act);
        QFETCH(QStringList, brought);
        RelatedLibrary library;
        library.open();
        QSignalSpy offers(library.model.get(), &LibraryModel::undoable);
        const auto before = library.everything();
        QStringList changed;
        {
            QSignalSpy said(library.world->service.get(), &library::LibraryService::animeChanged);
            act(*library.model);
            for (const auto& change : said) {
                changed.append(change.first().toString());
            }
            changed.removeDuplicates();
        }
        library.settle();
        QCOMPARE(offers.size(), 1);
        QVERIFY(library.everything() != before);
        for (const auto& slug : brought) {
            QVERIFY2(library.of(slug).inLibrary, qPrintable(slug));
        }
        // The last one first: each goes back to what it found.
        QStringList taken;
        connect(library.world->service.get(), &library::LibraryService::animeChanged, this,
                [&](const QString& slug) {
                    if (changed.contains(slug) && !taken.contains(slug)) {
                        taken.prepend(slug);
                    }
                });
        QSignalSpy told(library.world->service.get(), &library::LibraryService::animeChanged);
        library.model->undo();
        QCOMPARE(taken, changed);
        for (const auto& slug : brought) { // out again
            QVERIFY2(told.contains(QVariantList{slug}), qPrintable(slug));
        }
        library.settle();
        COMPARE_LIBRARY(library.everything(), before);
        // And the list says so.
        library.model->readAgain();
        QCOMPARE(library.model->total(), 5);
        QCOMPARE(library.model->archivedCount(), 1);
        library.model->undo(); // once
        library.settle();
        COMPARE_LIBRARY(library.everything(), before);
    }

    // Taken back after something else, that stays and the rest is as it was.
    void undoLeavesWhatCameAfter() {
        const auto saga = QStringLiteral("saga-1");
        const auto side = QStringLiteral("side-1");
        const auto sequel = QStringLiteral("saga-2");
        const auto solo = QStringLiteral("solo");
        RelatedLibrary library;
        library.open();
        auto& model = *library.model;
        auto& service = *library.world->service;
        auto& repo = *library.world->repo;
        QSignalSpy said(&model, &LibraryModel::message);
        const auto before = library.everything();

        // A favourite or a note is no way of starting it: it waits again, with them.
        model.setWatchLater({saga}, false);
        library.settle();
        QVERIFY(service.setFlag(saga, library::Flag::Favorite, true));
        QVERIFY(service.setNote(saga, QStringLiteral("Otra.")));
        model.undo();
        QVERIFY(library.of(saga).watchLater && library.of(saga).favorite);
        QCOMPARE(library.of(saga).note, QStringLiteral("Otra."));
        QVERIFY(!library.of(sequel).inLibrary);
        QVERIFY(service.setFlag(saga, library::Flag::Favorite, false));
        QVERIFY(service.setNote(saga, QStringLiteral("Con calma.")));
        COMPARE_LIBRARY(library.everything(), before);

        // What it brought and is the person's by now, stays.
        model.setWatchLater({saga}, false);
        library.settle();
        QVERIFY(service.setFlag(sequel, library::Flag::Favorite, true));
        model.undo();
        QVERIFY(library.of(saga).watchLater);
        QVERIFY(library.of(sequel).inLibrary && library.of(sequel).favorite);
        QVERIFY(service.remove(sequel));

        // Followed by hand since a change of another kind: that is not what is taken back.
        QVERIFY(library.world->db->run(QStringLiteral("DELETE FROM personal_exclusion")));
        model.setFavorite({side}, true);
        QVERIFY(service.follow(side));
        library.settle();
        QVERIFY(library.of(sequel).inLibrary);
        model.undo();
        QVERIFY(!library.of(side).favorite && !library.of(side).watchLater);
        QVERIFY(library.of(sequel).inLibrary);
        QVERIFY(repo.franchiseForSlug(side)->has_value());

        // Out of the library since: nothing of it comes back.
        model.setFavorite({solo}, false);
        QVERIFY(service.remove(solo));
        auto now = library.everything();
        model.undo();
        COMPARE_LIBRARY(library.everything(), now);
        model.readAgain();
        QVERIFY(model.archive({saga, side}, true));
        QVERIFY(service.remove(side));
        model.undo();
        QVERIFY(!library.of(saga).archived && library.of(saga).inLibrary);
        QVERIFY(!library.of(side).inLibrary);
        QCOMPARE(said.size(), 0);
    }

    // Out of Ver más tarde and gone on with since, by any of the ways of doing it: it stays out.
    void aWorkGoneOnWithDoesNotWaitAgain_data() {
        using Act = std::function<void(LibraryFixture&, const QString&)>;
        QTest::addColumn<Act>("act");
        QTest::addColumn<bool>("notices");
        const auto keep = Act([](LibraryFixture& world, const QString& slug) {
            QVERIFY(!world.keep(slug, 1).isEmpty());
        });
        QTest::newRow("an episode on disk") << keep << true;
        QTest::newRow("an episode on disk, with its notices off") << keep << false;
        QTest::newRow("automatic downloads") << Act([](LibraryFixture& world, const QString& slug) {
            QVERIFY(world.service->setFlag(slug, library::Flag::AutoDownload, true));
        }) << true;
        QTest::newRow("the next ones on disk")
            << Act([](LibraryFixture& world, const QString& slug) {
                   QVERIFY(world.db->run(
                       QStringLiteral("UPDATE anime SET keep_ahead = 2 WHERE slug = ?"), {slug}));
               })
            << true;
        QTest::newRow("in the playlist") << Act([](LibraryFixture& world, const QString& slug) {
            QVERIFY(world.service->addToPlaylist(slug, {1}, library::UpNext::Place::Last));
        }) << true;
        // It says what was watched, and not when: the work has no activity of today.
        QTest::newRow("its progress in AniList")
            << Act([](LibraryFixture& world, const QString& slug) {
                   QVERIFY(world.db->run(QStringLiteral("UPDATE episode SET state = 2, state_at = "
                                                        "NULL WHERE slug = ? AND number = 1"),
                                         {slug}));
               })
            << true;
    }
    void aWorkGoneOnWithDoesNotWaitAgain() {
        using Act = std::function<void(LibraryFixture&, const QString&)>;
        QFETCH(Act, act);
        QFETCH(bool, notices);
        const auto saga = QStringLiteral("saga-1");
        RelatedLibrary library;
        library.open();
        if (!notices) { // turned on, it would no longer wait
            QVERIFY(library.world->service->setFlag(saga, library::Flag::Notify, false));
        }
        QVERIFY(library.of(saga).watchLater);
        library.model->setWatchLater({saga}, false);
        library.settle();
        act(*library.world, saga);
        library.model->undo();
        library.settle();
        QVERIFY(!library.of(saga).watchLater);
        QCOMPARE(library.of(QStringLiteral("saga-2")).inLibrary, notices);
    }

    // Out of Ver más tarde and its notices off since: it waits again all the same, with what it
    // brought gone, and its notices stay as they were left.
    void outOfLaterIsTakenBackWithItsNoticesOff() {
        const auto saga = QStringLiteral("saga-1");
        RelatedLibrary library;
        library.open();
        const auto before = library.everything();
        library.model->setWatchLater({saga}, false);
        library.settle();
        QVERIFY(library.of(QStringLiteral("saga-2")).inLibrary);
        QVERIFY(library.world->service->setFlag(saga, library::Flag::Notify, false));
        library.model->undo();
        library.settle();
        QVERIFY(library.of(saga).watchLater && !library.of(saga).notify);
        QVERIFY(library.world->repo->setFlag(saga, library::Flag::Notify, true));
        COMPARE_LIBRARY(library.everything(), before);
    }

    // Followed again by its notices, it brings its seasons; taken back they go, and the list is
    // told once. Gone on with since, they stay.
    void aWorkFollowedByItsNoticesIsTakenBack() {
        const auto saga = QStringLiteral("saga-1");
        const auto sequel = QStringLiteral("saga-2");
        RelatedLibrary library;
        library.open();
        auto& service = *library.world->service;
        auto& repo = *library.world->repo;
        QVERIFY(repo.setFlag(saga, library::Flag::Notify, false));
        QVERIFY(repo.setWatchLater(saga, false));
        const auto before = library.everything();
        QSignalSpy lists(&service, &library::LibraryService::listChanged);
        for (const bool seen : {false, true}) {
            const auto followed = service.change(
                saga, [&] { return service.setFlag(saga, library::Flag::Notify, true); });
            QVERIFY(followed);
            service.refresh(saga);
            library.settle();
            QVERIFY(library.of(sequel).inLibrary);
            if (seen) {
                QVERIFY(service.markWatched(saga, 1));
            }
            lists.clear();
            QVERIFY(service.undo(*followed));
            QCOMPARE(lists.size(), 1);
            library.settle();
            QCOMPARE(library.of(sequel).inLibrary, seen);
            QCOMPARE(repo.franchiseForSlug(sequel)->has_value(), seen);
            if (!seen) {
                COMPARE_LIBRARY(library.everything(), before);
            }
        }
        // The list is told of one that comes back to it, and not of a score.
        const auto one = QStringLiteral("duo-1");
        const auto archived = service.change(one, [&] { return service.archive(one, true); });
        const auto scored = service.change(one, [&] { return service.setScore(one, 9); });
        QVERIFY(archived && scored);
        lists.clear();
        QVERIFY(service.undo(*scored));
        QCOMPARE(lists.size(), 0);
        QVERIFY(service.undo(*archived));
        QCOMPARE(lists.size(), 1);
    }

    // What moves a work without starting it is taken back whatever is done with it since.
    void outOfTheArchiveAgainWithOneSeenSince() {
        const auto one = QStringLiteral("duo-1");
        RelatedLibrary library;
        library.open();
        QVERIFY(library.model->archive({one}, true));
        QVERIFY(library.world->service->markWatched(one, 2));
        library.model->undo();
        QVERIFY(!library.of(one).archived);
        QCOMPARE(library.world->repo->episode(one, 2)->value().state, library::WatchState::Watched);
    }

    // One taken back leaves its franchise, which stays for two others that are one after the other:
    // both waited when it was followed, and were followed by hand since.
    void theFranchiseOfThoseLeftStays() {
        const auto saga = QStringLiteral("saga-1");
        const auto second = QStringLiteral("saga-2");
        const auto side = QStringLiteral("side-1");
        RelatedLibrary library;
        library.open();
        auto& repo = *library.world->repo;
        QVERIFY(repo.setInLibrary(second, true));
        QVERIFY(repo.setWatchLater(second, true));
        QVERIFY(repo.removePersonalRecord(QStringLiteral("saga-3"))); // and nobody brings this one
        library.model->readAgain();
        library.model->setWatchLater({saga}, false);
        library.settle();
        for (const auto& slug : {side, second}) {
            QVERIFY(library.world->service->follow(slug));
            library.settle();
        }
        QCOMPARE(repo.franchiseMembers(saga).value(), (QStringList{saga, second, side}));
        library.model->undo();
        library.settle();
        QVERIFY(library.of(saga).watchLater);
        QVERIFY(!repo.franchiseForSlug(saga)->has_value());
        QCOMPARE(repo.franchiseMembers(side).value(), (QStringList{second, side}));
    }

    // Of several, the one started since goes on, with its franchise, and the others wait again.
    void undoOfSeveralLeavesTheOneStarted() {
        const auto saga = QStringLiteral("saga-1");
        const auto side = QStringLiteral("side-1");
        const auto one = QStringLiteral("duo-1");
        const auto two = QStringLiteral("duo-2");
        for (const auto& [started, others] :
             {std::pair(saga, QStringList{side, two}), std::pair(side, QStringList{saga, two})}) {
            RelatedLibrary library;
            library.open();
            library.model->setWatchLater({saga, side, two}, false);
            library.settle();
            QVERIFY(library.world->service->markWatched(started, 1));
            library.model->undo();
            library.settle();
            QVERIFY(!library.of(started).watchLater);
            for (const auto& other : others) {
                QVERIFY(library.of(other).watchLater);
                QVERIFY(!library.world->repo->franchiseForSlug(other)->has_value());
            }
            QCOMPARE(library.world->repo->franchiseMembers(started)->size(), 3);
            QVERIFY(!library.world->repo->franchiseForSlug(one)->has_value());
        }
    }

    // A franchise has a title for the window while it has a work in that place.
    void aFranchiseIsThereWhileItHasWorks() {
        LibraryFixture world;
        QVERIFY(world.add(QStringLiteral("one"), QStringLiteral("One")));
        const auto saga =
            world.repo->createFranchise(QStringLiteral("Saga"), QStringLiteral("one"));
        QVERIFY(saga);
        LibraryModel model(*world.service, *world.manager, *world.api);
        QCOMPARE(model.franchiseTitle(*saga, false), QStringLiteral("Saga"));
        QCOMPARE(model.franchiseTitle(*saga, true), QString());
        QVERIFY(model.archive({QStringLiteral("one")}, true));
        QCOMPARE(model.franchiseTitle(*saga, false), QString());
        QCOMPARE(model.franchiseTitle(*saga, true), QStringLiteral("Saga"));
        QVERIFY(model.removePersonal({QStringLiteral("one")}));
        QCOMPARE(model.franchiseTitle(*saga, true), QString());
        QCOMPARE(model.franchiseTitle(999, false), QString());
    }

    // Its downloads go with a work deleted for good, those left for later too, and it is said
    // before; what had finished, and those of the others, stay.
    void deletingAWorkCancelsItsDownloads() {
        using downloads::TaskState;
        const auto one = QStringLiteral("one");
        const auto two = QStringLiteral("two");
        const auto other = QStringLiteral("other");
        LibraryFixture world;
        for (const auto& slug : {one, two, other}) {
            QVERIFY(world.add(slug, slug.toUpper(), 4));
        }
        QHash<QString, QList<qint64>> ids;
        QStringList partials;
        const auto seed = [&](const QString& slug, double number, TaskState state, qint64 done,
                              bool held = false) {
            const auto path = QStringLiteral("%1/%2-%3.mp4").arg(world.downloads, slug).arg(number);
            auto task = world.queue->create(slug, number, slug.toUpper(), api::Audio::Sub,
                                            downloads::TaskOrigin::Manual, path);
            QVERIFY(task);
            task->state = state;
            task->held = held;
            task->bytesDone = done;
            task->bytesTotal = 400'000'000;
            QVERIFY(world.queue->save(*task));
            ids[slug].append(task->id);
            if (state != TaskState::Completed) {
                QFile partial(path + QStringLiteral(".part"));
                QVERIFY(partial.open(QIODevice::WriteOnly) && partial.write("half") == 4);
                partials.append(partial.fileName());
            }
        };
        const qint64 megas = 1'000'000;
        seed(one, 1, TaskState::Completed, 400 * megas);
        seed(one, 2, TaskState::Paused, 100 * megas);
        seed(one, 3, TaskState::Failed, 0);
        seed(one, 4, TaskState::Paused, 50 * megas, true);
        seed(two, 1, TaskState::Paused, 0, true);
        seed(other, 1, TaskState::Paused, 30 * megas);
        seed(other, 2, TaskState::Paused, 0, true);
        world.manager->setQueueRunning(false);
        world.manager->start(true);
        QTRY_COMPARE(world.manager->tasks().size(), 7);
        LibraryModel model(*world.service, *world.manager, *world.api);

        QCOMPARE(model.removalDownloadsText({two}),
                 QStringLiteral("Eliminar cancela también 1 descarga sin terminar."));
        QCOMPARE(model.removalDownloadsText({one, two}),
                 QStringLiteral("Eliminar cancela también 4 descargas sin terminar y borra los "
                                "150 MB que llevan."));
        // Not deleted: nothing is cancelled.
        QVERIFY(world.db->run(QStringLiteral("CREATE TEMP TRIGGER stop BEFORE UPDATE ON anime "
                                             "BEGIN SELECT RAISE(ABORT, 'no'); END")));
        QVERIFY(!model.removePersonal({two}));
        QCOMPARE(world.manager->heldCount(), 3);
        QVERIFY(world.db->run(QStringLiteral("DROP TRIGGER stop")));

        QVERIFY(model.removePersonal({one, two}));
        const auto states = [&](const QString& slug) {
            QList<TaskState> states;
            for (const auto id : std::as_const(ids[slug])) {
                states.append(world.manager->task(id)->state);
            }
            return states;
        };
        QCOMPARE(states(one), (QList{TaskState::Completed, TaskState::Cancelled,
                                     TaskState::Cancelled, TaskState::Cancelled}));
        QCOMPARE(states(two), QList{TaskState::Cancelled});
        QCOMPARE(states(other), (QList{TaskState::Paused, TaskState::Paused}));
        QCOMPARE(world.manager->heldCount(), 1);
        const auto left = [&partials] {
            return std::ranges::count_if(partials,
                                         [](const auto& path) { return QFileInfo::exists(path); });
        };
        QTRY_COMPARE(left(), 2);
        QCOMPARE(model.removalDownloadsText({one, two}), QString());
    }

    // The poster of a franchise is the first of its works in its order that has a cover, and behind
    // it come the others in that order, each with its place, as many as a poster shows.
    void aFranchiseHasItsWorksBehindIt() {
        LibraryFixture world;
        const auto saga = world.repo->createFranchise(QStringLiteral("Saga"));
        QVERIFY(saga);
        const auto add = [&](const QString& slug, int year, const QString& poster) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug.toUpper();
            record.startYear = year;
            record.posterUrl = QUrl(poster);
            return world.repo->saveSnapshot(record) && world.repo->setInLibrary(slug, true) &&
                   world.repo->setFranchiseMember(*saga, slug, true);
        };
        // By title, the last one came first.
        QVERIFY(add(QStringLiteral("c"), 2001, QString()));
        QVERIFY(add(QStringLiteral("a"), 2009, QStringLiteral("http://x/a")));
        QVERIFY(add(QStringLiteral("b"), 2005, QStringLiteral("http://x/b")));
        LibraryModel model(*world.service, *world.manager, *world.api);
        const auto row = [&] { return model.index(model.indexOfGroup(*saga)); };
        const auto behind = [&] {
            QStringList said;
            for (const auto& work : row().data(LibraryModel::InsideRole).toList()) {
                const auto map = work.toMap();
                said.append(map.value(QStringLiteral("slug")).toString() +
                            map.value(QStringLiteral("place")).toString() +
                            map.value(QStringLiteral("posterUrl")).toUrl().path());
            }
            return said;
        };
        QCOMPARE(row().data(LibraryModel::PosterRole).toUrl(), QUrl(QStringLiteral("http://x/b")));
        QCOMPARE(behind(), (QStringList{QStringLiteral("c1"), QStringLiteral("a3/a")}));

        QSignalSpy changed(&model, &LibraryModel::dataChanged);
        QVERIFY(model.setFranchiseMember(*saga, QStringLiteral("c"), false));
        QCOMPARE(behind(), QStringList{QStringLiteral("a2/a")});
        QVERIFY(std::ranges::any_of(changed, [](const QList<QVariant>& change) {
            return change.at(2).value<QList<int>>().contains(LibraryModel::InsideRole);
        }));

        for (int i = 0; i < 20; ++i) {
            QVERIFY(
                add(QStringLiteral("z%1").arg(i, 2, 10, QLatin1Char('0')), 2010 + i, QString()));
        }
        LibraryModel longer(*world.service, *world.manager, *world.api);
        const auto whole = longer.index(longer.indexOfGroup(*saga));
        QCOMPARE(whole.data(LibraryModel::InsideRole).toList().size(), 6);
        QCOMPARE(whole.data(LibraryModel::WorksRole).toStringList().size(), 22);
        // A work alone has none.
        QVERIFY(longer.index(longer.indexOf(QStringLiteral("c")))
                    .data(LibraryModel::InsideRole)
                    .toList()
                    .isEmpty());
    }

    // The sample in Ajustes: the longest franchise, filled up when it is short.
    void aSampleOfAFranchise() {
        LibraryFixture world;
        LibraryModel empty(*world.service, *world.manager, *world.api);
        QVERIFY(empty.sampleWorks().isEmpty());
        const auto saga = world.repo->createFranchise(QStringLiteral("Saga"));
        QVERIFY(saga);
        for (int i = 0; i < 9; ++i) {
            library::AnimeRecord record;
            record.slug = QStringLiteral("w%1").arg(i);
            record.title = record.slug;
            record.startYear = 2020 - i;
            record.posterUrl = QUrl(i == 8 ? QString() : QStringLiteral("http://x/") + record.slug);
            QVERIFY(world.repo->saveSnapshot(record) &&
                    world.repo->setInLibrary(record.slug, true));
            QVERIFY(i < 5 || i > 6 || world.repo->setFranchiseMember(*saga, record.slug, true));
        }
        const auto titles = [](const LibraryModel& model) {
            QStringList list;
            for (const auto& work : model.sampleWorks()) {
                list.append(work.toMap().value(QStringLiteral("title")).toString());
            }
            return list.join(u' ');
        };
        LibraryModel model(*world.service, *world.manager, *world.api);
        QCOMPARE(titles(model), QStringLiteral("w6 w5 w0 w1"));
        for (int i = 0; i < 8; ++i) {
            QVERIFY(world.repo->setFranchiseMember(*saga, QStringLiteral("w%1").arg(i), true));
        }
        LibraryModel longer(*world.service, *world.manager, *world.api);
        QCOMPARE(titles(longer), QStringLiteral("w7 w6 w5 w4 w3 w2 w1"));
    }

    // An episode between two of them counts, on the card as in the list.
    void aSpecialEpisodeCountsEverywhere() {
        LibraryFixture world;
        library::AnimeRecord record;
        record.slug = QStringLiteral("ferry");
        record.title = QStringLiteral("Ferry");
        record.status = api::AnimeStatus::Finished;
        record.episodeCount = 3;
        QVERIFY(world.repo->saveSnapshot(record) && world.repo->setInLibrary(record.slug, true));
        QVERIFY(world.repo->syncEpisodes(record.slug,
                                         {{.id = QStringLiteral("1"), .number = 1},
                                          {.id = QStringLiteral("1.5"), .number = 1.5},
                                          {.id = QStringLiteral("2"), .number = 2},
                                          {.id = QStringLiteral("3"), .number = 3}},
                                         false));
        QVERIFY(!world.keep(record.slug, 1).isEmpty());
        LibraryModel model(*world.service, *world.manager, *world.api);
        QCOMPARE(model.featured().value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Ep. 1 de 4"));
        const auto row = model.index(0);
        QCOMPARE(row.data(LibraryModel::FactsRole).toString(), QStringLiteral("4 ep."));
        QCOMPARE(row.data(LibraryModel::SeenTextRole).toString(), QStringLiteral("0/4"));
    }

    // What waits to be downloaded, whole and in the letters a poster has room for.
    void aLineHasAShorterOne() {
        LibraryFixture world;
        QVERIFY(world.add(QStringLiteral("run"), QStringLiteral("A run"), 24, 20));
        QVERIFY(world.add(QStringLiteral("one"), QStringLiteral("B one"), 24, 23));
        QVERIFY(world.add(QStringLiteral("seen"), QStringLiteral("C seen"), 2, 2));
        LibraryModel model(*world.service, *world.manager, *world.api);
        const auto line = [&model](int row, int role) {
            return model.index(row).data(role).toString();
        };
        QCOMPARE(line(0, LibraryModel::LineRole), QStringLiteral("Para descargar · Ep. 21 a 24"));
        QCOMPARE(line(0, LibraryModel::BriefRole), QStringLiteral("Para descargar · 4 ep."));
        QCOMPARE(line(1, LibraryModel::LineRole), QStringLiteral("Para descargar · Ep. 24"));
        QCOMPARE(line(1, LibraryModel::BriefRole), QString());
        QCOMPARE(line(2, LibraryModel::BriefRole), QString());
    }

    // What the menu of a work needs of its downloads, and of one that is not in the library.
    void theMenuOfFailuresAndFilms() {
        LibraryFixture world;
        QVERIFY(world.add(QStringLiteral("bad"), QStringLiteral("Bad"), 2));
        auto task = world.queue->create(QStringLiteral("bad"), 1, QStringLiteral("Bad"),
                                        api::Audio::Sub, downloads::TaskOrigin::Manual,
                                        world.root.filePath(QStringLiteral("bad-1")));
        QVERIFY(task);
        task->state = downloads::TaskState::Failed;
        QVERIFY(world.queue->save(*task));
        LibraryModel model(*world.service, *world.manager, *world.api);
        const auto value = [&model](const QString& slug, const char* key, double episode = -1) {
            return model.workState(slug, episode).value(QLatin1StringView(key));
        };
        world.manager->setQueueRunning(false);
        world.manager->start(true);
        QTRY_VERIFY(value(QStringLiteral("bad"), "failed").toBool());
        QVERIFY(model.archive({QStringLiteral("bad")}, true));
        QVERIFY(!value(QStringLiteral("bad"), "failed").toBool()); // only back to the library
        QVERIFY(model.archive({QStringLiteral("bad")}, false));
        model.retryDownloads(QStringLiteral("bad"));
        QTRY_VERIFY(!value(QStringLiteral("bad"), "failed").toBool());

        const auto known = [&world](const QString& slug, const QString& category,
                                    std::optional<int> count) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug;
            record.category = category;
            record.episodeCount = count;
            return world.repo->saveSnapshot(record).has_value();
        };
        QVERIFY(known(QStringLiteral("film"), QStringLiteral("Película"), std::nullopt));
        QVERIFY(known(QStringLiteral("parts"), QStringLiteral("Película"), 3));
        QVERIFY(known(QStringLiteral("show"), QStringLiteral("TV Anime"), std::nullopt));
        QVERIFY(value(QStringLiteral("film"), "single", 1).toBool());
        QVERIFY(!value(QStringLiteral("parts"), "single", 1).toBool());
        QVERIFY(!value(QStringLiteral("show"), "single", 1).toBool());
        QVERIFY(!value(QStringLiteral("nobody"), "single", 1).toBool());

        // Already there, or nothing asked for: nothing is queued and it stays out.
        QSignalSpy added(&model, &LibraryModel::addedToLibrary);
        QVERIFY(world.manager->enqueueMany(QStringLiteral("show"), {1}, QStringLiteral("Show"),
                                           downloads::TaskOrigin::Manual));
        model.downloadWork(QStringLiteral("show"), QStringLiteral("Show"), {}, {1});
        model.downloadWork(QStringLiteral("film"), QStringLiteral("Film"), {}, {});
        QCOMPARE(added.size(), 0);
        QVERIFY(!model.contains(QStringLiteral("show")));
        QVERIFY(!model.contains(QStringLiteral("film")));
    }

    // Series-level play CTAs use "Continuar ep. X" once started (even at position 0 of the next
    // episode) and "Ver ep. 1" before beginning; single-episode works use "Continuar" only when
    // mid-way. Ready shelf cards expose vertical posterUrl and actionText.
    void playCtaAndReadyShelfPosters() {
        LibraryFixture world;
        const auto addWork = [&](const QString& slug, const QString& title, int episodes,
                                 const QString& category, const QUrl& poster) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.category = category;
            record.status = api::AnimeStatus::Finished;
            record.episodeCount = episodes;
            record.posterUrl = poster;
            QVERIFY(world.repo->saveSnapshot(record));
            QVERIFY(world.repo->setInLibrary(slug, true));
            QList<api::Episode> list;
            for (int n = 1; n <= episodes; ++n) {
                list.append({.id = slug + QString::number(n), .number = double(n)});
            }
            QVERIFY(world.repo->syncEpisodes(slug, list, false));
        };
        const QUrl startedPoster(QStringLiteral("https://img.test/started-poster.webp"));
        const QUrl freshPoster(QStringLiteral("https://img.test/fresh-poster.webp"));
        const QUrl moviePoster(QStringLiteral("https://img.test/movie-poster.webp"));
        addWork(QStringLiteral("started"), QStringLiteral("Started Show"), 12,
                QStringLiteral("TV Anime"), startedPoster);
        addWork(QStringLiteral("fresh"), QStringLiteral("Fresh Show"), 12,
                QStringLiteral("TV Anime"), freshPoster);
        addWork(QStringLiteral("movie"), QStringLiteral("Solo Movie"), 1,
                QStringLiteral("Película"), moviePoster);

        QVERIFY(
            world.repo->setWatchState(QStringLiteral("started"), 1, library::WatchState::Watched));
        QVERIFY(!world.keep(QStringLiteral("started"), 2).isEmpty());
        QVERIFY(!world.keep(QStringLiteral("fresh"), 1).isEmpty());
        QVERIFY(!world.keep(QStringLiteral("movie"), 1).isEmpty());

        LibraryModel model(*world.service, *world.manager, *world.api);
        // "started" leads featured with watchedEpisodes=1, resumePositionMs=0 -> "Continuar ep. 2".
        QCOMPARE(model.featured().value(QStringLiteral("slug")).toString(),
                 QStringLiteral("started"));
        QCOMPARE(model.featured().value(QStringLiteral("actionText")).toString(),
                 QStringLiteral("Continuar ep. 2"));
        QCOMPARE(model.workState(QStringLiteral("started"), -1)
                     .value(QStringLiteral("playText"))
                     .toString(),
                 QStringLiteral("Continuar ep. 2"));
        QCOMPARE(model.workState(QStringLiteral("fresh"), -1)
                     .value(QStringLiteral("playText"))
                     .toString(),
                 QStringLiteral("Ver ep. 1"));
        QCOMPARE(model.workState(QStringLiteral("movie"), -1)
                     .value(QStringLiteral("playText"))
                     .toString(),
                 QStringLiteral("Ver"));

        // Ready shelf carries vertical posterUrl and play actionText for each non-featured anime.
        const auto* ready = model.readyShelf();
        QCOMPARE(ready->rowCount(), 2);
        QHash<QString, app::Card> by_slug;
        for (const auto& card : ready->cards()) {
            by_slug.insert(card.slug, card);
        }
        QCOMPARE(by_slug.value(QStringLiteral("fresh")).posterUrl, freshPoster);
        QCOMPARE(by_slug.value(QStringLiteral("fresh")).actionText, QStringLiteral("Ver ep. 1"));
        QCOMPARE(by_slug.value(QStringLiteral("fresh")).brief, QString());
        QCOMPARE(by_slug.value(QStringLiteral("movie")).posterUrl, moviePoster);
        QCOMPARE(by_slug.value(QStringLiteral("movie")).actionText, QStringLiteral("Ver"));
        QCOMPARE(by_slug.value(QStringLiteral("movie")).brief, QString());

        // Mid-way series exposes a brief fallback dropping "de N" (and a compact tier) via
        // BriefRole, while mid-way single-episode movies switch to "Continuar" with empty brief.
        QVERIFY(world.repo->setWatchState(QStringLiteral("started"), 2,
                                          library::WatchState::Watching, 600'000, 1'440'000));
        QVERIFY(world.repo->setWatchState(QStringLiteral("movie"), 1, library::WatchState::Watching,
                                          600'000, 5'400'000));
        LibraryModel resumed(*world.service, *world.manager, *world.api);
        QCOMPARE(resumed.workState(QStringLiteral("movie"), -1)
                     .value(QStringLiteral("playText"))
                     .toString(),
                 QStringLiteral("Continuar"));
        bool found_started_card = false;
        for (int row = 0; row < resumed.readyShelf()->rowCount(); ++row) {
            const auto idx = resumed.readyShelf()->index(row);
            if (idx.data(app::CardModel::SlugRole).toString() == u"started") {
                found_started_card = true;
                QCOMPARE(idx.data(app::CardModel::PosterRole).toUrl(), startedPoster);
                QCOMPARE(idx.data(app::CardModel::ActionTextRole).toString(),
                         QStringLiteral("Continuar ep. 2"));
                QCOMPARE(idx.data(app::CardModel::CaptionRole).toString(),
                         QStringLiteral("Ep. 2 de 12 · quedan 14 min"));
                QCOMPARE(idx.data(app::CardModel::BriefRole).toString(),
                         QStringLiteral("Ep. 2 · quedan 14 min") + QChar(0x9c) +
                             QStringLiteral("Ep. 2 · 14 min"));
            }
        }
        QVERIFY(found_started_card);
    }

    // Deleting an anime from the library while JDownloader is offline immediately removes both
    // active/failed JD downloads and failed native downloads from visible Descargas and silently
    // cleans up JDownloader once it reconnects.
    void deletingAWorkWhileJdIsOfflineRemovesItFromDownloadsAndCancelsOnReconnect() {
        using downloads::DownloadEngine;
        using downloads::TaskOrigin;
        using downloads::TaskState;
        testing::FakeDownloadFixture f;
        f.init(false);
        const auto stop = qScopeGuard([&f] { f.cleanup(); });

        auto jd_server = std::make_unique<HttpTestServer>();
        QVERIFY(jd_server->listen());
        const auto port = static_cast<quint16>(jd_server->url().port());
        qint64 next_job = 77;
        QHash<qint64, qint64> job_links;
        QHash<qint64, bool> job_moved;
        QSet<qint64> aborted_jobs;
        QSet<qint64> removed_links;
        const auto install_jd = [&](HttpTestServer& server) {
            server.route("GET", "/linkgrabberv2/addLinks", [&](const auto&) {
                const qint64 job = next_job++;
                job_links.insert(job, job + 11);
                return HttpTestServer::Response{.body = QByteArrayLiteral("{\"data\":{\"id\":") +
                                                        QByteArray::number(job) +
                                                        QByteArrayLiteral("}}")};
            });
            server.route("GET", "/linkgrabberv2/queryLinkCrawlerJobs", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (const auto job : job_links.keys()) {
                    if (q.contains(QString::number(job))) {
                        arr.append(QJsonObject{{QStringLiteral("jobId"), job},
                                               {QStringLiteral("checking"), false},
                                               {QStringLiteral("crawling"), false}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{QStringLiteral("data"), arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/queryLinks", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.key())) && !job_moved.value(it.key()) &&
                        !removed_links.contains(it.value())) {
                        arr.append(
                            QJsonObject{{QStringLiteral("uuid"), it.value()},
                                        {QStringLiteral("name"), QStringLiteral("ep.mp4")},
                                        {QStringLiteral("availability"), QStringLiteral("ONLINE")},
                                        {QStringLiteral("bytesTotal"), 8}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{QStringLiteral("data"), arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/moveToDownloadlist", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.value()))) {
                        job_moved.insert(it.key(), true);
                    }
                }
                return HttpTestServer::Response{.body = "{\"data\":null}"};
            });
            server.route("GET", "/downloadsV2/forceDownload", [](const auto&) {
                return HttpTestServer::Response{.body = "{\"data\":null}"};
            });
            server.route("GET", "/downloadsV2/queryLinks", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.key())) && job_moved.value(it.key()) &&
                        !removed_links.contains(it.value())) {
                        arr.append(QJsonObject{{QStringLiteral("uuid"), it.value()},
                                               {QStringLiteral("name"), QStringLiteral("ep.mp4")},
                                               {QStringLiteral("finished"), false},
                                               {QStringLiteral("running"), true},
                                               {QStringLiteral("bytesLoaded"), 2},
                                               {QStringLiteral("bytesTotal"), 8},
                                               {QStringLiteral("speed"), 0}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{QStringLiteral("data"), arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/abort", [&](const auto& r) {
                aborted_jobs.insert(QUrl::fromPercentEncoding(r.query).toLongLong());
                return HttpTestServer::Response{.body = "{\"data\":true}"};
            });
            for (const auto& prefix :
                 {QByteArray("/linkgrabberv2/"), QByteArray("/downloadsV2/")}) {
                server.route("GET", prefix + "removeLinks", [&](const auto& r) {
                    const auto q = QUrl::fromPercentEncoding(r.query);
                    for (const auto uuid : job_links.values()) {
                        if (q.contains(QString::number(uuid))) {
                            removed_links.insert(uuid);
                        }
                    }
                    return HttpTestServer::Response{.body = "{\"data\":null}"};
                });
            }
        };
        install_jd(*jd_server);

        const auto slug = testing::kFrieren;
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(slug,
                                        {{.id = QStringLiteral("1"), .number = 1},
                                         {.id = QStringLiteral("2"), .number = 2},
                                         {.id = QStringLiteral("3"), .number = 3}},
                                        false));
        f.downloadEngine = DownloadEngine::JDownloaderLocal;
        f.jdEndpoint = jd_server->url();
        f.resolveTo(
            testing::resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}),
            slug);
        f.makeManager();

        // Ep. 1: active Downloading in JD (job 77).
        const auto id1 = *f.manager->enqueue(slug, 1, testing::titleOf(slug), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(job_moved.value(77) && f.taskOf(id1) &&
                                     f.taskOf(id1)->state == TaskState::Downloading &&
                                     !f.taskOf(id1)->engineLinkIds.isEmpty(),
                                 testing::kDownloadTestTimeout);
        const auto staging1 = f.taskOf(id1)->engineDestination;

        // Ep. 2: handed-over JD task (job 78) that already Failed while JD was offline.
        const auto id2 = *f.manager->enqueue(slug, 2, testing::titleOf(slug), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(job_moved.value(78) && f.taskOf(id2) &&
                                     f.taskOf(id2)->state == TaskState::Downloading &&
                                     !f.taskOf(id2)->engineLinkIds.isEmpty(),
                                 testing::kDownloadTestTimeout);
        const auto staging2 = f.taskOf(id2)->engineDestination;
        auto failed_jd = *f.taskOf(id2);
        failed_jd.state = TaskState::Failed;
        failed_jd.issue = downloads::TaskIssue::Engine;

        // Ep. 3: native Failed task with a partial file on disk.
        const auto native_path = f.episodePath(slug, 3) + QStringLiteral(".mp4");
        auto native_task = f.repository->create(slug, 3, testing::titleOf(slug), api::Audio::Sub,
                                                TaskOrigin::Manual, native_path);
        QVERIFY(native_task);
        native_task->state = TaskState::Failed;
        native_task->issue = downloads::TaskIssue::Connection;
        QVERIFY(f.repository->save(*native_task));
        QVERIFY(QDir().mkpath(QFileInfo(native_path).absolutePath()));
        QFile partial(native_path + QStringLiteral(".part"));
        QVERIFY(partial.open(QIODevice::WriteOnly) && partial.write("half") == 4);
        partial.close();

        // Reload so Ep. 2 is Failed and Ep. 3 is Failed while Ep. 1 resumes Downloading.
        bool stopped = false;
        f.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        QVERIFY(f.repository->save(failed_jd));
        f.manager.reset();
        f.engine.reset();
        f.makeManager();
        QTRY_COMPARE_WITH_TIMEOUT(f.taskOf(id1)->state, TaskState::Downloading,
                                  testing::kDownloadTestTimeout);
        QCOMPARE(f.taskOf(id2)->state, TaskState::Failed);
        QCOMPARE(f.taskOf(native_task->id)->state, TaskState::Failed);

        library::LibraryService service(*f.library, *f.api);
        LibraryModel model(service, *f.manager, *f.api);
        QVERIFY(model.contains(slug));

        // Take JD offline, then remove the anime from the library.
        // Windows TCP connect() to a closed loopback port retries SYN for ~2-15 s under CI load.
        jd_server.reset();
        QSignalSpy deferred(f.manager.get(), &downloads::DownloadManager::jdCancelDeferred);
        QVERIFY(model.removePersonal({slug}));
        QVERIFY(!model.contains(slug));

        QTRY_VERIFY_WITH_TIMEOUT(!f.manager->activeTaskFor(slug, 1) &&
                                     !f.manager->activeTaskFor(slug, 2) &&
                                     !f.manager->activeTaskFor(slug, 3),
                                 2 * testing::kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(deferred.size(), 1, 2 * testing::kDownloadTestTimeout);
        QCOMPARE(f.manager->pendingJdCancelCount(), 2);
        QCOMPARE(f.taskOf(id1)->state, TaskState::Cancelled);
        QCOMPARE(f.taskOf(id2)->state, TaskState::Cancelled);
        QCOMPARE(f.taskOf(native_task->id)->state, TaskState::Cancelled);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(partial.fileName()),
                                 testing::kDownloadTestTimeout);

        // Bring JD back online on the same port: both jobs are aborted & removed silently.
        jd_server = std::make_unique<HttpTestServer>();
        install_jd(*jd_server);
        QVERIFY(jd_server->listen(port));
        QTRY_VERIFY_WITH_TIMEOUT(aborted_jobs.contains(77) && aborted_jobs.contains(78) &&
                                     removed_links.contains(88) && removed_links.contains(89),
                                 testing::kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f.manager->pendingJdCancelCount(), 0,
                                  testing::kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging1) && !QFileInfo::exists(staging2),
                                 testing::kDownloadTestTimeout);
        QCOMPARE(deferred.size(), 1); // never re-notified on reconnect
    }

    // B2: Removing a library anime with disconnected JDownloaderCloud tasks must emit
    // jdCancelDeferred AFTER "Eliminado de la biblioteca" so the reconnect toast is never
    // overwritten on the same tick.
    void removingWorkWithDisconnectedCloudJdEmitsReconnectNoticeAfterRemovedMessage() {
        using downloads::DownloadEngine;
        using downloads::TaskOrigin;
        using downloads::TaskState;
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
        QTRY_VERIFY_WITH_TIMEOUT(connected, testing::kDownloadTestTimeout);

        const auto slug = testing::kFrieren;
        QVERIFY(f.library->setInLibrary(slug, true));
        QVERIFY(f.library->syncEpisodes(
            slug,
            {{.id = QStringLiteral("1"), .number = 1}, {.id = QStringLiteral("2"), .number = 2}},
            false));
        f.downloadEngine = DownloadEngine::JDownloaderCloud;
        f.jdDevice = cloud_server.deviceId;
        f.myJDownloader = &cloud;
        f.jdPollInterval = std::chrono::seconds(5);
        f.resolveTo(
            testing::resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}),
            slug);
        f.makeManager();

        const auto id1 = *f.manager->enqueue(slug, 1, testing::titleOf(slug), TaskOrigin::Manual);
        const auto id2 = *f.manager->enqueue(slug, 2, testing::titleOf(slug), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(f.taskOf(id1)->enginePhase == u"transferring" &&
                                     f.taskOf(id2)->enginePhase == u"transferring",
                                 testing::kDownloadTestTimeout);

        cloud.disconnectAccount();
        QVERIFY(!cloud.isConnected());

        library::LibraryService service(*f.library, *f.api);
        LibraryModel model(service, *f.manager, *f.api);
        QStringList events;
        QObject::connect(&model, &LibraryModel::message, this, [&](const QString& text, bool) {
            events.append(QStringLiteral("library:") + text);
        });
        QObject::connect(f.manager.get(), &downloads::DownloadManager::jdCancelDeferred, this,
                         [&] { events.append(QStringLiteral("jd-deferred")); });

        QVERIFY(model.removePersonal({slug}));
        QTRY_VERIFY_WITH_TIMEOUT(events.contains(QStringLiteral("jd-deferred")),
                                 testing::kDownloadTestTimeout);
        QCOMPARE(events, (QStringList{QStringLiteral("library:Eliminado de la biblioteca"),
                                      QStringLiteral("jd-deferred")}));
        QCOMPARE(f.manager->pendingJdCancelCount(), 2);
        QCOMPARE(f.taskOf(id1)->state, TaskState::Cancelled);
        QCOMPARE(f.taskOf(id2)->state, TaskState::Cancelled);
    }
};

QTEST_GUILESS_MAIN(LibraryModelTest)
#include "library_model_test.moc"
