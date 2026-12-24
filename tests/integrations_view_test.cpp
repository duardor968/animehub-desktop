#include "app/integrations_view.h"
#include "fake_anilist.h"
#include "library/library_service.h"

#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace animehub;
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;
using animehub::testing::FakeAniList;
using app::AniListView;
using app::DiscordView;
using integrations::anilist::Service;
using State = AniListView::State;

class IntegrationsViewTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> folder_;
    std::unique_ptr<app::AppSettings> settings_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> repository_;
    std::unique_ptr<QNetworkAccessManager> network_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<library::LibraryService> library_;
    std::unique_ptr<FakeAniList> anilist_;
    std::unique_ptr<Service> service_;
    std::unique_ptr<AniListView> view_;
    QByteArray stored_;
    QList<QUrl> opened_;
    bool can_come_back_ = true;

    void addAnime(const QString& slug, const QString& title, int year, int episodes, int watched) {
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
        for (int number = 1; number <= episodes; ++number) {
            list.append({.id = QString::number(number), .number = static_cast<double>(number)});
        }
        QVERIFY(repository_->syncEpisodes(slug, list, false));
        if (watched > 0) {
            QVERIFY(repository_->setWatchedThrough(slug, watched));
        }
    }

    [[nodiscard]] static QString text(const QVariant& row, const QString& key) {
        return row.toMap().value(key).toString();
    }

private slots:
    void init() {
        folder_ = std::make_unique<QTemporaryDir>();
        settings_ = std::make_unique<app::AppSettings>(folder_->filePath(u"settings.ini"_s),
                                                       folder_->path());
        auto opened = storage::Database::open(u":memory:"_s);
        QVERIFY(opened);
        database_ = std::move(*opened);
        repository_ = std::make_unique<library::LibraryRepository>(*database_);
        network_ = std::make_unique<QNetworkAccessManager>();
        network_->setProxy(QNetworkProxy::NoProxy);
        api_ = std::make_unique<api::ApiClient>(
            *network_, api::ApiClient::Options{.baseUrl = QUrl(u"http://127.0.0.1:1/"_s)});
        library_ = std::make_unique<library::LibraryService>(*repository_, *api_);
        anilist_ = std::make_unique<FakeAniList>();
        QVERIFY(anilist_->listen());
        anilist_->add({.id = 1, .title = u"Frieren"_s, .year = 2023, .episodes = 28});
        anilist_->add({.id = 2, .title = u"Dr. Stone"_s, .year = 2019, .episodes = 24});
        anilist_->add({.id = 3, .title = u"Mushoku Tensei"_s, .year = 2021, .episodes = 11});
        anilist_->add({.id = 4, .title = u"Mushoku Tensei Part 2"_s, .year = 2021, .episodes = 12});
        stored_.clear();
        opened_.clear();
        can_come_back_ = true;
        Service::Options options;
        options.signIn.clientId = u"4321"_s;
        options.signIn.claim = [this] { return can_come_back_; };
        options.client.endpoint = anilist_->url();
        options.client.window = 600ms;
        options.retry = 50ms;
        service_ = std::make_unique<Service>(*library_, *database_, *network_,
                                             Service::Store{.read = [this] { return stored_; },
                                                            .save =
                                                                [this](const QByteArray& token) {
                                                                    stored_ = token;
                                                                    return true;
                                                                },
                                                            .remove = [this] { stored_.clear(); }},
                                             options);
        view_ = std::make_unique<AniListView>(*settings_, service_.get(),
                                              [this](const QUrl& url) { opened_.append(url); });
    }

    void cleanup() {
        view_.reset();
        service_.reset();
        library_.reset();
        anilist_.reset();
        api_.reset();
        network_.reset();
        repository_.reset();
        database_.reset();
        settings_.reset();
        folder_.reset();
    }

    void signIn() {
        view_->signIn();
        QCOMPARE(view_->state(), State::SigningIn);
        view_->finishSignIn(QString::fromLatin1(anilist_->token));
    }

    // Built without the identifiers there is nothing to show, and nothing breaks.
    void unavailable() {
        AniListView anilist(*settings_, nullptr, [](const QUrl&) {});
        QVERIFY(!anilist.available());
        QCOMPARE(anilist.state(), State::SignedOut);
        anilist.signIn();
        anilist.signOut();
        anilist.applyChanges();
        anilist.retry();
        anilist.search(u"x"_s);
        anilist.link(u"x"_s, {1});
        anilist.exclude(u"x"_s);
        anilist.lookAgain(u"x"_s);
        anilist.checkIncoming();
        anilist.bringIncoming();
        anilist.undoIncoming();
        QVERIFY(anilist.matches().isEmpty() && anilist.changes().isEmpty() &&
                anilist.incoming().isEmpty() && anilist.candidates(u"x"_s).isEmpty() &&
                anilist.refused().isEmpty());
        QVERIFY(anilist.statusText().isEmpty() && anilist.account().isEmpty());
        DiscordView discord(*settings_, nullptr);
        QVERIFY(!discord.available() && !discord.enabled() && discord.problem().isEmpty());
    }

    void offByDefault() {
        QVERIFY(!settings_->discordActivity());
        QVERIFY(!settings_->aniListSync());
        QVERIFY(view_->available() && !view_->enabled());
        QCOMPARE(view_->state(), State::SignedOut);
    }

    void discordSwitch() {
        integrations::DiscordPresence presence(
            *repository_, *api_, [] { return true; },
            {.applicationId = u"1"_s, .servers = [] { return QStringList(); }, .retry = 20ms});
        DiscordView view(*settings_, &presence);
        QSignalSpy changed(&view, &DiscordView::changed);
        QVERIFY(view.available() && !view.enabled());
        view.setEnabled(true);
        QVERIFY(view.enabled());
        QVERIFY(changed.count() > 0);
        QCOMPARE(presence.state(), integrations::DiscordPresence::State::Idle);
        QVERIFY(view.problem().isEmpty()); // nothing plays: Discord closed is no problem
        view.setEnabled(false);
        QCOMPARE(presence.state(), integrations::DiscordPresence::State::Off);
    }

    void signsIn() {
        view_->signIn();
        QCOMPARE(opened_.size(), 1);
        QCOMPARE(view_->signInPage(), opened_.first());
        QCOMPARE(view_->statusText(), u"Inicia sesión en el navegador"_s);
        view_->finishSignIn(u"https://example.com"_s);
        QCOMPARE(view_->signInProblem(), u"Esa dirección no contiene una sesión válida"_s);
        QCOMPARE(view_->state(), State::SigningIn);
        view_->finishSignIn(QString::fromLatin1(anilist_->token));
        QTRY_COMPARE(view_->state(), State::Synced);
        QVERIFY(view_->signInProblem().isEmpty() && view_->signInPage().isEmpty());
        QCOMPARE(view_->account(), u"Persona"_s);
        QVERIFY(view_->enabled());
        QCOMPARE(view_->statusText(), u"Al día"_s);
        QVERIFY(!view_->attention());
        view_->setEnabled(false);
        QCOMPARE(view_->state(), State::Off);
        QVERIFY(view_->statusText().isEmpty());
        QCOMPARE(view_->account(), u"Persona"_s);
        view_->signOut();
        QCOMPARE(view_->state(), State::SignedOut);
        QVERIFY(stored_.isEmpty() && !view_->enabled());
    }

    // A browser that could not come back is not opened: it would give the session to nobody.
    void browserThatCannotComeBack() {
        can_come_back_ = false;
        view_->signIn();
        QVERIFY(opened_.isEmpty() && view_->signInPage().isEmpty());
        QCOMPARE(view_->state(), State::SignedOut);
        QCOMPARE(view_->signInProblem(),
                 u"El sistema no permite volver del navegador a AnimeHub"_s);
    }

    // Nothing was pasted: the session AniList itself gave is not taken.
    void sessionNotTaken() {
        view_->signIn();
        service_->returned(u"animehub://anilist#access_token=head.other.signature"_s);
        QTRY_COMPARE(view_->state(), State::SignedOut);
        QCOMPARE(view_->signInProblem(), u"AniList no aceptó la sesión"_s);
        view_->signIn();
        service_->returned(u"animehub://anilist#access_token="_s +
                           QString::fromLatin1(anilist_->token));
        QTRY_COMPARE(view_->state(), State::Synced);
        QVERIFY(view_->signInProblem().isEmpty());
    }

    void changesToReview() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 28);
        // By when they were added, and by name those of the same moment: the same order here.
        addAnime(u"mushoku"_s, u"Mushoku Tensei"_s, 2021, 23, 15);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 8);
        QVERIFY(database_->run(u"UPDATE anime SET score = 9 WHERE slug = 'frieren'"_s));
        anilist_->list = {{2, {u"CURRENT"_s, 5, 0}}};
        signIn();
        QTRY_COMPARE(view_->state(), State::Review);
        QVERIFY(view_->attention());
        QCOMPARE(view_->statusText(), u"4 cambios por revisar"_s);
        const auto rows = view_->changes();
        QCOMPARE(text(rows.at(0), u"title"_s), u"Frieren"_s);
        QCOMPARE(text(rows.at(0), u"detail"_s),
                 u"Se añade a tu lista · 28 episodios · Completado · Puntuación 9"_s);
        QCOMPARE(text(rows.at(2), u"anilistTitle"_s), u"Mushoku Tensei Part 2"_s);
        QCOMPARE(text(rows.at(2), u"detail"_s), u"Se añade a tu lista · 4 episodios · Viendo"_s);
        QCOMPARE(text(rows.at(3), u"detail"_s), u"Episodio 5 → 8"_s);
        view_->applyChanges();
        QTRY_COMPARE(view_->state(), State::Synced);
        QVERIFY(view_->changes().isEmpty());
        QCOMPARE(anilist_->saves.size(), 4);
    }

    void matchesToCorrect() {
        addAnime(u"mushoku"_s, u"Mushoku Tensei"_s, 2021, 23, 0);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 50, 0);
        addAnime(u"nobody"_s, u"Nadie lo conoce"_s, 2019, 12, 0);
        QSignalSpy told(view_.get(), &AniListView::matchesChanged);
        signIn();
        QTRY_COMPARE(view_->state(), State::Synced);
        QTRY_VERIFY(told.count() > 0);
        QCOMPARE(view_->doubtfulCount(), 1);
        QCOMPARE(view_->statusText(), u"Al día · 1 anime por confirmar"_s);
        const auto rows = view_->matches();
        QCOMPARE(rows.size(), 3);
        QCOMPARE(text(rows.at(0), u"slug"_s), u"stone"_s); // the one to confirm, first
        QCOMPARE(text(rows.at(0), u"stateText"_s), u"Por confirmar"_s);
        QCOMPARE(text(rows.at(1), u"stateText"_s), u"No encontrado"_s);
        QCOMPARE(text(rows.at(2), u"stateText"_s), u"Vinculado"_s);
        QCOMPARE(text(rows.at(2), u"anilistDetail"_s), u"TV · 2021 · 23 episodios · 2 partes"_s);
        const auto candidates = view_->candidates(u"stone"_s);
        QCOMPARE(candidates.size(), 1);
        QCOMPARE(text(candidates.first(), u"detail"_s), u"TV · 2019 · 24 episodios"_s);
        QVERIFY(text(candidates.first(), u"poster"_s).startsWith(u"https://s4.anilist.co/small/"));
        view_->link(u"stone"_s, candidates.first().toMap().value(u"ids"_s).toList());
        QCOMPARE(view_->doubtfulCount(), 0);
        QCOMPARE(view_->statusText(), u"Al día"_s);

        view_->search(u"frieren"_s);
        QVERIFY(view_->searching());
        QTRY_VERIFY(!view_->searching());
        QCOMPARE(text(view_->searchResults().first(), u"title"_s), u"Frieren"_s);
        QVERIFY(text(view_->searchResults().first(), u"poster"_s)
                    .startsWith(u"https://s4.anilist.co/small/"));
        QVERIFY(view_->searchText().isEmpty());
        view_->search(u"zzz"_s);
        QTRY_COMPARE(view_->searchText(), u"Sin resultados"_s);
        anilist_->instead = [](const QString&, const QJsonObject&) {
            return std::optional(FakeAniList::error(500, u"x"_s));
        };
        view_->search(u"stone"_s);
        QTRY_COMPARE(view_->searchText(), u"No se pudo buscar en AniList"_s);
    }

    void waitingAndExpired() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 0);
        signIn();
        QTRY_COMPARE(view_->state(), State::Synced);
        bool offline = true;
        anilist_->instead = [&](const QString&, const QJsonObject&) {
            return offline
                       ? std::optional(animehub::testing::HttpTestServer::Response{.drop = true})
                       : std::nullopt;
        };
        QVERIFY(library_->markWatched(u"frieren"_s, 1));
        QTRY_COMPARE(view_->state(), State::Waiting);
        QCOMPARE(view_->statusText(), u"Sin conexión con AniList · 1 cambio pendiente"_s);
        // The list cannot be read: never taken for being up to date.
        view_->checkIncoming();
        QTRY_COMPARE(view_->incomingText(), u"No se pudo leer tu lista de AniList"_s);
        offline = false;
        anilist_->token = "head.other.signature";
        QSignalSpy expired(view_.get(), &AniListView::sessionExpired);
        QTRY_COMPARE(expired.count(), 1);
        QCOMPARE(view_->state(), State::Expired);
        QCOMPARE(view_->statusText(), u"La sesión de AniList caducó · 1 cambio pendiente"_s);
        view_->checkIncoming();
        QVERIFY(!view_->checkingIncoming());
        QCOMPARE(view_->incomingText(), u"No se pudo leer tu lista de AniList"_s);
        // What it said was of that session.
        view_->signIn();
        QVERIFY(view_->incomingText().isEmpty());
    }

    void bringsProgress() {
        addAnime(u"frieren"_s, u"Frieren"_s, 2023, 28, 2);
        addAnime(u"stone"_s, u"Dr. Stone"_s, 2019, 24, 0);
        anilist_->list = {{1, {u"CURRENT"_s, 6, 0}}, {2, {u"CURRENT"_s, 3, 0}}};
        signIn();
        QTRY_COMPARE(view_->state(), State::Synced);
        view_->checkIncoming();
        QVERIFY(view_->checkingIncoming());
        QTRY_VERIFY(!view_->checkingIncoming());
        QVERIFY(view_->incomingText().isEmpty());
        QCOMPARE(view_->incoming().size(), 2);
        QCOMPARE(text(view_->incoming().at(0), u"detail"_s), u"Episodio 2 → 6"_s);
        QCOMPARE(text(view_->incoming().at(1), u"detail"_s), u"Hasta el episodio 3"_s);
        QSignalSpy done(view_.get(), &AniListView::incomingDone);
        view_->bringIncoming();
        QCOMPARE(done.first().first().toString(), u"7 episodios marcados como vistos"_s);
        QVERIFY(view_->incoming().isEmpty() && view_->canUndoIncoming());
        view_->undoIncoming();
        QCOMPARE(view_->incoming().size(), 2);
        QVERIFY(!view_->canUndoIncoming());
        anilist_->list.clear();
        view_->checkIncoming();
        QTRY_COMPARE(view_->incomingText(), u"Tu progreso ya está al día"_s);
    }
};

QTEST_GUILESS_MAIN(IntegrationsViewTest)
#include "integrations_view_test.moc"
