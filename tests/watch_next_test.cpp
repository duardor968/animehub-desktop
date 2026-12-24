// What the app says to watch next: the sequel of what is seen, on an anime's page and on the home,
// and "Ver más tarde", which stays out of everything that follows an anime.

#include "app/anime_view.h"
#include "app/display.h"
#include "app/library_model.h"
#include "http_test_server.h"
#include "library_test_support.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

using namespace animehub;
using api::AnimeStatus;
using app::AnimeView;
using app::LibraryModel;
using testing::HttpTestServer;
using testing::LibraryFixture;
using Action = AnimeView::PrimaryAction;

namespace {

const auto kOne = QStringLiteral("season-1");
const auto kTwo = QStringLiteral("season-2");

struct Related {
    QString kind;
    QString slug;
    QString title;
    QString status = QStringLiteral("FINISHED");
    QString start; // "2027-01-07"
};

QJsonObject summary(const QString& slug, const QString& title, const QString& status,
                    const QString& start = {}) {
    return {{QStringLiteral("id"), slug},
            {QStringLiteral("slug"), slug},
            {QStringLiteral("title"), title},
            {QStringLiteral("status"), status},
            {QStringLiteral("startDate"),
             start.isEmpty() ? QJsonValue() : QJsonValue(start + QStringLiteral("T00:00:00.000Z"))},
            {QStringLiteral("mature"), false}};
}

// The API's answer for an anime with these relations and `episodes` episodes.
void serve(HttpTestServer& server, const QString& slug, const QString& title, const QString& status,
           int episodes, const QList<Related>& related = {}, const QList<Related>& incoming = {}) {
    auto data = summary(slug, title, status);
    data.insert(QStringLiteral("sourceUrl"), QStringLiteral("https://animeav1.com/media/") + slug);
    data.insert(QStringLiteral("genres"), QJsonArray{});
    data.insert(QStringLiteral("episodeCount"), episodes);
    const auto relations = [](const QList<Related>& list) {
        QJsonArray array;
        for (const auto& relation : list) {
            array.append(
                QJsonObject{{QStringLiteral("kind"), relation.kind},
                            {QStringLiteral("position"), array.size()},
                            {QStringLiteral("anime"), summary(relation.slug, relation.title,
                                                              relation.status, relation.start)}});
        }
        return array;
    };
    data.insert(QStringLiteral("relations"), relations(related));
    data.insert(QStringLiteral("incomingRelations"), relations(incoming));
    const auto path = QByteArray("/api/v1/anime/") + slug.toUtf8();
    server.json(path, QJsonDocument(QJsonObject{{QStringLiteral("data"), data}}).toJson());
    QJsonArray items;
    for (int number = 1; number <= episodes; ++number) {
        items.append(QJsonObject{{QStringLiteral("id"), slug + QString::number(number)},
                                 {QStringLiteral("number"), number},
                                 {QStringLiteral("title"), QJsonValue::Null},
                                 {QStringLiteral("imageUrl"), QJsonValue::Null},
                                 {QStringLiteral("publishedAt"), QJsonValue::Null}});
    }
    server.json(
        path + "/episodes",
        QJsonDocument(QJsonObject{{QStringLiteral("data"), items},
                                  {QStringLiteral("meta"),
                                   QJsonObject{{QStringLiteral("page"), 1},
                                               {QStringLiteral("perPage"), 50},
                                               {QStringLiteral("totalPages"), 1},
                                               {QStringLiteral("totalRecords"), episodes}}}})
            .toJson());
}

struct App {
    LibraryFixture fixture;
    std::unique_ptr<playback::Player> player;
    std::unique_ptr<app::AppSettings> settings;
    std::unique_ptr<LibraryModel> home;
    std::unique_ptr<AnimeView> page;

    explicit App(const QUrl& url = QUrl(QStringLiteral("http://127.0.0.1:1/"))) : fixture(url) {
        // The system's player "opens" whatever it is given.
        player = std::make_unique<playback::Player>(
            *fixture.repo,
            [] { return playback::PlayerSettings{.kind = playback::PlayerKind::System}; },
            [](const QString&) { return true; });
        settings = std::make_unique<app::AppSettings>(
            fixture.root.filePath(QStringLiteral("settings.ini")), fixture.downloads);
        QObject::connect(player.get(), &playback::Player::progressChanged, fixture.service.get(),
                         &library::LibraryService::announce); // as the app does
        page = std::make_unique<AnimeView>(app::Services{
            *fixture.api, *fixture.service, *fixture.manager, *player, *settings, {}, nullptr});
    }
    void showHome() {
        home = std::make_unique<LibraryModel>(*fixture.service, *fixture.manager, *fixture.api);
    }
    bool relate(const QString& from, const QString& to, const QString& kind) const {
        return fixture.db
            ->run(QStringLiteral("INSERT OR REPLACE INTO anime_relation(source_slug, target_slug, "
                                 "kind) VALUES (?, ?, ?)"),
                  {from, to, kind})
            .has_value();
    }
    // When it was last watched, whatever the clock says.
    bool lastWatched(const QString& slug, qint64 at) const {
        return fixture.db
            ->run(QStringLiteral("UPDATE anime SET last_activity_at = ? WHERE slug = ?"),
                  {at, slug})
            .has_value();
    }
    [[nodiscard]] QString nextText() const {
        return page->nextSeason().value(QStringLiteral("text")).toString();
    }
    [[nodiscard]] QString featured(const char* key) const {
        return home->featured().value(QLatin1StringView(key)).toString();
    }
};

QStringList slugs(const app::CardModel& cards) {
    QStringList slugs;
    for (const auto& card : cards.cards()) {
        slugs.append(card.slug);
    }
    return slugs;
}

QString figure(const AnimeView& page, const QString& caption) {
    for (const auto& item : page.figures()) {
        const auto map = item.toMap();
        if (map.value(QStringLiteral("caption")).toString() == caption) {
            return map.value(QStringLiteral("value")).toString();
        }
    }
    return {};
}

} // namespace

class WatchNextTest : public QObject {
    Q_OBJECT
private slots:
    // Seen, with its sequel in the library and no network: the button goes on with it, playing
    // it when it is on disk and opening its page when it is not.
    void theButtonGoesOnWithTheSequel() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 2, 1));
        QVERIFY(fixture.add(kTwo, QStringLiteral("Frieren 2"), 2));
        QVERIFY(app.relate(kOne, kTwo, QStringLiteral("SEQUEL")));
        app.page->open(kOne);
        QCOMPARE(app.page->primaryAction(), Action::DownloadAll); // one is left
        QVERIFY(app.page->nextSeason().isEmpty());

        QVERIFY(fixture.service->markWatched(kOne, 2));
        QCOMPARE(app.page->primaryAction(), Action::NextSeason);
        QCOMPARE(app.page->primaryText(), QStringLiteral("Seguir con Frieren 2"));
        QVERIFY(app.page->primaryEnabled() && !app.page->primaryQuiet());
        QVERIFY(app.page->canRewatch());
        QVERIFY(!app.page->showSecondaryDownload());
        // Beside it, seeing it again says what a press does.
        QCOMPARE(app.page->rewatchText(), QStringLiteral("Descargar ep. 1"));
        QVERIFY(app.page->rewatchDownloads());
        QCOMPARE(app.nextText(), app.page->primaryText());

        QSignalSpy next(app.page.get(), &AnimeView::nextSeasonRequested);
        app.page->primary();
        QCOMPARE(next.takeFirst(), (QVariantList{kTwo, false}));
        QVERIFY(!fixture.keep(kTwo, 1).isEmpty());
        app.page->primary();
        QCOMPARE(next.takeFirst(), (QVariantList{kTwo, true}));

        // The sequel seen from its own page too: nothing else, and the button steps back.
        QVERIFY(fixture.service->markWatchedThrough(kTwo, 2));
        QCOMPARE(app.page->primaryAction(), Action::Download);
        QVERIFY(app.page->primaryQuiet() && !app.page->canRewatch());
        // Undone there, it is back.
        QVERIFY(fixture.service->markAllUnwatched(kTwo));
        QCOMPARE(app.page->primaryAction(), Action::NextSeason);

        // The first episode on its way, and on disk.
        app.page->rewatch();
        QVERIFY(!app.page->canRewatch());
        QVERIFY(!fixture.keep(kOne, 1).isEmpty());
        app.page->open(kTwo);
        app.page->open(kOne);
        QVERIFY(app.page->canRewatch() && !app.page->rewatchDownloads());
        QCOMPARE(app.page->rewatchText(), QStringLiteral("Volver a ver"));
    }

    // An anime that is not followed keeps no relations: its page has those the API gives, and
    // the copy saved of them without network.
    void theSequelComesFromTheApiToo() {
        HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kOne, QStringLiteral("Frieren"), QStringLiteral("FINISHED"), 1,
              {{QStringLiteral("SIDE_STORY"), QStringLiteral("ova"), QStringLiteral("OVA")}},
              {{QStringLiteral("PREQUEL"), kTwo, QStringLiteral("Frieren 2")}});
        App app(server.url(QStringLiteral("/api/v1/")));
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 1, 1));
        QVERIFY(fixture.repo->setFlag(kOne, library::Flag::Notify, false));
        app.page->open(kOne);
        QCOMPARE(app.page->primaryAction(), Action::Download);
        QTRY_COMPARE(app.page->primaryText(), QStringLiteral("Seguir con Frieren 2"));
        QTRY_VERIFY(!app.page->refreshing());
        QCOMPARE(fixture.repo->sequelsOf(kOne)->size(), 0);

        api::ApiClient offline(fixture.network,
                               {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/api/v1/")),
                                .cacheDirectory = fixture.root.path()});
        QCOMPARE(app.nextText(), QStringLiteral("Seguir con Frieren 2"));
        // Taken out of the library by hand, it is not brought up again.
        QVERIFY(fixture.repo->setInLibrary(kTwo, true));
        QVERIFY(fixture.service->remove(kTwo));
        QCOMPARE(app.page->primaryAction(), Action::Download);
    }

    void aSequelNotStartedYetSaysWhen_data() {
        QTest::addColumn<QString>("start");
        QTest::addColumn<QString>("when");
        const auto today = QDate::currentDate();
        const auto soon = today.addDays(40);
        QTest::newRow("with its day")
            << soon.toString(Qt::ISODate)
            << QStringLiteral("Próximamente · ") + app::display::date(soon.startOfDay(), today);
        QTest::newRow("without a date") << QString() << QStringLiteral("Próximamente");
        QTest::newRow("a day gone by")
            << today.addDays(-3).toString(Qt::ISODate) << QStringLiteral("Próximamente");
    }
    void aSequelNotStartedYetSaysWhen() {
        QFETCH(QString, start);
        QFETCH(QString, when);
        HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kOne, QStringLiteral("Frieren"), QStringLiteral("FINISHED"), 1,
              {{QStringLiteral("SEQUEL"), kTwo, QStringLiteral("Frieren 2"),
                QStringLiteral("UPCOMING"), start}});
        App app(server.url(QStringLiteral("/api/v1/")));
        QVERIFY(app.fixture.add(kOne, QStringLiteral("Frieren"), 1, 1));
        app.page->open(kOne);
        QTRY_COMPARE(app.page->nextSeason().value(QStringLiteral("state")).toString(),
                     QStringLiteral("upcoming"));
        QCOMPARE(app.page->nextSeason().value(QStringLiteral("when")).toString(), when);
        QCOMPARE(figure(*app.page, QStringLiteral("Secuela")), when);
        QCOMPARE(app.page->primaryAction(), Action::Download); // nothing to press for it
        QVERIFY(app.page->primaryQuiet());
    }

    // A series still airing, up to date: it waits for its own next episode.
    void anAiringOneWaitsForItsOwn() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 2, 2, AnimeStatus::Airing));
        QVERIFY(fixture.add(kTwo, QStringLiteral("Frieren 2"), 2));
        QVERIFY(app.relate(kOne, kTwo, QStringLiteral("SEQUEL")));
        app.page->open(kOne);
        QCOMPARE(app.page->primaryAction(), Action::Upcoming);
        QVERIFY(app.page->nextSeason().isEmpty());
        app.showHome();
        QVERIFY(app.home->featured().isEmpty());
        QCOMPARE(app.home->nextShelf()->rowCount(), 0);
    }

    // Kept for later, its sequel is still what the page of the first goes on with; the home does
    // not push it.
    void aSequelForLaterStaysOffTheHome() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 2, 2));
        QVERIFY(fixture.add(kTwo, QStringLiteral("Frieren 2"), 2));
        QVERIFY(app.relate(kOne, kTwo, QStringLiteral("SEQUEL")));
        app.showHome();
        QCOMPARE(app.featured("slug"), kTwo);
        QVERIFY(fixture.service->saveForLater(**fixture.repo->anime(kTwo)));
        QTRY_VERIFY(app.home->featured().isEmpty());
        app.page->open(kOne);
        QCOMPARE(app.page->primaryText(), QStringLiteral("Seguir con Frieren 2"));
    }

    // The home shows what was last watched, not what has the newest file, and after the last
    // episode of a season, the next one.
    void theHomeGoesOnWithWhatWasLastWatched() {
        App app;
        auto& fixture = app.fixture;
        const auto old = QStringLiteral("old");
        const auto fresh = QStringLiteral("fresh");
        QVERIFY(fixture.add(old, QStringLiteral("Old"), 3, 1));
        QVERIFY(fixture.add(fresh, QStringLiteral("Fresh"), 3));
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 2, 1));
        QVERIFY(fixture.add(kTwo, QStringLiteral("Frieren 2"), 2));
        for (const auto& slug : {old, fresh, kOne}) {
            QVERIFY(!fixture.keep(slug, 2).isEmpty());
        }
        fixture.keep(fresh, 1);
        QVERIFY(app.relate(kOne, kTwo, QStringLiteral("SEQUEL")));
        QVERIFY(app.lastWatched(old, 5000) && app.lastWatched(kOne, 9000));
        app.showHome();
        QCOMPARE(app.featured("slug"), kOne);
        QCOMPARE(app.featured("action"), QStringLiteral("play"));
        QCOMPARE(app.featured("actionText"), QStringLiteral("Ver ep. 2"));
        QCOMPARE(app.home->readyCount(), 3);
        QCOMPARE(app.home->readyShelf()->rowCount(), 2);

        // Its last episode seen: the sequel, not on disk, opens.
        QVERIFY(fixture.service->markWatched(kOne, 2));
        QTRY_COMPARE(app.featured("slug"), kTwo);
        QCOMPARE(app.featured("action"), QStringLiteral("open"));
        QCOMPARE(app.featured("actionText"), QStringLiteral("Ver ficha"));
        QCOMPARE(app.featured("detail"), QStringLiteral("Secuela de Frieren"));
        QCOMPARE(app.home->readyShelf()->rowCount(), 2); // all of what is on disk
        QCOMPARE(app.home->nextShelf()->rowCount(), 0);  // it is above
        // On disk, it plays.
        fixture.keep(kTwo, 1);
        fixture.service->announce(kTwo);
        QTRY_COMPARE(app.featured("action"), QStringLiteral("play"));
        QCOMPARE(app.featured("slug"), kTwo);
        QCOMPARE(app.featured("actionText"), QStringLiteral("Ver ep. 1"));
        // Something else watched after: that, and the sequel waits with the rest.
        QVERIFY(fixture.repo->clearEpisodeFile(kTwo, 1));
        QVERIFY(app.lastWatched(kOne, 9000) && app.lastWatched(old, 12'000));
        fixture.service->announce(kTwo);
        fixture.service->announce(kOne);
        fixture.service->announce(old);
        QTRY_COMPARE(app.featured("slug"), old);
        QCOMPARE(slugs(*app.home->nextShelf()), QStringList{kTwo});
        QCOMPARE(app.home->nextShelf()->cards().first().caption,
                 QStringLiteral("Secuela de Frieren"));
        // Queued, it is on its way: no longer to be decided.
        fixture.manager->start(true);
        QVERIFY(fixture.manager->enqueue(kTwo, 1, QStringLiteral("Frieren 2"),
                                         downloads::TaskOrigin::Manual,
                                         downloads::EnqueuePolicy::EnqueueOnly));
        QTRY_COMPARE(app.home->nextShelf()->rowCount(), 0);
    }

    void anArchivedStoryIsNotBroughtUp() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 1, 1));
        QVERIFY(fixture.add(kTwo, QStringLiteral("Frieren 2"), 1));
        QVERIFY(app.relate(kOne, kTwo, QStringLiteral("SEQUEL")));
        app.showHome();
        QCOMPARE(app.featured("slug"), kTwo);
        QVERIFY(fixture.service->archive(kTwo, true));
        QTRY_VERIFY(app.home->featured().isEmpty());
        app.page->open(kOne);
        QCOMPARE(app.page->primaryAction(), Action::Download);
        QVERIFY(fixture.service->archive(kOne, true)); // both put away: from there, it goes on
        QCOMPARE(app.page->primaryAction(), Action::NextSeason);
        QTRY_VERIFY(app.home->featured().isEmpty());
    }

    // Everything that reads what is followed leaves out what is kept for later.
    void nothingFollowsWhatIsForLater() {
        App app;
        auto& fixture = app.fixture;
        auto& repo = *fixture.repo;
        const auto slug = QStringLiteral("airing");
        QVERIFY(fixture.add(slug, QStringLiteral("Airing"), 4, 0, AnimeStatus::Airing));
        QVERIFY(repo.setFlag(slug, library::Flag::AutoDownload, true));
        app.showHome();
        const auto count = [&app](LibraryModel::Filter filter) {
            return app.home->filterCounts().at(static_cast<int>(filter));
        };
        QCOMPARE(app.home->downloadCount(), 1);
        QCOMPARE(app.home->pendingCount(), 4);
        QCOMPARE(repo.followedSlugs()->size(), 1);
        QCOMPARE(repo.followedEntries()->size(), 1);
        QCOMPARE(count(LibraryModel::Filter::WatchLater), 0);
        QVERIFY(!app.home->followedText().isEmpty());

        app.page->open(slug);
        QVERIFY(app.page->notify() && app.page->autoDownload());
        app.page->setWatchLater(true);
        QVERIFY(app.page->watchLater());
        QVERIFY(!app.page->notify() && !app.page->autoDownload());
        QTRY_COMPARE(app.home->downloadCount(), 0);
        QCOMPARE(app.home->pendingCount(), 0);
        QCOMPARE(app.home->downloadPendingOf(slug), QString());
        QVERIFY(repo.followedSlugs()->isEmpty() && repo.followedEntries()->isEmpty());
        QCOMPARE(count(LibraryModel::Filter::WatchLater), 1);
        QCOMPARE(count(LibraryModel::Filter::All), 1);
        QCOMPARE(app.home->followedText(), QString());
        app.home->setFilter(LibraryModel::Filter::WatchLater);
        QCOMPARE(app.home->slugAt(0), slug);
        // A file it already had does not bring it to "Para ver" either.
        fixture.keep(slug, 1);
        fixture.service->announce(slug);
        QTRY_VERIFY(app.home->index(0).data(LibraryModel::ReadyRole).toBool());
        QCOMPARE(app.home->readyCount(), 0);

        // It keeps what it had for when it is followed again.
        app.page->setWatchLater(false);
        QVERIFY(app.page->notify() && app.page->autoDownload());
        QTRY_COMPARE(app.home->downloadCount(), 1);
    }

    // Today's agenda and "Solo los que sigo".
    void theScheduleLeavesItOut() {
        HttpTestServer server;
        QVERIFY(server.listen());
        const auto now = QDateTime::currentDateTime();
        const auto aired = (now.time() > QTime(0, 1) ? QDateTime(now.date(), QTime(0, 0, 30)) : now)
                               .toUTC()
                               .toString(Qt::ISODateWithMs);
        const auto slug = QStringLiteral("airing");
        const QJsonObject entry{
            {QStringLiteral("anime"),
             summary(slug, QStringLiteral("Airing"), QStringLiteral("AIRING"))},
            {QStringLiteral("latestEpisode"), QJsonObject{{QStringLiteral("id"), slug},
                                                          {QStringLiteral("number"), 3},
                                                          {QStringLiteral("publishedAt"), aired}}},
            {QStringLiteral("basisPublishedAt"), aired},
            {QStringLiteral("isFinalEpisode"), false}};
        server.json("/api/v1/schedule",
                    QJsonDocument(QJsonObject{{QStringLiteral("data"), QJsonArray{entry}},
                                              {QStringLiteral("meta"),
                                               QJsonObject{{QStringLiteral("fetchedAt"), aired},
                                                           {QStringLiteral("nextRefreshAt"), aired},
                                                           {QStringLiteral("stale"), false}}}})
                        .toJson());
        App app(server.url(QStringLiteral("/api/v1/")));
        QVERIFY(app.fixture.add(slug, QStringLiteral("Airing"), 4, 0, AnimeStatus::Airing));
        app.showHome();
        app.home->start();
        const auto today = [&app] {
            const auto agenda = app.home->agenda();
            return agenda.isEmpty()
                       ? -1
                       : agenda.first().toMap().value(QStringLiteral("items")).toList().size();
        };
        QTRY_COMPARE(today(), 1);
        const auto followed = [&app] {
            return app.home->weeklySchedule().first().toMap().value(QStringLiteral("followed"));
        };
        QVERIFY(followed().toBool());
        QVERIFY(app.fixture.service->saveForLater(**app.fixture.repo->anime(slug)));
        QTRY_COMPARE(today(), 0);
        QVERIFY(!followed().toBool());
        QVERIFY(
            app.home->weeklySchedule().first().toMap().value(QStringLiteral("inLibrary")).toBool());
        QVERIFY(app.fixture.service->follow(slug));
        QTRY_COMPARE(today(), 1);
    }

    // The background refresh of one for later brings no notice and no season; started, both.
    void itsRefreshBringsNothing() {
        HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kOne, QStringLiteral("Frieren"), QStringLiteral("AIRING"), 3,
              {{QStringLiteral("SEQUEL"), kTwo, QStringLiteral("Frieren 2")}});
        serve(server, kTwo, QStringLiteral("Frieren 2"), QStringLiteral("FINISHED"), 1);
        App app(server.url(QStringLiteral("/api/v1/")));
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 2, 0, AnimeStatus::Airing));
        QVERIFY(fixture.repo->setFlag(kOne, library::Flag::AutoDownload, true));
        QVERIFY(fixture.repo->setWatchLater(kOne, true));
        QSignalSpy episodes(fixture.service.get(), &library::LibraryService::newEpisodes);
        QSignalSpy members(fixture.service.get(), &library::LibraryService::newFranchiseMembers);
        QVERIFY(fixture.db->run(QStringLiteral("UPDATE anime SET refreshed_at = 1000")));
        fixture.service->sweep();                              // it is due, as any other
        QTRY_COMPARE(fixture.repo->episodes(kOne)->size(), 3); // its list is kept up to date
        QTRY_VERIFY(!fixture.service->isRefreshing(kOne));
        QCOMPARE(episodes.size(), 0);
        QCOMPARE(members.size(), 0);
        QVERIFY(!(*fixture.repo->anime(kTwo)) || !(*fixture.repo->anime(kTwo))->inLibrary);
        QCOMPARE((*fixture.repo->entry(kOne))->newEpisodes, 0);

        // Followed, its season comes.
        QVERIFY(fixture.service->follow(kOne));
        QTRY_VERIFY(*fixture.repo->anime(kTwo) && (*fixture.repo->anime(kTwo))->inLibrary);
    }

    // Playing, downloading or marking an episode starts it; so does asking for its notices.
    void startingItEndsTheWait_data() {
        QTest::addColumn<int>("how");
        QTest::newRow("play") << 0;
        QTest::newRow("download") << 1;
        QTest::newRow("mark as watched") << 2;
        QTest::newRow("notices") << 3;
        QTest::newRow("new episodes") << 4;
        QTest::newRow("the player says it is watched") << 5;
    }
    void startingItEndsTheWait() {
        QFETCH(int, how);
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 3, 0, AnimeStatus::Airing));
        fixture.keep(kOne, 1);
        fixture.manager->start(true);
        QVERIFY(fixture.repo->setWatchLater(kOne, true));
        app.page->open(kOne);
        QVERIFY(app.page->watchLater());
        switch (how) {
        case 0:
            app.page->play(1);
            break;
        case 1:
            app.page->download(2);
            break;
        case 2:
            app.page->markWatched(1);
            break;
        case 3:
            app.page->setNotify(true);
            break;
        case 4:
            app.page->setAutoDownload(true);
            break;
        default:
            QVERIFY(fixture.repo->setWatchState(kOne, 1, library::WatchState::Watching, 200'000,
                                                1'440'000));
            fixture.service->announce(kOne);
            break;
        }
        QVERIFY(!app.page->watchLater());
        QVERIFY(app.page->notify());
        QCOMPARE(fixture.repo->followedSlugs()->size(), 1);
    }

    // The catalog's bookmark is another thing: it follows. Kept for later from its page, an
    // anime joins the library without that.
    void keptFromTheCatalog() {
        HttpTestServer server;
        QVERIFY(server.listen());
        serve(server, kOne, QStringLiteral("Frieren"), QStringLiteral("AIRING"), 3,
              {{QStringLiteral("SEQUEL"), kTwo, QStringLiteral("Frieren 2")}});
        App app(server.url(QStringLiteral("/api/v1/")));
        auto& repo = *app.fixture.repo;
        QSignalSpy added(app.page.get(), &AnimeView::addedToLibrary);
        app.page->open(kOne);
        QTRY_VERIFY(app.page->loaded() && !app.page->refreshing());
        app.page->setWatchLater(true);
        QVERIFY(app.page->inLibrary() && app.page->watchLater());
        QCOMPARE(added.size(), 1);
        QTRY_VERIFY(!app.fixture.service->isRefreshing(kOne));
        QVERIFY(repo.followedSlugs()->isEmpty());
        QVERIFY(!(*repo.anime(kTwo))->inLibrary); // its season did not come with it

        // Out of the library and back with "Deshacer": as it was, its audio too.
        app.page->setAudio(AnimeView::Audio::Dubbed);
        app.page->setInLibrary(false);
        QVERIFY(!app.page->inLibrary() && !app.page->watchLater());
        app.page->undo();
        QVERIFY(app.page->inLibrary() && app.page->watchLater());
        QCOMPARE(app.page->audio(), AnimeView::Audio::Dubbed);

        app.page->markAllWatched();
        QVERIFY(!app.page->watchLater());
        app.page->undo();
        QVERIFY(app.page->watchLater());
        app.page->setInLibrary(false);
        app.page->setInLibrary(true); // the bookmark
        QVERIFY(!app.page->watchLater() && app.page->notify());
    }

    // The audio of a series rules every download of it, by hand or not; the others keep the one
    // of Ajustes.
    void aSeriesAudioRulesItsDownloads() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 4));
        QVERIFY(fixture.add(kTwo, QStringLiteral("Other"), 1));
        fixture.manager->start(true);
        app.page->open(kOne);
        QCOMPARE(app.page->audio(), AnimeView::Audio::FromSettings);
        QCOMPARE(app.page->audioChoices().first(), QStringLiteral("Según Ajustes · Subtitulado"));
        app.settings->setDubbed(true);
        QCOMPARE(app.page->audioChoices(),
                 (QStringList{QStringLiteral("Según Ajustes · Doblado"),
                              QStringLiteral("Subtitulado"), QStringLiteral("Doblado")}));
        const auto audio_of = [&fixture](const QString& slug, double number) {
            const auto task = fixture.manager->activeTaskFor(slug, number);
            return task ? std::optional(task->audio) : std::nullopt;
        };
        app.page->download(1);
        QCOMPARE(audio_of(kOne, 1), api::Audio::Sub); // the fixture's settings
        app.page->setAudio(AnimeView::Audio::Dubbed);
        QCOMPARE(app.page->audio(), AnimeView::Audio::Dubbed);
        app.page->download(2);
        QCOMPARE(audio_of(kOne, 2), api::Audio::Dub);
        QVERIFY(fixture.manager->enqueue(kOne, 3, QStringLiteral("Frieren"),
                                         downloads::TaskOrigin::Automatic));
        QCOMPARE(audio_of(kOne, 3), api::Audio::Dub);
        // One asked from the browser as well, whatever the device's profile said.
        QVERIFY(fixture.manager->enqueueMany(
            kOne, {4}, QStringLiteral("Frieren"), downloads::TaskOrigin::Manual,
            QStringLiteral("0193e8a0-0000-7000-8000-000000000001"),
            downloads::DownloadSettings{.directory = fixture.downloads}));
        QCOMPARE(audio_of(kOne, 4), api::Audio::Dub);
        QVERIFY(fixture.manager->enqueue(kTwo, 1, QStringLiteral("Other"),
                                         downloads::TaskOrigin::Manual));
        QCOMPARE(audio_of(kTwo, 1), api::Audio::Sub);
        app.page->setAudio(AnimeView::Audio::FromSettings);
        QVERIFY(!(*fixture.repo->anime(kOne))->audio);
    }

    void sharesItsPageAndWhatIsFollowed() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(QStringLiteral("b"), QStringLiteral("[Zeta]"), 3, 1));
        QVERIFY(
            fixture.add(QStringLiteral("a"), QStringLiteral("Beta"), 3, 0, AnimeStatus::Airing));
        QVERIFY(fixture.add(QStringLiteral("c"), QStringLiteral("Seen"), 3, 3));
        QVERIFY(fixture.add(QStringLiteral("d"), QStringLiteral("Not begun"), 3));
        app.page->open(QStringLiteral("sousou-no-frieren"));
        QCOMPARE(app.page->shareUrl(),
                 QStringLiteral("https://animehub.duardo.dev/anime/sousou-no-frieren"));
        app.showHome();
        QCOMPARE(app.home->followedText(),
                 QStringLiteral("Beta · https://animehub.duardo.dev/anime/a\n"
                                "[Zeta] · https://animehub.duardo.dev/anime/b"));
    }

    // One file in use does not cost the undo of the others.
    void cleaningAnAnimeUndoesWhatWent() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.add(kOne, QStringLiteral("Frieren"), 2, 2));
        const auto playing = fixture.keep(kOne, 1);
        const auto idle = fixture.keep(kOne, 2);
        fixture.open_files.insert(playing);
        app.page->open(kOne);
        QSignalSpy undoable(app.page.get(), &AnimeView::undoable);
        app.page->trashWatched();
        QCOMPARE(undoable.size(), 1);
        QCOMPARE(undoable.first().first().toString(),
                 QStringLiteral("1 episodio en la Papelera · ") + app::display::bytes(1000) +
                     QStringLiteral(". Un archivo sigue en el disco: está en uso."));
        QVERIFY(!QFile::exists(idle) && QFile::exists(playing));
        app.page->undo();
        QVERIFY(QFile::exists(idle));
        QCOMPARE(app.page->onDiskCount(), 2);
    }

    void aThousandAnime() {
        App app;
        auto& fixture = app.fixture;
        QVERIFY(fixture.db->run(QStringLiteral("PRAGMA synchronous = OFF")));
        for (int i = 0; i < 1000; ++i) {
            const auto slug = QStringLiteral("anime-%1").arg(i);
            QVERIFY(fixture.add(slug, QStringLiteral("Anime %1").arg(i), 2, i % 2 == 0 ? 2 : 0));
            if (i % 2 == 1) {
                QVERIFY(app.relate(QStringLiteral("anime-%1").arg(i - 1), slug,
                                   QStringLiteral("SEQUEL")));
            }
        }
        QElapsedTimer clock;
        clock.start();
        app.showHome();
        const auto built = clock.nsecsElapsed();
        QCOMPARE(app.home->nextShelf()->rowCount(), 499);
        QSignalSpy changed(app.home.get(), &LibraryModel::entriesChanged);
        fixture.service->announce(QStringLiteral("anime-7"));
        clock.restart();
        QVERIFY(changed.wait());
        const auto applied = clock.nsecsElapsed();
        clock.restart();
        app.page->open(QStringLiteral("anime-0"));
        const auto opened = clock.nsecsElapsed();
        QCOMPARE(app.page->primaryAction(), Action::NextSeason);
        qInfo("1000 anime: home %.1f ms, one change %.1f ms (40 of them waiting), page %.1f ms",
              built / 1e6, applied / 1e6, opened / 1e6);
    }
};

QTEST_GUILESS_MAIN(WatchNextTest)
#include "watch_next_test.moc"
