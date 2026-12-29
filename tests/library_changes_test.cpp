// What a library asks the API to follow its works, against a server that answers late, twice, cut
// or not at all: an episode is never lost nor told twice.

#include "fake_api.h"
#include "library/library_repository.h"
#include "library/library_service.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <utility>

using namespace animehub;
using namespace animehub::library;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;
using testing::FakeApi;

namespace {

constexpr auto kEver = "1970-01-01T00:00:00.000Z"_L1;
constexpr qint64 kDay = 24LL * 3600 * 1000;

QByteArray episodesPage(int page, int count, int pages) {
    QJsonArray items;
    for (int number = (page - 1) * 50 + 1; number < (page - 1) * 50 + 1 + count; ++number) {
        items.append(QJsonObject{{u"id"_s, QString::number(number)}, {u"number"_s, number}});
    }
    return QJsonDocument(QJsonObject{{u"data"_s, items},
                                     {u"meta"_s, QJsonObject{{u"page"_s, page},
                                                             {u"perPage"_s, 50},
                                                             {u"totalPages"_s, pages},
                                                             {u"totalRecords"_s, pages * 50}}}})
        .toJson(QJsonDocument::Compact);
}

// Remembers which works were asked for, in order. The server may see them in another one: those on
// their way at once travel by different connections.
class Network final : public QNetworkAccessManager {
public:
    explicit Network(QStringList& works) : works_(works) {}

    std::function<void(const QUrl&)> asks; // called as each request leaves

protected:
    QNetworkReply* createRequest(Operation operation, const QNetworkRequest& request,
                                 QIODevice* body) override {
        if (asks) {
            asks(request.url());
        }
        const auto parts = request.url().path().split(u'/');
        if (parts.size() == 5 && parts.at(3) == u"anime" && parts.at(4) != u"changes") {
            works_.append(parts.at(4));
        }
        return QNetworkAccessManager::createRequest(operation, request, body);
    }

private:
    QStringList& works_;
};

} // namespace

class LibraryChangesTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;
    std::unique_ptr<FakeApi> server_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<LibraryRepository> repository_;
    std::unique_ptr<Network> network_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<LibraryService> service_;
    QList<std::pair<QString, QList<double>>> told_;
    QStringList asked_; // the works, in the order they were asked for
    qint64 clock_ = 0;  // how far this computer's clock is from the right time

    // Nothing by itself after the first question: each test moves on what it is about.
    [[nodiscard]] LibraryService::MaintenancePolicy policy() const {
        return {.startupSweepDelay = 0ms,
                .sweepInterval = 1h,
                .sweepSpacing = 0ms,
                .finishedSweepSpacing = 0ms,
                .franchiseExpansionSpacing = 0ms,
                .homeInterval = 1h,
                .changesInterval = 1h,
                .changesRetry = 1h,
                .now = [this] { return QDateTime::currentDateTimeUtc().addMSecs(clock_); },
                .uptime = [this] { return server_->now; }}; // the time that goes by is its own
    }

    // AnimeHub starts, on the library as it was left.
    void start(const LibraryService::MaintenancePolicy& policy,
               std::chrono::milliseconds timeout = 5s) {
        stop();
        repository_ = std::make_unique<LibraryRepository>(*database_);
        network_ = std::make_unique<Network>(asked_);
        api_ = std::make_unique<api::ApiClient>(
            *network_, api::ApiClient::Options{.baseUrl = server_->url(),
                                               .cacheDirectory = root_->filePath(u"cache"_s),
                                               .timeout = timeout});
        service_ = std::make_unique<LibraryService>(*repository_, *api_);
        connect(service_.get(), &LibraryService::newEpisodes, this,
                [this](const QString& slug, const QList<double>& numbers) {
                    told_.append({slug, numbers});
                });
        service_->setMaintenancePolicy(policy);
        service_->startWatching(1h);
    }
    void start() {
        start(policy());
    }
    void stop() {
        service_.reset();
        api_.reset();
        network_.reset();
    }

    // A followed work of the library, with the episodes the server has, looked at `age` ago.
    void own(const QString& slug, const QString& status = u"AIRING"_s, int episodes = 3,
             qint64 age = 3600 * 1000) {
        server_->add(slug, status, episodes);
        AnimeRecord record;
        record.slug = slug;
        record.title = slug;
        record.status = api::statusFromKey(status);
        QVERIFY(repository_->saveSnapshot(record));
        QVERIFY(repository_->setInLibrary(slug, true));
        QList<api::Episode> known;
        for (int number = 1; number <= episodes; ++number) {
            known.append({.id = slug + QString::number(number), .number = double(number)});
        }
        QVERIFY(repository_->syncEpisodes(slug, known, false));
        looked(slug, age);
    }
    void looked(const QString& slug, qint64 age) {
        QVERIFY(database_->run(u"UPDATE anime SET refreshed_at = ? WHERE slug = ?"_s,
                               {storage::nowMs() - age, slug}));
    }

    // One of the catalogue, as its card knows it.
    [[nodiscard]] static AnimeRecord recordOf(const QString& slug) {
        AnimeRecord record;
        record.slug = record.title = slug;
        record.status = api::AnimeStatus::Airing;
        return record;
    }
    void withoutChanges() {
        server_->onChanges = [](const QString&) {
            return FakeApi::Response{.status = 404, .body = "{\"title\":\"Not Found\"}"};
        };
    }
    // AnimeHub starts, and what its first question was answered is learned.
    void startAnswered() {
        const auto now = QDateTime::currentDateTimeUtc();
        const auto asked = server_->sinces.size();
        start();
        QTRY_VERIFY(server_->sinces.size() > asked);
        if (server_->onChanges) {
            QTest::qWait(50);
        } else {
            QTRY_VERIFY(ChangeLog(*database_).askedAt() >= now);
        }
    }
    // The next question, now: the computer woke up.
    void askAgain() {
        const auto asked = server_->sinces.size();
        auto awake = policy();
        awake.homeInterval = 10ms;
        service_->setMaintenancePolicy(awake);
        QTRY_VERIFY(server_->homes >= 2);
        clock_ += 7 * 60 * 1000;
        QTRY_VERIFY(server_->sinces.size() > asked);
        service_->setMaintenancePolicy(policy());
    }

    // The library knows everything up to the server's last half hour.
    void upToDate() {
        ChangeLog log(*database_);
        QVERIFY(log.advance(
            {.text = server_->until(), .ms = server_->now / FakeApi::kStep * FakeApi::kStep},
            QDateTime::currentDateTimeUtc().addSecs(-1)));
    }
    [[nodiscard]] QString keptUntil() const {
        const ChangeLog log(*database_); // as the next start reads it
        return log.until() ? log.until()->text : QString();
    }
    [[nodiscard]] bool passing() const {
        return ChangeLog(*database_).pass().has_value();
    }
    [[nodiscard]] int newEpisodes(const QString& slug) const {
        const auto entry = repository_->entry(slug);
        return entry && *entry ? (*entry)->newEpisodes : -1;
    }

private slots:
    void init() {
        root_ = std::make_unique<QTemporaryDir>();
        server_ = std::make_unique<FakeApi>();
        QVERIFY(server_->listen());
        auto opened = storage::Database::open(root_->filePath(u"library.sqlite3"_s));
        QVERIFY(opened);
        database_ = std::move(*opened);
        repository_ = std::make_unique<LibraryRepository>(*database_);
        told_.clear();
        asked_.clear();
        clock_ = 0;
    }

    void cleanup() {
        stop();
        repository_.reset();
        database_.reset();
        server_.reset();
        root_.reset();
    }

    // Point 1: `since` is the last `until` word for word, only what changed is asked for, and as
    // fresh as its change.
    void asksOnceAndRefreshesOnlyWhatChanged() {
        for (const auto* slug : {"one", "two", "three"}) {
            own(QString::fromLatin1(slug));
        }
        own(u"over"_s, u"FINISHED"_s, 12, 5 * kDay);
        server_->add(u"stranger"_s, u"AIRING"_s, 1);
        upToDate();
        const auto since = server_->until();
        server_->change(u"two"_s, 1);
        server_->change(u"stranger"_s, 1);
        const auto changed_at = FakeApi::text(server_->works[u"two"_s].changedAt);
        server_->now += FakeApi::kStep;

        start();
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE(server_->sinces, QStringList{since});
        QCOMPARE(server_->refreshedSlugs(), QStringList{u"two"_s});
        QCOMPARE(server_->refreshes.first().asOf, changed_at);
        QCOMPARE(server_->refreshes.first().episodesAsOf, changed_at);
        QCOMPARE(told_.size(), 1);
        QCOMPARE(told_.first().first, u"two"_s);
        QCOMPARE(told_.first().second, QList<double>{4});
        QCOMPARE(newEpisodes(u"two"_s), 1);
        QCOMPARE(server_->requests(), 3);
    }

    // The same change comes again while its half hour is not over, now or after a restart.
    void theSameChangeAgainIsNothingNew() {
        own(u"one"_s);
        upToDate();
        server_->change(u"one"_s, 1); // after `until`, in its same half hour
        auto often = policy();
        often.changesInterval = 40ms;
        start(often);
        QTRY_VERIFY(server_->sinces.size() >= 4);
        QCOMPARE(server_->refreshed(u"one"_s), 1);
        QCOMPARE(QSet<QString>(server_->sinces.begin(), server_->sinces.end()),
                 QSet<QString>{server_->until()});
        const auto asked = server_->sinces.size();
        start();
        QTRY_VERIFY(server_->sinces.size() > asked);
        QTest::qWait(50);
        QCOMPARE(server_->refreshed(u"one"_s), 1);
        QCOMPARE(told_.size(), 1);

        // Another one of the same work is.
        server_->change(u"one"_s, 1);
        start();
        QTRY_COMPARE(told_.size(), 2);
        QCOMPARE(told_.last().second, QList<double>{5});
        QCOMPARE(server_->refreshed(u"one"_s), 2);
    }

    // Point 4: a change that brings no episode says nothing, and is shown.
    void anotherSynopsisIsNoNews() {
        own(u"old"_s, u"FINISHED"_s, 12, 5 * kDay);
        upToDate();
        server_->change(u"old"_s);
        start();
        QSignalSpy shown(service_.get(), &LibraryService::animeChanged);
        QTRY_COMPARE(server_->refreshed(u"old"_s), 1);
        QTRY_COMPARE(shown.size(), 1);
        QVERIFY(told_.isEmpty());
        QCOMPARE(newEpisodes(u"old"_s), 0);
        QCOMPARE((*repository_->anime(u"old"_s))->synopsis, server_->works[u"old"_s].synopsis);
    }

    // Point 2, and a library of 0.7.1 at its first start: no moment kept, so every work is looked
    // at once, those followed on air first, and nothing it already had is told.
    void theFirstStartLooksAtEveryWorkOnce() {
        own(u"airing"_s, u"AIRING"_s, 7, 3600 * 1000);
        own(u"recent"_s, u"FINISHED"_s, 12, 3600 * 1000); // not due by its age
        own(u"stale"_s, u"FINISHED"_s, 12, 3 * kDay);
        const auto until = server_->until();
        start();
        QTRY_VERIFY(!keptUntil().isEmpty() && !passing());
        QCOMPARE(server_->sinces, QStringList{kEver});
        QCOMPARE(server_->refreshes.size(), 3);
        QCOMPARE(asked_, (QStringList{u"airing"_s, u"stale"_s, u"recent"_s}));
        for (const auto& refresh : std::as_const(server_->refreshes)) {
            QCOMPARE(refresh.asOf, until);
            QCOMPARE(refresh.episodesAsOf, until);
        }
        QVERIFY(told_.isEmpty());
        QCOMPARE(keptUntil(), until);
        start();
        QTRY_COMPARE(server_->sinces.size(), 2);
        QCOMPARE(server_->sinces.last(), until);
        QTest::qWait(50);
        QCOMPARE(server_->refreshes.size(), 3);
    }

    // Closed in the middle of that pass, it goes on with those left; what changes meanwhile does
    // not wait for its end.
    void aPassGoesOnWhereItWasLeft() {
        for (const auto* slug : {"a", "b", "c", "d"}) {
            own(QString::fromLatin1(slug), u"FINISHED"_s, 2, 3 * kDay);
        }
        own(u"airing"_s);
        auto slow = policy();
        slow.finishedSweepSpacing = 200ms;
        start(slow);
        QTRY_COMPARE(server_->refreshes.size(), 2); // the one on air and the first of the rest
        QTRY_VERIFY(!service_->isRefreshing(server_->refreshes.last().slug));
        QVERIFY(passing());
        const auto until = keptUntil();
        server_->change(u"airing"_s, 1);

        start(slow);
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(server_->sinces.last(), until);
        start();
        QTRY_VERIFY(!passing());
        for (const auto* slug : {"a", "b", "c", "d"}) {
            QCOMPARE(server_->refreshed(QString::fromLatin1(slug)), 1);
        }
        QCOMPARE(server_->refreshed(u"airing"_s), 2);
        QCOMPARE(told_.size(), 1);
    }

    void anIncompleteAnswerIsOnePass() {
        own(u"one"_s);
        own(u"over"_s, u"FINISHED"_s, 12, 3600 * 1000);
        upToDate();
        server_->now += 31 * kDay; // AnimeHub was closed for a month
        server_->change(u"over"_s, 1);
        auto often = policy();
        often.changesInterval = 40ms;
        start(often);
        QTRY_VERIFY(!keptUntil().isEmpty() && !passing() && server_->refreshes.size() >= 2);
        QTRY_VERIFY(server_->sinces.size() >= 4);
        QCOMPARE(server_->refreshed(u"one"_s), 1);
        QVERIFY(server_->refreshed(u"over"_s) <= 2); // the pass, and its change after `until`
        QCOMPARE(told_.size(), 1);
        QCOMPARE(keptUntil(), server_->until());
    }

    // A server that never can tell is followed as one without the question, not pass after pass.
    void neverCompleteDoesNotChainPasses() {
        own(u"one"_s);
        own(u"over"_s, u"FINISHED"_s, 12, 3600 * 1000);
        upToDate();
        server_->onChanges = [this](const QString& since) {
            server_->now += FakeApi::kStep; // each gives another `until`
            return FakeApi::Response{.body = QJsonDocument(server_->answer(since, false)).toJson()};
        };
        auto often = policy();
        often.changesInterval = 20ms;
        start(often);
        QTRY_VERIFY(server_->sinces.size() >= 8);
        QCOMPARE(server_->refreshed(u"one"_s), 1);
        QCOMPARE(server_->refreshed(u"over"_s), 1);
        clock_ = kDay + 1000;
        QTRY_COMPARE(server_->refreshed(u"over"_s), 2); // the next day, once more
        const auto asked = server_->sinces.size();
        QTRY_VERIFY(server_->sinces.size() >= asked + 5);
        QCOMPARE(server_->refreshed(u"over"_s), 2);
    }

    // Point 3: without an answer, by their age as before.
    void withoutAnAnswerItLooksByAge_data() {
        QTest::addColumn<FakeApi::Response>("answer");
        const auto of = [](int status, const QByteArray& body) {
            return FakeApi::Response{.status = status, .body = body};
        };
        QTest::newRow("not there") << of(404, "{\"title\":\"Not Found\"}");
        QTest::newRow("fails") << of(500, "{\"title\":\"Internal Server Error\"}");
        QTest::newRow("cut") << FakeApi::Response{.drop = true};
        QTest::newRow("a portal's page") << of(200, "<html>Sign in</html>");
        QTest::newRow("no complete")
            << of(200, R"({"data":[],"meta":{"until":"2026-12-24T14:30:00.000Z"}})");
        QTest::newRow("no zone") << of(
            200, R"({"data":[],"meta":{"until":"2026-12-24T14:30:00","complete":true}})");
        QTest::newRow("a work without its time")
            << of(200, R"({"data":[{"slug":"airing"}],"meta":{"until":"2026-12-24T14:30:00.000Z",)"
                       R"("complete":true}})");
    }
    void withoutAnAnswerItLooksByAge() {
        QFETCH(FakeApi::Response, answer);
        own(u"airing"_s, u"AIRING"_s, 3, 3600 * 1000);
        own(u"stale"_s, u"FINISHED"_s, 12, 25 * 3600 * 1000);
        own(u"recent"_s, u"FINISHED"_s, 12, 23 * 3600 * 1000);
        server_->works[u"airing"_s].episodes = 4;
        server_->onChanges = [&](const QString&) { return answer; };
        start();
        QTRY_COMPARE(server_->refreshes.size(), 2);
        QTRY_COMPARE(told_.size(), 1);
        QTest::qWait(50);
        QCOMPARE(server_->refreshes.size(), 2);
        QCOMPARE(asked_, (QStringList{u"airing"_s, u"stale"_s}));
        QVERIFY(keptUntil().isEmpty());
        // Qt sends again by itself, once, what a closed connection left without any answer.
        QCOMPARE(server_->sinces.size(), answer.drop ? 2 : 1);
    }

    // The works the last good answer covered are not due until a day after it.
    void aFailureAfterAGoodAnswerIsNoSweep() {
        own(u"stale"_s, u"FINISHED"_s, 12, 5 * kDay);
        upToDate();
        server_->onChanges = [](const QString&) { return FakeApi::Response{.status = 500}; };
        start();
        QTRY_COMPARE(server_->sinces.size(), 1);
        QTest::qWait(80);
        QVERIFY(server_->refreshes.isEmpty());
        clock_ = kDay + 1000;
        start();
        QTRY_COMPARE(server_->refreshed(u"stale"_s), 1);
    }

    // Once it answers again, what the failure put in line is no longer needed.
    void anAnswerEndsTheSweepOfAFailure() {
        for (const auto* slug : {"a", "b", "c"}) {
            own(QString::fromLatin1(slug), u"FINISHED"_s, 2, 3 * kDay);
        }
        upToDate();
        clock_ = 3 * kDay; // it last answered three days ago
        bool fails = true;
        server_->onChanges = [&](const QString&) -> std::optional<FakeApi::Response> {
            return fails ? std::optional(FakeApi::Response{.status = 500}) : std::nullopt;
        };
        auto slow = policy();
        slow.finishedSweepSpacing = 300ms;
        slow.changesRetry = 100ms;
        slow.changesInterval = 100ms;
        start(slow);
        QTRY_COMPARE(server_->refreshes.size(), 1);
        fails = false;
        QTRY_COMPARE(keptUntil(), server_->until());
        const auto asked = server_->sinces.size();
        QTRY_VERIFY(server_->sinces.size() >= asked + 5);
        QVERIFY(server_->refreshes.size() <= 2);
    }

    // The net: a week without an answer naming it.
    void whatNoAnswerNamesIsLookedAtEveryWeek() {
        own(u"six"_s, u"AIRING"_s, 3, 6 * kDay);
        own(u"eight"_s, u"AIRING"_s, 3, 8 * kDay);
        own(u"nine"_s, u"FINISHED"_s, 3, 9 * kDay);
        upToDate();
        start();
        QTRY_COMPARE(server_->refreshes.size(), 2);
        QTest::qWait(50);
        QCOMPARE(server_->refreshes.size(), 2);
        QCOMPARE(asked_, (QStringList{u"nine"_s, u"eight"_s}));
        QCOMPARE(server_->refreshes.first().asOf, server_->until());
    }

    // RED ZONE. Closed between the answer and the writing: the question is the same again, what
    // was written is not asked for twice, and no episode is told twice or left out.
    void closingBeforeWritingRepeatsAndNeverSkips() {
        for (const auto* slug : {"a", "b", "c"}) {
            own(QString::fromLatin1(slug));
        }
        upToDate();
        const auto since = keptUntil();
        for (const auto* slug : {"a", "b", "c"}) {
            server_->change(QString::fromLatin1(slug), 1);
        }
        server_->now += FakeApi::kStep;
        server_->onWork = [](const QString& slug,
                             bool episodes) -> std::optional<FakeApi::Response> {
            return slug == u"b" && episodes ? std::optional(FakeApi::Response{.delayMs = 60'000})
                                            : std::nullopt;
        };
        start();
        QTRY_COMPARE(server_->refreshed(u"b"_s), 1);
        QTRY_COMPARE(told_.size(), 2);
        QCOMPARE(keptUntil(), since);
        stop();

        server_->onWork = {};
        start();
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE(server_->sinces, (QStringList{since, since}));
        QCOMPARE(server_->refreshed(u"a"_s), 1);
        QCOMPARE(server_->refreshed(u"b"_s), 2);
        QCOMPARE(server_->refreshed(u"c"_s), 1);
        QCOMPARE(told_.size(), 3);
        for (const auto* slug : {"a", "b", "c"}) {
            QCOMPARE(newEpisodes(QString::fromLatin1(slug)), 1);
        }
    }

    // RED ZONE. A second answer names a newer change of a work whose refresh, for the first, is
    // still on its way: that one may not hold it.
    void twoAnswersInARowLoseNothing() {
        own(u"one"_s);
        upToDate();
        server_->change(u"one"_s, 1);
        const auto first = FakeApi::text(server_->works[u"one"_s].changedAt);
        bool slow = true;
        const auto old = episodesPage(1, 4, 1); // what the first refresh was answered
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            return slow && episodes ? std::optional(FakeApi::Response{.body = old, .delayMs = 300})
                                    : std::nullopt;
        };
        auto often = policy();
        often.changesInterval = 50ms;
        often.sweepSpacing = 5ms;
        start(often, 2s);
        QTRY_COMPARE(server_->refreshed(u"one"_s), 1);
        QTRY_VERIFY(!server_->refreshes.first().episodesAsOf.isEmpty());
        slow = false;
        // Only the next answer names it: no other question may make up for what this one loses.
        bool named = false;
        server_->onChanges = [&](const QString&) -> std::optional<FakeApi::Response> {
            return std::exchange(named, true) ? std::optional(FakeApi::Response{.delayMs = 60'000})
                                              : std::nullopt;
        };
        server_->change(u"one"_s, 1);
        const auto second = FakeApi::text(server_->works[u"one"_s].changedAt);
        server_->now += FakeApi::kStep; // the `until` to keep is past both
        QTRY_COMPARE(told_.size(), 2);
        QCOMPARE(told_.at(0).second, QList<double>{4});
        QCOMPARE(told_.at(1).second, QList<double>{5});
        QCOMPARE(server_->refreshes.at(0).asOf, first);
        QCOMPARE(server_->refreshes.at(1).asOf, second);
        server_->onChanges = {};
        const auto asked = server_->sinces.size();
        QTRY_VERIFY_WITH_TIMEOUT(server_->sinces.size() >= asked + 2, 20000);
        QCOMPARE(server_->refreshed(u"one"_s), 2);
    }

    // RED ZONE. The page of the work was asked for before the change: the work waits for it to end
    // and is asked for again, without another question.
    void aChangeWaitsForThePageOnItsWay() {
        own(u"one"_s);
        upToDate();
        server_->change(u"one"_s, 1);
        bool slow = true;
        const auto old = episodesPage(1, 3, 1);
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            return slow && episodes ? std::optional(FakeApi::Response{.body = old, .delayMs = 300})
                                    : std::nullopt;
        };
        start();
        service_->refreshShown(u"one"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        QTRY_COMPARE(server_->sinces.size(), 1);
        QTRY_VERIFY(!server_->refreshes.isEmpty() &&
                    !server_->refreshes.first().episodesAsOf.isEmpty());
        slow = false;
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first().second, QList<double>{4});
        QCOMPARE(server_->refreshed(u"one"_s), 2);
        QCOMPARE(server_->sinces.size(), 1);
    }

    // RED ZONE. An answer that comes after its question was given up is nothing.
    void aLateAnswerKeepsTheMoment() {
        own(u"one"_s);
        upToDate();
        const auto since = keptUntil();
        server_->change(u"one"_s, 1);
        server_->now += FakeApi::kStep;
        int question = 0;
        server_->onChanges = [&](const QString& asked) -> std::optional<FakeApi::Response> {
            if (++question > 1) {
                return std::nullopt;
            }
            return FakeApi::Response{.body = QJsonDocument(server_->answer(asked, true)).toJson(),
                                     .delayMs = 600};
        };
        auto often = policy();
        often.changesRetry = 500ms;
        start(often, 200ms);
        QTRY_COMPARE(server_->sinces.size(), 2);
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE(server_->sinces, (QStringList{since, since}));
        QCOMPARE(told_.size(), 1);
        QCOMPARE(newEpisodes(u"one"_s), 1);
    }

    // RED ZONE. This computer's clock moves; the moments are the server's.
    void aClockThatMovesChangesNoMoment_data() {
        QTest::addColumn<qint64>("moved");
        QTest::newRow("a year back") << -365 * kDay;
        QTest::newRow("a year ahead") << 365 * kDay;
    }
    void aClockThatMovesChangesNoMoment() {
        QFETCH(qint64, moved);
        own(u"one"_s);
        own(u"over"_s, u"FINISHED"_s, 12, 3600 * 1000);
        upToDate();
        const auto since = keptUntil();
        server_->change(u"one"_s, 1);
        server_->now += FakeApi::kStep;
        clock_ = moved;
        start();
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE(server_->sinces, QStringList{since});
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first().second, QList<double>{4});
        // Its age says nothing any more: looked at once.
        QTRY_COMPARE(server_->refreshed(u"over"_s), 1);
    }

    // The server no longer takes the moment it gave: as at the first start.
    void aRefusedMomentStartsOver() {
        own(u"one"_s);
        own(u"over"_s, u"FINISHED"_s, 12, 3600 * 1000);
        upToDate();
        const auto since = keptUntil();
        server_->now -= 2 * FakeApi::kStep;
        server_->works[u"one"_s].episodes = 4;
        start();
        QTRY_VERIFY(!passing() && keptUntil() == server_->until());
        QCOMPARE(server_->sinces, (QStringList{since, kEver}));
        QCOMPARE(server_->refreshes.size(), 2);
        QCOMPARE(told_.size(), 1);
    }

    // Point 6: nothing begins to be asked while the server says to wait. By when each request
    // leaves, since the answer that said so was heard: what left before could not know, and goes on
    // with its list; a computer that stalls only makes the next one later.
    void waitsAsLongAsItIsTold() {
        own(u"one"_s);
        own(u"two"_s);
        upToDate();
        server_->change(u"one"_s, 1);
        server_->change(u"two"_s, 1);
        const FakeApi::Response wait{.status = 429, .headers = {{"Retry-After", "1"}}};
        bool limit = true;
        server_->onWork = [&](const QString&, bool) {
            return std::exchange(limit, false) ? std::optional(wait) : std::nullopt;
        };
        auto often = policy();
        often.changesInterval = 50ms;
        often.changesRetry = 50ms;
        often.sweepSpacing = 200ms;
        start(often);
        QElapsedTimer heard;
        qint64 next = -1; // the first request after that, whatever it asks for
        connect(network_.get(), &QNetworkAccessManager::finished, this, [&](QNetworkReply* reply) {
            if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 429) {
                heard.start();
                next = -1;
            }
        });
        network_->asks = [&](const QUrl& url) {
            if (heard.isValid() && next < 0 && !url.path().endsWith(u"/episodes")) {
                next = heard.elapsed();
            }
        };
        QTRY_VERIFY(heard.isValid());
        QCoreApplication::processEvents();
        service_->checkNow();
        QTRY_COMPARE(told_.size(), 2);
        QVERIFY2(next >= 950, qPrintable(QString::number(next)));
        QTRY_COMPARE(keptUntil(), server_->until());

        // The question itself, too.
        heard.invalidate();
        limit = true;
        server_->onChanges = [&](const QString&) {
            return std::exchange(limit, false) ? std::optional(wait) : std::nullopt;
        };
        QTRY_VERIFY(heard.isValid());
        QTRY_VERIFY(next >= 0);
        QVERIFY2(next >= 950, qPrintable(QString::number(next)));
        network_->asks = {};
    }

    // One the API no longer has is as written; a page of something in between is no answer.
    void aWorkThatIsGoneHoldsNothingBack() {
        own(u"gone"_s);
        own(u"here"_s);
        upToDate();
        const auto since = keptUntil();
        server_->change(u"gone"_s);
        server_->change(u"here"_s, 1);
        server_->now += FakeApi::kStep;
        server_->onWork = [](const QString& slug, bool) -> std::optional<FakeApi::Response> {
            return slug == u"gone" ? std::optional(FakeApi::Response{
                                         .status = 404, .body = "404 page not found\n"})
                                   : std::nullopt;
        };
        start();
        QTRY_COMPARE(told_.size(), 1);
        QTRY_VERIFY(!service_->isRefreshing(u"gone"_s) && !service_->isRefreshing(u"here"_s));
        QCOMPARE(keptUntil(), since);

        server_->onWork = {};
        server_->works[u"gone"_s].gone = true;
        start();
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE(server_->refreshed(u"here"_s), 1);
        const auto asked = server_->refreshed(u"gone"_s);
        // It came back: that is a change.
        server_->works[u"gone"_s].gone = false;
        server_->change(u"gone"_s, 1);
        start();
        QTRY_COMPARE(server_->refreshed(u"gone"_s), asked + 1);
        QTRY_COMPARE(told_.size(), 2);
    }

    // A work that fails keeps the moment where it was, is asked for again before its time, less
    // and less often, and nobody else is.
    void aWorkThatFailsIsAskedForAgain() {
        own(u"bad"_s);
        own(u"good"_s);
        upToDate();
        const auto since = keptUntil();
        server_->change(u"bad"_s, 1);
        server_->change(u"good"_s, 1);
        server_->now += FakeApi::kStep;
        bool fails = true;
        server_->onWork = [&](const QString& slug, bool) -> std::optional<FakeApi::Response> {
            return fails && slug == u"bad" ? std::optional(FakeApi::Response{.status = 500})
                                           : std::nullopt;
        };
        auto often = policy();
        often.changesRetry = 20ms;
        start(often);
        QTRY_VERIFY(server_->refreshed(u"bad"_s) >= 3);
        QCOMPARE(keptUntil(), since);
        fails = false;
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE(QSet<QString>(server_->sinces.begin(), server_->sinces.end()),
                 QSet<QString>{since});
        QCOMPARE(server_->refreshed(u"good"_s), 1);
        QCOMPARE(told_.size(), 2);
    }

    // Taken out of the library while it waited its turn.
    void aWorkTakenOutHoldsNothingBack() {
        own(u"one"_s);
        own(u"two"_s);
        upToDate();
        server_->change(u"one"_s, 1);
        server_->change(u"two"_s, 1);
        server_->now += FakeApi::kStep;
        auto slow = policy();
        slow.sweepSpacing = 200ms;
        start(slow);
        QTRY_COMPARE(server_->refreshed(u"one"_s), 1);
        QVERIFY(service_->remove(u"two"_s));
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE(server_->refreshed(u"two"_s), 0);
    }

    // Many at once go one by one, at today's pace.
    void manyChangesGoOneByOne() {
        for (int index = 0; index < 5; ++index) {
            own(QStringLiteral("work-%1").arg(index));
        }
        upToDate();
        for (int index = 0; index < 5; ++index) {
            server_->change(QStringLiteral("work-%1").arg(index), 1);
        }
        auto spaced = policy();
        spaced.sweepSpacing = 60ms;
        QList<qint64> at;
        QElapsedTimer clock;
        clock.start();
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            if (!episodes) {
                at.append(clock.elapsed());
            }
            return std::nullopt;
        };
        start(spaced);
        QTRY_COMPARE(told_.size(), 5);
        QCOMPARE(at.size(), 5);
        QVERIFY2(at.last() - at.first() >= 4 * 45, qPrintable(QString::number(at.last())));
    }

    // Back from sleep: its clock went on and its timers did not.
    void asksWhenTheComputerWakesUp() {
        own(u"one"_s);
        upToDate();
        auto awake = policy();
        awake.homeInterval = 50ms;
        start(awake);
        QTRY_VERIFY(server_->homes >= 3);
        QCOMPARE(server_->sinces.size(), 1);
        server_->change(u"one"_s, 1);
        clock_ += 8 * 3600 * 1000;
        QTRY_COMPARE(server_->sinces.size(), 2);
        QTRY_COMPARE(told_.size(), 1);
    }

    void asksWhenTheConnectionComesBack() {
        own(u"one"_s);
        upToDate();
        start();
        QTRY_COMPARE(server_->sinces.size(), 1);
        QTRY_COMPARE(keptUntil(), server_->until());
        bool down = true;
        server_->onHome = [&]() -> std::optional<FakeApi::Response> {
            return down ? std::optional(FakeApi::Response{.drop = true}) : std::nullopt;
        };
        service_->checkNow();
        QTRY_VERIFY(server_->homes >= 1);
        server_->change(u"one"_s, 1);
        QTest::qWait(50);
        QCOMPARE(server_->sinces.size(), 1);
        down = false;
        service_->checkNow();
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(server_->sinces.size(), 2);
    }

    // An anime's page does not put back an older copy than what is stored.
    void aPageAsksForNoLessThanWhatIsStored() {
        own(u"one"_s);
        upToDate();
        server_->change(u"one"_s, 1);
        const auto changed_at = FakeApi::text(server_->works[u"one"_s].changedAt);
        start();
        QTRY_COMPARE(told_.size(), 1);
        int shown = 0;
        const auto show = [&](const QString& slug) {
            shown = 0;
            service_->refreshShown(slug, this,
                                   [&](const api::Result<api::AnimeDetail>&) { ++shown; });
        };
        show(u"one"_s);
        QTRY_COMPARE(shown, 1);
        QTRY_VERIFY(!service_->isRefreshing(u"one"_s));
        QCOMPARE(server_->refreshes.last().asOf, changed_at);
        QCOMPARE(server_->refreshes.last().episodesAsOf, changed_at);
        // The saved copy is the same one whatever moment was named.
        server_->now += FakeApi::kStep;
        show(u"one"_s);
        QCOMPARE(shown, 1);
        QTRY_COMPARE(shown, 2);
        // One outside the library shares everybody's copy.
        server_->add(u"stranger"_s, u"AIRING"_s, 1);
        show(u"stranger"_s);
        QTRY_COMPARE(shown, 1);
        QVERIFY(server_->refreshes.last().asOf.isEmpty());
    }

    // RED ZONE. The second page fails: the episodes of the first are stored, so nobody would find
    // them new again.
    void episodesStoredBeforeAFailureAreTold() {
        own(u"long"_s, u"AIRING"_s, 50);
        upToDate();
        server_->change(u"long"_s, 60);
        int failures = 1;
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            const auto& last = server_->server().requests().last();
            if (episodes && last.query.contains("page=3") && failures-- > 0) {
                return FakeApi::Response{.status = 500};
            }
            return std::nullopt;
        };
        auto often = policy();
        often.changesRetry = 20ms;
        start(often);
        QTRY_COMPARE(told_.size(), 2);
        QList<double> numbers = told_.at(0).second + told_.at(1).second;
        QCOMPARE(numbers.size(), 60);
        std::ranges::sort(numbers);
        QCOMPARE(numbers.first(), 51);
        QCOMPARE(numbers.last(), 110);
        QCOMPARE(QSet<double>(numbers.begin(), numbers.end()).size(), 60);
        QCOMPARE(newEpisodes(u"long"_s), 60);
    }

    // RED ZONE. Taken out while its second page is on its way, and that page fails: what the first
    // one brought is still news when it comes back.
    void aRemovalWhosePageFailsLosesNothing() {
        own(u"long"_s, u"AIRING"_s, 49);
        upToDate();
        server_->change(u"long"_s, 2);
        server_->now += FakeApi::kStep;
        int cuts = 0;
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            if (!episodes || cuts > 0 ||
                !server_->server().requests().last().query.contains("page=2")) {
                return std::nullopt;
            }
            ++cuts;
            return FakeApi::Response{.status = 500, .delayMs = 200};
        };
        start();
        QTRY_COMPARE(cuts, 1);
        const auto removed =
            service_->change(u"long"_s, [&] { return service_->remove(u"long"_s); });
        QVERIFY(removed);
        QTRY_VERIFY(!service_->isRefreshing(u"long"_s));
        QVERIFY(told_.isEmpty());
        QVERIFY(service_->undo(*removed));
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first().second, (QList<double>{50, 51}));
        QCOMPARE(newEpisodes(u"long"_s), 2);
    }

    // The first list of a work is shown as it arrives.
    void aFirstListIsStoredPageByPage() {
        server_->add(u"long"_s, u"AIRING"_s, 120);
        upToDate();
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            if (!episodes || !server_->server().requests().last().query.contains("page=2")) {
                return std::nullopt;
            }
            return FakeApi::Response{.delayMs = 60'000};
        };
        start();
        QVERIFY(service_->add(recordOf(u"long"_s)));
        QTRY_COMPARE(repository_->episodes(u"long"_s)->size(), 50);
    }

    // RED ZONE. New episodes at both sides of a page, and the second one does not arrive: closed,
    // or taken out and brought back meanwhile, all of them are told, once.
    void episodesAtBothSidesOfAPageAreAllTold_data() {
        QTest::addColumn<int>("known");
        QTest::addColumn<int>("added");
        QTest::addColumn<QString>("how");
        for (const auto* how : {"closed", "closed twice", "brought back", "brought back, closed"}) {
            QTest::addRow("50 and 51, %s", how) << 49 << 2 << QString::fromLatin1(how);
            QTest::addRow("99 to 151, %s", how) << 98 << 53 << QString::fromLatin1(how);
        }
    }
    void episodesAtBothSidesOfAPageAreAllTold() {
        QFETCH(const int, known);
        QFETCH(const int, added);
        QFETCH(const QString, how);
        own(u"long"_s, u"AIRING"_s, known);
        upToDate();
        server_->change(u"long"_s, added);
        server_->now += FakeApi::kStep;
        const int pages = (known + added + 49) / 50;
        const auto last = "page=" + QByteArray::number(pages);
        int cuts = 0;
        const auto cut_last = [&](int delay) {
            server_->onWork = [&, delay](const QString&,
                                         bool episodes) -> std::optional<FakeApi::Response> {
                if (!episodes || !server_->server().requests().last().query.contains(last)) {
                    return std::nullopt;
                }
                ++cuts;
                return FakeApi::Response{.body = episodesPage(pages, 1, pages), .delayMs = delay};
            };
        };
        const bool back = how.startsWith(u"brought back");
        cut_last(how == u"brought back" ? 200 : 60'000);
        start();
        QTRY_COMPARE(cuts, 1);
        QVERIFY(told_.isEmpty());
        QCOMPARE(newEpisodes(u"long"_s), 0); // nothing is known that is not told
        if (back) {
            const auto removed =
                service_->change(u"long"_s, [&] { return service_->remove(u"long"_s); });
            QVERIFY(removed);
            QVERIFY(service_->undo(*removed));
        }
        if (how == u"closed twice") {
            start();
            QTRY_COMPARE(cuts, 2);
        }
        server_->onWork = {};
        if (how != u"brought back") {
            start();
        }
        QTRY_COMPARE(repository_->episodes(u"long"_s)->size(), known + added);
        QTRY_COMPARE(keptUntil(), server_->until());
        start();
        QTest::qWait(50);
        QList<double> numbers;
        for (const auto& [slug, episodes] : std::as_const(told_)) {
            numbers += episodes;
        }
        std::ranges::sort(numbers);
        QCOMPARE(numbers.size(), added);
        QCOMPARE(QSet<double>(numbers.begin(), numbers.end()).size(), added);
        QCOMPARE(numbers.first(), known + 1);
        QCOMPARE(newEpisodes(u"long"_s), added);
    }

    // RED ZONE. A work that comes into the library is cut before its episodes are all in, by
    // closing (twice in a row) or by the network: no answer names it for that, and it is looked at
    // again. Its first list tells nothing, whole or in two parts, and what comes out later is told
    // once.
    void aJoinThatIsCutIsLookedAtAgain_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("step");
        QTest::addColumn<bool>("answers");
        for (const auto* how : {"added", "added again", "kept"}) {
            for (const auto* step : {"page", "episodes", "second page"}) {
                for (const bool answers : {true, false}) {
                    QTest::addRow("%s, cut at its %s%s", how, step,
                                  answers ? "" : ", without /anime/changes")
                        << QString::fromLatin1(how) << QString::fromLatin1(step) << answers;
                }
            }
        }
    }
    void aJoinThatIsCutIsLookedAtAgain() {
        QFETCH(const QString, how);
        QFETCH(const QString, step);
        QFETCH(const bool, answers);
        const auto slug = u"new"_s;
        own(u"other"_s);
        if (how == u"added again") {
            own(slug, u"AIRING"_s, 60);
        }
        upToDate();
        if (!answers) {
            withoutChanges();
        }
        startAnswered();
        if (how == u"added again") {
            QVERIFY(service_->remove(slug));
            server_->change(slug, 4); // out of the library: nobody's news
            server_->now += FakeApi::kStep;
        } else {
            server_->add(slug, u"AIRING"_s, 64);
        }
        const auto held = [&](bool episodes) {
            const bool second = server_->server().requests().last().query.contains("page=2");
            return step == u"page" ? !episodes : episodes && second == (step == u"second page");
        };
        int cuts = 0;
        server_->onWork = [&](const QString& asked,
                              bool episodes) -> std::optional<FakeApi::Response> {
            if (asked != slug || !held(episodes)) {
                return std::nullopt;
            }
            ++cuts;
            return FakeApi::Response{.delayMs = 60'000};
        };
        if (how == u"kept") {
            QVERIFY(service_->remember(recordOf(slug)));
            QVERIFY(service_->setFlag(slug, Flag::Favorite, true));
        } else {
            QVERIFY(service_->add(recordOf(slug)));
        }
        QTRY_COMPARE(cuts, 1);
        start();
        QTRY_COMPARE(cuts, 2);
        stop();
        server_->onWork = {};
        clock_ += 26 * 3600 * 1000; // opened again the next day

        start();
        QTRY_COMPARE(repository_->episodes(slug)->size(), 64);
        QTRY_VERIFY(!service_->isRefreshing(slug));
        QVERIFY(told_.isEmpty());
        QCOMPARE(newEpisodes(slug), 0);
        const auto asked = server_->refreshed(slug);
        server_->change(slug, 1);
        server_->now += FakeApi::kStep;
        clock_ += 7 * 3600 * 1000;
        start();
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first(), std::pair(slug, QList<double>{65}));
        QCOMPARE(newEpisodes(slug), 1);
        start(); // and it is a work like any other
        QTRY_VERIFY(server_->sinces.size() >= 4);
        QTest::qWait(50);
        QCOMPARE(told_.size(), 1);
        if (answers) {
            QCOMPARE(server_->refreshed(slug), asked + 1);
        }
    }

    // The same by the network, with AnimeHub open: it goes on once the connection is back.
    void aJoinWithoutNetworkGoesOnWhenItIsBack_data() {
        QTest::addColumn<bool>("episodes");
        QTest::newRow("at its page") << false;
        QTest::newRow("at its episodes") << true;
    }
    void aJoinWithoutNetworkGoesOnWhenItIsBack() {
        QFETCH(const bool, episodes);
        own(u"other"_s);
        upToDate();
        startAnswered();
        server_->add(u"new"_s, u"AIRING"_s, 5);
        server_->onHome = [] { return FakeApi::Response{.drop = true}; };
        server_->onWork = [&](const QString&, bool asked) -> std::optional<FakeApi::Response> {
            return asked == episodes ? std::optional(FakeApi::Response{.drop = true})
                                     : std::nullopt;
        };
        QSignalSpy failed(service_.get(), &LibraryService::refreshFailed);
        QVERIFY(service_->add(recordOf(u"new"_s)));
        service_->checkNow();
        QTRY_COMPARE(failed.size(), 1);
        QTRY_VERIFY(server_->homes >= 1);
        QTest::qWait(50);
        const auto homes = server_->homes;
        server_->onHome = {};
        server_->onWork = {};
        service_->checkNow();
        QTRY_VERIFY(server_->homes > homes);
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 5);
        QVERIFY(told_.isEmpty());
        QTRY_VERIFY(!service_->isRefreshing(u"new"_s));

        // Its next one, named by an answer or seen first at the home, is news.
        server_->change(u"new"_s, 1);
        start();
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first().second, QList<double>{6});
    }

    // The works of a franchise come in together, with the one that was added or as it grows;
    // AnimeHub closes with the third on its way.
    void aFranchiseThatIsCutIsLookedAtAgain_data() {
        QTest::addColumn<bool>("grows");
        QTest::newRow("six with the one added") << false;
        QTest::newRow("four into the two there") << true;
    }
    void aFranchiseThatIsCutIsLookedAtAgain() {
        QFETCH(const bool, grows);
        own(u"other"_s);
        upToDate();
        const QStringList works{u"s1"_s, u"s2"_s, u"s3"_s, u"s4"_s, u"s5"_s, u"s6"_s};
        for (const auto& slug : works) {
            server_->add(slug, u"AIRING"_s, 3);
        }
        startAnswered();
        if (grows) {
            server_->works[u"s1"_s].sequels = {u"s2"_s};
            QVERIFY(service_->add(recordOf(u"s1"_s)));
            QTRY_COMPARE(repository_->episodes(u"s2"_s)->size(), 3);
            QTRY_VERIFY(!service_->isRefreshing(u"s2"_s));
        }
        server_->works[u"s1"_s].sequels = works.sliced(1);
        QSet<QString> answered;
        QString cut;
        server_->onWork = [&](const QString& slug,
                              bool episodes) -> std::optional<FakeApi::Response> {
            if (!episodes) {
                return std::nullopt;
            }
            if (answered.size() < 2) {
                answered.insert(slug);
                return std::nullopt;
            }
            cut = slug;
            return FakeApi::Response{.delayMs = 60'000};
        };
        if (grows) {
            server_->change(u"s1"_s);
            askAgain();
        } else {
            QVERIFY(service_->add(recordOf(u"s1"_s)));
        }
        QTRY_VERIFY(!cut.isEmpty());
        QVERIFY((*repository_->anime(cut))->refreshedAt.isValid());
        stop();
        server_->onWork = {};
        startAnswered();
        for (const auto& slug : works) {
            QTRY_COMPARE(repository_->episodes(slug)->size(), 3);
            QTRY_VERIFY(!service_->isRefreshing(slug));
        }
        QVERIFY(told_.isEmpty());

        for (const auto& slug : works) {
            server_->change(slug, 1);
        }
        server_->now += FakeApi::kStep;
        const auto asked = server_->refreshes.size();
        start();
        QTRY_COMPARE(keptUntil(), server_->until());
        startAnswered();
        QTest::qWait(50);
        QCOMPARE(server_->refreshes.size(), asked + works.size());
        QCOMPARE(told_.size(), works.size());
        for (const auto& slug : works) {
            QCOMPARE(told_.count(std::pair(slug, QList<double>{4})), 1);
            QCOMPARE(newEpisodes(slug), 1);
        }
    }

    // An episode that comes out after a work was added and before it could be looked at is news;
    // those that were out are not.
    void whatComesOutAfterACutJoinIsNews_data() {
        QTest::addColumn<bool>("known");
        QTest::newRow("added") << false;
        QTest::newRow("added again") << true;
    }
    void whatComesOutAfterACutJoinIsNews() {
        QFETCH(const bool, known);
        own(known ? u"new"_s : u"other"_s);
        upToDate();
        startAnswered();
        if (known) {
            QVERIFY(service_->remove(u"new"_s));
            server_->change(u"new"_s, 1); // while it was out
        } else {
            server_->add(u"new"_s, u"AIRING"_s, 4);
        }
        server_->onWork = [](const QString&, bool) { return FakeApi::Response{.delayMs = 60'000}; };
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QTRY_COMPARE(server_->refreshed(u"new"_s), 1);
        stop();
        server_->onWork = {};
        server_->now += 2 * FakeApi::kStep;
        server_->change(u"new"_s, 1);
        start();
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 5);
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first().second, QList<double>{5});
        QCOMPARE(newEpisodes(u"new"_s), 1);
        start();
        QTRY_COMPARE(server_->sinces.size(), 3);
        QTest::qWait(50);
        QCOMPARE(told_.size(), 1);
    }

    // The same where /anime/changes never answered: what was out, the home tells, asked before the
    // work was added or after.
    void whatComesOutAfterACutJoinIsNewsWithoutAnswers_data() {
        QTest::addColumn<bool>("before");
        QTest::addColumn<bool>("episodes");
        for (const bool before : {true, false}) {
            for (const bool episodes : {false, true}) {
                QTest::addRow("home %s, cut at its %s", before ? "before" : "after",
                              episodes ? "episodes" : "page")
                    << before << episodes;
            }
        }
    }
    void whatComesOutAfterACutJoinIsNewsWithoutAnswers() {
        QFETCH(const bool, before);
        QFETCH(const bool, episodes);
        own(u"other"_s);
        withoutChanges();
        server_->add(u"new"_s, u"AIRING"_s, 3);
        server_->change(u"new"_s, 1); // out before it is added, and the newest there is
        server_->now += 1000;         // the server says its time in seconds
        const auto out = server_->works[u"new"_s].publishedAt.value(4);
        server_->onHome = [out] {
            const QJsonObject anime{{u"id"_s, u"stranger"_s},
                                    {u"slug"_s, u"stranger"_s},
                                    {u"title"_s, u"stranger"_s},
                                    {u"status"_s, u"AIRING"_s},
                                    {u"mature"_s, false}};
            const auto episode = [](int number, qint64 published) {
                return QJsonObject{{u"id"_s, QString::number(number)},
                                   {u"number"_s, number},
                                   {u"publishedAt"_s, FakeApi::text(published)}};
            };
            const QJsonArray recent{
                QJsonObject{{u"anime"_s, anime}, {u"episode"_s, episode(1, out - kDay)}},
                QJsonObject{{u"anime"_s, anime}, {u"episode"_s, episode(2, out)}},
                QJsonObject{{u"anime"_s, anime}, {u"episode"_s, episode(3, out - 2 * kDay)}}};
            return FakeApi::Response{
                .body = QJsonDocument(
                            QJsonObject{{u"data"_s, QJsonObject{{u"featured"_s, QJsonArray{}},
                                                                {u"recentEpisodes"_s, recent},
                                                                {u"recentAnime"_s, QJsonArray{}}}}})
                            .toJson()};
        };
        startAnswered();
        // Another home is asked for only once the one before is read.
        const auto hear = [&] {
            const auto homes = server_->homes;
            QTRY_VERIFY((service_->checkNow(), server_->homes >= homes + 2));
        };
        if (before) {
            hear();
        }
        int cuts = 0;
        server_->onWork = [&](const QString& slug, bool asked) -> std::optional<FakeApi::Response> {
            if (slug != u"new" || asked != episodes) { // the other one may still be on its way
                return std::nullopt;
            }
            ++cuts;
            return FakeApi::Response{.delayMs = 60'000};
        };
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QTRY_COMPARE(cuts, 1);
        if (!before) {
            hear();
        }
        stop();
        server_->onWork = {};
        server_->now += 60 * 1000;
        server_->change(u"new"_s, 1);
        start();
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 5);
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first(), std::pair(u"new"_s, QList<double>{5}));
        QCOMPARE(newEpisodes(u"new"_s), 1);
        QTRY_VERIFY(!service_->isRefreshing(u"new"_s));
        start();
        QTRY_COMPARE(server_->sinces.size(), 3);
        QTest::qWait(50);
        QCOMPARE(told_.size(), 1);
    }

    // RED ZONE. Its page, asked for before an answer that found it out of the library, brings the
    // list of before when the work is already in it.
    void aPageOnItsWayIsNoRefreshOfAJoin() {
        own(u"other"_s);
        upToDate();
        server_->add(u"new"_s, u"AIRING"_s, 5);
        startAnswered();
        bool slow = true;
        const auto old = episodesPage(1, 4, 1);
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            return slow && episodes ? std::optional(FakeApi::Response{.body = old, .delayMs = 200})
                                    : std::nullopt;
        };
        service_->refreshShown(u"new"_s, this, [](const api::Result<api::AnimeDetail>&) {});
        QTRY_VERIFY(!server_->refreshes.isEmpty() && repository_->anime(u"new"_s)->has_value());
        QTest::qWait(20);
        slow = false;
        QVERIFY(service_->add(recordOf(u"new"_s)));
        QTRY_COMPARE(repository_->episodes(u"new"_s)->size(), 5);
        QTRY_VERIFY(!service_->isRefreshing(u"new"_s));
        QCOMPARE(server_->refreshed(u"new"_s), 2);
        QCOMPARE(server_->refreshes.last().episodesAsOf, server_->until());
        QVERIFY(told_.isEmpty());
        const auto joined = ChangeLog(*database_).joined();
        QVERIFY(joined && joined->isEmpty());
    }

    // RED ZONE. A work taken out and brought back: what came out in between is told, once,
    // wherever the answer that names it is, and whatever cuts the refresh that brings it.
    void undoingARemovalLosesNothing_data() {
        QTest::addColumn<QString>("when");
        QTest::addColumn<bool>("cut");
        for (const auto* when : {"after the answer", "with the answer on its way",
                                 "with the answer half written", "without /anime/changes"}) {
            QTest::addRow("%s", when) << QString::fromLatin1(when) << false;
            QTest::addRow("%s, and closed", when) << QString::fromLatin1(when) << true;
        }
    }
    void undoingARemovalLosesNothing() {
        QFETCH(const QString, when);
        QFETCH(const bool, cut);
        own(u"one"_s);
        own(u"two"_s);
        upToDate();
        if (when == u"without /anime/changes") {
            withoutChanges();
        }
        startAnswered();
        const auto removed = service_->change(u"one"_s, [&] { return service_->remove(u"one"_s); });
        QVERIFY(removed);
        server_->change(u"one"_s, 1);
        server_->change(u"two"_s, 1);
        server_->now += FakeApi::kStep;

        bool slow = true;
        server_->onWork = [&](const QString& slug,
                              bool episodes) -> std::optional<FakeApi::Response> {
            const bool late = slug == u"two" && when == u"with the answer half written";
            return slow && episodes && (late || (cut && slug == u"one"))
                       ? std::optional(FakeApi::Response{.delayMs = 60'000})
                       : std::nullopt;
        };
        if (when == u"after the answer") {
            askAgain();
            QTRY_COMPARE(keptUntil(), server_->until());
        } else if (when == u"with the answer on its way") {
            const auto answer =
                QJsonDocument(server_->answer(server_->sinces.last(), true)).toJson();
            server_->onChanges = [answer](const QString&) {
                return FakeApi::Response{.body = answer, .delayMs = 150};
            };
            askAgain();
        } else if (when == u"with the answer half written") {
            askAgain();
            QTRY_COMPARE(server_->refreshed(u"two"_s), 1);
        }
        QVERIFY(service_->undo(*removed));
        if (cut) {
            QTRY_VERIFY(server_->refreshed(u"one"_s) >= 1);
            QTest::qWait(30);
            slow = false;
            if (when != u"without /anime/changes") {
                server_->onChanges = {};
            }
            start();
        }
        const auto times = [this] { return told_.count(std::pair(u"one"_s, QList<double>{4})); };
        QTRY_COMPARE(times(), 1);
        if (when == u"after the answer" || when == u"with the answer half written") {
            const auto first =
                std::ranges::find(server_->refreshes, u"one"_s, &FakeApi::Refresh::slug);
            QCOMPARE(first->asOf, server_->until()); // no copy of before that answer
        }
        slow = false;
        if (when != u"without /anime/changes") {
            server_->onChanges = {};
        }
        start();
        QTest::qWait(100);
        QCOMPARE(times(), 1);
        QCOMPARE(newEpisodes(u"one"_s), 1);
        if (when != u"without /anime/changes") {
            QTRY_COMPARE(keptUntil(), server_->until());
            QCOMPARE(told_.count(std::pair(u"two"_s, QList<double>{4})), 1);
        }
    }

    // RED ZONE. Taken out with the refresh that brings an episode on its way, and another one comes
    // out before it is back. The one on its way ends with nobody to tell, or with the work back
    // and less than there is.
    void aRemovalWithItsEpisodeOnItsWayLosesNothing_data() {
        QTest::addColumn<bool>("back");
        QTest::newRow("back once it ended") << false;
        QTest::newRow("back before it ends") << true;
    }
    void aRemovalWithItsEpisodeOnItsWayLosesNothing() {
        QFETCH(const bool, back);
        own(u"one"_s);
        upToDate();
        server_->change(u"one"_s, 1);
        const auto old = episodesPage(1, 4, 1);
        bool slow = true;
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            return slow && episodes
                       ? std::optional(FakeApi::Response{.body = old, .delayMs = 2'000})
                       : std::nullopt;
        };
        start();
        QTRY_VERIFY(!server_->refreshes.isEmpty() &&
                    !server_->refreshes.first().episodesAsOf.isEmpty());
        slow = false;
        const auto removed = service_->change(u"one"_s, [&] { return service_->remove(u"one"_s); });
        QVERIFY(removed);
        server_->change(u"one"_s, 1);
        server_->now += FakeApi::kStep;
        askAgain();
        QTRY_COMPARE(keptUntil(), server_->until());
        if (!back) {
            // Out of the library it is stored like any other: taking it back makes it news again.
            QTRY_VERIFY(!service_->isRefreshing(u"one"_s));
            QCOMPARE(repository_->episodes(u"one"_s)->size(), 4);
            QVERIFY(told_.isEmpty());
        }
        QVERIFY(service_->undo(*removed));
        QTRY_COMPARE(repository_->episodes(u"one"_s)->size(), 5);
        QTRY_VERIFY(!service_->isRefreshing(u"one"_s));
        QList<double> numbers;
        for (const auto& [slug, episodes] : std::as_const(told_)) {
            numbers += episodes;
        }
        QCOMPARE(numbers, (QList<double>{4, 5}));
        QCOMPARE(newEpisodes(u"one"_s), 2);
        QCOMPARE(server_->refreshed(u"one"_s), 2);
        const auto joined = ChangeLog(*database_).joined();
        QVERIFY(joined && joined->isEmpty());
    }

    // The look of the net, cut halfway: not another week.
    void aLookOfTheNetThatIsCutIsRepeated_data() {
        QTest::addColumn<int>("known");
        QTest::newRow("at its only page") << 3;
        QTest::newRow("at the second one") << 60;
    }
    void aLookOfTheNetThatIsCutIsRepeated() {
        QFETCH(const int, known);
        own(u"eight"_s, u"AIRING"_s, known, 8 * kDay);
        QVERIFY(database_->run(u"UPDATE anime SET episodes_synced_at = refreshed_at"_s));
        upToDate();
        server_->works[u"eight"_s].episodes = known + 1;
        int cuts = 0;
        const auto last = "page=" + QByteArray::number(known / 50 + 1);
        server_->onWork = [&](const QString&, bool episodes) -> std::optional<FakeApi::Response> {
            if (!episodes || !server_->server().requests().last().query.contains(last)) {
                return std::nullopt;
            }
            ++cuts;
            return FakeApi::Response{.delayMs = 60'000};
        };
        start();
        QTRY_COMPARE(cuts, 1);
        server_->onWork = {};
        start();
        QTRY_COMPARE(told_.size(), 1);
        start();
        QTRY_COMPARE(server_->sinces.size(), 3);
        QTest::qWait(50);
        QCOMPARE(server_->refreshed(u"eight"_s), 2);
    }

    // A page the database does not take is not written: the moment stays and it is asked again.
    void aPageThatCannotBeWrittenIsAskedForAgain() {
        own(u"one"_s);
        upToDate();
        const auto since = keptUntil();
        server_->change(u"one"_s);
        server_->change(u"one"_s, 1);
        server_->now += FakeApi::kStep;
        QVERIFY(database_->run(u"CREATE TEMP TRIGGER full BEFORE UPDATE OF synopsis ON main.anime "
                               "BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END"_s));
        auto often = policy();
        often.changesRetry = 20ms;
        start(often);
        QTRY_VERIFY(server_->refreshed(u"one"_s) >= 2);
        QCOMPARE(keptUntil(), since);
        QVERIFY(database_->run(u"DROP TRIGGER full"_s));
        QTRY_COMPARE(keptUntil(), server_->until());
        QCOMPARE((*repository_->anime(u"one"_s))->synopsis, server_->works[u"one"_s].synopsis);
        QCOMPARE(told_.size(), 1);
        QCOMPARE(newEpisodes(u"one"_s), 1);
    }

    // RED ZONE. A refresh made for a broken picture finds the episode first.
    void anEpisodeFoundByARepairIsTold() {
        own(u"one"_s);
        const QUrl poster(u"https://old.example/one.webp"_s);
        AnimeRecord record;
        record.slug = record.title = u"one"_s;
        record.status = api::AnimeStatus::Airing;
        record.posterUrl = poster;
        QVERIFY(repository_->saveSnapshot(record));
        server_->works[u"one"_s].episodes = 4;
        upToDate();
        start();
        QTRY_COMPARE(server_->sinces.size(), 1);
        service_->repairMediaUrl(poster);
        QTRY_COMPARE(told_.size(), 1);
        QCOMPARE(told_.first().second, QList<double>{4});
    }

    // The server knows whose episodes are asked for, though they come before the detail.
    void theServerTakesBothInAnyOrder() {
        server_->add(u"one"_s, u"AIRING"_s, 60);
        QNetworkAccessManager network;
        const auto ask = [&](const QString& path) {
            auto* reply = network.get(QNetworkRequest(server_->url().resolved(QUrl(path))));
            QTRY_VERIFY(reply->isFinished());
            reply->deleteLater();
        };
        ask(u"anime/one/episodes?page=1&asOf=a"_s);
        ask(u"anime/one?asOf=a"_s);
        ask(u"anime/one/episodes?page=2&asOf=a"_s);
        ask(u"anime/one/episodes?page=1&asOf=b"_s);
        ask(u"anime/one?asOf=b"_s);
        ask(u"anime/one?asOf=c"_s);
        ask(u"anime/one/episodes?page=2&asOf=c"_s);
        QCOMPARE(server_->refreshes.size(), 3);
        for (const auto& refresh : std::as_const(server_->refreshes)) {
            QCOMPARE(refresh.episodesAsOf, refresh.asOf);
        }
    }

    void theLogKeepsWhatTheServerSaid() {
        const api::Instant until{.text = u"2026-12-24T16:30:00+02:00"_s, .ms = 1'798'122'600'000};
        const auto later = [&](qint64 ms) {
            return api::Instant{.text = FakeApi::text(until.ms + ms), .ms = until.ms + ms};
        };
        const auto now = QDateTime::fromMSecsSinceEpoch(1000, QTimeZone::UTC);
        {
            ChangeLog log(*database_);
            QVERIFY(!log.until() && !log.pass() && !log.asOf(u"one"_s));
            QVERIFY(log.startPass(until, now));
            QVERIFY(log.hold(u"one"_s, later(5)));
            QVERIFY(log.hold(u"two"_s, until));
            QVERIFY(log.hold(u"two"_s, later(-5))); // never less
        }
        {
            ChangeLog log(*database_);
            QCOMPARE(log.until()->text, until.text); // word for word
            QCOMPARE(log.until()->ms, until.ms);
            QCOMPARE(log.askedAt(), now);
            QCOMPARE(log.pass()->ms, until.ms);
            QVERIFY(log.holds(u"two"_s, until));
            QVERIFY(!log.holds(u"two"_s, later(1)));
            QCOMPARE(log.asOf(u"one"_s)->text, FakeApi::text(until.ms + 5));
            QCOMPARE(log.asOf(u"three"_s)->text, until.text);
            // While a pass is on, what it reached stays.
            QVERIFY(log.advance(later(1000), now));
            QVERIFY(log.holds(u"two"_s, until));
            QVERIFY(log.endPass());
            QVERIFY(!log.holds(u"two"_s, until));
        }
        ChangeLog log(*database_);
        QVERIFY(!log.pass());
        QCOMPARE(log.until()->ms, until.ms + 1000);
        // Another start over does not say that the works that joined were looked at.
        QVERIFY(repository_->saveSnapshot(recordOf(u"new"_s)));
        QVERIFY(log.join(u"new"_s, log.now()));
        QVERIFY(log.forget());
        QVERIFY(!ChangeLog(*database_).until());
        auto left = database_->run(u"SELECT COUNT(*) FROM maintenance"_s);
        QVERIFY(left && left->next());
        QCOMPARE(left->value(0).toInt(), 1);
        QCOMPARE(*ChangeLog(*database_).joined(), QSet<QString>{u"new"_s});
    }

    // RED ZONE. The library has since when each work is followed, whoever begins it, and only that.
    void theLogKeepsSinceWhenAWorkIsFollowed() {
        auto& log = repository_->changeLog();
        const auto since = [this](const QString& slug) {
            const auto joined = ChangeLog(*database_).joined(slug);
            return joined ? joined->value_or(-1) : -2;
        };
        qint64 uptime = 1000;
        log.setClocks([] { return QDateTime::currentDateTimeUtc(); }, [&] { return uptime; });
        const auto start = server_->now;
        QVERIFY(log.heard(QDateTime::fromMSecsSinceEpoch(start, QTimeZone::UTC)));
        const auto later = [&] {
            uptime += 60 * 1000;
            return start + uptime - 1000;
        };
        const auto one = u"one"_s;
        QVERIFY(repository_->saveSnapshot(recordOf(one)));
        auto at = later();
        QVERIFY(repository_->join(one));
        QCOMPARE(since(one), at);
        // Again there, or marked as a favourite: it was already.
        later();
        QVERIFY(repository_->join(one));
        QVERIFY(repository_->setFlag(one, Flag::Favorite, true));
        QVERIFY(repository_->setFlag(one, Flag::AutoDownload, true));
        QVERIFY(repository_->setFlag(one, Flag::Notify, false));
        QCOMPARE(since(one), at);
        QCOMPARE(log.joins(one), 1);
        // Its refresh is still due when it stops being followed, and it begins again later.
        QVERIFY(repository_->setFlag(one, Flag::AutoDownload, false));
        QCOMPARE(since(one), at);
        at = later();
        QVERIFY(repository_->setFlag(one, Flag::Notify, true));
        QCOMPARE(since(one), at);
        QVERIFY(repository_->setWatchLater(one, true));
        at = later();
        QVERIFY(repository_->setWatchLater(one, false));
        QCOMPARE(since(one), at);
        // Started, by whoever plays it.
        QVERIFY(repository_->setWatchLater(one, true));
        at = later();
        QVERIFY(repository_->setWatchState(one, 1, WatchState::Watching, 200'000));
        QCOMPARE(since(one), at);
        QVERIFY(repository_->setWatchLater(one, true));
        at = later();
        QVERIFY(repository_->setWatchedThrough(one, 1));
        QCOMPARE(since(one), at);
        QCOMPARE(log.joins(one), 5);
        later();
        QVERIFY(repository_->setWatchState(one, 2, WatchState::Watching, 200'000));
        QCOMPARE(since(one), at);
        QVERIFY(repository_->removePersonalRecord(one));
        QCOMPARE(since(one), -1);
        QCOMPARE(log.joins(one), 5);
        // One that comes in without being followed has a refresh due like any other.
        QVERIFY(repository_->setFlag(one, Flag::Notify, false));
        at = later();
        QVERIFY(repository_->join(one));
        QVERIFY(!(*repository_->anime(one))->followed());
        QCOMPARE(since(one), at);
    }
};

QTEST_GUILESS_MAIN(LibraryChangesTest)
#include "library_changes_test.moc"
