// What the library tells as new: every episode that comes out after its work was followed, once,
// and none that was out before, whatever is cut, closed, moved or asked meanwhile. And what he
// takes back, in any order with all of it (aRandomWalkTellsAndTakesBack). The server's
// time is `server_->now`; this computer's follows it, `skew_` away.

#include "app/library_model.h"
#include "downloads/aria2.h"
#include "downloads/download_manager.h"
#include "fake_api.h"
#include "library/library_repository.h"
#include "library/library_service.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QSqlRecord>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <utility>

using namespace animehub;
using namespace animehub::library;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;
using app::LibraryModel;
using testing::FakeApi;

namespace {

constexpr qint64 kMinute = 60'000;
constexpr qint64 kHour = 60 * kMinute;
constexpr qint64 kDay = 24 * kHour;
constexpr int kLate = 60'000; // an answer that never comes: what waits for it is closed first

// Counts the requests on their way.
class Network final : public QNetworkAccessManager {
public:
    int waiting = 0;

protected:
    QNetworkReply* createRequest(Operation operation, const QNetworkRequest& request,
                                 QIODevice* body) override {
        auto* reply = QNetworkAccessManager::createRequest(operation, request, body);
        ++waiting;
        connect(reply, &QNetworkReply::finished, this, [this] { --waiting; });
        return reply;
    }
};

// The library as a person has it, value by value: what is empty, or as it is of a work nobody has
// touched, is left out, and so is what only says what was fetched or told.
using Cells = QMap<QString, QString>;

Cells cellsOf(const storage::Database& db) {
    static const QList<std::pair<QString, QString>> tables{
        {u"anime"_s, u"SELECT slug, in_library, archived, added_at, watch_later, favorite, "
                     "notify = 0 AS muted, auto_download, score, note, audio, keep_ahead, "
                     "last_activity_at FROM anime"_s},
        {u"episode"_s, u"SELECT slug || '/' || number, state, position_ms, state_at, duration_ms "
                       "FROM episode"_s},
        {u"viewing"_s, u"SELECT slug || '/' || id, * FROM viewing"_s},
        {u"up_next"_s, u"SELECT slug || '/' || number, position, added_at FROM up_next"_s},
        {u"file"_s, u"SELECT slug || '/' || number, file_id FROM episode_file"_s},
        {u"hand"_s, u"SELECT substr(name, 9) || '/', 1 AS his FROM maintenance WHERE name LIKE "
                    "'by_hand/%'"_s},
        {u"out"_s, u"SELECT slug || '/', 1 AS excluded FROM personal_exclusion"_s},
        {u"franchise"_s, u"SELECT id, * FROM franchise"_s},
        {u"member"_s, u"SELECT franchise_id || '/' || slug, * FROM franchise_member"_s},
        {u"relation"_s, u"SELECT source_slug || '/' || target_slug, 1 AS related FROM "
                        "anime_relation"_s},
    };
    Cells cells;
    for (const auto& [table, sql] : tables) {
        auto rows = db.run(sql);
        if (!rows) {
            qFatal("%s: %s", qPrintable(table), qPrintable(rows.error().message));
        }
        while (rows->next()) {
            for (int column = 1; column < rows->record().count(); ++column) {
                const auto value = rows->value(column).toString();
                if (!value.isEmpty() && value != u"0") {
                    cells.insert(table + u'/' + rows->value(0).toString() + u'/' +
                                     rows->record().fieldName(column),
                                 value);
                }
            }
        }
    }
    return cells;
}

// The downloads there are, and those going of a work that is not in the library. `rows`, each of
// them whole, but for when it was last written.
struct Asked {
    QStringList all;
    QStringList astray;
    QMap<qint64, QString> rows;

    bool operator==(const Asked&) const = default;
};
Asked askedOf(const storage::Database& db) {
    Asked asked;
    auto rows = db.run(u"SELECT d.slug || '/' || d.number || '/' || d.state, "
                       "d.state NOT IN ('completed', 'cancelled') AND "
                       "COALESCE(a.in_library, 0) = 0 FROM download d LEFT JOIN anime a ON "
                       "a.slug = d.slug ORDER BY d.id"_s);
    while (rows && rows->next()) {
        (rows->value(1).toBool() ? asked.astray : asked.all).append(rows->value(0).toString());
    }
    asked.all += asked.astray;
    auto whole = db.run(u"SELECT * FROM download"_s);
    while (whole && whole->next()) {
        QStringList row;
        for (int column = 0; column < whole->record().count(); ++column) {
            if (const auto name = whole->record().fieldName(column); name != u"updated_at") {
                row << name + u'=' + whole->value(column).toString();
            }
        }
        asked.rows.insert(whole->value(u"id"_s).toLongLong(), row.join(u' '));
    }
    return asked;
}

} // namespace

class LibraryNewsTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;
    std::unique_ptr<FakeApi> server_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<LibraryRepository> repository_;
    std::unique_ptr<Network> network_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<LibraryService> service_;
    // The queue, stopped, and the cards of the window, of whoever asks for them.
    std::unique_ptr<downloads::DownloadRepository> queue_;
    std::unique_ptr<downloads::Aria2> aria_;
    std::unique_ptr<downloads::mega::Api> mega_;
    std::unique_ptr<downloads::pixeldrain::Api> pixeldrain_;
    std::unique_ptr<downloads::DownloadManager> manager_;
    std::unique_ptr<LibraryModel> cards_;
    QList<std::pair<QString, double>> told_;
    QList<std::pair<QString, double>> downloaded_; // by themselves
    bool spoken_ = false;                          // the server has said the time in this run
    qint64 skew_ = 0;   // how far this computer's clock is from the right time
    qint64 booted_ = 0; // when it started, by the right time
    int held_ = 0;      // answers of this run that will not come
    int run_ = 0;       // how many times AnimeHub has started
    bool goes_ = false; // what is asked to download goes in line, or is left for later

    [[nodiscard]] LibraryService::MaintenancePolicy policy() const {
        LibraryService::MaintenancePolicy policy{
            .startupSweepDelay = 0ms,
            .sweepInterval = 1h,
            .sweepSpacing = 0ms,
            .finishedSweepSpacing = 0ms,
            .franchiseExpansionSpacing = 0ms,
            .homeInterval = 1h,
            .changesInterval = 1h,
            .changesRetry = 1h,
            .now =
                [this] {
                    return QDateTime::fromMSecsSinceEpoch(server_->now + skew_, QTimeZone::UTC);
                },
        };
        policy.uptime = [this] { return server_->now - booted_; };
        return policy;
    }

    void start(std::chrono::milliseconds home = 1h) {
        start(policy(), home);
    }
    void start(const LibraryService::MaintenancePolicy& policy,
               std::chrono::milliseconds home = 1h) {
        stop();
        booted_ = server_->now - 5 * kMinute;
        repository_ = std::make_unique<LibraryRepository>(*database_);
        network_ = std::make_unique<Network>();
        api_ = std::make_unique<api::ApiClient>(
            *network_, api::ApiClient::Options{.baseUrl = server_->url(),
                                               .cacheDirectory = root_->filePath(u"cache"_s),
                                               .userAgent = QByteArray::number(++run_)});
        service_ = std::make_unique<LibraryService>(*repository_, *api_);
        connect(service_.get(), &LibraryService::newEpisodes, this,
                [this](const QString& slug, const QList<double>& numbers) {
                    for (const auto number : numbers) {
                        told_.append({slug, number});
                        // What AppController does with them.
                        if ((*repository_->anime(slug))->autoDownload) {
                            downloaded_.append({slug, number});
                        }
                    }
                });
        spoken_ = false;
        connect(api_.get(), &api::ApiClient::answered, this, [this] { spoken_ = true; });
        service_->setMaintenancePolicy(policy);
        service_->startWatching(home);
    }
    void openWindow() {
        queue_ = std::make_unique<downloads::DownloadRepository>(*database_);
        aria_ = std::make_unique<downloads::Aria2>(*network_, root_->filePath(u"missing.exe"_s),
                                                   QByteArray("test"));
        mega_ = std::make_unique<downloads::mega::Api>(*network_);
        pixeldrain_ = std::make_unique<downloads::pixeldrain::Api>(*network_);
        manager_ = std::make_unique<downloads::DownloadManager>(
            downloads::DownloadManager::Services{*api_, *aria_, *mega_, *pixeldrain_, *queue_,
                                                 *repository_},
            [this, folder = root_->filePath(u"Anime"_s)] { // forced, nothing starts either
                return downloads::DownloadSettings{
                    .directory = folder, .enqueueStartsQueue = goes_, .maxExtraForced = 0};
            });
        manager_->setQueueRunning(false);
        manager_->start(true);
        cards_ = std::make_unique<LibraryModel>(*service_, *manager_, *api_);
    }
    void stop() {
        cards_.reset();
        if (manager_) {
            manager_->shutdown([] {});
        }
        manager_.reset();
        pixeldrain_.reset();
        mega_.reset();
        aria_.reset();
        queue_.reset();
        service_.reset();
        api_.reset();
        network_.reset();
        held_ = 0;
    }
    // Until nothing is on its way but what will not come, nor about to be asked.
    void settle() {
        const QDeadlineTimer limit(20s);
        for (int quiet = 0; quiet < 8 && !limit.hasExpired();) {
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            if (network_->waiting <= held_) {
                ++quiet;
            } else {
                quiet = 0;
                QThread::usleep(100);
            }
        }
        QVERIFY2(!limit.hasExpired(), "it never settles");
    }
    // An answer that will not come, if it is this run that waits for it.
    FakeApi::Response hold() {
        held_ += server_->server().requests().last().headers.value("user-agent").toInt() == run_;
        return {.delayMs = kLate};
    }

    [[nodiscard]] static AnimeRecord recordOf(const QString& slug) {
        AnimeRecord record;
        record.slug = record.title = slug;
        record.status = api::AnimeStatus::Airing;
        return record;
    }
    // A followed work of the library, with the episodes the server has.
    void own(const QString& slug, int episodes = 3) {
        server_->add(slug, u"AIRING"_s, episodes);
        QVERIFY(repository_->saveSnapshot(recordOf(slug)));
        QVERIFY(repository_->setInLibrary(slug, true));
        QList<api::Episode> known;
        for (int number = 1; number <= episodes; ++number) {
            known.append({.id = slug + QString::number(number), .number = double(number)});
        }
        QVERIFY(repository_->syncEpisodes(slug, known, false));
    }
    void upToDate() {
        QVERIFY(ChangeLog(*database_)
                    .advance({.text = server_->until(),
                              .ms = server_->now / FakeApi::kStep * FakeApi::kStep},
                             QDateTime::fromMSecsSinceEpoch(server_->now, QTimeZone::UTC)));
    }
    void withoutChanges() {
        server_->onChanges = [](const QString&) {
            return FakeApi::Response{.status = 404, .body = "{\"title\":\"Not Found\"}"};
        };
    }
    // An episode comes out, minutes away from whatever happened before and from what comes next.
    void out(const QString& slug, qint64 after = kMinute) {
        server_->now += after;
        server_->change(slug, 1);
        server_->now += kMinute;
    }
    // From here on, the page of a work or its episodes do not arrive.
    void cut(bool episodes) {
        server_->onWork = [this, episodes](const QString&,
                                           bool asked) -> std::optional<FakeApi::Response> {
            return asked == episodes ? std::optional(hold()) : std::nullopt;
        };
    }
    // The list of a work takes a moment from that page on.
    void slowFrom(int first) {
        server_->onWork = [this, first](const QString&,
                                        bool episodes) -> std::optional<FakeApi::Response> {
            const auto page = server_->server().requests().last().query.split('&').first();
            server_->delayMs = episodes && page.mid(5).toInt() >= first ? 100 : 0;
            return std::nullopt;
        };
    }
    [[nodiscard]] qsizetype askedFor(const QString& slug, int page) const {
        return std::ranges::count_if(server_->server().requests(), [&](const auto& request) {
            return request.path == "/api/v1/anime/" + slug.toUtf8() + "/episodes" &&
                   request.query.split('&').first() == "page=" + QByteArray::number(page);
        });
    }
    void recentAtHome(const QList<std::pair<QString, qint64>>& episodes) {
        QJsonArray recent;
        for (const auto& [slug, published] : episodes) {
            recent.append(QJsonObject{
                {u"anime"_s, QJsonObject{{u"id"_s, slug},
                                         {u"slug"_s, slug},
                                         {u"title"_s, slug},
                                         {u"status"_s, u"AIRING"_s},
                                         {u"mature"_s, false}}},
                {u"episode"_s, QJsonObject{{u"id"_s, slug + u"-home"},
                                           {u"number"_s, server_->works.value(slug).episodes},
                                           {u"publishedAt"_s, FakeApi::text(published)}}}});
        }
        const auto body =
            QJsonDocument(QJsonObject{{u"data"_s, QJsonObject{{u"featured"_s, QJsonArray{}},
                                                              {u"recentEpisodes"_s, recent},
                                                              {u"recentAnime"_s, QJsonArray{}}}}})
                .toJson();
        server_->onHome = [body] { return FakeApi::Response{.body = body}; };
    }

    [[nodiscard]] static QList<double> of(const QString& slug,
                                          const QList<std::pair<QString, double>>& episodes) {
        QList<double> numbers;
        for (const auto& [whose, number] : episodes) {
            if (whose == slug) {
                numbers.append(number);
            }
        }
        std::ranges::sort(numbers);
        return numbers;
    }
    [[nodiscard]] QList<double> toldOf(const QString& slug) const {
        return of(slug, told_);
    }
    // The ones that count as new.
    [[nodiscard]] QList<double> newOf(const QString& slug) const {
        QList<double> numbers;
        for (const auto& episode : repository_->episodes(slug).value_or(QList<EpisodeRecord>{})) {
            if (episode.isNew) {
                numbers.append(episode.number);
            }
        }
        return numbers;
    }
    // His page looks at the work now.
    void look(const QString& slug) {
        settle();
        service_->refreshShown(slug, this, [](const api::Result<api::AnimeDetail>&) {});
        settle();
    }
    [[nodiscard]] int countOf(const QString& slug) const {
        const auto entry = repository_->entry(slug);
        return entry && *entry ? (*entry)->newEpisodes : -1;
    }
    [[nodiscard]] QSet<QString> joined() const {
        return ChangeLog(*database_).joined().value_or(QSet<QString>{u"?"_s});
    }

private slots:
    void init() {
        root_ = std::make_unique<QTemporaryDir>();
        server_ = std::make_unique<FakeApi>();
        QVERIFY(server_->listen());
        // A minute past the half hour, not before what the library writes by the real clock.
        server_->now = (storage::nowMs() / FakeApi::kStep + 1) * FakeApi::kStep + kMinute;
        auto opened = storage::Database::open(root_->filePath(u"library.sqlite3"_s));
        QVERIFY(opened);
        database_ = std::move(*opened);
        repository_ = std::make_unique<LibraryRepository>(*database_);
        told_.clear();
        downloaded_.clear();
        skew_ = 0;
        goes_ = false;
    }
    void cleanup() {
        stop();
        repository_.reset();
        database_.reset();
        server_.reset();
        root_.reset();
    }

    // RED ZONE. Added and cut before its first list is in; closed, and an episode comes out minutes
    // later. At the next start the home may be the first to speak, with something even newer.
    void whatComesOutAfterACutJoinIsToldOnce_data() {
        QTest::addColumn<bool>("answers");
        QTest::addColumn<bool>("homeFirst");
        QTest::addColumn<bool>("episodes");
        QTest::addColumn<qint64>("jump");
        for (const bool answers : {true, false}) {
            for (const bool home_first : {true, false}) {
                for (const bool episodes : {true, false}) {
                    for (const qint64 hours : {0, 2, -2}) {
                        QTest::addRow("%s, %s first, cut at its %s, clock %+lld h",
                                      answers ? "/changes" : "404", home_first ? "home" : "changes",
                                      episodes ? "episodes" : "page", static_cast<long long>(hours))
                            << answers << home_first << episodes << hours * kHour;
                    }
                }
            }
        }
    }
    void whatComesOutAfterACutJoinIsToldOnce() {
        QFETCH(const bool, answers);
        QFETCH(const bool, homeFirst);
        QFETCH(const bool, episodes);
        QFETCH(const qint64, jump);
        own(u"other"_s);
        if (answers) {
            upToDate();
        } else {
            withoutChanges();
        }
        server_->add(u"new"_s, u"AIRING"_s, 4);
        start();
        QTRY_COMPARE(server_->sinces.size(), 1);
        settle();
        out(u"new"_s); // the fifth, before he adds it
        skew_ += jump;
        cut(episodes);
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QTRY_COMPARE(held_, 1);
        stop();
        server_->onWork = {};
        out(u"new"_s, 13 * kMinute);
        recentAtHome({{u"new"_s, server_->works[u"new"_s].publishedAt.value(6)},
                      {u"stranger"_s, server_->now}});
        server_->now += 20 * kMinute;

        start(homeFirst ? 0ms : 1h);
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 6);
        settle();
        QCOMPARE(toldOf(u"new"_s), QList<double>{6});
        QCOMPARE(countOf(u"new"_s), 1);
        QVERIFY(joined().isEmpty());
        start(0ms);
        QTRY_COMPARE(server_->homes, homeFirst ? 2 : 1);
        settle();
        QCOMPARE(told_.size(), 1);
    }

    // RED ZONE. Added with nobody to say what time it is: the first answer puts it right, in the
    // same run or, by this computer's clock, in the next.
    void aJoinBeforeAnyAnswerIsPlacedByTheFirst_data() {
        QTest::addColumn<bool>("closed");
        QTest::addColumn<qint64>("jump");
        QTest::addColumn<QList<double>>("told");
        QTest::newRow("open") << false << qint64{0} << QList<double>{6};
        QTest::newRow("open, clock +2 h") << false << 2 * kHour << QList<double>{6};
        QTest::newRow("open, clock -2 h") << false << -2 * kHour << QList<double>{6};
        QTest::newRow("closed") << true << qint64{0} << QList<double>{6};
        // Nothing says when it was: one too many, and none missed.
        QTest::newRow("closed, clock -2 h") << true << -2 * kHour << QList<double>{5, 6};
    }
    void aJoinBeforeAnyAnswerIsPlacedByTheFirst() {
        QFETCH(const bool, closed);
        QFETCH(const qint64, jump);
        QFETCH(const QList<double>, told);
        own(u"other"_s);
        upToDate();
        skew_ = -37 * kMinute; // wrong all along
        server_->add(u"new"_s, u"AIRING"_s, 4);
        out(u"new"_s);
        const auto down = [] { return FakeApi::Response{.drop = true}; };
        server_->onHome = down;
        server_->onChanges = [down](const QString&) { return down(); };
        server_->onWork = [down](const QString&, bool) { return down(); };
        start(0ms);
        settle();
        QVERIFY(service_->add(recordOf(u"new"_s)));
        settle();
        skew_ += jump;
        out(u"new"_s, 9 * kMinute);
        server_->onHome = {};
        server_->onChanges = {};
        server_->onWork = {};
        if (closed) {
            start();
        } else {
            service_->checkNow();
        }
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 6);
        settle();
        QCOMPARE(toldOf(u"new"_s), told);
        QCOMPARE(countOf(u"new"_s), told.size());
    }

    // No Date, or one nobody can read: nothing is missed, and what came out in the day before he
    // added it may be told, once.
    void withoutADateNothingIsMissed_data() {
        QTest::addColumn<QByteArray>("date");
        QTest::addColumn<qint64>("skew");
        for (const qint64 hours : {0, 12, -12}) {
            QTest::addRow("none, clock %+lld h", static_cast<long long>(hours))
                << QByteArray() << hours * kHour;
        }
        QTest::newRow("unreadable") << QByteArray("a while ago") << qint64{0};
    }
    void withoutADateNothingIsMissed() {
        QFETCH(const QByteArray, date);
        QFETCH(const qint64, skew);
        server_->date = [date] { return date; };
        skew_ = skew;
        own(u"other"_s);
        upToDate();
        server_->add(u"new"_s, u"AIRING"_s, 4);
        out(u"new"_s);           // the fifth, two days before
        out(u"new"_s, 2 * kDay); // the sixth, a minute before
        start();
        settle();
        cut(true);
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QTRY_COMPARE(held_, 1);
        stop();
        server_->onWork = {};
        out(u"new"_s);
        start();
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 7);
        settle();
        const auto told = toldOf(u"new"_s);
        QCOMPARE(told.count(7), 1);
        QVERIFY(told.count(6) <= 1);
        QVERIFY(!told.contains(5));
        start();
        settle();
        QCOMPARE(toldOf(u"new"_s), told);
    }

    // RED ZONE. The moment is the server's: what it says, and the time gone by since, the time
    // asleep included. This computer's clock has no part in it.
    void theLogKnowsWhenAWorkJoined() {
        const auto at = [](qint64 ms) {
            return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC);
        };
        const auto when = [this](const QString& slug) {
            const auto joined = ChangeLog(*database_).joined(slug);
            return joined ? joined->value_or(-1) : -2;
        };
        for (const auto* slug : {"early", "one", "two", "three", "four"}) {
            QVERIFY(repository_->saveSnapshot(recordOf(QString::fromLatin1(slug))));
        }
        constexpr qint64 kNow = 1'798'123'739'000;
        qint64 clock = 5000; // decades wrong
        qint64 uptime = 100;
        ChangeLog log(*database_);
        log.setClocks([&] { return at(clock); }, [&] { return uptime; });
        QVERIFY(log.join(u"early"_s, log.now()));
        uptime += kHour;
        clock -= 3000;
        QVERIFY(log.heard(at(kNow)));
        QCOMPARE(when(u"early"_s), kNow - kHour);
        QVERIFY(log.join(u"one"_s, log.now()));
        QCOMPARE(when(u"one"_s), kNow);
        clock += kDay; // moved by hand
        QVERIFY(log.join(u"two"_s, log.now()));
        QCOMPARE(when(u"two"_s), kNow);
        uptime += 8 * kHour; // asleep
        QVERIFY(log.join(u"three"_s, log.now()));
        QCOMPARE(when(u"three"_s), kNow + 8 * kHour);
        // An answer that comes late, or an old copy, does not take it back; a later one moves it.
        QVERIFY(log.heard(at(kNow)));
        QVERIFY(log.join(u"three"_s, log.now()));
        QCOMPARE(when(u"three"_s), kNow + 8 * kHour);
        QVERIFY(log.heard(at(kNow + 9 * kHour)));
        QVERIFY(log.join(u"four"_s, log.now()));
        QCOMPARE(when(u"four"_s), kNow + 9 * kHour);
        QCOMPARE(when(u"one"_s), kNow); // what was known stays
        QCOMPARE(when(u"early"_s), kNow - kHour);

        // One kept from before the first answer is put right as it is written.
        ChangeLog early(*database_);
        early.setClocks([&] { return at(clock); }, [&] { return uptime; });
        const auto since = early.now();
        QVERIFY(since.at < 0);
        uptime += kHour;
        clock -= kDay;
        QVERIFY(early.heard(at(kNow)));
        QVERIFY(early.join(u"one"_s, since));
        QCOMPARE(when(u"one"_s), kNow - kHour);

        // A second time that the database did not take leaves the first one.
        ChangeLog again(*database_);
        again.setClocks([&] { return at(clock); }, [&] { return uptime; });
        QVERIFY(again.join(u"two"_s, again.now()));
        uptime += kHour;
        clock += kHour;
        QVERIFY(!database_->transaction([&]() -> storage::Stored<void> {
            if (auto joined = again.join(u"two"_s, again.now()); !joined) {
                return {};
            }
            return std::unexpected(storage::StorageError{u"full"_s});
        }));
        QVERIFY(again.heard(at(kNow)));
        QCOMPARE(when(u"two"_s), kNow - kHour);

        const auto before = uptimeMs();
        QVERIFY(before > 0);
        QTRY_VERIFY(uptimeMs() > before);
    }

    // The Date is a whole second. An episode of the very second in which the work was added is told
    // even if it was a little before: one too many is better than one missed.
    void anEpisodeOfTheSameSecondIsTold() {
        own(u"other"_s);
        upToDate();
        server_->now = server_->now / 1000 * 1000 + 700;
        server_->add(u"new"_s, u"AIRING"_s, 1);
        auto& work = server_->works[u"new"_s];
        work.episodes = 4;
        work.publishedAt = {{2, server_->now - 1000}, // the second before
                            {3, server_->now - 400},  // the same, before
                            {4, server_->now + 200}}; // and after
        start();
        settle();
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 4);
        settle();
        QCOMPARE(toldOf(u"new"_s), (QList<double>{3, 4}));
    }

    // A copy kept by Cloudflare comes with its Age and the Date of now: they are not added.
    void theAgeOfACopyMovesNothing() {
        own(u"other"_s);
        upToDate();
        server_->age = 1800;
        server_->add(u"new"_s, u"AIRING"_s, 4);
        start();
        settle();
        cut(true);
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QTRY_COMPARE(held_, 1);
        stop();
        server_->onWork = {};
        out(u"new"_s, 5 * kMinute);
        start();
        QTRY_COMPARE(toldOf(u"new"_s), QList<double>{5});
    }

    // RED ZONE. His page finds the episode before the refresh that waits its turn, or the home, or
    // the next question.
    void aPageTellsWhatItFinds_data() {
        QTest::addColumn<int>("known");
        QTest::addColumn<int>("added");
        QTest::addColumn<bool>("queued");
        QTest::newRow("one, in line") << 3 << 1 << true;
        QTest::newRow("one, nobody asked yet") << 3 << 1 << false;
        QTest::newRow("at both sides of a page of the list, in line") << 49 << 2 << true;
        QTest::newRow("three pages, nobody asked yet") << 60 << 60 << false;
    }
    void aPageTellsWhatItFinds() {
        QFETCH(const int, known);
        QFETCH(const int, added);
        QFETCH(const bool, queued);
        own(u"first"_s);
        own(u"one"_s, known);
        upToDate();
        auto slow = policy();
        if (queued) {
            slow.sweepSpacing = 1h; // it stays in line
            server_->change(u"first"_s);
            server_->change(u"one"_s, added);
            server_->now += FakeApi::kStep;
        }
        start(slow);
        QTRY_COMPARE(server_->sinces.size(), 1);
        settle();
        if (!queued) {
            server_->now += kMinute;
            server_->change(u"one"_s, added);
        }
        QCOMPARE(server_->refreshed(u"one"_s), 0);
        int shown = 0;
        int reads = 0;
        const auto read = [&reads](const QString& slug) { reads += slug == u"one" ? 1 : 0; };
        connect(service_.get(), &LibraryService::refreshed, this, read);
        connect(service_.get(), &LibraryService::animeChanged, this, read);
        service_->refreshShown(u"one"_s, this,
                               [&](const api::Result<api::AnimeDetail>&) { ++shown; });
        QTRY_COMPARE(shown, 1);
        settle();
        QCOMPARE(reads, 2); // the page reads its detail and its list, whatever their size
        QCOMPARE(toldOf(u"one"_s).size(), added);
        QCOMPARE(countOf(u"one"_s), added);
        QCOMPARE(repository_->episodes(u"one"_s)->size(), known + added);
        // Whoever asks later finds nothing new.
        server_->now += FakeApi::kStep;
        start();
        settle();
        QCOMPARE(toldOf(u"one"_s).size(), added);
        QCOMPARE(countOf(u"one"_s), added);
        QCOMPARE(ChangeLog(*database_).until()->text, server_->until());
    }

    // RED ZONE. Its page is on its way when he adds it, and the second half of the list is asked
    // for once an episode has come out.
    void aPageOnItsWayTellsWhatComesOutOnceAdded() {
        own(u"other"_s);
        upToDate();
        server_->add(u"long"_s, u"AIRING"_s, 60);
        start();
        settle();
        server_->delayMs = 150;
        service_->refreshShown(u"long"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        QTRY_VERIFY(!server_->refreshes.isEmpty() && // both have reached it
                    server_->server().count("/api/v1/anime/long/episodes") == 1);
        server_->delayMs = 0;
        QVERIFY(service_->add(recordOf(u"long"_s)));
        out(u"long"_s);
        QTRY_COMPARE(repository_->episodes(u"long"_s)->size(), 61);
        settle();
        QCOMPARE(toldOf(u"long"_s), QList<double>{61});
        QCOMPARE(countOf(u"long"_s), 1);
    }

    // RED ZONE. Every way of beginning to follow a work and of leaving it, with nothing on its way
    // or with a refresh that was asked for before, and taken back or not. What came out while he
    // followed it is told, counted as new and, if he asked for that, downloaded by itself, once;
    // the rest is not. The fourth comes out before he does anything, and nobody has seen it.
    void everyWayInAndOut_data() {
        QTest::addColumn<QString>("way");
        QTest::addColumn<bool>("begins");
        QTest::addColumn<bool>("busy");
        QTest::addColumn<bool>("undone");
        const auto add = [](const char* way, bool begins) {
            for (const bool busy : {false, true}) {
                for (const bool undone : {false, true}) {
                    QTest::addRow("%s, %s%s", way, busy ? "refresh in flight" : "at rest",
                                  undone ? ", undone" : "")
                        << QString::fromLatin1(way) << begins << busy << undone;
                }
            }
        };
        for (const auto* way :
             {"add", "add from the playlist", "favorite", "scored", "follow", "played", "watched",
              "notify", "notify, later", "automatic", "automatic, later", "automatic, outside"}) {
            add(way, true);
        }
        for (const auto* way : {"later", "muted", "muted with its downloads", "not automatic",
                                "removed", "removed with its downloads"}) {
            add(way, false);
        }
    }
    void everyWayInAndOut() {
        QFETCH(const QString, way);
        QFETCH(const bool, begins);
        QFETCH(const bool, busy);
        QFETCH(const bool, undone);
        const auto one = u"one"_s;
        const bool outside = way.startsWith(u"add") || way == u"favorite" || way == u"scored" ||
                             way == u"automatic, outside";
        const bool later =
            way == u"follow" || way == u"played" || way == u"watched" || way.endsWith(u", later");
        own(u"other"_s);
        own(one);
        if (outside) {
            QVERIFY(repository_->setInLibrary(one, false));
        } else if (later) {
            QVERIFY(repository_->setWatchLater(one, true));
        } else if (begins || way == u"not automatic") {
            QVERIFY(repository_->setFlag(one, Flag::Notify, false));
        }
        if (!begins && (way.contains(u"downloads") || way == u"not automatic")) {
            QVERIFY(repository_->setFlag(one, Flag::AutoDownload, true));
        }
        QVERIFY(repository_->changeLog().endJoin(one));
        upToDate();
        start();
        settle();
        out(one);
        if (busy) {
            // It leaves the server with the fourth, and arrives once he has done it.
            server_->delayMs = 60;
            service_->refresh(one);
            QTRY_VERIFY(service_->isRefreshing(one));
            QTRY_COMPARE(askedFor(one, 1), 1);
            server_->delayMs = 0;
        }
        const auto act = [&]() -> Stored<void> {
            if (way == u"add") {
                return service_->add(recordOf(one));
            }
            if (way == u"add from the playlist") {
                return service_->addToPlaylist(one, {1}, UpNext::Place::Last);
            }
            if (way == u"scored") {
                return service_->setScore(one, 7);
            }
            if (way == u"follow") {
                return service_->follow(one);
            }
            if (way == u"played") {
                return repository_->setWatchState(one, 1, WatchState::Watching, 200'000);
            }
            if (way == u"watched") {
                return service_->markWatched(one, 1);
            }
            if (way == u"later") {
                return service_->saveForLater(recordOf(one));
            }
            if (way.startsWith(u"removed")) {
                return service_->remove(one);
            }
            if (way == u"muted with its downloads") {
                if (auto done = service_->setFlag(one, Flag::AutoDownload, false); !done) {
                    return done;
                }
            }
            return service_->setFlag(one,
                                     way == u"favorite"           ? Flag::Favorite
                                     : way.contains(u"automatic") ? Flag::AutoDownload
                                                                  : Flag::Notify,
                                     begins);
        };
        const auto done = service_->change(one, act);
        QVERIFY(done);
        QCOMPARE((*repository_->anime(one))->followed(), begins);
        if (undone && busy) {
            QVERIFY(service_->undo(*done)); // before it arrives
        }
        out(one);
        look(one);
        if (undone && !busy) {
            QCOMPARE(toldOf(one), begins ? QList<double>{5} : QList<double>{});
            QVERIFY(service_->undo(*done));
            settle();
        }
        const bool followed = begins != undone;
        const bool automatic =
            begins ? !undone && way.startsWith(u"automatic")
                   : undone && (way.contains(u"downloads") || way == u"not automatic");
        QCOMPARE((*repository_->anime(one))->followed(), followed);
        // Told while he followed it is told: taken back, it only stops counting.
        const auto news = !followed ? QList<double>{}
                          : undone  ? QList<double>{4, 5}
                                    : QList<double>{5};
        const auto told = begins && undone && !busy ? QList<double>{5} : news;
        QCOMPARE(newOf(one), news);
        QCOMPARE(toldOf(one), told);
        QCOMPARE(of(one, downloaded_),
                 automatic || (!told.isEmpty() && way.startsWith(u"automatic")) ? told
                                                                                : QList<double>{});
        // The next one, and whoever looks later, the same.
        out(one);
        start();
        look(one);
        start(0ms);
        look(one);
        const auto next = followed ? QList<double>{6} : QList<double>{};
        QCOMPARE(newOf(one), news + next);
        QCOMPARE(toldOf(one), told + next);
        QVERIFY(joined().isEmpty());
        QCOMPARE(repository_->episodes(one)->size(), 6);
    }

    // RED ZONE. A refresh that carries the fourth ends just as he stops following: nobody is told
    // and nothing counts. Page by page, wherever the change falls.
    void hisChangeInTheMiddleOfAList_data() {
        QTest::addColumn<QString>("way");
        QTest::addColumn<bool>("undone");
        for (const auto* way : {"later", "muted", "removed"}) {
            QTest::addRow("%s", way) << QString::fromLatin1(way) << false;
            QTest::addRow("%s, undone", way) << QString::fromLatin1(way) << true;
        }
    }
    void hisChangeInTheMiddleOfAList() {
        QFETCH(const QString, way);
        QFETCH(const bool, undone);
        const auto one = u"long"_s;
        own(one, 98);
        upToDate();
        start();
        settle();
        server_->now += kMinute;
        server_->change(one, 154);
        server_->now += kMinute;
        slowFrom(2);
        service_->refresh(one);
        QTRY_COMPARE(askedFor(one, 2), 1);
        const auto done = service_->change(one, [&] {
            return way == u"later"   ? service_->saveForLater(recordOf(one))
                   : way == u"muted" ? service_->setFlag(one, Flag::Notify, false)
                                     : service_->remove(one);
        });
        QVERIFY(done);
        if (undone) {
            QTRY_COMPARE(askedFor(one, 3), 1);
            QVERIFY(service_->undo(*done));
        }
        QTRY_COMPARE(repository_->episodes(one)->size(), 252);
        settle();
        const auto told = toldOf(one);
        QCOMPARE(told.size(), undone ? 154 : 0);
        QCOMPARE(QSet<double>(told.begin(), told.end()).size(), told.size());
        QCOMPARE(newOf(one), told);
        QVERIFY(joined().isEmpty());
    }

    // RED ZONE. Muted, heard again and both taken back while a refresh is on its way: whatever is
    // done with that one, the episode it carries is told, also if it is closed right after.
    void takingAllOfItBackInFlightTellsTheEpisode_data() {
        QTest::addColumn<bool>("closed");
        QTest::newRow("open") << false;
        QTest::newRow("closed") << true;
    }
    void takingAllOfItBackInFlightTellsTheEpisode() {
        QFETCH(const bool, closed);
        const auto one = u"one"_s;
        own(one);
        upToDate();
        start();
        settle();
        out(one);
        server_->delayMs = 60;
        askAgain(); // it is in the answer, and its refresh is asked for
        QTRY_COMPARE(askedFor(one, 1), 1);
        server_->delayMs = 0;
        const auto set = [&](bool on) {
            return service_->change(one, [&] { return service_->setFlag(one, Flag::Notify, on); });
        };
        const auto off = set(false);
        const auto on = set(true);
        QVERIFY(off && on);
        QVERIFY(service_->undo(*on));
        QVERIFY(service_->undo(*off));
        if (closed) {
            server_->onWork = [this](const QString&, bool) { return std::optional(hold()); };
            QTRY_COMPARE(server_->refreshed(one), 2); // the one that follows
            server_->onWork = {};
            start();
        }
        QTRY_COMPARE(toldOf(one), QList<double>{4});
        settle();
        QCOMPARE(newOf(one), QList<double>{4});
    }

    // RED ZONE. Added and cut, muted, and heard again once its page has the whole list: what was
    // out before he added it is still not news.
    void aMutedJoinComesBackWithItsMoment() {
        const auto one = u"one"_s;
        own(u"other"_s);
        upToDate();
        server_->add(one, u"AIRING"_s, 2);
        out(one);
        start();
        settle();
        cut(false);
        QVERIFY(service_->add(recordOf(one)));
        QTRY_COMPARE(held_, 1);
        start();
        server_->onWork = {};
        out(one);
        const auto muted =
            service_->change(one, [&] { return service_->setFlag(one, Flag::Notify, false); });
        QVERIFY(muted);
        look(one);
        QCOMPARE(repository_->episodes(one)->size(), 4);
        QVERIFY(joined().isEmpty());
        QVERIFY(service_->undo(*muted));
        QCOMPARE(repository_->episodes(one)->size(), 3); // only that one is asked for again
        settle();
        QCOMPARE(toldOf(one), QList<double>{4});
        QCOMPARE(newOf(one), QList<double>{4});
        QVERIFY(joined().isEmpty());
    }

    // Muted, heard and muted again with the server down, and the first of them taken back: it is
    // followed since always, not since the second time.
    void takingTheFirstOfThreeBackGoesToWhereItWas() {
        const auto one = u"one"_s;
        own(one);
        upToDate();
        start();
        settle();
        const auto muted =
            service_->change(one, [&] { return service_->setFlag(one, Flag::Notify, false); });
        QVERIFY(muted);
        out(one);
        cut(false);
        QVERIFY(service_->setFlag(one, Flag::Notify, true));
        QTRY_COMPARE(held_, 1);
        QVERIFY(service_->setFlag(one, Flag::Notify, false));
        QVERIFY(service_->undo(*muted));
        server_->onWork = {};
        start();
        look(one);
        QCOMPARE(toldOf(one), QList<double>{4});
        QCOMPARE(newOf(one), QList<double>{4});
    }

    // Kept for later and cut, followed, and that taken back: its refresh is still due.
    void takingAFollowBackLeavesItsRefreshDue() {
        const auto one = u"one"_s;
        own(u"other"_s);
        upToDate();
        server_->add(one, u"AIRING"_s, 3);
        start();
        settle();
        cut(false);
        QVERIFY(service_->saveForLater(recordOf(one)));
        QTRY_COMPARE(held_, 1);
        const auto followed = service_->change(one, [&] { return service_->follow(one); });
        QVERIFY(followed);
        QVERIFY(service_->undo(*followed));
        QVERIFY(joined().contains(one));
        server_->onWork = {};
        start();
        QTRY_COMPARE(repository_->episodes(one)->size(), 3);
        settle();
        QVERIFY(told_.isEmpty() && joined().isEmpty());
    }

    // What he did with an episode while he did not follow the work stays when he takes that back.
    void takingItBackKeepsWhatHeHasOfAnEpisode() {
        const auto one = u"one"_s;
        own(one);
        upToDate();
        start();
        settle();
        const auto muted =
            service_->change(one, [&] { return service_->setFlag(one, Flag::Notify, false); });
        QVERIFY(muted);
        for (int number = 4; number <= 8; ++number) {
            out(one);
        }
        look(one);
        QVERIFY(database_->run(u"INSERT INTO download (slug, number, anime_title, state, "
                               "target_path, queue_order, created_at, updated_at) VALUES ('one', "
                               "8, 'one', 'queued', '8.mkv', 1, 0, 0)"_s));
        QVERIFY(repository_->setEpisodeFile(one, 4, root_->filePath(u"4.mkv"_s), 1));
        QVERIFY(service_->addToPlaylist(one, {5}, UpNext::Place::Last));
        QVERIFY(service_->markWatched(one, 6));
        QVERIFY(service_->undo(*muted));
        settle();
        QCOMPARE(toldOf(one), QList<double>{7});
        QCOMPARE((*repository_->episode(one, 4))->filePath, root_->filePath(u"4.mkv"_s));
        QCOMPARE((*repository_->episode(one, 6))->state, WatchState::Watched);
        QCOMPARE(repository_->episodes(one)->size(), 8);
    }

    // A work of 0.7.1 whose list never came, taken out, looked at and brought back: nothing is told
    // of what was out before, and all of what came out since.
    void aWorkOfBeforeWithNoListComesBackInSilence_data() {
        QTest::addColumn<QString>("way");
        QTest::newRow("removed") << u"removed"_s;
        QTest::newRow("muted") << u"muted"_s;
    }
    void aWorkOfBeforeWithNoListComesBackInSilence() {
        QFETCH(const QString, way);
        const auto one = u"one"_s;
        own(u"other"_s);
        upToDate();
        server_->add(one, u"AIRING"_s, 11);
        out(one);
        QVERIFY(repository_->saveSnapshot(recordOf(one)));
        QVERIFY(repository_->setInLibrary(one, true));
        QVERIFY(repository_->changeLog().endJoin(one));
        start(1h);
        QTRY_VERIFY(spoken_);
        const auto done = service_->change(one, [&] {
            return way == u"removed" ? service_->remove(one)
                                     : service_->setFlag(one, Flag::Notify, false);
        });
        QVERIFY(done);
        look(one);
        QCOMPARE(repository_->episodes(one)->size(), 12);
        out(one);
        look(one);
        QVERIFY(service_->undo(*done));
        settle();
        QCOMPARE(toldOf(one), QList<double>{13});
        QCOMPARE(newOf(one), QList<double>{13});
        QCOMPARE(repository_->episodes(one)->size(), 13);
    }

    // RED ZONE. A portal answers for the server, or its clock is not set: neither says the time.
    void whoIsNotTheServerSaysNoTime_data() {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<qint64>("ahead"); // of the right time, or its own time
        QTest::newRow("a portal ahead") << QByteArray("<html>Sign in</html>") << 4 * kHour;
        QTest::newRow("a portal behind") << QByteArray("<html>Sign in</html>") << -4 * kHour;
        QTest::newRow("1970") << QByteArray() << qint64{0};
        QTest::newRow("ten minutes past 1970") << QByteArray() << 10 * kMinute;
    }
    void whoIsNotTheServerSaysNoTime() {
        QFETCH(const QByteArray, body);
        QFETCH(const qint64, ahead);
        const auto one = u"one"_s;
        own(u"other"_s);
        upToDate();
        server_->add(one, u"AIRING"_s, 3);
        server_->now += 2 * kDay; // the third came out long ago
        server_->works[one].publishedAt = {{3, server_->now - 2 * kDay}};
        const auto right = server_->date;
        server_->date = [this, ahead, is_portal = !body.isEmpty()] {
            return FakeApi::httpDate((is_portal ? server_->now : 0) + ahead);
        };
        if (!body.isEmpty()) {
            const auto portal = [body] { return FakeApi::Response{.body = body}; };
            server_->onHome = portal;
            server_->onChanges = [portal](const QString&) { return portal(); };
            server_->onWork = [portal](const QString&, bool) { return portal(); };
        }
        start(0ms);
        settle();
        QVERIFY(!spoken_);
        server_->onWork = {};
        server_->onHome = {};
        server_->onChanges = {};
        if (!body.isEmpty()) {
            server_->date = right;
        }
        QVERIFY(service_->add(recordOf(one)));
        settle();
        QCOMPARE(repository_->episodes(one)->size(), 3);
        server_->date = right;
        out(one, kHour);
        start();
        look(one);
        QCOMPARE(toldOf(one), QList<double>{4});
        QCOMPARE(newOf(one), QList<double>{4});
    }

    // An instant at the start of its second, the one in which he added it.
    void anEpisodeOfTheFirstInstantOfTheSecondIsTold() {
        own(u"other"_s);
        upToDate();
        server_->now = server_->now / 1000 * 1000;
        server_->add(u"new"_s, u"AIRING"_s, 1);
        auto& work = server_->works[u"new"_s];
        work.episodes = 3;
        work.publishedAt = {{2, server_->now - 1}, {3, server_->now}};
        start();
        settle();
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QCOMPARE(*repository_->changeLog().joined(u"new"_s), server_->now);
        settle();
        QCOMPARE(toldOf(u"new"_s), QList<double>{3});
    }

    // Opened in a hotel, before its portal let him through: the page says what the API says as soon
    // as it answers, and the list with it.
    void aPageOpenedBehindAPortalIsRightOnceOut() {
        const auto one = u"one"_s;
        own(one);
        upToDate();
        start();
        settle();
        out(one);
        const auto page = [] {
            return FakeApi::Response{.body = "<html>Sign in to the Wi-Fi</html>"};
        };
        server_->onWork = [page](const QString&, bool) { return page(); };
        QList<bool> shown;
        const auto open = [&] {
            service_->refreshShown(one, this, [&](const api::Result<api::AnimeDetail>& detail) {
                shown.append(detail.has_value());
            });
            settle();
        };
        open();
        QCOMPARE(shown, QList<bool>{false});
        server_->onWork = {};
        shown.clear();
        open();
        QCOMPARE(shown, QList<bool>{true});
        QCOMPARE(toldOf(one), QList<double>{4});
    }

    // Nobody is told of a work he does not follow.
    void aPageOfAWorkNotFollowedTellsNothing_data() {
        QTest::addColumn<QString>("what");
        for (const auto* what : {"outside", "later", "muted"}) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }
    void aPageOfAWorkNotFollowedTellsNothing() {
        QFETCH(const QString, what);
        own(u"one"_s);
        upToDate();
        if (what == u"outside") {
            QVERIFY(repository_->setInLibrary(u"one"_s, false));
        } else if (what == u"later") {
            QVERIFY(repository_->setWatchLater(u"one"_s, true));
        } else {
            QVERIFY(repository_->setFlag(u"one"_s, Flag::Notify, false));
        }
        start();
        settle();
        out(u"one"_s);
        service_->refreshShown(u"one"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        QTRY_COMPARE(repository_->episodes(u"one"_s)->size(), 4);
        settle();
        QVERIFY(told_.isEmpty());
    }

    // The page of a work that joined and was cut fills as it arrives, and only what came out since
    // waits for the end.
    void aCutJoinIsShownAsItArrives() {
        own(u"other"_s);
        upToDate();
        server_->add(u"long"_s, u"AIRING"_s, 119);
        start();
        settle();
        cut(false);
        QVERIFY(service_->add(recordOf(u"long"_s)));
        QTRY_COMPARE(held_, 1);
        stop();
        server_->onWork = {};
        out(u"long"_s);
        server_->onWork = [this](const QString& slug,
                                 bool episodes) -> std::optional<FakeApi::Response> {
            if (!episodes || slug != u"long" ||
                !server_->server().requests().last().query.contains("page=3")) {
                return std::nullopt;
            }
            return hold();
        };
        start();
        int pages = 0;
        connect(service_.get(), &LibraryService::refreshed, this,
                [&pages](const QString& slug) { pages += slug == u"long" ? 1 : 0; });
        QTRY_COMPARE(repository_->episodes(u"long"_s)->size(), 100);
        QTRY_COMPARE(pages, 2);
        QVERIFY(told_.isEmpty());
        server_->onWork = {};
        start();
        QTRY_COMPARE(repository_->episodes(u"long"_s)->size(), 120);
        settle();
        QCOMPARE(toldOf(u"long"_s), QList<double>{120});
        QCOMPARE(countOf(u"long"_s), 1);
    }

    // Taken back while its first list is on its way: the page that shows it still gets the list.
    void aWorkTakenBackKeepsItsFirstList() {
        own(u"other"_s);
        upToDate();
        server_->add(u"long"_s, u"AIRING"_s, 70);
        start();
        settle();
        QVERIFY(service_->remember(recordOf(u"long"_s)));
        slowFrom(1);
        const auto added =
            service_->change(u"long"_s, [&] { return service_->add(recordOf(u"long"_s)); });
        QVERIFY(added);
        QTRY_COMPARE(askedFor(u"long"_s, 1), 1);
        QVERIFY(service_->undo(*added));
        QVERIFY(!(*repository_->anime(u"long"_s))->inLibrary);
        QTRY_COMPARE(repository_->episodes(u"long"_s)->size(), 70);
        settle();
        QVERIFY(told_.isEmpty());
        QVERIFY(joined().isEmpty());
    }

    // RED ZONE. Taken out with one page of its news in and the others on their way, and back before
    // the last one: none of them is lost, though the list it has now is as long as if it had all.
    void aRemovalInTheMiddleOfItsNewsLosesNone_data() {
        QTest::addColumn<bool>("isCut");
        QTest::newRow("followed for long") << false;
        QTest::newRow("cut when it was added") << true;
    }
    void aRemovalInTheMiddleOfItsNewsLosesNone() {
        QFETCH(const bool, isCut);
        own(u"other"_s);
        if (isCut) {
            server_->add(u"long"_s, u"AIRING"_s, 98);
            upToDate();
            start();
            settle();
            cut(false);
            QVERIFY(service_->add(recordOf(u"long"_s)));
            QTRY_COMPARE(held_, 1);
            stop();
        } else {
            own(u"long"_s, 98);
            upToDate();
        }
        server_->now += kMinute;
        server_->change(u"long"_s, 154);
        server_->now += FakeApi::kStep;
        slowFrom(2);
        start();
        QTRY_COMPARE(askedFor(u"long"_s, 2), 1);
        const auto removed =
            service_->change(u"long"_s, [&] { return service_->remove(u"long"_s); });
        QVERIFY(removed);
        QTRY_COMPARE(askedFor(u"long"_s, 3), 1);
        QVERIFY(service_->undo(*removed));
        QTRY_COMPARE(repository_->episodes(u"long"_s)->size(), 252);
        settle();
        const auto told = toldOf(u"long"_s);
        QCOMPARE(told.size(), 154);
        QCOMPARE(QSet<double>(told.begin(), told.end()).size(), 154);
        QCOMPARE(countOf(u"long"_s), 154);
    }

    // Kept for later, and then followed: what came out while it waited is not news, cut or not.
    void whatCameOutBeforeItWasFollowedIsNoNews_data() {
        QTest::addColumn<bool>("isCut");
        QTest::newRow("in one go") << false;
        QTest::newRow("cut") << true;
    }
    void whatCameOutBeforeItWasFollowedIsNoNews() {
        QFETCH(const bool, isCut);
        own(u"one"_s);
        upToDate();
        QVERIFY(repository_->setWatchLater(u"one"_s, true));
        start();
        settle();
        out(u"one"_s);
        if (isCut) {
            cut(true);
        }
        QVERIFY(service_->follow(u"one"_s));
        if (isCut) {
            QTRY_COMPARE(held_, 1);
            stop();
            server_->onWork = {};
            out(u"one"_s, 5 * kMinute);
            start();
        }
        QTRY_COMPARE(repository_->episodes(u"one"_s)->size(), isCut ? 5 : 4);
        settle();
        QCOMPARE(toldOf(u"one"_s), isCut ? QList<double>{5} : QList<double>{});
        QCOMPARE(countOf(u"one"_s), isCut ? 1 : 0);
    }

    // RED ZONE. Taken out, and its page finds an episode before he takes that back: it is told as
    // if it had never left. The page of one that stays out shows it, whatever was cut before.
    void aPageOfAWorkTakenOutHidesNothing_data() {
        QTest::addColumn<bool>("isCut");
        QTest::addColumn<bool>("back");
        for (const bool is_cut : {false, true}) {
            for (const bool back : {false, true}) {
                QTest::addRow("%s, %s", is_cut ? "cut before" : "whole", back ? "back" : "out")
                    << is_cut << back;
            }
        }
    }
    void aPageOfAWorkTakenOutHidesNothing() {
        QFETCH(const bool, isCut);
        QFETCH(const bool, back);
        own(u"other"_s);
        upToDate();
        server_->add(u"one"_s, u"AIRING"_s, 3);
        start();
        settle();
        if (isCut) {
            cut(false);
        }
        QVERIFY(service_->add(recordOf(u"one"_s)));
        settle();
        if (isCut) {
            server_->onWork = {};
            start();
            QVERIFY(joined().contains(u"one"_s));
        }
        const auto removed = service_->change(u"one"_s, [&] { return service_->remove(u"one"_s); });
        QVERIFY(removed);
        settle();
        out(u"one"_s);
        service_->refreshShown(u"one"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        settle();
        QCOMPARE(repository_->episodes(u"one"_s)->size(), 4);
        QVERIFY(told_.isEmpty());
        if (back) {
            QVERIFY(service_->undo(*removed));
            settle();
            QCOMPARE(repository_->episodes(u"one"_s)->size(), 4);
            QCOMPARE(toldOf(u"one"_s), QList<double>{4});
            QCOMPARE(countOf(u"one"_s), 1);
        }
    }

    // Added, told of an episode and taken back: added again, that one is not new. If he had begun
    // to watch it, it stays with what it has.
    void aWorkTakenBackLeavesNoNews_data() {
        QTest::addColumn<bool>("begun");
        QTest::newRow("out") << false;
        QTest::newRow("begun") << true;
    }
    void aWorkTakenBackLeavesNoNews() {
        QFETCH(const bool, begun);
        own(u"other"_s);
        upToDate();
        server_->add(u"one"_s, u"AIRING"_s, 3);
        start();
        settle();
        const auto added =
            service_->change(u"one"_s, [&] { return service_->add(recordOf(u"one"_s)); });
        QVERIFY(added);
        settle();
        out(u"one"_s);
        service_->refreshShown(u"one"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        settle();
        QCOMPARE(countOf(u"one"_s), 1);
        if (begun) {
            QVERIFY(service_->markWatched(u"one"_s, 1));
        }
        QVERIFY(service_->undo(*added));
        QCOMPARE((*repository_->anime(u"one"_s))->inLibrary, begun);
        QVERIFY(service_->add(recordOf(u"one"_s)));
        settle();
        QCOMPARE(countOf(u"one"_s), begun ? 1 : 0);
        QCOMPARE(told_.size(), 1);
    }

    // The same of the works that one brought with it.
    void theWorksItBroughtLeaveNoNews() {
        own(u"other"_s);
        upToDate();
        server_->add(u"one"_s, u"AIRING"_s, 3).sequels = {u"two"_s};
        server_->add(u"two"_s, u"AIRING"_s, 3);
        start();
        settle();
        const auto added =
            service_->change(u"one"_s, [&] { return service_->add(recordOf(u"one"_s)); });
        QVERIFY(added);
        QTRY_COMPARE(repository_->episodes(u"two"_s)->size(), 3);
        settle();
        out(u"two"_s);
        service_->refreshShown(u"two"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        settle();
        QCOMPARE(countOf(u"two"_s), 1);
        QVERIFY(service_->undo(*added));
        QVERIFY(!(*repository_->anime(u"two"_s))->inLibrary);
        QVERIFY(joined().isEmpty());
        QVERIFY(service_->add(recordOf(u"one"_s)));
        QTRY_VERIFY((*repository_->anime(u"two"_s))->inLibrary);
        settle();
        QCOMPARE(countOf(u"two"_s), 0);
        QCOMPARE(told_.size(), 1);
    }

    // Kept for later from the catalogue, where nothing was known of it, and taken back: added
    // then, it is followed like any other.
    void aWorkKeptForLaterAndTakenBackIsFollowedOnceAdded() {
        own(u"other"_s);
        upToDate();
        server_->add(u"one"_s, u"AIRING"_s, 3);
        start();
        settle();
        const auto later =
            service_->change(u"one"_s, [&] { return service_->saveForLater(recordOf(u"one"_s)); });
        QVERIFY(later);
        settle();
        QVERIFY(service_->undo(*later));
        QVERIFY(service_->add(recordOf(u"one"_s)));
        settle();
        QVERIFY((*repository_->anime(u"one"_s))->followed());
        out(u"one"_s);
        service_->refreshShown(u"one"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        settle();
        QCOMPARE(toldOf(u"one"_s), QList<double>{4});
    }

    // The database does not take the undo: nothing of it is left.
    void anUndoThatFailsLeavesNothing_data() {
        QTest::addColumn<QString>("fails");
        QTest::newRow("at the work") << u"UPDATE OF in_library ON main.anime"_s;
        QTest::newRow("at the end") << u"DELETE ON main.personal_exclusion"_s;
    }
    void anUndoThatFailsLeavesNothing() {
        QFETCH(const QString, fails);
        own(u"one"_s);
        upToDate();
        start();
        settle();
        const auto removed = service_->change(u"one"_s, [&] { return service_->remove(u"one"_s); });
        QVERIFY(removed);
        QVERIFY(database_->run(u"CREATE TEMP TRIGGER full BEFORE "_s + fails +
                               u" BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END"_s));
        QVERIFY(!service_->undo(*removed));
        QVERIFY(joined().isEmpty());
        QVERIFY(!(*repository_->anime(u"one"_s))->inLibrary);
        QVERIFY(database_->run(u"DROP TRIGGER full"_s));
        out(u"one"_s);
        QVERIFY(service_->undo(*removed));
        QTRY_COMPARE(toldOf(u"one"_s), QList<double>{4});
        settle();
        QVERIFY(joined().isEmpty());
    }

    // One added, cut and taken out comes back with the moment it had; one that never had its list
    // nor a moment, with the one of now.
    void aWorkThatComesBackKeepsItsMoment_data() {
        QTest::addColumn<bool>("known");
        QTest::newRow("with its moment") << true;
        QTest::newRow("with none") << false;
    }
    void aWorkThatComesBackKeepsItsMoment() {
        QFETCH(const bool, known);
        own(u"other"_s);
        withoutChanges();
        server_->add(u"new"_s, u"AIRING"_s, 3);
        out(u"new"_s);
        start();
        settle();
        cut(false);
        if (known) {
            QVERIFY(service_->add(recordOf(u"new"_s)));
            QTRY_COMPARE(held_, 1);
        } else {
            QVERIFY(repository_->saveSnapshot(recordOf(u"new"_s)));
            QVERIFY(repository_->setInLibrary(u"new"_s, true));
        }
        const auto removed = service_->change(u"new"_s, [&] { return service_->remove(u"new"_s); });
        QVERIFY(removed);
        if (known) {
            out(u"new"_s);
        }
        QVERIFY(service_->undo(*removed));
        stop();
        server_->onWork = {};
        if (!known) {
            out(u"new"_s);
        }
        recentAtHome({{u"stranger"_s, server_->works[u"new"_s].publishedAt.value(4) - kMinute}});
        start(0ms);
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 5);
        settle();
        QCOMPARE(toldOf(u"new"_s), QList<double>{5});
        QCOMPARE(countOf(u"new"_s), 1);
    }

    // Marked before its list is in, and taken back once it is: the episode is one it already had,
    // and keeps the file it has been given since.
    void aMarkTakenBackIsNoNews_data() {
        QTest::addColumn<bool>("filed");
        QTest::addColumn<bool>("listed");
        QTest::newRow("as it was") << false << true;
        QTest::newRow("with its file") << true << true;
        QTest::newRow("with its file, and no list yet") << true << false;
    }
    void aMarkTakenBackIsNoNews() {
        QFETCH(const bool, filed);
        QFETCH(const bool, listed);
        server_->add(u"new"_s, u"AIRING"_s, 3);
        start();
        settle();
        QVERIFY(service_->remember(recordOf(u"new"_s)));
        QVERIFY(service_->setNote(u"new"_s, u"kept"_s));
        const auto marked =
            service_->change(u"new"_s, [&] { return service_->markEpisodes(u"new"_s, {1}, true); });
        QVERIFY(marked);
        if (listed) {
            settle();
            QCOMPARE(repository_->episodes(u"new"_s)->size(), 3);
        }
        const auto file = root_->filePath(u"new-1.mp4"_s);
        if (filed) {
            QVERIFY(repository_->setEpisodeFile(u"new"_s, 1, file, 1000));
        }
        QVERIFY(*service_->undo(*marked));
        QCOMPARE(repository_->episodes(u"new"_s)->first().state, WatchState::Unwatched);
        QCOMPARE(repository_->episodes(u"new"_s)->first().filePath, filed ? file : QString());
        settle();
        QCOMPARE(repository_->episodes(u"new"_s)->size(), 3);
        look(u"new"_s);
        QCOMPARE(toldOf(u"new"_s), QList<double>());
        QCOMPARE(countOf(u"new"_s), 0);
    }

    // Told of while he followed it by its notices, and one of it played: the notices are taken back
    // whatever was played, and what they told of does not stay as new.
    void whatNoticesTakenBackToldOfIsNotNew() {
        own(u"one"_s);
        QVERIFY(repository_->setFlag(u"one"_s, Flag::Notify, false));
        upToDate();
        start();
        settle();
        const auto followed = service_->change(
            u"one"_s, [&] { return service_->setFlag(u"one"_s, Flag::Notify, true); });
        QVERIFY(followed);
        out(u"one"_s);
        look(u"one"_s);
        QCOMPARE(newOf(u"one"_s), QList<double>{4});
        QVERIFY(repository_->setWatchState(u"one"_s, 1, WatchState::Watching, 200'000));
        QVERIFY(*service_->undo(*followed));
        QVERIFY(!(*repository_->anime(u"one"_s))->followed());
        QCOMPARE(newOf(u"one"_s), QList<double>());
        QCOMPARE((*repository_->episodes(u"one"_s))[0].state, WatchState::Watching);
    }

    // Added, and put away since: it stays there, not out of the library and archived at once.
    void whatWasPutAwaySinceStays() {
        server_->add(u"new"_s, u"AIRING"_s, 3);
        start();
        settle();
        const auto added =
            service_->change(u"new"_s, [&] { return service_->add(recordOf(u"new"_s)); });
        QVERIFY(added);
        QVERIFY(service_->archive(u"new"_s, true));
        QVERIFY(!*service_->undo(*added));
        const auto work = **repository_->anime(u"new"_s);
        QVERIFY(work.inLibrary && work.archived);
    }

    // A library of 0.7.1, which kept none of these moments: its counts stay, and nothing it had, or
    // had not looked at yet, is told by the first start.
    void aLibraryOfBeforeKeepsItsCounts() {
        own(u"one"_s, 5);
        own(u"two"_s, 3);
        QVERIFY(
            database_->run(u"UPDATE episode SET is_new = 1 WHERE slug = 'one' AND number > 3"_s));
        server_->add(u"cut"_s, u"AIRING"_s, 3);
        out(u"cut"_s);
        QVERIFY(repository_->saveSnapshot(recordOf(u"cut"_s)));
        QVERIFY(repository_->setInLibrary(u"cut"_s, true));
        QVERIFY(database_->run(u"DELETE FROM maintenance"_s));
        start(0ms);
        QTRY_COMPARE(repository_->episodes(u"cut"_s)->size(), 4);
        QTRY_VERIFY(ChangeLog(*database_).until().has_value());
        settle();
        QVERIFY(told_.isEmpty());
        QCOMPARE(countOf(u"one"_s), 2);
        QCOMPARE(countOf(u"two"_s), 0);
        QCOMPARE(countOf(u"cut"_s), 0);
    }

    // RED ZONE. Whatever he does, in any order: each episode that came out while he followed the
    // work is told and counted once, and none that came out while he did not; and a change taken
    // back leaves every table as it was before it, or does not answer. Put there by the videos of a
    // folder, undoing it takes it out, unless he has done something to it. More of them, or others,
    // with ANIMEHUB_WALKS and ANIMEHUB_WALK_SEED.
    void aRandomWalkTellsAndTakesBack() {
        const int walks = qEnvironmentVariableIsSet("ANIMEHUB_WALKS")
                              ? qEnvironmentVariableIntValue("ANIMEHUB_WALKS")
                              : 60;
        const int seed = qEnvironmentVariableIntValue("ANIMEHUB_WALK_SEED");
        int wrong = 0;
        for (int walk = seed; walk < seed + walks; ++walk) {
            const auto said = walkOnce(static_cast<quint32>(walk));
            cleanup();
            init();
            if (QTest::currentTestFailed()) {
                qWarning("walk %d did not end", walk);
                return;
            }
            if (!said.isEmpty()) {
                ++wrong;
                qWarning("walk %d: %s", walk, qPrintable(said));
            }
        }
        QCOMPARE(wrong, 0);
    }

private:
    // What the plain model says of an episode, by when it came out. It must be told, and count; it
    // may have been told, and count; the same, but it counts no more; or neither. With nobody to
    // say the time, one of the day before he followed it is told again, or not.
    enum class Due { Yes, Maybe, Quiet, No, Again };

    // The work of the walk, as he has it.
    struct His {
        bool inside = false;
        bool later = false;
        bool notify = true;
        bool automatic = false;
        QMap<int, Due> due;        // of its episodes, by when each came out
        QMap<int, Due> downloaded; // Yes, Maybe or No, by itself

        [[nodiscard]] bool followed() const {
            return inside && !later && (notify || automatic);
        }
        [[nodiscard]] bool sameAs(const His& other) const {
            return inside == other.inside && later == other.later && notify == other.notify &&
                   automatic == other.automatic;
        }
        void came(int number) {
            due.insert(number, followed() ? Due::Yes : Due::No);
            downloaded.insert(number, followed() && automatic ? Due::Yes : Due::No);
        }
        // What was to be told, was or not.
        static void loosen(QMap<int, Due>& episodes, Due from, Due to) {
            for (auto& one : episodes) {
                one = one == from ? to : one;
            }
        }
        void became(const His& before, bool spoken) {
            if (before.inside && !inside) {
                loosen(due, Due::Yes, Due::Quiet);
                loosen(due, Due::Maybe, Due::Quiet);
            } else if (before.followed() && !followed()) {
                loosen(due, Due::Yes, Due::Maybe);
            }
            if (!before.followed() && followed() && !spoken) {
                for (const auto from : {Due::No, Due::Quiet, Due::Maybe}) {
                    loosen(due, from, Due::Again);
                }
                for (const auto from : {Due::No, Due::Maybe}) {
                    loosen(downloaded, from, automatic ? Due::Again : from);
                }
            }
            if (followed() && automatic) {
                // One nobody had seen yet is downloaded as it is told.
                for (const auto& [number, is_due] : due.asKeyValueRange()) {
                    if (is_due != Due::No && downloaded.value(number) == Due::No) {
                        downloaded[number] = Due::Maybe;
                    }
                }
            } else {
                loosen(downloaded, Due::Yes, Due::Maybe);
            }
        }
        // Not followed any more, nor before: what it was told of since is no longer new.
        void forget(const His& before) {
            for (const auto& [number, is_due] : due.asKeyValueRange()) {
                if (!before.due.contains(number) && is_due != Due::No) {
                    is_due = Due::Quiet;
                }
            }
        }
        // As it was before, with what came out since.
        void back(const His& before) {
            const auto since = due;
            const auto downloads = downloaded;
            const bool was = followed();
            *this = before;
            for (const auto& [number, is_due] : since.asKeyValueRange()) {
                const auto download = downloads.value(number);
                if (due.contains(number)) { // what the change made of the ones out before
                    due[number] = is_due == Due::Again ? Due::Again : due[number];
                    // Still followed meanwhile, it may have been told without its download.
                    const bool changed = downloaded[number] == Due::No
                                             ? download != Due::No
                                             : was && download != Due::Yes;
                    downloaded[number] = download == Due::Again ? Due::Again
                                         : changed              ? Due::Maybe
                                                                : downloaded[number];
                    continue;
                }
                came(number);
                if (!followed() && is_due != Due::No) {
                    due[number] = Due::Quiet;
                }
                // Told while he had not asked for its download, it is not downloaded now.
                if (!followed() || !automatic || (was && download != Due::Yes)) {
                    downloaded[number] =
                        download == Due::No && (!automatic || !followed()) ? Due::No : Due::Maybe;
                }
            }
        }
    };

    // What is wrong with the downloads once what was asked of them is taken back: each it moved is
    // as it was, unless something else has moved it since, or asked for its episode; and the rest,
    // as they are.
    static QString wrongDownloads(bool any, const Asked& copy, const Asked& left, const Asked& now,
                                  const Asked& is) {
        auto ids = copy.rows.keys() + left.rows.keys() + now.rows.keys() + is.rows.keys();
        const auto episode = [](const QString& row) { return row.section(u' ', 1, 2); };
        QStringList since; // the episodes asked for
        for (const auto& [id, row] : now.rows.asKeyValueRange()) {
            if (!left.rows.contains(id)) {
                since << episode(row);
            }
        }
        QStringList wrong;
        for (const auto id : QSet<qint64>(ids.cbegin(), ids.cend())) {
            const auto was = copy.rows.value(id);
            const auto found = now.rows.value(id);
            const auto row = is.rows.value(id);
            const bool moved = was != left.rows.value(id);
            const bool stands = found == left.rows.value(id) && !since.contains(episode(was));
            if (moved && stands ? !any || row != was
                                : row != found && !(any && moved && row == was)) {
                wrong << u"download %1 is [%2], not [%3] (found [%4])"_s.arg(id).arg(row, was,
                                                                                     found);
            }
        }
        for (const auto& astray : is.astray) {
            if (!now.astray.contains(astray) && !copy.astray.contains(astray)) {
                wrong << u"it has no work: "_s + astray;
            }
        }
        return wrong.join(u"; "_s);
    }

    // What is wrong with a change of `a` taken back: `copy` and `left`, the library before and
    // after it; `now` and `is`, before and after taking it back.
    static QString wrongWith(bool any, bool started, bool asks, const std::pair<Cells, Asked>& copy,
                             const std::pair<Cells, Asked>& left,
                             const std::pair<Cells, Asked>& now,
                             const std::pair<Cells, Asked>& is) {
        if (asks) {
            if (const auto wrong =
                    wrongDownloads(any, copy.second, left.second, now.second, is.second);
                !wrong.isEmpty()) {
                return wrong;
            }
        } else if (is.second.rows != now.second.rows) {
            return u"it touched the downloads"_s;
        } else if (is.second.astray != now.second.astray &&
                   is.second.astray != copy.second.astray) {
            return u"a download has no work: "_s + is.second.astray.join(u", "_s);
        }
        const auto of_a = [](const QString& key) { // what he does with it, not what it is linked to
            return !key.startsWith(u"relation/") && key.section(u'/', 1, 1) == u"a";
        };
        QStringList keys =
            copy.first.keys() + left.first.keys() + now.first.keys() + is.first.keys();
        keys.removeDuplicates();
        const auto moved = [&](const QString& key) {
            return now.first.value(key) != left.first.value(key);
        };
        const bool since =
            now.second.all != left.second.all ||
            std::ranges::any_of(keys, [&](const QString& key) { return of_a(key) && moved(key); });
        QStringList wrong;
        for (const auto& key : std::as_const(keys)) {
            const auto value = is.first.value(key);
            const auto was = copy.first.value(key);
            const auto found = now.first.value(key);
            // Only one of a work is in progress: another one started makes it give way.
            const bool state = key.startsWith(u"episode/a/") && key.endsWith(u"/state");
            const bool gave_way = state && found.isEmpty() && left.first.value(key) == u"1";
            bool right = value == was || value == found || (state && since && value.isEmpty());
            if (!any) {
                right = value == found;
            } else if (!since && (of_a(key) || started)) {
                right = value == was; // with what it brought
            } else if (of_a(key) && moved(key) && !gave_way && !key.startsWith(u"viewing/")) {
                right = value == found;
            }
            if (!right) {
                wrong << u"%1 is %2, not %3 (found %4)"_s.arg(key, value, was, found);
            }
        }
        return wrong.join(u"; "_s);
    }

    // Whether something of the work is his, by which it stays in the library whatever else goes.
    static bool isHis(const std::pair<Cells, Asked>& library, const QString& slug) {
        static const QStringList of_the_app{u"in_library"_s, u"archived"_s, u"added_at"_s,
                                            u"muted"_s,      u"state_at"_s, u"duration_ms"_s};
        return std::ranges::any_of(library.first.keys(),
                                   [&](const QString& key) {
                                       return key.section(u'/', 1, 1) == slug &&
                                              !key.startsWith(u"out/") &&
                                              !key.startsWith(u"relation/") &&
                                              !of_the_app.contains(key.section(u'/', -1));
                                   }) ||
               std::ranges::any_of(library.second.all, [&](const QString& row) {
                   return row.startsWith(slug + u'/') && !row.endsWith(u"/completed") &&
                          !row.endsWith(u"/cancelled");
               });
    }

    // One walk; what went wrong and how it got there, or nothing.
    QString walkOnce(quint32 seed) {
        QRandomGenerator random(seed);
        const auto a = u"a"_s;
        const auto b = u"b"_s;
        const bool answers = random.bounded(3) != 0;
        QStringList steps{answers ? u"/changes"_s : u"404"_s};
        own(b);
        server_->add(a, u"AIRING"_s, random.bounded(2) == 0 ? 3 : 48);
        if (random.bounded(2) == 0) { // followed, it brings its next season
            server_->add(u"c"_s, u"AIRING"_s, 2);
            server_->works[a].sequels = {u"c"_s};
        }
        const auto speaks = [&] { // the server, as it should
            server_->onWork = {};
            server_->onHome = {};
            server_->onChanges = {};
            if (!answers) {
                withoutChanges();
            }
            server_->date = [this] { return FakeApi::httpDate(server_->now); };
            server_->delayMs = 0;
        };
        speaks();
        if (answers && random.bounded(2) == 0) {
            upToDate();
        }
        bool sound = true; // it is the server that answers, and says its time

        His his;                    // `b`, all along, followed
        std::function<bool()> back; // takes the last change back; whether there was any
        His before;                 // that change
        bool leaves = true; // no table of it is left out: taking a work out is not taken back
        bool asks = false;  // it is of its downloads
        std::optional<WorkChange::Around> linked; // the library until its videos were found
        std::pair<Cells, Asked> copy;
        std::pair<Cells, Asked> left;
        const auto library = [this] { return std::pair(cellsOf(*database_), askedOf(*database_)); };
        bool was_followed = false; // after it
        QString misnamed;
        const auto made = [&](const std::function<void(His&)>& model, bool spoken) {
            left = library();
            model(his);
            was_followed = his.followed();
            his.became(before, spoken);
            if (his.inside && !asks && !isHis(left, a)) { // taken out, nothing of it is left
                misnamed = u"not his by hand"_s;
            }
        };
        // What he does to it, and what the model makes of it.
        const auto act = [&](const QString& name, const std::function<Stored<void>()>& done,
                             const std::function<void(His&)>& model) {
            steps << name;
            before = his;
            copy = library();
            leaves = true;
            asks = false;
            const bool spoken = spoken_;
            auto change = service_->change(a, done);
            if (!change) {
                return false;
            }
            back = [this, change = std::move(*change)] { return service_->undo(change).value(); };
            made(model, spoken);
            return true;
        };
        const auto moved = [&](const std::function<void(His&)>& model) { // by the app
            const auto was = his;
            model(his);
            his.became(was, spoken_);
            back = nullptr; // its notice has gone
        };
        // The same from a card, or from the selection: the window offers to take it back, or not.
        const auto press = [&](const QString& name, const std::function<void(LibraryModel&)>& done,
                               const std::function<void(His&)>& model) {
            cards_->readAgain();
            const auto was = library();
            const bool spoken = spoken_;
            const QSignalSpy told(cards_.get(), &LibraryModel::undoable);
            const QSignalSpy quiet(cards_.get(), &LibraryModel::quietlyUndoable);
            const QSignalSpy for_good(cards_.get(), &LibraryModel::doneForGood);
            const QSignalSpy joined(cards_.get(), &LibraryModel::addedToLibrary);
            QString change; // of its downloads
            const auto asked = connect(cards_->requests(), &app::DownloadRequests::told, this,
                                       [&change](const QString&, const QString&,
                                                 const QString& changed) { change = changed; });
            done(*cards_);
            disconnect(asked);
            if (told.isEmpty() && quiet.isEmpty() && for_good.isEmpty() && change.isEmpty()) {
                if (library() != was) {
                    misnamed = u"nothing, for "_s + name;
                }
                return; // nothing to do, and what was done before is still the last thing
            }
            steps << name + (change.isEmpty() ? QString() : u" («%1»)"_s.arg(change));
            if (!joined.isEmpty() && joined.first().at(1) != quiet.first().at(0)) {
                misnamed = joined.first().at(1).toString();
            }
            before = his;
            copy = was;
            leaves = true;
            back = nullptr;
            asks = !change.isEmpty();
            if (asks) {
                back = [this] {
                    const QSignalSpy declined(cards_->requests(),
                                              &app::DownloadRequests::undoDeclined);
                    cards_->requests()->undo();
                    return declined.isEmpty();
                };
            } else if (for_good.isEmpty()) {
                back = [this] {
                    const QSignalSpy declined(cards_.get(), &LibraryModel::undoDeclined);
                    cards_->undo();
                    return declined.isEmpty();
                };
            }
            made(model, spoken);
        };

        start(random.bounded(2) == 0 ? 0ms : 1h);
        openWindow();
        settle();
        const int length = 6 + random.bounded(14);
        for (int step = 0; step < length && !QTest::currentTestFailed(); ++step) {
            bool done = true;
            switch (random.bounded(32)) {
            case 0:
            case 1:
            case 2: { // an episode comes out
                const bool of_a = random.bounded(4) != 0;
                settle(); // no answer takes minutes to come
                out(of_a ? a : b, random.bounded(1, 50) * kMinute);
                if (of_a) {
                    his.came(server_->works[a].episodes);
                }
                steps << (of_a ? u"out a"_s : u"out b"_s);
                break;
            }
            case 3: // the server fails, somebody else answers for it, or it does again
                speaks();
                sound = true;
                switch (random.bounded(7)) {
                case 0:
                    cut(false);
                    steps << u"cut page"_s;
                    break;
                case 1:
                    cut(true);
                    steps << u"cut episodes"_s;
                    break;
                case 2:
                    server_->onWork = [](const QString&, bool) {
                        return FakeApi::Response{.status = 500};
                    };
                    steps << u"500"_s;
                    break;
                case 3:
                    server_->delayMs = 1 + random.bounded(8);
                    steps << u"slow"_s;
                    break;
                case 4: {
                    const auto page = [] {
                        return FakeApi::Response{.body = "<html>Sign in to the Wi-Fi</html>"};
                    };
                    server_->onWork = [page](const QString&, bool) { return page(); };
                    server_->onHome = page;
                    server_->onChanges = [page](const QString&) { return page(); };
                    const auto ahead = random.bounded(2) == 0 ? 4 * kHour : -4 * kHour;
                    server_->date = [this, ahead] {
                        return FakeApi::httpDate(server_->now + ahead);
                    };
                    sound = false;
                    steps << u"portal"_s;
                    break;
                }
                case 5:
                    server_->date = [] { return QByteArray("Thu, 01 Jan 1970 00:00:00 GMT"); };
                    sound = false;
                    steps << u"1970"_s;
                    break;
                default:
                    steps << u"works"_s;
                }
                break;
            case 4: // he adds it, now or for later, or takes it out
            case 5:
                if (his.inside) {
                    done = act(
                        u"remove"_s, [&] { return service_->remove(a); },
                        [](His& his) {
                            his.inside = his.later = his.automatic = false;
                            his.notify = true;
                        });
                    leaves = false;
                    manager_->cancelSeries(a);
                } else if (random.bounded(2) == 0) {
                    press(
                        u"card add"_s, [&](LibraryModel& cards) { cards.addWork(a, a, {}); },
                        [](His& his) { his.inside = true; });
                } else {
                    done = act(
                        u"add"_s, [&] { return service_->add(recordOf(a)); },
                        [](His& his) { his.inside = true; });
                }
                break;
            case 6: // leaves it for later, or no longer
                if (his.inside && his.later) {
                    const bool plays = random.bounded(3) == 0;
                    done = act(
                        plays ? u"play"_s : u"follow"_s,
                        [&] {
                            return plays ? repository_->setWatchState(a, 1, WatchState::Watching,
                                                                      200'000)
                                         : service_->follow(a);
                        },
                        [](His& his) { his.later = false; });
                } else if (!his.inside && random.bounded(2) == 0) {
                    press(
                        u"card later"_s, [&](LibraryModel& cards) { cards.addForLater(a, a, {}); },
                        [](His& his) { his.inside = his.later = true; });
                } else {
                    done = act(
                        u"later"_s, [&] { return service_->saveForLater(recordOf(a)); },
                        [](His& his) { his.inside = his.later = true; });
                }
                break;
            case 7:   // its notices
            case 8: { // or its downloads by themselves
                const bool downloads = random.bounded(2) == 0;
                const bool on = !(downloads ? his.automatic : his.notify);
                if (!his.inside && !on) {
                    continue;
                }
                if (!service_->remember(recordOf(a))) {
                    return u"it was not kept"_s;
                }
                done =
                    act((downloads ? u"automatic "_s : u"notices "_s) + (on ? u"on"_s : u"off"_s),
                        [&] {
                            return service_->setFlag(
                                a, downloads ? Flag::AutoDownload : Flag::Notify, on);
                        },
                        [&](His& his) {
                            (downloads ? his.automatic : his.notify) = on;
                            if (on) {
                                his.inside = true;
                                his.later = false;
                            }
                        });
                break;
            }
            case 9: // and takes that back
            case 14: {
                if (!back) {
                    continue;
                }
                steps << u"undo"_s;
                const auto now = library();
                const bool any = std::exchange(back, nullptr)();
                const auto is = library();
                if (leaves) {
                    if (const auto wrong = wrongWith(any, !before.followed() && was_followed, asks,
                                                     copy, left, now, is);
                        !wrong.isEmpty()) {
                        return wrong + u" after: "_s + steps.join(u", "_s);
                    }
                }
                const auto work = (*repository_->anime(a)).value_or(AnimeRecord{});
                auto found = his;
                found.inside = work.inLibrary;
                found.later = work.watchLater;
                found.notify = work.notify;
                found.automatic = work.autoDownload;
                if (found.sameAs(his)) { // it is where it was, whatever else of it goes back
                    break;
                }
                if (found.sameAs(before)) {
                    his.back(before);
                } else { // gone on with since: only a part of it goes back
                    std::swap(found, his);
                    his.became(found, spoken_);
                    if (was_followed && !before.followed() && !his.followed()) {
                        his.forget(before);
                    }
                }
                break;
            }
            case 10: // closed, by a kill or not, and opened again
                if (random.bounded(2) == 0) {
                    settle();
                }
                stop();
                back = nullptr;
                server_->now += random.bounded(3) * 20 * kMinute;
                start(random.bounded(2) == 0 ? 0ms : 1h);
                openWindow();
                steps << u"restart"_s;
                if (random.bounded(4) != 0) {
                    settle();
                }
                break;
            case 11: // it looks at the home, or asks what changed
                if (random.bounded(2) == 0) {
                    const auto& work = server_->works[a];
                    if (sound) {
                        recentAtHome(
                            {{a, work.publishedAt.value(work.episodes, server_->now - kDay)},
                             {u"stranger"_s, server_->now}});
                    }
                    service_->checkNow();
                    steps << u"home"_s;
                } else {
                    settle();
                    askAgain();
                    steps << u"changes"_s;
                }
                break;
            case 12: // somebody moves this computer's clock, once the server has spoken
                settle();
                if (!spoken_) {
                    continue;
                }
                skew_ += random.bounded(2) == 0 ? 2 * kHour : -2 * kHour;
                steps << u"clock"_s;
                break;
            case 25: // its videos are in the folder he looks in
                if (his.inside) {
                    continue;
                }
                linked = repository_->around().value();
                done = service_->addFound(recordOf(a)).has_value();
                moved([](His& his) { his.inside = true; });
                steps << u"link"_s;
                break;
            case 26: { // which he takes back
                if (!linked) {
                    continue;
                }
                const auto until = *std::exchange(linked, std::nullopt);
                const bool stays = isHis(library(), a);
                done = service_->takeOut({a}, until).has_value();
                const bool there = (*repository_->anime(a)).value_or(AnimeRecord{}).inLibrary;
                // Its next season, there before, may be what brings it.
                if (his.inside && !stays && !(there && until.library.contains(u"c"_s))) {
                    moved([](His& his) {
                        his.inside = his.automatic = false;
                        his.notify = true;
                    });
                }
                steps << u"unlink"_s;
                break;
            }
            case 13:
                service_->refreshShown(a, this, [](const api::Result<api::AnimeDetail>&) {});
                steps << u"page"_s;
                break;
            case 15: { // he marks some of the ones it had, or that he has not seen them
                const bool seen = random.bounded(3) != 0;
                if (!seen && !his.inside) {
                    continue;
                }
                const QList<double> numbers =
                    random.bounded(2) == 0 ? QList<double>{1, 2} : QList<double>{3};
                done = act((seen ? u"seen %1"_s : u"unseen %1"_s).arg(numbers.last()),
                           [&]() -> Stored<void> {
                               const auto joined = !seen        ? Stored<void>()
                                                   : his.inside ? service_->follow(a)
                                                                : service_->add(recordOf(a));
                               return joined ? service_->markEpisodes(a, numbers, seen) : joined;
                           },
                           [seen](His& his) {
                               his.inside = his.inside || seen;
                               his.later = his.later && !seen;
                           });
                break;
            }
            case 16: // scores it, or stars it, which keeps it
                if (!service_->remember(recordOf(a))) {
                    return u"it was not kept"_s;
                }
                if (random.bounded(2) == 0) {
                    done = act(
                        u"score"_s, [&] { return service_->setScore(a, 1 + random.bounded(10)); },
                        [](His& his) { his.inside = true; });
                } else {
                    done = act(
                        u"note"_s,
                        [&] { return service_->setNote(a, QString::number(random.bounded(100))); },
                        [](His& his) { his.inside = true; });
                }
                break;
            case 17: { // of the selection: its star, "Ver más tarde", Archivo
                const auto work = (*repository_->anime(a)).value_or(AnimeRecord{});
                const auto kind = random.bounded(3);
                const bool on = !(kind == 0   ? work.favorite
                                  : kind == 1 ? his.later
                                              : work.archived);
                const auto name = QStringList{u"star"_s, u"mark later"_s, u"archive"_s}[kind];
                if (!his.inside) {
                    continue;
                }
                press(
                    name + (on ? u" on"_s : u" off"_s),
                    [&](LibraryModel& cards) {
                        if (kind == 0) {
                            cards.setFavorite({a}, on);
                        } else if (kind == 1) {
                            cards.setWatchLater({a}, on);
                        } else {
                            cards.archive({a}, on);
                        }
                    },
                    [&](His& his) { his.later = kind == 1 ? on : his.later; });
                break;
            }
            case 18: // downloads some of the ones it had, from a card, or puts them for later
            case 19:
            case 20:
            case 21: {
                if (goes_ != (random.bounded(2) == 0)) {
                    goes_ = !goes_;
                    emit manager_->addingChanged();
                }
                const auto first = 1.0 + random.bounded(3);
                const auto numbers =
                    random.bounded(2) == 0 ? QList<double>{first} : QList<double>{1, 2, 3};
                const bool all = his.inside && random.bounded(4) == 0; // of those chosen
                const bool starts = std::ranges::all_of(numbers, [&](double number) {
                    return manager_->activeTaskFor(a, number).value_or(downloads::Task{}).held;
                });
                press(
                    u"card download "_s + (all ? u"all"_s : QString::number(numbers.size())),
                    [&](LibraryModel& cards) {
                        all ? cards.downloadWorks({a}) : cards.downloadWork(a, a, {}, numbers);
                    },
                    [starts](His& his) { // taken out, what was left for later starts by itself
                        his.inside = his.inside || !starts;
                        his.later = false;
                    });
                break;
            }
            case 22: // moves them there, takes them out, or starts them
            case 23:
            case 24: {
                const auto kind = random.bounded(3);
                const bool some = random.bounded(2) == 0;
                QList<qint64> ids;
                for (const auto& task : manager_->tasks()) {
                    if (task.slug == a && (!some || random.bounded(2) == 0)) {
                        ids << task.id;
                    }
                }
                const bool force = random.bounded(3) == 0;
                press(
                    QStringList{u"to later"_s, u"out of later"_s, u"start"_s}[kind],
                    [&](LibraryModel& cards) {
                        if (kind == 0) {
                            cards.requests()->moveToLater(ids);
                        } else if (kind == 1) {
                            cards.requests()->removeFromLater(ids);
                        } else {
                            cards.requests()->start(ids, force);
                        }
                    },
                    [](His&) {});
                break;
            }
            case 27: // one of its episodes has its file, or it is put away, by somebody else
            case 28: {
                if (!his.inside) {
                    continue;
                }
                const auto number = 1 + random.bounded(3);
                const bool filed = random.bounded(3) != 0;
                if (!(filed ? repository_->setEpisodeFile(
                                  a, number, root_->filePath(u"a-%1.mp4"_s.arg(number)), 1000)
                            : service_->archive(a, true))) {
                    return u"it was not kept"_s;
                }
                steps << (filed ? u"file %1"_s.arg(number) : u"put away"_s);
                break;
            }
            default: // or it is asked for, or played, by nobody who takes anything back
                if (!his.inside) {
                    continue;
                }
                if (random.bounded(2) == 0) {
                    if (!manager_->enqueueMany(a, {1.0 + random.bounded(3)}, a,
                                               downloads::TaskOrigin::Automatic)) {
                        return u"it was not queued"_s;
                    }
                    steps << u"queued"_s;
                } else {
                    const auto was = his;
                    if (!repository_->setWatchState(a, 1.0 + random.bounded(3),
                                                    random.bounded(2) == 0 ? WatchState::Watching
                                                                           : WatchState::Watched,
                                                    200'000)) {
                        return u"it was not played"_s;
                    }
                    his.later = false;
                    his.became(was, spoken_);
                    steps << u"player"_s;
                }
            }
            if (!done) {
                return u"a change failed after: "_s + steps.join(u", "_s);
            }
            if (!misnamed.isEmpty()) {
                return u"another name, "_s + misnamed + u" after: "_s + steps.join(u", "_s);
            }
            if (const auto work = (*repository_->anime(a)).value_or(AnimeRecord{});
                work.inLibrary != his.inside || work.followed() != his.followed()) {
                return u"it is followed, or not, as it should not after: "_s + steps.join(u", "_s);
            } else if (work.archived && !work.inLibrary) {
                return u"it is archived out of the library after: "_s + steps.join(u", "_s);
            }
            if (random.bounded(2) == 0) {
                settle();
            } else if (random.bounded(2) == 0) {
                QTest::qWait(random.bounded(6)); // halfway
            }
        }
        // In the end everything answers.
        speaks();
        stop();
        server_->now += FakeApi::kStep;
        start();
        settle();
        start(0ms);
        settle();

        const auto told = toldOf(a);
        const auto counted = newOf(a);
        const auto downloads = of(a, downloaded_);
        QStringList faults;
        const auto check = [&faults](const char* what, int number, qsizetype times, Due is_due,
                                     bool due_now) {
            if (times > (is_due == Due::Again ? 2 : 1) || (is_due == Due::No && times > 0) ||
                (is_due == Due::Yes && due_now && times == 0)) {
                faults << u"a%1 %2 %3 times"_s.arg(number).arg(QLatin1StringView(what)).arg(times);
            }
        };
        for (const auto& [number, is_due] : his.due.asKeyValueRange()) {
            check("told", number, told.count(number), is_due, true);
            check("counted", number, counted.count(number), is_due == Due::Quiet ? Due::No : is_due,
                  true);
            check("downloaded", number, downloads.count(number), his.downloaded.value(number),
                  true);
        }
        for (const auto number : told + counted + downloads) {
            if (!his.due.contains(static_cast<int>(number))) {
                faults << u"a%1 was there from the start"_s.arg(number);
            }
        }
        const auto work = (*repository_->anime(a)).value_or(AnimeRecord{});
        if (work.inLibrary != his.inside || work.followed() != his.followed()) {
            faults << u"a is there or followed, or not, as it should not"_s;
        }
        for (int number = 4; number <= server_->works[b].episodes; ++number) {
            if (toldOf(b).count(number) != 1) {
                faults << u"b%1 told %2 times"_s.arg(number).arg(toldOf(b).count(number));
            }
        }
        return faults.isEmpty() ? QString()
                                : faults.join(u", "_s) + u" after: "_s + steps.join(u", "_s);
    }

    // The next question, now: the computer woke up.
    void askAgain() {
        const auto asked = server_->sinces.size();
        const auto homes = server_->homes;
        auto awake = policy();
        awake.homeInterval = 2ms;
        service_->setMaintenancePolicy(awake);
        QTRY_VERIFY(server_->homes > homes);
        server_->now += 7 * kMinute;
        QTRY_VERIFY(server_->sinces.size() > asked);
        service_->setMaintenancePolicy(policy());
    }
};

QTEST_GUILESS_MAIN(LibraryNewsTest)
#include "library_news_test.moc"
