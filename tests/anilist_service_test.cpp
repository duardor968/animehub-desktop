#include "fake_anilist.h"
#include "http_test_server.h"
#include "integrations/anilist_plan.h"
#include "integrations/anilist_service.h"
#include "library/library_service.h"

#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

using namespace animehub;
using namespace animehub::integrations::anilist;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;
using animehub::testing::FakeAniList;
using animehub::testing::HttpTestServer;
using library::WatchState;
using State = Service::State;

namespace {

// Everything logged while it lives: neither a token nor a title may be there.
class Log final {
public:
    Log() {
        text().clear();
        previous_ =
            qInstallMessageHandler([](QtMsgType, const QMessageLogContext&,
                                      const QString& message) { text() += message + u'\n'; });
    }
    ~Log() {
        qInstallMessageHandler(previous_);
    }
    static QString& text() {
        static QString log;
        return log;
    }

private:
    QtMessageHandler previous_;
};

} // namespace

class AniListServiceTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> folder_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> repository_;
    std::unique_ptr<QNetworkAccessManager> network_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<library::LibraryService> library_;
    std::unique_ptr<FakeAniList> anilist_;
    std::unique_ptr<Service> service_;
    QByteArray stored_; // the system's store
    bool store_works_ = true;
    std::chrono::milliseconds retry_ = 50ms;

    void open() {
        auto opened = storage::Database::open(folder_->filePath(u"library.sqlite3"_s));
        QVERIFY(opened);
        database_ = std::move(*opened);
        repository_ = std::make_unique<library::LibraryRepository>(*database_);
        library_ = std::make_unique<library::LibraryService>(*repository_, *api_);
    }

    void make(const QString& client = u"4321"_s) {
        Service::Options options;
        options.signIn.clientId = client;
        options.signIn.port = 0;
        options.client.endpoint = anilist_->url();
        options.client.window = 600ms;
        options.client.timeout = 5s;
        options.retry = retry_;
        options.retryLimit = 200ms;
        options.recheck = 0ms;
        service_ = std::make_unique<Service>(*library_, *database_, *network_,
                                             Service::Store{.read = [this] { return stored_; },
                                                            .save =
                                                                [this](const QByteArray& token) {
                                                                    if (store_works_) {
                                                                        stored_ = token;
                                                                    }
                                                                    return store_works_;
                                                                },
                                                            .remove = [this] { stored_.clear(); }},
                                             options);
        connect(service_.get(), &Service::signedIn, service_.get(),
                [service = service_.get()] { service->setEnabled(true); });
    }

    // Closed and opened again, with the integration on.
    void restart() {
        service_.reset();
        library_.reset();
        repository_.reset();
        database_.reset();
        open();
        make();
        service_->setEnabled(true);
    }

    void addAnime(const QString& slug, const QString& title, int year, int episodes, int watched,
                  int first = 1) {
        library::AnimeRecord record;
        record.slug = slug;
        record.title = title;
        record.category = u"TV Anime"_s;
        record.startYear = year;
        record.episodeCount = episodes;
        record.status = api::AnimeStatus::Finished;
        QVERIFY(repository_->saveSnapshot(record));
        QVERIFY(repository_->setInLibrary(slug, true));
        QList<api::Episode> list;
        for (int number = first; number < first + episodes; ++number) {
            list.append({.id = QString::number(number), .number = static_cast<double>(number)});
        }
        QVERIFY(repository_->syncEpisodes(slug, list, false));
        if (watched > 0) {
            QVERIFY(repository_->setWatchedThrough(slug, first + watched - 1));
        }
    }

    void setScore(const QString& slug, int score) {
        QVERIFY(database_->run(u"UPDATE anime SET score = ? WHERE slug = ?"_s, {score, slug}));
        library_->announce(slug);
    }

    void signIn() {
        const auto page = service_->signIn();
        QVERIFY(page.toString().endsWith(u"?client_id=4321&response_type=token"_s));
        service_->finishSignIn(u"http://127.0.0.1:38917/anilist#access_token="_s +
                               QString::fromLatin1(anilist_->token) +
                               u"&token_type=Bearer&expires_in=31536000"_s);
    }

    // Signed in, compared and level.
    void connected() {
        signIn();
        QTRY_VERIFY(service_->state() == State::Review || service_->state() == State::Synced);
        service_->applyChanges();
        QTRY_VERIFY(service_->state() == State::Synced && service_->pendingCount() == 0);
    }

    [[nodiscard]] QString titleLink(const QString& slug) const {
        for (const auto& [work, match] : service_->matches()) {
            if (work.slug == slug && !match.parts.isEmpty()) {
                return match.parts.first().title;
            }
        }
        return {};
    }

    [[nodiscard]] MatchState matchState(const QString& slug) const {
        for (const auto& [work, match] : service_->matches()) {
            if (work.slug == slug) {
                return match.state;
            }
        }
        return MatchState::Missing;
    }

private slots:
    void init() {
        folder_ = std::make_unique<QTemporaryDir>();
        network_ = std::make_unique<QNetworkAccessManager>();
        network_->setProxy(QNetworkProxy::NoProxy);
        api_ = std::make_unique<api::ApiClient>(
            *network_, api::ApiClient::Options{.baseUrl = QUrl(u"http://127.0.0.1:1/"_s)});
        anilist_ = std::make_unique<FakeAniList>();
        QVERIFY(anilist_->listen());
        stored_.clear();
        store_works_ = true;
        retry_ = 50ms;
        open();
        anilist_->add({.id = 1, .title = u"Frieren"_s, .year = 2023, .episodes = 28});
        anilist_->add({.id = 2, .title = u"Dr. Stone"_s, .year = 2019, .episodes = 24});
        anilist_->add({.id = 3, .title = u"Mushoku Tensei"_s, .year = 2021, .episodes = 11});
        anilist_->add({.id = 4, .title = u"Mushoku Tensei Part 2"_s, .year = 2021, .episodes = 12});
        make();
    }

    void cleanup() {
        service_.reset();
        library_.reset();
        repository_.reset();
        database_.reset();
        api_.reset();
        network_.reset();
        anilist_.reset();
        folder_.reset();
    }

    // --- Off

    void offItDoesNothing() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        QCOMPARE(service_->state(), State::SignedOut);
        const auto dump = [this] {
            QStringList rows;
            for (const auto* table :
                 {"anilist_match", "anilist_part", "anilist_pending", "anilist_account"}) {
                auto query =
                    database_->run(u"SELECT COUNT(*) FROM "_s + QString::fromLatin1(table));
                query->next();
                rows.append(query->value(0).toString());
            }
            return rows;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        service_->setEnabled(true); // on, and nobody signed in
        QVERIFY(library_->markWatched(u"frieren"_s, 7));
        QTest::qWait(100);
        QCOMPARE(dump(), (QStringList{u"0"_s, u"0"_s, u"0"_s, u"0"_s}));
        QVERIFY(anilist_->kinds.isEmpty());

        connected();
        const auto asked = anilist_->kinds.size();
        service_->setEnabled(false);
        QCOMPARE(service_->state(), State::Off);
        const auto before = dump();
        QVERIFY(library_->markWatched(u"frieren"_s, 8));
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 3);
        library_->announce(u"stone"_s);
        emit library_->listChanged();
        QTest::qWait(1200);
        QCOMPARE(dump(), before);
        QCOMPARE(anilist_->kinds.size(), asked);
        // Started again while off: not a request, not a row.
        service_.reset();
        make();
        QCOMPARE(service_->state(), State::Off);
        QTest::qWait(100);
        QCOMPARE(dump(), before);
        QCOMPARE(anilist_->kinds.size(), asked);
        // On again, what was watched meanwhile is shown before anything is written.
        service_->setEnabled(true);
        QTRY_COMPARE(service_->state(), State::Review);
        QCOMPARE(service_->changes().size(), 2);
        QCOMPARE(anilist_->list.value(1).progress, 7);
    }

    void withoutIdentifier() {
        service_.reset();
        make({});
        QVERIFY(!service_->isAvailable());
        QVERIFY(service_->signIn().isEmpty());
        service_->setEnabled(true);
        QCOMPARE(service_->state(), State::SignedOut);
    }

    // --- The session

    // The whole way of the browser, page included.
    void browserComesBack() {
        SignIn sign_in({.clientId = u"4321"_s, .port = 0});
        QSignalSpy authorized(&sign_in, &SignIn::authorized);
        QVERIFY(sign_in.start());
        QCOMPARE(sign_in.page(), QUrl(u"https://anilist.co/api/v2/oauth/authorize?client_id=4321&"
                                      "response_type=token"_s));
        const QUrl address(u"http://127.0.0.1:%1/anilist"_s.arg(sign_in.port()));
        const auto ask = [&](const QByteArray& method, const QUrl& url, const QByteArray& body,
                             const QByteArray& secret, const QByteArray& host = {}) {
            QNetworkRequest request(url);
            request.setHeader(QNetworkRequest::ContentTypeHeader, u"text/plain"_s);
            if (!secret.isEmpty()) {
                request.setRawHeader("X-AnimeHub", secret);
            }
            if (!host.isEmpty()) {
                request.setRawHeader("Host", host);
            }
            std::unique_ptr<QNetworkReply> reply(
                network_->sendCustomRequest(request, method, body));
            QSignalSpy finished(reply.get(), &QNetworkReply::finished);
            [&] { QVERIFY(finished.wait()); }();
            return std::pair(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(),
                             reply->readAll());
        };
        const auto [status, page] = ask("GET", address, {}, {});
        QCOMPARE(status, 200);
        const auto at = page.indexOf("nonce=\"") + 7;
        const auto secret = page.mid(at, page.indexOf('"', at) - at);
        QCOMPARE(secret.size(), 48);
        QVERIFY(!page.contains("%SECRET%"));
        // Neither another page, nor another name for this computer, nor another path.
        const QByteArray answer = "access_token=" + anilist_->token + "&token_type=Bearer";
        QCOMPARE(ask("POST", address, answer, {}).first, 403);
        QCOMPARE(ask("POST", address, answer, "guess").first, 403);
        QCOMPARE(ask("GET", address, {}, {}, "evil.example").first, 404);
        QCOMPARE(ask("GET", address.resolved(QUrl(u"/other"_s)), {}, {}).first, 404);
        QCOMPARE(ask("POST", address, "access_token=nonsense", secret).first, 400);
        QVERIFY(sign_in.isActive());
        QCOMPARE(authorized.count(), 0);
        QCOMPARE(ask("POST", address, answer, secret).first, 204);
        QCOMPARE(authorized.count(), 1);
        QCOMPARE(authorized.first().first().toByteArray(), anilist_->token);
        QVERIFY(!sign_in.isActive()); // nobody listens any more

        QSignalSpy denied(&sign_in, &SignIn::denied);
        QVERIFY(sign_in.start());
        const QUrl again(u"http://127.0.0.1:%1/anilist"_s.arg(sign_in.port()));
        const auto second = ask("GET", again, {}, {}).second;
        const auto next = second.mid(second.indexOf("nonce=\"") + 7, 48);
        QVERIFY(next != secret);
        QCOMPARE(ask("POST", again, "error=access_denied", next).first, 400);
        QCOMPARE(denied.count(), 1);
    }

    void nobodyComesBack() {
        SignIn sign_in({.clientId = u"1"_s, .port = 0, .patience = 30ms});
        QSignalSpy expired(&sign_in, &SignIn::expired);
        QVERIFY(sign_in.start());
        QTRY_COMPARE(expired.count(), 1);
        QVERIFY(!sign_in.isActive());
    }

    void signsInAndOut() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        QSignalSpy failed(service_.get(), &Service::signInFailed);
        QVERIFY(!service_->signIn().isEmpty());
        QCOMPARE(service_->state(), State::SigningIn);
        service_->finishSignIn(u"not a token"_s);
        QCOMPARE(failed.count(), 1);
        QCOMPARE(service_->state(), State::SigningIn);
        service_->cancelSignIn();
        QCOMPARE(service_->state(), State::SignedOut);
        QVERIFY(anilist_->kinds.isEmpty());

        connected();
        QCOMPARE(stored_, anilist_->token);
        QCOMPARE(service_->account()->name, u"Persona"_s);
        QCOMPARE(anilist_->list.value(1).progress, 5);
        QVERIFY(anilist_->userAgents.first().startsWith("AnimeHub-Desktop"));

        service_->signOut();
        QCOMPARE(service_->state(), State::SignedOut);
        QVERIFY(stored_.isEmpty());
        QVERIFY(!service_->account());
        const auto asked = anilist_->kinds.size();
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTest::qWait(100);
        QCOMPARE(anilist_->kinds.size(), asked);
        restart();
        QCOMPARE(service_->state(), State::SignedOut);
    }

    void sessionThatCannotBeKept() {
        store_works_ = false;
        QSignalSpy failed(service_.get(), &Service::signInFailed);
        signIn();
        QTRY_COMPARE(failed.count(), 1);
        QCOMPARE(failed.first().first().value<Service::SignInFailure>(),
                 Service::SignInFailure::NotSaved);
        QCOMPARE(service_->state(), State::SignedOut);
    }

    // Revoked there, or past its year: said once, and what is watched meanwhile waits.
    void revokedSession() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        QSignalSpy expired(service_.get(), &Service::sessionExpired);
        const auto old = anilist_->token;
        anilist_->token = "head.other.signature";
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(expired.count(), 1);
        QCOMPARE(service_->state(), State::Expired);
        QVERIFY(stored_.isEmpty());
        const auto asked = anilist_->kinds.size();
        QVERIFY(library_->markWatched(u"frieren"_s, 7));
        QTest::qWait(100);
        QCOMPARE(anilist_->kinds.size(), asked);
        QCOMPARE(service_->pendingCount(), 1);

        restart();
        QSignalSpy again(service_.get(), &Service::sessionExpired);
        QTest::qWait(100);
        QCOMPARE(service_->state(), State::Expired);
        QCOMPARE(again.count(), 0);
        QCOMPARE(anilist_->kinds.size(), asked);
        // The same person: it goes on where it was, without asking again.
        signIn();
        QTRY_COMPARE(anilist_->list.value(1).progress, 7);
        QTRY_COMPARE(service_->state(), State::Synced);
        QCOMPARE(service_->pendingCount(), 0);
    }

    // Turned off with its page open in the browser, or its account being read.
    void turnedOffWhileSigningInAgain() {
        connected();
        QSignalSpy expired(service_.get(), &Service::sessionExpired);
        const auto valid = std::exchange(anilist_->token, "head.other.signature");
        service_->readList();
        QTRY_COMPARE(expired.count(), 1);
        anilist_->token = valid;
        QVERIFY(!service_->signIn().isEmpty());
        service_->setEnabled(false);
        QCOMPARE(service_->state(), State::Off);
        service_->setEnabled(true);
        QCOMPARE(service_->state(), State::Expired);
        signIn();
        QCOMPARE(service_->state(), State::SigningIn);
        service_->setEnabled(false);
        QCOMPARE(service_->state(), State::Off);
        QTest::qWait(100);
        QVERIFY(stored_.isEmpty());
    }

    void expiredByItsOwnDate() {
        connected();
        const auto payload =
            "{\"exp\":" + QByteArray::number(QDateTime::currentSecsSinceEpoch() - 10) + "}";
        stored_ = "head." + payload.toBase64(QByteArray::Base64UrlEncoding) + ".signature";
        service_.reset();
        make();
        QSignalSpy expired(service_.get(), &Service::sessionExpired);
        const auto asked = anilist_->kinds.size();
        service_->setEnabled(true);
        QCOMPARE(expired.count(), 1);
        QCOMPARE(service_->state(), State::Expired);
        QTest::qWait(100);
        QCOMPARE(anilist_->kinds.size(), asked);
    }

    // What waited for one person never goes to another's list.
    void anotherPerson() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        anilist_->token = "head.other.signature";
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(service_->state(), State::Expired);
        anilist_->userId = 88;
        anilist_->list.clear();
        const auto saved = anilist_->saves.size();
        signIn();
        QTRY_COMPARE(service_->state(), State::Review);
        QCOMPARE(anilist_->saves.size(), saved);
        QCOMPARE(service_->pendingCount(), 0);
        QCOMPARE(service_->account()->userId, 88);
    }

    // --- The first comparison

    void nothingIsWrittenBeforeTheYes() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 28);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 3);
        addAnime(u"mushoku"_s, u"Mushoku Tensei"_s, 2021, 23, 15);
        addAnime(u"unknown"_s, u"Nadie lo conoce"_s, 2020, 12, 12);
        setScore(u"frieren"_s, 9);
        setScore(u"stone"_s, 7);
        anilist_->list = {{2, {u"PAUSED"_s, 10, 85}}, {3, {u"CURRENT"_s, 11, 0}}};
        signIn();
        QTRY_COMPARE(service_->state(), State::Review);
        QTest::qWait(100);
        QVERIFY(anilist_->saves.isEmpty());
        QCOMPARE(service_->changes().size(), 2);
        const auto& frieren = service_->changes().at(0);
        QCOMPARE(frieren.work.slug, u"frieren"_s);
        QVERIFY(!frieren.writes.first().before);
        QCOMPARE(frieren.writes.first().progress, 28);
        QCOMPARE(frieren.writes.first().status, u"COMPLETED"_s);
        QCOMPARE(frieren.writes.first().score, 90);
        const auto& mushoku = service_->changes().at(1);
        QCOMPARE(mushoku.writes.size(), 2);
        QCOMPARE(mushoku.writes.at(0).status, u"COMPLETED"_s);
        QVERIFY(!mushoku.writes.at(0).progress);
        QCOMPARE(mushoku.writes.at(1).progress, 4);
        QCOMPARE(mushoku.writes.at(1).status, u"CURRENT"_s);
        QCOMPARE(matchState(u"unknown"_s), MatchState::Missing);

        // Closed before answering: asked again, nothing written.
        restart();
        QTRY_COMPARE(service_->state(), State::Review);
        QVERIFY(anilist_->saves.isEmpty());

        service_->applyChanges();
        QTRY_COMPARE(service_->state(), State::Synced);
        QTRY_COMPARE(service_->pendingCount(), 0);
        QCOMPARE(anilist_->saves.size(), 3);
        QCOMPARE(anilist_->list.value(1), (FakeAniList::Entry{u"COMPLETED"_s, 28, 90}));
        // Further there, paused there and scored there: as the person left it.
        QCOMPARE(anilist_->list.value(2), (FakeAniList::Entry{u"PAUSED"_s, 10, 85}));
        QCOMPARE(anilist_->list.value(3), (FakeAniList::Entry{u"COMPLETED"_s, 11, 0}));
        QCOMPARE(anilist_->list.value(4), (FakeAniList::Entry{u"CURRENT"_s, 4, 0}));
        // A new start asks nothing.
        const auto asked = anilist_->kinds.size();
        restart();
        QTest::qWait(100);
        QCOMPARE(service_->state(), State::Synced);
        QCOMPARE(anilist_->kinds.size(), asked);
    }

    // The works already on the list are recognised without a search each.
    void theListSparesSearches() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 3);
        addAnime(u"mushoku"_s, u"Mushoku Tensei"_s, 2021, 23, 15);
        anilist_->list = {{1, {u"CURRENT"_s, 5, 0}},
                          {2, {u"CURRENT"_s, 3, 0}},
                          {3, {u"COMPLETED"_s, 11, 0}},
                          {4, {u"CURRENT"_s, 4, 0}}};
        anilist_->chunk = 2; // in several chunks
        signIn();
        QTRY_COMPARE(service_->state(), State::Synced); // level: there is nothing to ask
        QCOMPARE(anilist_->count(u"list"_s), 2);
        QCOMPARE(anilist_->count(u"search"_s), 0);
        QVERIFY(anilist_->saves.isEmpty());
        QCOMPARE(titleLink(u"stone"_s), u"Dr. Stone"_s);
    }

    void watchedWhileReviewing() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        signIn();
        QTRY_COMPARE(service_->state(), State::Review);
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QCOMPARE(service_->changes().first().writes.first().progress, 6);
        QVERIFY(anilist_->saves.isEmpty());
    }

    // The only change left out while reviewing: there is nothing to say yes to.
    void nothingLeftToReview() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        signIn();
        QTRY_COMPARE(service_->state(), State::Review);
        service_->exclude(u"frieren"_s);
        QCOMPARE(service_->state(), State::Synced);
        QVERIFY(service_->changes().isEmpty());
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTest::qWait(100);
        QVERIFY(anilist_->saves.isEmpty());
        QCOMPARE(service_->pendingCount(), 0);
    }

    // A library that cannot be read is not a library where nothing changes.
    void unreadableWhileReviewing() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        signIn();
        QTRY_COMPARE(service_->state(), State::Review);
        QVERIFY(database_->run(u"ALTER TABLE anilist_part RENAME TO away"_s));
        service_->applyChanges();
        QCOMPARE(service_->state(), State::Waiting);
        QVERIFY(database_->run(u"ALTER TABLE away RENAME TO anilist_part"_s));
        QTRY_COMPARE(service_->state(), State::Review);
        QCOMPARE(service_->changes().size(), 1);
        QVERIFY(anilist_->saves.isEmpty());
        service_->applyChanges();
        QTRY_COMPARE(anilist_->list.value(1).progress, 5);
    }

    // --- From then on

    void whatIsWatchedGoesUp() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 0);
        connected();
        QVERIFY(anilist_->saves.isEmpty());
        // Under way is not watched.
        QVERIFY(library_->markWatching(u"frieren"_s, 1, 60'000));
        QTest::qWait(100);
        QVERIFY(anilist_->saves.isEmpty());
        QVERIFY(library_->markWatched(u"frieren"_s, 1));
        QTRY_COMPARE(anilist_->list.value(1), (FakeAniList::Entry{u"CURRENT"_s, 1, 0}));
        QVERIFY(library_->markWatchedThrough(u"frieren"_s, 28));
        QTRY_COMPARE(anilist_->list.value(1), (FakeAniList::Entry{u"COMPLETED"_s, 28, 0}));
        setScore(u"frieren"_s, 8);
        QTRY_COMPARE(anilist_->list.value(1).score, 80);
        setScore(u"frieren"_s, 10);
        QTRY_COMPARE(anilist_->list.value(1).score, 100);
        QTRY_COMPARE(service_->pendingCount(), 0);
        // Only what changed is in each one.
        QCOMPARE(anilist_->saves.last(), (QJsonObject{{u"media"_s, 1}, {u"scoreRaw"_s, 100}}));
        // Taken back here: there it stays.
        const auto saved = anilist_->saves.size();
        QVERIFY(library_->markAllUnwatched(u"frieren"_s));
        QTest::qWait(100);
        QCOMPARE(anilist_->saves.size(), saved);
        QCOMPARE(anilist_->list.value(1).progress, 28);
    }

    // The person was there after the last time: what is there now rules.
    void neverLowers_data() {
        QTest::addColumn<FakeAniList::Entry>("there");
        QTest::addColumn<FakeAniList::Entry>("after"); // the sixth episode is watched here
        using Entry = FakeAniList::Entry;
        QTest::newRow("further") << Entry{u"CURRENT"_s, 12, 0} << Entry{u"CURRENT"_s, 12, 0};
        QTest::newRow("completed")
            << Entry{u"COMPLETED"_s, 28, 70} << Entry{u"COMPLETED"_s, 28, 70};
        QTest::newRow("dropped earlier")
            << Entry{u"DROPPED"_s, 3, 40} << Entry{u"CURRENT"_s, 6, 40};
        QTest::newRow("dropped further")
            << Entry{u"DROPPED"_s, 9, 40} << Entry{u"DROPPED"_s, 9, 40};
        QTest::newRow("planned") << Entry{u"PLANNING"_s, 0, 0} << Entry{u"CURRENT"_s, 6, 0};
        QTest::newRow("watched again")
            << Entry{u"REPEATING"_s, 2, 90} << Entry{u"REPEATING"_s, 6, 90};
    }

    void neverLowers() {
        QFETCH(FakeAniList::Entry, there);
        QFETCH(FakeAniList::Entry, after);
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        anilist_->list.insert(1, there);
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(service_->pendingCount(), 0);
        QCOMPARE(anilist_->list.value(1), after);
    }

    void removedThereStaysRemoved() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        anilist_->list.clear();
        restart();
        service_->readList();
        QTRY_VERIFY(!service_->isReadingList());
        library_->announce(u"frieren"_s);
        QTest::qWait(100);
        QVERIFY(anilist_->list.isEmpty());
    }

    void newInTheLibrary() {
        connected();
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 2);
        library_->announce(u"stone"_s);
        QTRY_COMPARE(anilist_->list.value(2), (FakeAniList::Entry{u"CURRENT"_s, 2, 0}));
        // Out of the library: nothing of it is kept.
        QVERIFY(library_->markWatched(u"stone"_s, 3));
        QVERIFY(library_->remove(u"stone"_s));
        QTRY_COMPARE(service_->pendingCount(), 0);
        QVERIFY(service_->matches().isEmpty());
        QTest::qWait(50);
        QVERIFY(anilist_->list.contains(2));
    }

    // --- The queue

    void withoutConnection() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 3);
        connected();
        bool offline = true;
        anilist_->instead = [&](const QString&, const QJsonObject&) {
            return offline ? std::optional(HttpTestServer::Response{.drop = true}) : std::nullopt;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(service_->state(), State::Waiting);
        QVERIFY(library_->markWatched(u"stone"_s, 4));
        QVERIFY(library_->markWatched(u"frieren"_s, 7));
        QCOMPARE(service_->pendingCount(), 2);
        restart(); // closed without connection
        QTRY_COMPARE(service_->state(), State::Waiting);
        QCOMPARE(service_->pendingCount(), 2);
        anilist_->saves.clear();
        offline = false;
        QTRY_COMPARE(service_->pendingCount(), 0);
        // One write per work, the one that waited longest first.
        QCOMPARE(anilist_->saves.size(), 2);
        QCOMPARE(anilist_->saves.at(0).value(u"media").toInt(), 1);
        QCOMPARE(anilist_->list.value(1).progress, 7);
        QCOMPARE(anilist_->list.value(2).progress, 4);
        QCOMPARE(service_->state(), State::Synced);
    }

    // Written there, and the answer lost with the connection or the app: not written again.
    void lostAnswer() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        anilist_->saves.clear();
        bool lose = true;
        anilist_->instead =
            [&](const QString& kind,
                const QJsonObject& variables) -> std::optional<HttpTestServer::Response> {
            if (kind == u"save" && std::exchange(lose, false)) {
                anilist_->list[1].progress = variables.value(u"progress").toInt();
                return HttpTestServer::Response{.drop = true};
            }
            return std::nullopt;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_VERIFY(!lose);
        restart();
        QTRY_COMPARE(service_->pendingCount(), 0);
        QCOMPARE(anilist_->list.value(1).progress, 6);
        QVERIFY(anilist_->saves.isEmpty());
    }

    // Another episode watched while the previous one is being sent.
    void changedWhileSending() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        bool first = true;
        anilist_->instead = [&](const QString& kind,
                                const QJsonObject&) -> std::optional<HttpTestServer::Response> {
            if (kind == u"save" && std::exchange(first, false)) {
                [&] { QVERIFY(library_->markWatched(u"frieren"_s, 7)); }();
            }
            return std::nullopt;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(service_->pendingCount(), 0);
        QCOMPARE(anilist_->list.value(1).progress, 7);
    }

    // It waits what AniList says, and the request goes on by itself.
    void tooManyRequests() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        int refusals = 0;
        QElapsedTimer clock;
        anilist_->instead = [&](const QString& kind,
                                const QJsonObject&) -> std::optional<HttpTestServer::Response> {
            if (kind != u"save" || refusals > 0) {
                return std::nullopt;
            }
            ++refusals;
            clock.start();
            auto response = FakeAniList::error(429, u"Too Many Requests."_s);
            response.headers.append(std::pair<QByteArray, QByteArray>("Retry-After", "1"));
            return response;
        };
        const auto asked = anilist_->kinds.size();
        const auto searches = anilist_->count(u"search"_s);
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_VERIFY(service_->isHeld());
        // Meanwhile not a single request, not even one the person asks for.
        service_->search(u"stone"_s);
        QTRY_COMPARE(anilist_->list.value(1).progress, 6);
        QVERIFY(clock.elapsed() >= 950);
        QTRY_COMPARE(anilist_->count(u"search"_s), searches + 1);
        QVERIFY(!service_->isHeld());
        QCOMPARE(anilist_->kinds.size(), asked + 4); // read, save refused, save, search
    }

    // The last one of the minute: the next waits without being refused.
    void lastRequestOfTheMinute() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        anilist_->instead = [&](const QString& kind,
                                const QJsonObject&) -> std::optional<HttpTestServer::Response> {
            if (kind != u"read") {
                return std::nullopt;
            }
            HttpTestServer::Response response;
            response.body = R"({"data":{"Page":{"media":[{"id":1,"episodes":28,"mediaListEntry":)"
                            R"({"status":"CURRENT","progress":5,"score":0}}]}}})";
            response.headers = {{"X-RateLimit-Limit", "30"}, {"X-RateLimit-Remaining", "0"}};
            return response;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_VERIFY(service_->isHeld());
        QCOMPARE(anilist_->list.value(1).progress, 5);
        QTRY_COMPARE(anilist_->list.value(1).progress, 6);
    }

    void aniListDown_data() {
        QTest::addColumn<HttpTestServer::Response>("response");
        QTest::newRow("closed for a while")
            << FakeAniList::error(403, u"The AniList API has been temporarily disabled."_s);
        QTest::newRow("server error") << FakeAniList::error(500, u"Internal Server Error"_s);
        QTest::newRow("a page of its network")
            << HttpTestServer::Response{.status = 502, .body = "<html>Bad gateway</html>"};
        QTest::newRow("nonsense") << HttpTestServer::Response{.status = 200, .body = "{\"a\""};
    }

    void aniListDown() {
        QFETCH(HttpTestServer::Response, response);
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        int failures = 0;
        anilist_->instead = [&](const QString&, const QJsonObject&) {
            return ++failures <= 3 ? std::optional(response) : std::nullopt;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(service_->state(), State::Waiting);
        QTRY_COMPARE(anilist_->list.value(1).progress, 6);
        QTRY_COMPARE(service_->state(), State::Synced);
        QCOMPARE(stored_, anilist_->token); // the session is not to blame
    }

    // One AniList will never take does not hold the rest.
    void refusedChange() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 3);
        connected();
        bool refuse = true;
        int asked = 0;
        anilist_->instead =
            [&](const QString& kind,
                const QJsonObject& variables) -> std::optional<HttpTestServer::Response> {
            if (kind == u"save" && variables.value(u"media").toInt() == 1 && refuse) {
                ++asked;
                return FakeAniList::error(400, u"validation"_s, 200);
            }
            return std::nullopt;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QVERIFY(library_->markWatched(u"stone"_s, 4));
        QTRY_COMPARE(anilist_->list.value(2).progress, 4);
        QTRY_COMPARE(service_->refused(), QStringList{u"frieren"_s});
        QTRY_COMPARE(service_->state(), State::Synced);
        library_->announce(u"frieren"_s); // it is not tried again and again
        QTest::qWait(100);
        QCOMPARE(asked, 1);
        refuse = false;
        service_->retry();
        QTRY_COMPARE(anilist_->list.value(1).progress, 6);
        QTRY_VERIFY(service_->refused().isEmpty());
    }

    // --- Which work is which

    void doubtfulOnesAreForThePerson() {
        anilist_->add({.id = 5, .title = u"Frieren"_s, .year = 2023, .episodes = 28});
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5); // two of them: nobody can say
        signIn();
        QTRY_COMPARE(service_->state(), State::Synced);
        QCOMPARE(matchState(u"frieren"_s), MatchState::Doubtful);
        QVERIFY(anilist_->saves.isEmpty());
        QCOMPARE(service_->matches().first().match.candidates.size(), 2);
        service_->link(u"frieren"_s, {99}); // not one it proposed
        QCOMPARE(matchState(u"frieren"_s), MatchState::Doubtful);
        service_->link(u"frieren"_s, {5});
        QCOMPARE(matchState(u"frieren"_s), MatchState::Linked);
        QTRY_COMPARE(anilist_->list.value(5), (FakeAniList::Entry{u"CURRENT"_s, 5, 0}));
        QVERIFY(!anilist_->list.contains(1));

        // The wrong one: changed for another, found by hand.
        QSignalSpy searched(service_.get(), &Service::searched);
        service_->search(u"stone"_s);
        QTRY_COMPARE(searched.count(), 1);
        QCOMPARE(searched.first().at(1).value<QList<Media>>().size(), 1);
        service_->link(u"frieren"_s, {2});
        QTRY_COMPARE(anilist_->list.value(2).progress, 5);
        // Not to be there: what it was told stays, and nothing else goes.
        service_->exclude(u"frieren"_s);
        QCOMPARE(matchState(u"frieren"_s), MatchState::Excluded);
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTest::qWait(100);
        QCOMPARE(anilist_->list.value(2).progress, 5);
        // Kept across starts, and never looked for again by itself.
        restart();
        service_->readList();
        QTRY_VERIFY(!service_->isReadingList());
        QCOMPARE(matchState(u"frieren"_s), MatchState::Excluded);
        // Of two alike, the one on the person's list.
        service_->lookAgain(u"frieren"_s);
        QTRY_COMPARE(matchState(u"frieren"_s), MatchState::Linked);
        QCOMPARE(service_->matches().first().match.parts.first().id, 5);
    }

    void takenDownThere() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        anilist_->works.remove(1);
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(matchState(u"frieren"_s), MatchState::Doubtful);
        QTRY_COMPARE(service_->pendingCount(), 0);
        QTRY_COMPARE(service_->state(), State::Synced);
    }

    // A season that goes on here after its AniList work ended has a second one there.
    void secondHalfBegins() {
        addAnime(u"mushoku"_s, u"Mushoku Tensei"_s, 2021, 11, 11);
        connected();
        QCOMPARE(anilist_->list.value(3).status, u"COMPLETED"_s);
        addAnime(u"mushoku"_s, u"Mushoku Tensei"_s, 2021, 23, 13);
        library_->announce(u"mushoku"_s);
        QTRY_COMPARE(anilist_->list.value(4), (FakeAniList::Entry{u"CURRENT"_s, 2, 0}));
        QCOMPARE(anilist_->list.value(3).progress, 11);
    }

    // --- How it counts

    void episodesAsAniListCountsThem_data() {
        QTest::addColumn<int>("first");
        QTest::addColumn<int>("last");
        QTest::addColumn<int>("watched"); // -1: none
        QTest::addColumn<int>("there");   // its episodes; 0: not known
        QTest::addColumn<int>("progress");
        QTest::newRow("plain") << 1 << 12 << 5 << 12 << 5;
        QTest::newRow("none") << 1 << 12 << -1 << 12 << 0;
        QTest::newRow("prologue apart") << 0 << 12 << 5 << 12 << 5;
        QTest::newRow("prologue counted") << 0 << 12 << 5 << 13 << 6;
        QTest::newRow("only the prologue") << 0 << 12 << 0 << 12 << 0;
        QTest::newRow("a film numbered 0") << 0 << 0 << 0 << 1 << 1;
        QTest::newRow("goes on from the first season") << 13 << 24 << 15 << 12 << 3;
        QTest::newRow("more here than there") << 1 << 14 << 14 << 13 << 13;
        QTest::newRow("not known there") << 1 << 14 << 14 << 0 << 14;
    }

    void episodesAsAniListCountsThem() {
        QFETCH(int, first);
        QFETCH(int, last);
        QFETCH(int, watched);
        QFETCH(int, there);
        QFETCH(int, progress);
        LocalWork work;
        work.title.finished = true;
        work.firstNumber = first;
        work.lastNumber = last;
        if (watched >= 0) {
            work.watchedThrough = watched;
        }
        QCOMPARE(reachOf(work, {{.id = 1, .episodes = there}}).progress, progress);
    }

    // --- From there to here

    void progressComesDownOnlyWhenAsked() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 2);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 20);
        addAnime(u"mushoku"_s, u"Mushoku Tensei"_s, 2021, 23, 0);
        QVERIFY(
            repository_->setWatchState(u"frieren"_s, 3, WatchState::Watching, 90'000, 1'440'000));
        anilist_->list = {{1, {u"CURRENT"_s, 6, 0}},
                          {2, {u"CURRENT"_s, 9, 0}},
                          {3, {u"COMPLETED"_s, 11, 0}},
                          {4, {u"CURRENT"_s, 2, 0}}};
        connected();
        const auto watched = [this](const QString& slug) {
            return (*repository_->entry(slug))->watchedEpisodes;
        };
        const auto episodes = [this] {
            QStringList rows;
            auto query = database_->run(
                u"SELECT slug, number, state, position_ms, state_at, is_new FROM episode "
                "ORDER BY slug, number"_s);
            while (query->next()) {
                QStringList row;
                for (int column = 0; column < 6; ++column) {
                    row.append(query->value(column).toString());
                }
                rows.append(row.join(u'|'));
            }
            return rows;
        };
        QCOMPARE(watched(u"frieren"_s), 2);
        QCOMPARE(watched(u"mushoku"_s), 0);
        const auto before = episodes();
        const auto saved = anilist_->saves.size();

        service_->readList();
        QTRY_COMPARE(service_->incoming().size(), 2);
        QCOMPARE(service_->incoming().at(0).through, 6);
        QCOMPARE(service_->incoming().at(1).through, 13);
        QCOMPARE(service_->bringProgress(), 4 + 13);
        QCOMPARE(watched(u"frieren"_s), 6);
        QCOMPARE(watched(u"stone"_s), 20);
        QCOMPARE(watched(u"mushoku"_s), 13);
        QVERIFY(service_->incoming().isEmpty());
        // It is not told back, and an episode watched since stays on undo.
        QTest::qWait(100);
        QCOMPARE(anilist_->saves.size(), saved);
        QVERIFY(service_->canUndo());
        service_->undoBringProgress();
        QCOMPARE(episodes(), before);
        QVERIFY(!service_->canUndo());

        QCOMPARE(service_->bringProgress(), 17);
        QVERIFY(library_->markWatched(u"frieren"_s, 4));
        service_->undoBringProgress();
        QCOMPARE(watched(u"frieren"_s), 3);
    }

    // --- What it says

    void nothingPersonalIsLogged() {
        const Log log;
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 5);
        connected();
        int failures = 0;
        anilist_->instead = [&](const QString&, const QJsonObject&) {
            return ++failures <= 2 ? std::optional(FakeAniList::error(500, u"Frieren broke"_s))
                                   : std::nullopt;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 6));
        QTRY_COMPARE(anilist_->list.value(1).progress, 6);
        anilist_->token = "head.other.signature";
        QVERIFY(library_->markWatched(u"frieren"_s, 7));
        QTRY_COMPARE(service_->state(), State::Expired);
        QVERIFY2(Log::text().contains(u"HTTP 500"), qPrintable(Log::text()));
        QVERIFY2(!Log::text().contains(u"rieren"), qPrintable(Log::text()));
        QVERIFY2(!Log::text().contains(u"eyJzdWIi"), qPrintable(Log::text()));
    }

    // Through the proxy the person set for the rest of the app.
    void goesThroughTheProxy() {
        QTcpServer proxy;
        proxy.setProxy(QNetworkProxy::NoProxy);
        QVERIFY(proxy.listen(QHostAddress::LocalHost));
        QByteArray received;
        connect(&proxy, &QTcpServer::newConnection, &proxy, [&] {
            auto* socket = proxy.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&received, socket] {
                received += socket->readAll();
                socket->write("HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n");
            });
        });
        network_->setProxy({QNetworkProxy::HttpProxy, u"127.0.0.1"_s, proxy.serverPort()});
        service_.reset();
        Service::Options options;
        options.signIn = {.clientId = u"4321"_s, .port = 0};
        options.client.endpoint = QUrl(u"http://anilist.example/"_s);
        service_ =
            std::make_unique<Service>(*library_, *database_, *network_,
                                      Service::Store{.read = [] { return QByteArray(); },
                                                     .save = [](const QByteArray&) { return true; },
                                                     .remove = [] {}},
                                      options);
        QSignalSpy failed(service_.get(), &Service::signInFailed);
        signIn();
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY2(received.startsWith("POST http://anilist.example/"), received.constData());
        QVERIFY(anilist_->kinds.isEmpty());
    }
};

QTEST_GUILESS_MAIN(AniListServiceTest)
#include "anilist_service_test.moc"
