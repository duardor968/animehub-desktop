// What the library tells as new: every episode that comes out after its work was followed, once,
// and none that was out before, whatever is cut, closed, moved or asked meanwhile. The server's
// time is `server_->now`; this computer's follows it, `skew_` away.

#include "fake_api.h"
#include "library/library_repository.h"
#include "library/library_service.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <utility>

using namespace animehub;
using namespace animehub::library;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;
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
    QList<std::pair<QString, double>> told_;
    qint64 skew_ = 0;   // how far this computer's clock is from the right time
    qint64 booted_ = 0; // when it started, by the right time
    int held_ = 0;      // answers of this run that will not come
    int run_ = 0;       // how many times AnimeHub has started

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
                    }
                });
        service_->setMaintenancePolicy(policy);
        service_->startWatching(home);
    }
    void stop() {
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

    [[nodiscard]] QList<double> toldOf(const QString& slug) const {
        QList<double> numbers;
        for (const auto& [told, number] : told_) {
            if (told == slug) {
                numbers.append(number);
            }
        }
        std::ranges::sort(numbers);
        return numbers;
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
        skew_ = 0;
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
        QVERIFY(log.join(u"early"_s));
        uptime += kHour;
        clock -= 3000;
        QVERIFY(log.heard(at(kNow)));
        QCOMPARE(when(u"early"_s), kNow - kHour);
        QVERIFY(log.join(u"one"_s));
        QCOMPARE(when(u"one"_s), kNow);
        clock += kDay; // moved by hand
        QVERIFY(log.join(u"two"_s));
        QCOMPARE(when(u"two"_s), kNow);
        uptime += 8 * kHour; // asleep
        QVERIFY(log.join(u"three"_s));
        QCOMPARE(when(u"three"_s), kNow + 8 * kHour);
        // An answer that comes late, or an old copy, does not take it back; a later one moves it.
        QVERIFY(log.heard(at(kNow)));
        QVERIFY(log.join(u"three"_s));
        QCOMPARE(when(u"three"_s), kNow + 8 * kHour);
        QVERIFY(log.heard(at(kNow + 9 * kHour)));
        QVERIFY(log.join(u"four"_s));
        QCOMPARE(when(u"four"_s), kNow + 9 * kHour);
        QCOMPARE(when(u"one"_s), kNow); // what was known stays
        QCOMPARE(when(u"early"_s), kNow - kHour);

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
    // work is told and counted once, and none that came out while he did not. More of them, or
    // others, with ANIMEHUB_WALKS and ANIMEHUB_WALK_SEED.
    void aRandomWalkTellsEachEpisodeOnce() {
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
    // What the plain model says of an episode, by when it came out.
    enum class Due { Yes, Maybe, No };

    // One walk; what went wrong and how it got there, or nothing.
    QString walkOnce(quint32 seed) {
        QRandomGenerator random(seed);
        const auto a = u"a"_s;
        const auto b = u"b"_s;
        const bool answers = random.bounded(3) != 0;
        QStringList steps{answers ? u"/changes"_s : u"404"_s};
        own(b);
        server_->add(a, u"AIRING"_s, random.bounded(2) == 0 ? 3 : 48);
        if (!answers) {
            withoutChanges();
        } else if (random.bounded(2) == 0) {
            upToDate();
        }

        // The model: when each episode came out, against what he followed then.
        bool inside = false;
        bool followed = false;       // or kept for later
        QMap<int, Due> due;          // of `a`; of `b`, all of them
        QMap<int, Due> when_removed; // and what it was when he took it out
        std::optional<WorkChange> last;
        bool last_is_removal = false;
        bool followed_then = false;
        const auto leaves = [&] {
            for (auto& one : due) {
                one = one == Due::Yes ? Due::Maybe : one; // told or not, it was
            }
            inside = false;
        };

        start(random.bounded(2) == 0 ? 0ms : 1h);
        settle();
        const int length = 6 + random.bounded(10);
        for (int step = 0; step < length && !QTest::currentTestFailed(); ++step) {
            switch (random.bounded(10)) {
            case 0:
            case 1: { // an episode comes out
                const bool of_a = random.bounded(3) != 0;
                settle(); // no answer takes minutes to come
                out(of_a ? a : b, random.bounded(1, 50) * kMinute);
                if (of_a) {
                    due.insert(server_->works[a].episodes, inside && followed ? Due::Yes : Due::No);
                }
                steps << (of_a ? u"out a"_s : u"out b"_s);
                break;
            }
            case 2: // the server fails, or answers again
                server_->onWork = {};
                server_->delayMs = 0;
                switch (random.bounded(5)) {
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
                default:
                    steps << u"works"_s;
                }
                break;
            case 3: // he adds it, now or for later, follows it, or takes it out
            case 4: {
                if (inside && !followed && random.bounded(2) == 0) {
                    if (!service_->follow(a)) {
                        return u"following failed"_s;
                    }
                    last.reset();
                    followed = true;
                    steps << u"follow"_s;
                    break;
                }
                const bool later = !inside && random.bounded(3) == 0;
                if (inside) {
                    when_removed = due;
                }
                if (auto done =
                        service_->change(a,
                                         [&] {
                                             return inside  ? service_->remove(a)
                                                    : later ? service_->saveForLater(recordOf(a))
                                                            : service_->add(recordOf(a));
                                         });
                    done) {
                    last = std::move(*done);
                } else {
                    return u"a change failed"_s;
                }
                last_is_removal = inside;
                steps << (inside ? u"remove"_s : later ? u"later"_s : u"add"_s);
                if (inside) {
                    followed_then = followed;
                    leaves();
                } else {
                    inside = true;
                    followed = !later;
                }
                break;
            }
            case 5: // and takes that back
                if (!last) {
                    continue;
                }
                if (!service_->undo(*std::exchange(last, std::nullopt))) {
                    return u"an undo failed"_s;
                }
                steps << u"undo"_s;
                if (last_is_removal) {
                    for (auto one = due.begin(); one != due.end(); ++one) {
                        one.value() =
                            when_removed.value(one.key(), followed_then ? Due::Yes : Due::No);
                    }
                    inside = true;
                    followed = followed_then;
                } else {
                    leaves();
                }
                break;
            case 6: // closed, by a kill or not, and opened again
                if (random.bounded(2) == 0) {
                    settle();
                }
                stop();
                last.reset();
                server_->now += random.bounded(3) * 20 * kMinute;
                start(random.bounded(2) == 0 ? 0ms : 1h);
                steps << u"restart"_s;
                if (random.bounded(4) != 0) {
                    settle();
                }
                break;
            case 7: // it looks at the home, or asks what changed
                if (random.bounded(2) == 0) {
                    const auto& work = server_->works[a];
                    recentAtHome({{a, work.publishedAt.value(work.episodes, server_->now - kDay)},
                                  {u"stranger"_s, server_->now}});
                    service_->checkNow();
                    steps << u"home"_s;
                } else {
                    settle();
                    askAgain();
                    steps << u"changes"_s;
                }
                break;
            case 8: // somebody moves this computer's clock, once the server has spoken
                settle();
                skew_ += random.bounded(2) == 0 ? 2 * kHour : -2 * kHour;
                steps << u"clock"_s;
                break;
            default:
                service_->refreshShown(a, this, [](const api::Result<api::AnimeDetail>&) {});
                steps << u"page"_s;
            }
            if (random.bounded(2) == 0) {
                settle();
            } else if (random.bounded(2) == 0) {
                QTest::qWait(random.bounded(6)); // halfway
            }
        }
        // In the end everything answers.
        server_->onWork = {};
        server_->delayMs = 0;
        stop();
        server_->now += FakeApi::kStep;
        start();
        settle();
        start(0ms);
        settle();

        const auto told = toldOf(a);
        int count = 0;
        QStringList faults;
        for (const auto& [number, is_due] : due.asKeyValueRange()) {
            const auto times = told.count(number);
            count += is_due == Due::Yes ? 1 : 0;
            if (times > 1 || (is_due == Due::No && times > 0) ||
                (is_due == Due::Yes && inside && times == 0)) {
                faults << u"a%1 told %2 times"_s.arg(number).arg(times);
            }
        }
        for (const auto number : told) {
            if (!due.contains(static_cast<int>(number))) {
                faults << u"a%1 was there from the start"_s.arg(number);
            }
        }
        if (inside && followed && countOf(a) != count) {
            faults << u"a counts %1 new, not %2"_s.arg(countOf(a)).arg(count);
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
