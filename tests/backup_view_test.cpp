#include "app/backup_view.h"
#include "closed_folder.h"
#include "http_test_server.h"
#include "library/library_service.h"
#include "library_dump.h"
#include "util/file_names.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QRegularExpression>
#include <QSemaphore>
#include <QSignalSpy>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <utility>
#include <vector>

using namespace animehub;
using namespace animehub::app;
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

// What Ajustes › Copia de seguridad says and lets the person do.
class BackupViewTest : public QObject {
    Q_OBJECT

    // For 40 works on a slow computer.
    static constexpr auto kLong = 60s;

    struct App {
        QString data;
        QNetworkAccessManager network;
        AppSettings settings;
        std::unique_ptr<storage::Database> database;
        library::LibraryRepository repository;
        api::ApiClient api;
        library::LibraryService library;
        QAtomicInt busy;
        QSemaphore go;
        backup::BackupService service;
        BackupView view;

        explicit App(const QString& folder, const QString& portable = {},
                     const QUrl& url = QUrl(u"http://127.0.0.1:1/"_s))
            : data(folder), settings(backup::settingsPath(data), data + u"/downloads"_s),
              database(std::move(*storage::Database::open(backup::libraryPath(data)))),
              repository(*database),
              api(network, {.baseUrl = url, .cacheDirectory = data + u"/cache"_s}),
              library(repository, api), service(data, {.automaticDelay = 0ms,
                                                       .now =
                                                           [this] {
                                                               busy = 1;
                                                               go.acquire();
                                                               return QDateTime::currentDateTime();
                                                           }}),
              view(service, library, api, settings, portable) {}

        void add(const QString& slug, const QString& title, int episodes) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = title;
            anime.posterUrl = QUrl(u"https://img.test/%1.jpg"_s.arg(slug));
            QVERIFY(repository.saveSnapshot(anime));
            QVERIFY(repository.setInLibrary(slug, true));
            for (int number = 1; number <= episodes; ++number)
                QVERIFY(repository.setWatchState(slug, number, library::WatchState::Watched));
        }
        [[nodiscard]] bool idle() const {
            return view.activity() == BackupView::Activity::None;
        }
        // Until the service has answered all that it has been asked.
        void answered() {
            bool done = false;
            service.askLastLink([&done](const auto&) { done = true; });
            QTRY_VERIFY_WITH_TIMEOUT(done, kLong);
        }
        // What the service is asked from here on waits for `go`.
        void hold() {
            busy = 0;
            service.startAutomatic();
            QTRY_VERIFY(busy == 1);
        }
        // Until the view has looked, or not, at what has just been done to a work.
        void looked() {
            QTimer later;
            QSignalSpy passed(&later, &QTimer::timeout);
            later.start(100ms); // those that end before go before, however late it is
            QVERIFY(passed.wait());
        }
    };

    // An API with these anime, by slug, of three episodes each, one a page.
    struct Catalog {
        testing::HttpTestServer server;
        QHash<QString, QString> titles;
        QMultiHash<QString, QString> sequels; // by the anime they follow
        bool bothWays = false;                // the ones that follow say it too, as the real one
        QSet<QString> closed;                 // their pages do not answer
        QSet<QString> slow;                   // their pages are still to come
        QSet<QString> broken;                 // what is asked and gets an error
        QStringList asked;
        int limited = 0; // how many questions it asks to wait for

        static QJsonObject fixture(const QString& name) {
            QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/") + name);
            return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object()
                                                  : QJsonObject();
        }
        static testing::HttpTestServer::Response reply(const QJsonObject& body, int status = 200) {
            return {.status = status,
                    .body = QJsonDocument(body).toJson(),
                    .headers = {{"Content-Type", "application/json"}}};
        }
        static QJsonObject with(QJsonObject anime, const QString& slug, const QString& title) {
            anime[u"id"_s] = slug;
            anime[u"slug"_s] = slug;
            anime[u"title"_s] = title;
            anime[u"startDate"_s] = u"2020-01-10T00:00:00.000Z"_s; // the same whoever says it
            return anime;
        }

        explicit Catalog(const QHash<QString, QString>& anime) : titles(anime) {
            if (!server.listen())
                qFatal("no server");
            server.route("GET", "/api/v1/catalog/suggestions", [this](const auto& request) {
                const auto text = QUrlQuery(QString::fromUtf8(request.query))
                                      .queryItemValue(u"q"_s, QUrl::FullyDecoded);
                asked.append(text);
                if (limited > 0) {
                    --limited;
                    auto wait = reply({}, 429);
                    wait.headers.emplace_back("Retry-After", "1");
                    return wait;
                }
                if (broken.contains(text))
                    return reply({}, 500);
                auto body = fixture(u"suggestions.json"_s);
                const auto shape = body[u"data"_s].toArray().first().toObject();
                QJsonArray found;
                for (const auto& [slug, title] : titles.asKeyValueRange()) {
                    if (title.contains(text.split(u' ').first(), Qt::CaseInsensitive))
                        found.append(with(shape, slug, title));
                }
                body[u"data"_s] = found;
                return reply(body);
            });
            for (const auto& [slug, title] : titles.asKeyValueRange()) {
                const auto path = "/api/v1/anime/" + slug.toUtf8();
                server.route("GET", path, [this, slug, title](const auto&) {
                    auto body = fixture(u"anime.json"_s);
                    auto anime = with(body[u"data"_s].toObject(), slug, title);
                    const auto shape = anime[u"relations"_s].toArray().first().toObject();
                    const auto listed = [&](const QStringList& others) {
                        QJsonArray relations;
                        for (const auto& other : others) {
                            auto relation = shape;
                            relation[u"anime"_s] =
                                with(shape[u"anime"_s].toObject(), other, titles.value(other));
                            relations.append(relation);
                        }
                        return relations;
                    };
                    anime[u"relations"_s] = listed(sequels.values(slug));
                    if (bothWays)
                        anime[u"incomingRelations"_s] = listed(sequels.keys(slug));
                    body[u"data"_s] = anime;
                    auto answer = closed.contains(slug) ? reply({}, 503) : reply(body);
                    answer.delayMs = slow.contains(slug) ? 60'000 : 0;
                    return answer;
                });
                server.route("GET", path + "/episodes", [this, slug](const auto& request) {
                    if (broken.contains(slug))
                        return reply({}, 500);
                    auto body = fixture(u"episodes.json"_s);
                    const int page = QUrlQuery(QString::fromUtf8(request.query))
                                         .queryItemValue(u"page"_s)
                                         .toInt();
                    auto episode = body[u"data"_s].toArray().first().toObject();
                    episode[u"id"_s] = slug + QString::number(page);
                    episode[u"number"_s] = page;
                    body[u"data"_s] = QJsonArray{episode};
                    body[u"meta"_s] = QJsonObject{{u"page"_s, page},     {u"perPage"_s, 1},
                                                  {u"totalPages"_s, 3},  {u"totalRecords"_s, 3},
                                                  {u"firstNumber"_s, 1}, {u"lastNumber"_s, 3}};
                    return reply(body);
                });
            }
        }
        [[nodiscard]] QUrl url() const {
            return server.url(u"/api/v1/"_s);
        }
        [[nodiscard]] library::AnimeRecord record(const QString& slug) const {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = titles.value(slug);
            return anime;
        }
    };

    std::unique_ptr<QTemporaryDir> temp_;
    QString data_;

    QString path(const QString& name) const {
        return temp_->filePath(name);
    }
    static void write(const QString& file, const QByteArray& bytes) {
        QVERIFY(QDir().mkpath(QFileInfo(file).path()));
        QFile out(file);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(bytes);
    }

    // The library, without what is in the archive.
    static QStringList works(const App& app) {
        QStringList slugs;
        const auto entries = app.repository.entries();
        for (const auto& entry : *entries)
            slugs.append(entry.slug);
        slugs.sort();
        return slugs;
    }
    // Every anime it refreshes has answered, and so have those these brought.
    static void settle(App& app) {
        const auto rested = [&app] {
            const auto slugs = app.repository.librarySlugs();
            return std::ranges::all_of(*slugs, [&app](const QString& slug) {
                return !app.library.isRefreshing(slug) &&
                       (*app.repository.anime(slug))->refreshedAt.isValid();
            });
        };
        QTRY_VERIFY_WITH_TIMEOUT(rested(), kLong);
    }
    static void link(App& app, const QString& folder, bool offered = true) {
        QSignalSpy linked(&app.view, &BackupView::linked);
        if (app.view.search().isEmpty())
            app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY_WITH_TIMEOUT(!app.view.search().isEmpty(), kLong);
        app.view.linkFound(false);
        QTRY_COMPARE_WITH_TIMEOUT(linked.size(), 1, kLong);
        if (offered)
            QTRY_VERIFY_WITH_TIMEOUT(!app.view.linkedText().isEmpty(), kLong);
        else
            notOffered(app);
    }
    static void undo(App& app) {
        app.view.undoLink();
        QTRY_COMPARE_WITH_TIMEOUT(app.view.linkedText(), QString(), kLong);
        QTRY_VERIFY_WITH_TIMEOUT(app.idle(), kLong);
    }
    // Neither now nor once it is looked at again, and asking for it does nothing.
    static void notOffered(App& app) {
        settle(app);
        app.answered();
        QTRY_COMPARE(app.view.linkedText(), QString());
        const auto whole = testing::everythingIn(*app.database, testing::kFetched);
        for (const auto& ask : {&BackupView::refreshFiles, &BackupView::undoLink}) {
            (app.view.*ask)();
            QTRY_VERIFY(app.idle());
            app.answered();
            QVERIFY(!backup::undoLink(app.data)->origin.before);
            QCOMPARE(app.view.linkedText(), QString());
        }
        COMPARE_LIBRARY(testing::everythingIn(*app.database, testing::kFetched), whole);
    }

    // All that a person can have done or been given, row by row. The rest of what is known of an
    // anime is the catalog's.
    static QStringList stateOf(const App& app) {
        QStringList said;
        for (const auto* sql :
             {"SELECT 'anime', slug, in_library, archived, watch_later, favorite, notify, "
              "auto_download, score, note, audio, keep_ahead, added_at, last_activity_at FROM "
              "anime WHERE in_library = 1 OR archived OR watch_later OR favorite OR notify = 0 OR "
              "auto_download OR score IS NOT NULL OR note <> '' OR audio IS NOT NULL OR keep_ahead "
              "OR added_at IS NOT NULL OR last_activity_at IS NOT NULL",
              "SELECT 'episode', slug, number, state, position_ms, state_at, is_new, file_path, "
              "file_size FROM episode WHERE state <> 0 OR position_ms <> 0 OR is_new OR file_path "
              "IS NOT NULL",
              "SELECT 'viewing', * FROM viewing", "SELECT 'playlist', * FROM up_next",
              "SELECT 'out', slug FROM personal_exclusion", "SELECT 'franchise', * FROM franchise",
              "SELECT 'member', * FROM franchise_member",
              "SELECT 'relation', source_slug, target_slug FROM anime_relation",
              "SELECT 'file', e.slug, e.number, f.path, f.size FROM episode_file e JOIN media_file "
              "f ON f.id = e.file_id",
              "SELECT 'path', path, size FROM media_file", "SELECT 'download', * FROM download",
              "SELECT 'AniList', * FROM anilist_match",
              // One that is there waits for a refresh since it is followed.
              "SELECT 'mark', name FROM maintenance WHERE name NOT LIKE 'changes.%' OR (name LIKE "
              "'changes.joined/%' AND SUBSTR(name, 16) NOT IN (SELECT slug FROM anime WHERE "
              "in_library = 1))"}) {
            auto rows = app.database->run(QString::fromLatin1(sql));
            if (!rows)
                qFatal("%s", qPrintable(rows.error().message));
            while (rows->next()) {
                QStringList row;
                for (int column = 0; column < rows->record().count(); ++column)
                    row.append(rows->isNull(column) ? u"null"_s : rows->value(column).toString());
                said.append(row.join(u' '));
            }
        }
        QFile missing(QDir(app.data).filePath(u"missing-files.json"_s));
        if (missing.open(QIODevice::ReadOnly)) {
            const auto files = QJsonDocument::fromJson(missing.readAll()).array();
            for (const auto& file : files)
                said.append(u"missing "_s +
                            QString::fromUtf8(
                                QJsonDocument(file.toObject()).toJson(QJsonDocument::Compact)));
        }
        said.append(u"downloads in "_s + app.settings.downloadDirectory());
        said.sort();
        return said;
    }

    // The videos not recognised and why, but for those of a trip.
    static QStringList reasons(const App& app) {
        QStringList said;
        for (const auto& video : app.view.unknownVideos()) {
            const auto row = video.toMap();
            said.append(row.value(u"title"_s).toString() + u": "_s +
                        row.value(u"detail"_s).toString());
        }
        return said.filter(QRegularExpression(u"^(?!viaje|vacaciones)"_s));
    }

private slots:
    void init() {
        temp_ = std::make_unique<QTemporaryDir>();
        data_ = path(u"data"_s);
        QVERIFY(QDir().mkpath(data_));
    }

    void createsAndRestoresACopy() {
        App app(data_);
        app.add(u"uno"_s, u"Uno"_s, 1);
        QVERIFY(app.view.suggestedFile().fileName().startsWith(u"AnimeHub 20"));
        QSignalSpy created(&app.view, &BackupView::created);
        app.view.create(QUrl::fromLocalFile(path(u"mi copia"_s)));
        QCOMPARE(app.view.activity(), BackupView::Activity::Creating);
        QCOMPARE(app.view.activityText(), u"Creando la copia…"_s);
        app.view.create(QUrl::fromLocalFile(path(u"otra"_s))); // one thing at a time
        QTRY_COMPARE(created.size(), 1);
        QCOMPARE(created.first().first().toString(), path(u"mi copia.ahbackup"_s));
        QVERIFY(app.idle());
        QCOMPARE(app.view.activityText(), QString());
        QVERIFY(!QFileInfo::exists(path(u"otra.ahbackup"_s)));

        // What it would replace has gone on since.
        app.add(u"dos"_s, u"Dos"_s, 2);
        QSignalSpy restart(&app.view, &BackupView::restartNeeded);
        app.view.openCopy(QUrl::fromLocalFile(path(u"mi copia.ahbackup"_s)));
        QTRY_VERIFY(!app.view.restoring().isEmpty());
        QCOMPARE(app.view.restoring().value(u"content"_s).toString(),
                 u"1 anime · 1 episodio visto"_s);
        QCOMPARE(app.view.restoring().value(u"version"_s).toString(),
                 u"AnimeHub "_s + QStringLiteral(ANIMEHUB_VERSION));
        QCOMPARE(app.view.restoring().value(u"current"_s).toString(),
                 u"2 animes · 3 episodios vistos"_s);
        app.view.dismissRestore();
        QVERIFY(app.view.restoring().isEmpty());
        app.view.restore(); // nothing chosen any more
        QVERIFY(app.idle());
        app.view.openCopyAt(path(u"mi copia.ahbackup"_s));
        QTRY_VERIFY(!app.view.restoring().isEmpty());
        QCOMPARE(restart.size(), 0);
        app.view.restore();
        QCOMPARE(app.view.activity(), BackupView::Activity::Restoring);
        QTRY_COMPARE(restart.size(), 1);
        QVERIFY(app.view.restoring().isEmpty());
        QCOMPARE(app.view.problem(), QString());
        QVERIFY(QFileInfo::exists(data_ + u"/restore/restore.json"));
    }

    void saysWhyACopyCannotBeRestored() {
        App app(data_);
        write(path(u"foto.ahbackup"_s), "JFIF");
        app.view.openCopy(QUrl::fromLocalFile(path(u"foto.ahbackup"_s)));
        QTRY_VERIFY(!app.view.problem().isEmpty());
        QCOMPARE(app.view.problem(), u"Este archivo no es una copia de seguridad de AnimeHub."_s);
        QVERIFY(app.view.restoring().isEmpty());
        // The next thing asked for starts clean.
        app.view.create(QUrl::fromLocalFile(path(u"a.ahbackup"_s)));
        QCOMPARE(app.view.problem(), QString());
        QTRY_VERIFY(app.idle());
        app.view.create(QUrl::fromLocalFile(path(u"no/existe/a.ahbackup"_s)));
        QTRY_VERIFY(app.view.problem().startsWith(u"No se pudo guardar."));
        QCOMPARE(BackupView::describe({backup::BackupIssue::NewerVersion, {}, u"1.4.0"_s}),
                 u"Esta copia es de AnimeHub 1.4.0, una versión más reciente. Actualiza AnimeHub "
                 u"para restaurarla."_s);
        for (int issue = 0; issue <= int(backup::BackupIssue::LibraryUnavailable); ++issue)
            QVERIFY(BackupView::describe({static_cast<backup::BackupIssue>(issue), {}, {}})
                        .endsWith(u'.'));
    }

    void listsTheCopies() {
        App app(data_);
        app.add(u"uno"_s, u"Uno"_s, 1200);
        app.add(u"dos"_s, u"Dos"_s, 0);
        QVERIFY(QDir().mkpath(backup::copiesFolder(data_)));
        QVERIFY(backup::createCopy(data_, backup::copiesFolder(data_) + u"/auto-x.ahbackup"_s,
                                   backup::BackupKind::Automatic));
        QCOMPARE(app.view.automaticText(), u"Se hace una automática cada día que hay cambios"_s);
        app.view.refreshCopies();
        QTRY_COMPARE(app.view.copies().size(), 1);
        QCOMPARE(app.view.automaticText(),
                 u"Última copia automática: "_s +
                     app.view.copies().first().toMap().value(u"date"_s).toString());
        const auto copy = app.view.copies().first().toMap();
        QCOMPARE(copy.value(u"kind"_s).toString(), u"Automática"_s);
        QCOMPARE(copy.value(u"content"_s).toString(), u"2 animes · 1.200 episodios vistos"_s);
        QVERIFY(copy.value(u"size"_s).toString().endsWith(u"KB"));
        // A damaged library that a restore put aside is there too.
        write(backup::copiesFolder(data_) +
                  u"/library-before-restore-20260102-030405-006.sqlite3"_s,
              "x");
        app.view.refreshCopies();
        QTRY_COMPARE(app.view.copies().size(), 2);
        const auto damaged = app.view.copies().last().toMap();
        QCOMPARE(damaged.value(u"kind"_s).toString(), u"Dañada"_s);
        QVERIFY(damaged.value(u"date"_s).toString().endsWith(u"3:04"));
        QCOMPARE(damaged.value(u"content"_s).toString(), u"Puede no recuperarse entera"_s);
        app.view.openCopyAt(damaged.value(u"path"_s).toString());
        // Of the copy, not of the library in use.
        QTRY_COMPARE(app.view.problem(),
                     u"La copia está dañada o incompleta y no se puede restaurar."_s);
        emit app.service.automaticFailed({backup::BackupIssue::CannotWrite, {}, {}});
        QCOMPARE(app.view.automaticProblem(),
                 u"No se pudo hacer la copia automática. No se pudo guardar. Comprueba que queda "
                 u"espacio y que puedes escribir en la carpeta."_s);
        emit app.service.automaticFinished(false);
        QCOMPARE(app.view.automaticProblem(), QString());
    }

    void findsAndLinksTheVideos() {
        App app(data_);
        app.add(u"uno"_s, u"Uno"_s, 5);
        for (const int number : {1, 2, 3, 5})
            QVERIFY(app.repository.setEpisodeFile(u"uno"_s, number,
                                                  path(u"viejo/Uno - 0%1.mp4"_s.arg(number)), 5));
        app.view.refreshFiles();
        app.library.verifyFiles();
        QTRY_COMPARE(app.view.missingEpisodes(), 4);
        QCOMPARE(app.view.missingText(), u"4 episodios descargados ya no están en su carpeta"_s);

        const auto folder = path(u"nuevo"_s);
        for (const int number : {1, 2, 3})
            write(folder + u"/Uno/Uno - 0%1.mp4"_s.arg(number), "video");
        write(folder + u"/Uno/Uno - 05.mp4"_s, "vid");
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QCOMPARE(app.view.activityText(), u"Buscando episodios…"_s);
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.search().value(u"summary"_s).toString(),
                 u"3 episodios encontrados · 1 no está · 1 vídeo no reconocido"_s);
        QCOMPARE(app.view.foundWorks(),
                 (QVariantList{QVariantMap{{u"title"_s, u"Uno"_s},
                                           {u"poster"_s, QUrl(u"https://img.test/uno.jpg"_s)},
                                           {u"detail"_s, u"Episodios 1-3"_s}}}));
        QCOMPARE(app.view.missingWorks().first().toMap().value(u"detail"_s).toString(),
                 u"Episodio 5"_s);
        QCOMPARE(app.view.unknownVideos().first().toMap().value(u"title"_s).toString(),
                 u"Uno - 05.mp4"_s);
        QVERIFY((*app.repository.episode(u"uno"_s, 1))->filePath.isEmpty());

        QSignalSpy linked(&app.view, &BackupView::linked);
        QSignalSpy changed(&app.library, &library::LibraryService::animeChanged);
        QSignalSpy list(&app.library, &library::LibraryService::listChanged);
        const auto before = testing::everythingIn(*app.database);
        app.view.linkFound(true);
        QTRY_COMPARE(linked.size(), 1);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(list.size(), 1);
        QCOMPARE((*app.repository.episode(u"uno"_s, 1))->filePath, folder + u"/Uno/Uno - 01.mp4"_s);
        QCOMPARE(app.settings.downloadDirectory(), folder);
        QTRY_COMPARE(app.view.missingEpisodes(), 1);
        QCOMPARE(app.view.missingText(), u"1 episodio descargado ya no está en su carpeta"_s);

        // Taken back, with the download folder, and done again.
        QCOMPARE(app.view.linkedText(),
                 u"3 episodios enlazados desde "_s + QDir::toNativeSeparators(folder));
        app.view.undoLink();
        QCOMPARE(app.view.activityText(), u"Deshaciendo…"_s);
        QTRY_COMPARE(app.view.linkedText(), QString());
        QCOMPARE(app.view.missingEpisodes(), 4);
        COMPARE_LIBRARY(testing::everythingIn(*app.database), before);
        QCOMPARE(app.settings.downloadDirectory(), data_ + u"/downloads"_s);
        QVERIFY((*app.repository.episode(u"uno"_s, 1))->filePath.isEmpty());
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        app.view.linkFound(false);
        QTRY_COMPARE(linked.size(), 2);
        QTRY_VERIFY(!app.view.linkedText().isEmpty());
        QCOMPARE(app.settings.downloadDirectory(), data_ + u"/downloads"_s);
        app.view.keepLink();
        QCOMPARE(app.view.linkedText(), QString());
        QCOMPARE(app.view.missingEpisodes(), 1);
        app.view.dismissMissing();
        QCOMPARE(app.view.missingText(), QString());
        app.view.refreshFiles();

        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.missingText(), QString());
        QCOMPARE(app.view.search().value(u"summary"_s).toString(),
                 u"Ningún episodio por enlazar en esta carpeta · 1 no está · 1 vídeo no reconocido "
                 u"· 3 vídeos ya enlazados"_s);
        app.view.dismissSearch();
        QVERIFY(app.view.search().isEmpty());
        app.view.searchIn(QUrl::fromLocalFile(path(u"desconectado"_s)));
        QTRY_COMPARE(app.view.problem(), u"La carpeta no existe o su disco no está conectado."_s);
    }

    // Who has the files and an empty library: the catalog says what they are, and they join it.
    void addsTheAnimeItHasFilesOf() {
        Catalog catalog({{u"uno"_s, u"Uno: El comienzo"_s},
                         {u"uno-2"_s, u"Uno: El comienzo 2"_s},
                         {u"dos"_s, u"Dos"_s},
                         {u"tres"_s, u"Tres"_s},
                         {u"tres-otra"_s, u"Tres"_s}});
        catalog.limited = 1;
        App app(data_, {}, catalog.url());
        const auto folder = path(u"anime"_s);
        for (const auto* name : {"Uno El comienzo - 01", "Uno El comienzo - 02", "Dos - 03",
                                 "Dos - 09", "Tres - 01", "Nadie - 01", "vacaciones"})
            write(folder + u'/' + QString::fromLatin1(name) + u".mp4"_s, "video");
        write(folder + u"/Dos - 01.mkv"_s, "");
        for (int video = 0; video < 60; ++video) // as many as make it say how it goes
            write(folder + u"/viaje %1.mp4"_s.arg(video), "video");
        QStringList said;
        connect(&app.view, &BackupView::activityChanged, &app.view,
                [&] { said.append(app.view.activityText()); });
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QVERIFY(said.contains(u"Buscando episodios… 50 vídeos"_s));
        QVERIFY2(said.contains(u"Buscando animes en el catálogo… 1 de 4"_s),
                 qPrintable(said.join(u" | "_s) + app.view.problem()));
        // One question a title, and the one it was told to wait for again.
        QCOMPARE(catalog.asked.size(), 5);
        // Two are called just «Tres», «Dos» has three episodes and «Dos - 01» is empty.
        QCOMPARE(app.view.search().value(u"summary"_s).toString(),
                 u"3 episodios encontrados · 65 vídeos no reconocidos"_s);
        QCOMPARE(reasons(app),
                 (QStringList{
                     u"Dos - 01.mkv: Su nombre no es el de ningún episodio de tu biblioteca"_s,
                     u"Dos - 09.mp4: El catálogo no tiene este episodio"_s,
                     u"Nadie - 01.mp4: Su nombre no es el de ningún episodio de tu biblioteca"_s,
                     u"Tres - 01.mp4: Hay varios animes que se llaman así"_s}));
        QCOMPARE(app.view.search().value(u"added"_s).toInt(), 2);
        QStringList works;
        for (const auto& work : app.view.foundWorks())
            works.append(work.toMap().value(u"title"_s).toString() + u": "_s +
                         work.toMap().value(u"detail"_s).toString());
        works.sort();
        QCOMPARE(works,
                 (QStringList{u"Dos: Episodio 3 · Se añade a tu biblioteca"_s,
                              u"Uno: El comienzo: Episodios 1-2 · Se añade a tu biblioteca"_s}));
        QVERIFY(app.repository.entries()->isEmpty()); // nothing yet

        // One it could not read is not added, and it is said.
        catalog.closed.insert(u"dos"_s);
        QSignalSpy linked(&app.view, &BackupView::linked);
        QSignalSpy message(&app.view, &BackupView::message);
        app.view.linkFound(true);
        QCOMPARE(app.view.activityText(), u"Añadiendo animes… 0 de 2"_s);
        QTRY_COMPARE(linked.size(), 1);
        QCOMPARE(app.settings.downloadDirectory(), folder);
        QCOMPARE((*app.repository.episode(u"uno"_s, 2))->filePath,
                 folder + u"/Uno El comienzo - 02.mp4"_s);
        QVERIFY(!(*app.repository.anime(u"dos"_s))->inLibrary);
        QCOMPARE(message.size(), 1);
        QCOMPARE(message.first().first().toString(),
                 u"No se pudieron leer los episodios de 1 anime. Vuelve a buscarlos dentro de un "
                 u"momento."_s);

        // Later it can.
        catalog.closed.clear();
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.search().value(u"found"_s).toInt(), 1);
        QCOMPARE(app.view.search().value(u"added"_s).toInt(), 1);
        app.view.linkFound(false);
        QTRY_COMPARE(linked.size(), 2);
        QVERIFY((*app.repository.anime(u"dos"_s))->inLibrary);
        QCOMPARE(message.size(), 1);

        // Its videos gone since they were found: neither they nor their anime are added.
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.search().value(u"found"_s).toInt(), 0);
        write(folder + u"/Uno El comienzo 2 - 01.mp4"_s, "video");
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_COMPARE(app.view.search().value(u"added"_s).toInt(), 1);
        QVERIFY(QFile::remove(folder + u"/Uno El comienzo 2 - 01.mp4"_s));
        app.settings.setDownloadDirectory(data_);
        app.view.linkFound(true);
        QTRY_COMPARE(message.size(), 2);
        QCOMPARE(
            message.last().first().toString(),
            u"Los vídeos de 1 anime ya no están como se encontraron. Vuelve a buscarlos dentro "
            u"de un momento."_s);
        QVERIFY(!(*app.repository.anime(u"uno-2"_s))->inLibrary);
        QCOMPARE(app.settings.downloadDirectory(), data_);
    }

    // What the catalog cannot place is said, and adds nothing.
    void leavesOutWhatTheCatalogDoesNotHave() {
        const auto extended = u"Un título tan largo que no cabe entero en el nombre de un archivo "
                              u"ni en lo que admite el catálogo como texto de búsqueda"_s;
        Catalog catalog({{u"uno"_s, u"Uno"_s},
                         {u"cafe"_s, u"Café"_s},
                         {u"largo"_s, extended + u" y termina"_s},
                         {u"roto"_s, u"Roto"_s}});
        const auto folder = path(u"anime"_s);
        for (const auto* name : {"Uno - 00", "Uno - 01.5", "Uno - 04", "X - 01"})
            write(folder + u'/' + QString::fromLatin1(name) + u".mp4"_s, "video");
        App app(data_, {}, catalog.url());
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.search().value(u"summary"_s).toString(),
                 u"Ningún episodio por enlazar en esta carpeta · 4 vídeos no reconocidos"_s);
        QCOMPARE(app.view.search().value(u"added"_s).toInt(), 0);
        QCOMPARE(app.view.problem(), QString());
        QCOMPARE(
            reasons(app),
            (QStringList{u"Uno - 00.mp4: El catálogo no tiene este episodio"_s,
                         u"Uno - 01.5.mp4: El catálogo no tiene este episodio"_s,
                         u"Uno - 04.mp4: El catálogo no tiene este episodio"_s,
                         u"X - 01.mp4: Su nombre no es el de ningún episodio de tu biblioteca"_s}));

        // An accent in two characters, and a title cut to fit.
        const auto cut = util::downloadBasePath(folder, catalog.titles[u"largo"_s], 2);
        QVERIFY(QFileInfo(cut).fileName().size() > 105);
        write(cut + u".mp4"_s, "video");
        write(folder + u"/Cafe\u0301 - 03.mp4"_s, "video");
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.search().value(u"found"_s).toInt(), 2);
        const auto longest = std::ranges::max(catalog.asked, {}, &QString::size);
        QVERIFY(longest.size() > 80 && longest.size() <= 100);
        QVERIFY(extended.startsWith(longest + u' ')); // whole words

        // An error of the server is no title that nobody has: with one alone, the rest are asked.
        write(folder + u"/Averia - 01.mp4"_s, "video");
        write(folder + u"/Roto - 01.mp4"_s, "video");
        catalog.broken = {u"Averia"_s, u"roto"_s};
        const auto failing = u"El catálogo no ha respondido a todo: puede haber más episodios. "
                             u"Vuelve a buscar dentro de un momento."_s;
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.problem(), failing);
        QCOMPARE(app.view.search().value(u"found"_s).toInt(), 2);
        QCOMPARE(app.view.search().value(u"added"_s).toInt(), 2);
        QCOMPARE(reasons(app).filter(u"no ha respondido"_s),
                 (QStringList{u"Averia - 01.mp4: El catálogo no ha respondido"_s,
                              u"Roto - 01.mp4: El catálogo no ha respondido"_s}));
        // With several in a row, it is not asked any more.
        for (const auto* name : {"Averia", "Averia 2", "Averia 3", "Averia 4", "Averia 5"}) {
            write(folder + u"/roto/"_s + QString::fromLatin1(name) + u" - 01.mp4"_s, "video");
            catalog.broken.insert(QString::fromLatin1(name));
        }
        catalog.asked.clear();
        app.view.searchIn(QUrl::fromLocalFile(folder + u"/roto"_s));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.problem(), failing);
        QCOMPARE(catalog.asked.size(), 3);
        QCOMPARE(reasons(app).filter(u"no ha respondido"_s).size(), 5);
        QVERIFY(app.repository.entries()->isEmpty());
    }

    // Undoing it takes back the anime too, also after closing, but for those gone on with.
    void takesBackTheAnimeItAdded() {
        Catalog catalog({{u"uno"_s, u"Uno"_s},
                         {u"uno-despues"_s, u"Uno, después"_s},
                         {u"dos"_s, u"Dos"_s},
                         {u"tres"_s, u"Tres"_s}});
        catalog.sequels.insert(u"uno"_s, u"uno-despues"_s); // it comes to the library with it
        const auto folder = path(u"anime"_s);
        for (const auto* name : {"Uno - 01", "Uno - 02", "Dos - 01", "Tres - 01"})
            write(folder + u'/' + QString::fromLatin1(name) + u".mp4"_s, "video");
        const auto import = [&folder](App& app) {
            QSignalSpy linked(&app.view, &BackupView::linked);
            app.view.searchIn(QUrl::fromLocalFile(folder));
            QTRY_VERIFY(!app.view.search().isEmpty());
            app.view.linkFound(true);
            QTRY_COMPARE(linked.size(), 1);
            QTRY_VERIFY(!app.view.linkedText().isEmpty());
            settle(app);
        };
        const auto from = u" desde "_s + QDir::toNativeSeparators(folder);
        {
            App app(data_, {}, catalog.url());
            app.add(u"antes"_s, u"Antes"_s, 1);
            // Taken out by hand before: undone, nothing brings it back either.
            app.add(u"tres"_s, u"Tres"_s, 0);
            QVERIFY(app.library.remove(u"tres"_s));
            import(app);
            QCOMPARE(app.view.linkedText(), u"4 episodios enlazados y 3 animes añadidos"_s + from);
            QCOMPARE(works(app),
                     (QStringList{u"antes"_s, u"dos"_s, u"tres"_s, u"uno"_s, u"uno-despues"_s}));
        }
        {
            App app(data_, {}, catalog.url());
            app.view.refreshFiles();
            QTRY_COMPARE(app.view.linkedText(),
                         u"4 episodios enlazados y 3 animes añadidos"_s + from);
            QSignalSpy told(&app.library, &library::LibraryService::animeChanged);
            app.view.undoLink();
            QTRY_COMPARE(app.view.linkedText(), QString());
            QCOMPARE(works(app), QStringList{u"antes"_s});
            QVERIFY(told.contains(QVariantList{u"uno-despues"_s})); // that came by itself too
            for (const auto* table : {"franchise", "franchise_member", "anime_relation"}) {
                auto rows =
                    app.database->run(u"SELECT COUNT(*) FROM "_s + QLatin1StringView(table));
                QVERIFY(rows && rows->next());
                QCOMPARE(rows->value(0).toInt(), 0);
            }
            auto excluded = app.database->run(u"SELECT slug FROM personal_exclusion"_s);
            QVERIFY(excluded && excluded->next());
            QCOMPARE(excluded->value(0).toString(), u"tres"_s);
            QVERIFY(!excluded->next());
            excluded->finish();
            QCOMPARE(app.settings.downloadDirectory(), data_ + u"/downloads"_s);

            // Once they do something with one of them, it is theirs, and so are the rest.
            import(app);
            QVERIFY(app.library.setScore(u"uno"_s, 8));
            notOffered(app);
            const QStringList there{u"antes"_s, u"dos"_s, u"tres"_s, u"uno"_s, u"uno-despues"_s};
            QCOMPARE(works(app), there);
            QCOMPARE((*app.repository.episode(u"uno"_s, 1))->filePath, folder + u"/Uno - 01.mp4"_s);

            // Taken out by hand, they can be found and linked again, and that undone.
            for (const auto& slug : there.mid(1))
                QVERIFY(app.library.remove(slug));
            QTRY_COMPARE(works(app), QStringList{u"antes"_s});
            import(app);
            QCOMPARE(app.view.linkedText(), u"4 episodios enlazados y 3 animes añadidos"_s + from);
            undo(app);
            QCOMPARE(works(app), QStringList{u"antes"_s});

            // One that was out before, too: taken out again, it is theirs to say.
            import(app);
            QVERIFY(app.library.remove(u"tres"_s));
            notOffered(app);
            QCOMPARE(works(app), (QStringList{u"antes"_s, u"dos"_s, u"uno"_s}));
        }
    }

    // What is said while it is undone is of before or of after: never one figure of each. What was
    // done with a work meanwhile counts all the same.
    void saysNothingHalfUndone_data() {
        using Act = std::function<void(App&)>;
        QTest::addColumn<Act>("before");
        QTest::addColumn<Act>("meanwhile");
        QTest::addColumn<QStringList>("told");
        const Act nothing = [](App&) {};
        const Act look = [](App& app) { app.view.reviewLink(); };
        const Act add = [](App& app) {
            library::AnimeRecord anime;
            anime.slug = anime.title = u"otro"_s;
            QVERIFY(app.library.add(anime));
        };
        const QStringList undone{u"2 missing"_s};
        const QStringList left{u"1 missing"_s};
        QTest::newRow("looked at before") << look << nothing << undone;
        QTest::newRow("looked at meanwhile") << nothing << look << undone;
        QTest::newRow("one added before") << add << nothing << left;
        QTest::newRow("one added meanwhile") << nothing << add << left;
    }
    void saysNothingHalfUndone() {
        QFETCH(const std::function<void(App&)>, before);
        QFETCH(const std::function<void(App&)>, meanwhile);
        QFETCH(const QStringList, told);
        const auto folder = path(u"anime"_s);
        write(folder + u"/Uno - 01.mp4"_s, "video");
        App app(data_);
        app.add(u"uno"_s, u"Uno"_s, 2);
        for (const int number : {1, 2})
            QVERIFY(app.repository.setEpisodeFile(u"uno"_s, number,
                                                  path(u"old/Uno - 0%1.mp4"_s.arg(number)), 5));
        app.view.refreshFiles();
        app.library.verifyFiles();
        QTRY_COMPARE(app.view.missingEpisodes(), 2);
        link(app, folder);
        app.looked();
        app.answered();
        QCOMPARE(app.view.missingEpisodes(), 1);

        QStringList said;
        connect(&app.view, &BackupView::missingChanged, &app.view, [&] {
            said.append(u"%1 missing%2"_s.arg(app.view.missingEpisodes())
                            .arg(app.view.linkedText().isEmpty() ? QString() : u", linked"_s));
        });
        bool again = false; // it could be asked for once more
        connect(&app.view, &BackupView::activityChanged, &app.view,
                [&] { again = again || (app.idle() && !app.view.linkedText().isEmpty()); });
        app.hold();
        before(app);
        app.looked();
        app.view.undoLink();
        meanwhile(app);
        app.looked();
        app.go.release();
        QTRY_VERIFY(app.idle());
        app.looked();
        app.answered();
        QCOMPARE(said, told);
        QVERIFY(!again);
    }

    // Nor one touched while others are being added, though these come to nothing.
    void oneTouchedWhileOthersAreAddedIsNotUndone() {
        Catalog catalog({{u"uno"_s, u"Uno"_s}, {u"dos"_s, u"Dos"_s}});
        write(path(u"one/Uno - 01.mp4"_s), "video");
        write(path(u"two/Dos - 01.mp4"_s), "video");
        App app(data_, {}, catalog.url());
        link(app, path(u"one"_s));
        settle(app);
        app.view.searchIn(QUrl::fromLocalFile(path(u"two"_s)));
        QTRY_VERIFY(!app.view.search().isEmpty());
        catalog.slow.insert(u"dos"_s);
        app.view.linkFound(false);
        QVERIFY(app.library.setScore(u"uno"_s, 8));
        QTRY_COMPARE(app.view.linkedText(), QString());
        QVERIFY(!app.idle());
        app.view.cancel();
        notOffered(app);
    }

    // As many as the last time and from the same folder, they are told all the same.
    void tellsTheSameTwice() {
        const auto folder = path(u"anime"_s);
        App app(data_);
        app.add(u"uno"_s, u"Uno"_s, 2);
        QStringList told;
        connect(&app.view, &BackupView::missingChanged, &app.view, [&] {
            if (const auto text = app.view.linkedText(); !text.isEmpty())
                told.append(text);
        });
        for (const int number : {1, 2}) {
            write(folder + u"/Uno - 0%1.mp4"_s.arg(number), "video");
            link(app, folder);
            app.answered();
            QCOMPARE(told, QStringList(number, app.view.linkedText()));
        }
    }

    // What was read before it was dismissed, or kept, does not bring it back.
    void whatIsDismissedDoesNotComeBack() {
        const auto folder = path(u"anime"_s);
        write(folder + u"/Uno - 01.mp4"_s, "video");
        App app(data_);
        app.add(u"uno"_s, u"Uno"_s, 2);
        QVERIFY(app.repository.setEpisodeFile(u"uno"_s, 2, path(u"old/Uno - 02.mp4"_s), 5));
        app.view.refreshFiles();
        app.library.verifyFiles();
        QTRY_COMPARE(app.view.missingEpisodes(), 1);
        link(app, folder);
        app.answered();
        for (const auto& dismiss : {&BackupView::keepLink, &BackupView::dismissMissing}) {
            app.hold();
            app.view.refreshFiles();
            (app.view.*dismiss)();
            QSignalSpy changed(&app.view, &BackupView::missingChanged);
            app.go.release();
            app.answered();
            app.looked();
            app.answered();
            QCOMPARE(changed.size(), 0);
        }
        QCOMPARE(app.view.linkedText(), QString());
        QCOMPARE(app.view.missingEpisodes(), 0);
    }

    // What it took to the library with the seasons their franchise brings, and no more; and
    // nothing of it once the person has added another.
    void undoesOnlyWhatItAdded() {
        Catalog catalog({{u"uno"_s, u"Uno"_s},
                         {u"uno-2"_s, u"Uno 2"_s},
                         {u"uno-3"_s, u"Uno 3"_s},
                         {u"dos"_s, u"Dos"_s},
                         {u"tres"_s, u"Tres"_s},
                         {u"tres-2"_s, u"Tres 2"_s},
                         {u"zeta"_s, u"Zeta"_s},
                         {u"zeta-2"_s, u"Zeta 2"_s},
                         {u"aparte"_s, u"Aparte"_s}});
        catalog.sequels = {{u"uno"_s, u"uno-2"_s},
                           {u"uno-2"_s, u"uno-3"_s}, // of which there is no file
                           {u"tres"_s, u"tres-2"_s},
                           {u"zeta"_s, u"zeta-2"_s}};
        const auto folder = path(u"anime"_s);
        const auto video = [&folder](const QString& name) {
            return folder + u'/' + name + u".mp4"_s;
        };
        for (const auto& name : {u"Uno - 01"_s, u"Uno 2 - 01"_s, u"Dos - 01"_s})
            write(video(name), "video");
        const auto record = [&catalog](const QString& slug) { return catalog.record(slug); };
        const auto import = [&folder](App& app) { link(app, folder); };
        const auto from = u" desde "_s + QDir::toNativeSeparators(folder);
        App app(data_, {}, catalog.url());

        // The second season came with the first one, before its turn.
        import(app);
        QCOMPARE(app.view.linkedText(), u"3 episodios enlazados y 3 animes añadidos"_s + from);
        QTRY_COMPARE(works(app), (QStringList{u"dos"_s, u"uno"_s, u"uno-2"_s, u"uno-3"_s}));
        undo(app);
        QCOMPARE(works(app), QStringList());

        // Only the second one could be linked: they stay together, and leave together.
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QVERIFY(QFile::remove(video(u"Uno - 01"_s)));
        import(app);
        QCOMPARE(app.view.linkedText(), u"2 episodios enlazados y 3 animes añadidos"_s + from);
        undo(app);
        QCOMPARE(works(app), QStringList());

        // Theirs from before keeps the season it had brought, but for its video.
        write(video(u"Tres - 01"_s), "video");
        write(video(u"Zeta 2 - 01"_s), "video");
        QVERIFY(app.library.add(record(u"zeta"_s)));
        QTRY_VERIFY(works(app).contains(u"zeta-2"_s));
        settle(app);
        import(app);
        QCOMPARE(app.view.linkedText(), u"4 episodios enlazados y 3 animes añadidos"_s + from);
        settle(app);
        undo(app);
        QCOMPARE(works(app), (QStringList{u"zeta"_s, u"zeta-2"_s}));
        QVERIFY((*app.repository.episode(u"zeta-2"_s, 1))->filePath.isEmpty());

        // Added by hand meanwhile: one of those found, before its turn, and one of none.
        const auto middle = connect(&app.view, &BackupView::activityChanged, &app.view, [&] {
            if (app.view.activityText().startsWith(u"Añadiendo animes… 1 de"_s)) {
                QVERIFY(app.library.add(record(u"aparte"_s)));
                QVERIFY(app.library.add(record(u"tres"_s)));
            }
        });
        link(app, folder, false);
        disconnect(middle);
        settle(app);
        QCOMPARE(works(app), (QStringList{u"aparte"_s, u"dos"_s, u"tres"_s, u"tres-2"_s, u"uno-2"_s,
                                          u"uno-3"_s, u"zeta"_s, u"zeta-2"_s}));
    }

    // What each step of linking and undoing leaves of what the person does around it.
    void keepsWhatThePersonDoesAround() {
        const QHash<QString, QString> titles{{u"uno"_s, u"Uno"_s},
                                             {u"uno-2"_s, u"Uno 2"_s},
                                             {u"uno-3"_s, u"Uno 3"_s},
                                             {u"uno-4"_s, u"Uno 4"_s},
                                             {u"otro"_s, u"Otro"_s}};
        struct Case {
            std::unique_ptr<Catalog> catalog;
            QString folder;
            std::unique_ptr<App> app;

            [[nodiscard]] QString video(const QString& name) const {
                return folder + u'/' + name + u".mp4"_s;
            }
            [[nodiscard]] QStringList excluded() const {
                QStringList slugs;
                auto rows = app->database->run(u"SELECT slug FROM personal_exclusion"_s);
                while (rows && rows->next())
                    slugs.append(rows->value(0).toString());
                slugs.sort();
                return slugs;
            }
            // Something else happens as the first of those found has joined.
            void onceOneJoined(const std::function<void()>& act) const {
                connect(&app->view, &BackupView::activityChanged, &app->view,
                        [this, act, done = false]() mutable {
                            if (app->view.activityText().startsWith(u"Añadiendo animes… 1 de"_s) &&
                                !std::exchange(done, true))
                                act();
                        });
            }
        };
        int made = 0;
        // «Uno» and its two seasons, one after another, and videos of some.
        const auto start = [&](const QStringList& videos) {
            const auto data = path(u"case%1"_s.arg(++made));
            Case it{std::make_unique<Catalog>(titles), data + u"/anime"_s, nullptr};
            it.catalog->bothWays = true;
            it.catalog->sequels = {{u"uno"_s, u"uno-2"_s}, {u"uno-2"_s, u"uno-3"_s}};
            for (const auto& name : videos)
                write(it.video(name + u" - 01"_s), "video");
            it.app = std::make_unique<App>(data, QString(), it.catalog->url());
            it.app->library.setMaintenancePolicy({.franchiseExpansionSpacing = 0ms});
            return it;
        };
        const QStringList all{u"uno"_s, u"uno-2"_s, u"uno-3"_s};

        { // By hand while it is undone; the others are of its franchise.
            const auto it = start({u"Uno"_s});
            link(*it.app, it.folder);
            QTRY_COMPARE(works(*it.app), all);
            it.app->view.undoLink();
            QVERIFY(it.app->library.add(it.catalog->record(u"uno-2"_s)));
            QTRY_COMPARE(it.app->view.linkedText(), QString());
            QTRY_COMPARE(works(*it.app), all);
        }
        { // By hand and to the archive before linking: it stays there.
            const auto it = start({u"Uno 3"_s});
            it.catalog->sequels.clear();
            it.app->view.searchIn(QUrl::fromLocalFile(it.folder));
            QTRY_COMPARE(it.app->view.search().value(u"added"_s).toInt(), 1);
            QVERIFY(it.app->library.add(it.catalog->record(u"uno-3"_s)));
            QVERIFY(it.app->library.archive(u"uno-3"_s, true));
            link(*it.app, it.folder);
            QCOMPARE(it.app->view.linkedText(),
                     u"1 episodio enlazado desde "_s + QDir::toNativeSeparators(it.folder));
            QVERIFY((*it.app->repository.anime(u"uno-3"_s))->archived);
            undo(*it.app);
            QVERIFY((*it.app->repository.anime(u"uno-3"_s))->archived);
            QVERIFY((*it.app->repository.anime(u"uno-3"_s))->inLibrary);
        }
        { // Taken out by hand before, and followed since by one that is there: out again.
            const auto it = start({u"Uno 2"_s});
            const auto sequels = std::exchange(it.catalog->sequels, {});
            for (const auto& slug : all)
                QVERIFY(it.app->library.add(it.catalog->record(slug)));
            settle(*it.app);
            QVERIFY(it.app->library.remove(u"uno-2"_s));
            QVERIFY(it.app->library.remove(u"uno-3"_s));
            it.catalog->sequels = sequels;
            link(*it.app, it.folder);
            settle(*it.app);
            QCOMPARE(works(*it.app), (QStringList{u"uno"_s, u"uno-2"_s}));
            undo(*it.app);
            QCOMPARE(works(*it.app), QStringList{u"uno"_s});
            QCOMPARE(it.excluded(), (QStringList{u"uno-2"_s, u"uno-3"_s}));
        }
        { // Taken out by hand as it comes, before its turn: linking does not bring it back.
            const auto it = start({u"Uno"_s, u"Uno 2"_s});
            it.onceOneJoined([&it] {
                QVERIFY(it.app->library.remove(works(*it.app).contains(u"uno-2"_s) ? u"uno-2"_s
                                                                                   : u"uno"_s));
            });
            link(*it.app, it.folder, false);
            QCOMPARE(it.excluded(), QStringList{u"uno-2"_s});
            QVERIFY(!(*it.app->repository.anime(u"uno-2"_s))->inLibrary);
        }
        { // Another video of theirs that comes meanwhile is not of linking.
            const auto it = start({u"Uno 2"_s});
            it.catalog->sequels.clear();
            QVERIFY(it.app->library.add(it.catalog->record(u"otro"_s)));
            settle(*it.app);
            it.onceOneJoined([&it] {
                QVERIFY(it.app->repository.importEpisodeFile(u"otro"_s, 1, u"/own/Otro - 01.mp4"_s,
                                                             5, false));
            });
            link(*it.app, it.folder, false);
            QCOMPARE(works(*it.app), (QStringList{u"otro"_s, u"uno-2"_s}));
        }
        { // The first of three has no videos after all, and the last one keeps it.
            const auto it = start({u"Uno"_s, u"Uno 3"_s});
            it.app->view.searchIn(QUrl::fromLocalFile(it.folder));
            QTRY_COMPARE(it.app->view.search().value(u"added"_s).toInt(), 2);
            QVERIFY(QFile::remove(it.video(u"Uno - 01"_s)));
            link(*it.app, it.folder);
            QTRY_COMPARE(works(*it.app), all);
            undo(*it.app);
            QCOMPARE(works(*it.app), QStringList());
        }
        { // Two of theirs go one after another since: undone, that would not be as it was.
            const auto it = start({u"Uno 2"_s});
            const auto sequels = std::exchange(it.catalog->sequels, {{u"uno"_s, u"otro"_s}});
            const QStringList there{u"otro"_s, u"uno"_s, u"uno-3"_s, u"uno-4"_s};
            for (const auto& slug : there + QStringList{u"uno-2"_s})
                QVERIFY(it.app->library.add(it.catalog->record(slug)));
            settle(*it.app);
            QVERIFY(it.app->library.remove(u"uno-2"_s));
            it.catalog->sequels.unite(sequels);
            it.catalog->sequels.insert(u"uno-3"_s, u"uno-4"_s);
            link(*it.app, it.folder);
            settle(*it.app);
            for (const auto& slug : {u"uno-3"_s, u"uno-4"_s}) {
                it.app->library.refresh(slug);
                settle(*it.app);
            }
            QCOMPARE(it.app->repository.franchises()->size(), 1);
            QCOMPARE(it.app->repository.franchises()->first().members.size(), 5);
            notOffered(*it.app);
            QCOMPARE(works(*it.app).size(), 5);
        }
        { // Stopped by who hears that it joined.
            const auto it = start({u"Uno"_s, u"Uno 3"_s});
            const auto stop = connect(&it.app->library, &library::LibraryService::listChanged,
                                      &it.app->view, [&it] { it.app->view.cancel(); });
            it.app->view.searchIn(QUrl::fromLocalFile(it.folder));
            QTRY_COMPARE(it.app->view.search().value(u"added"_s).toInt(), 2);
            it.app->view.linkFound(false);
            QTRY_VERIFY(it.app->idle());
            disconnect(stop);
            QCOMPARE(works(*it.app), QStringList());
            QTRY_VERIFY(!it.app->library.isRefreshing(u"uno"_s));
            QCOMPARE(works(*it.app), QStringList());
        }
        { // One that cannot be written: nothing is left half done, and it can be done again.
            const auto it = start({u"Uno"_s});
            link(*it.app, it.folder);
            QTRY_COMPARE(works(*it.app), all);
            settle(*it.app);
            QVERIFY(it.app->database->run(
                u"CREATE TRIGGER full BEFORE DELETE ON anime_relation BEGIN SELECT RAISE(ABORT, "
                u"'full'); END"_s));
            it.app->view.undoLink();
            QTRY_VERIFY(it.app->idle());
            QVERIFY(!it.app->view.problem().isEmpty());
            QCOMPARE(works(*it.app), all);
            QTRY_COMPARE(it.app->view.linkedText(),
                         u"1 episodio enlazado y 1 anime añadido desde "_s +
                             QDir::toNativeSeparators(it.folder));
            QVERIFY(it.app->database->run(u"DROP TRIGGER full"_s));
            undo(*it.app);
            QCOMPARE(it.app->view.problem(), QString());
            QCOMPARE(works(*it.app), QStringList());
        }
    }

    // Whatever they do with a work that was not there, by hand, it is not offered from then on:
    // not either once they take it back, or AnimeHub opens again.
    void oneTouchedIsNotUndone_data() {
        QTest::addColumn<std::function<void(App&)>>("act");
        QTest::addColumn<std::function<void(App&)>>("back");
        const auto row = [](const char* name, const std::function<void(App&)>& act,
                            const std::function<void(App&)>& back = {}) {
            QTest::addRow("%s", name) << act << back;
        };
        const auto brought = u"uno-2"_s; // by «Uno», the one linked
        const auto record = [](const QString& slug, const QString& title) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = title;
            return anime;
        };
        const auto flag = [](const QString& slug, library::Flag which, bool value) {
            return [=](App& app) { QVERIFY(app.library.setFlag(slug, which, value)); };
        };
        const auto run = [](const QString& sql) {
            return [=](App& app) {
                QVERIFY(app.database->run(sql));
                app.view.reviewLink(); // as AppController, for what the library says nothing of
            };
        };
        row("another added",
            [=](App& app) { QVERIFY(app.library.add(record(u"otro"_s, u"Otro"_s))); });
        row("added", [=](App& app) { QVERIFY(app.library.add(record(brought, u"Uno 2"_s))); });
        row(
            "for later",
            [=](App& app) { QVERIFY(app.library.saveForLater(record(brought, u"Uno 2"_s))); },
            [=](App& app) { QVERIFY(app.library.follow(brought)); });
        row("for later, followed and muted [SC]", [=](App& app) {
            QVERIFY(app.library.saveForLater(record(u"uno"_s, u"Uno"_s)));
            QVERIFY(app.library.follow(u"uno"_s));
            QVERIFY(app.library.setFlag(u"uno"_s, library::Flag::Notify, false));
        });
        row("muted", flag(brought, library::Flag::Notify, false),
            flag(brought, library::Flag::Notify, true));
        row("downloads by themselves", flag(brought, library::Flag::AutoDownload, true),
            flag(brought, library::Flag::AutoDownload, false));
        row("favorite", flag(brought, library::Flag::Favorite, true),
            flag(brought, library::Flag::Favorite, false));
        row(
            "archived", [=](App& app) { QVERIFY(app.library.archive(brought, true)); },
            [=](App& app) { QVERIFY(app.library.archive(brought, false)); });
        row("favorite, archived and no longer favorite [SH]", [=](App& app) {
            const auto change = app.library.change(brought, [&] {
                return app.library.setFlag(brought, library::Flag::Favorite, true);
            });
            QVERIFY(change && app.library.archive(brought, true));
            QTRY_COMPARE(app.view.linkedText(), QString());
            QVERIFY(app.library.undo(*change) && app.library.archive(brought, false));
        });
        row(
            "score", [=](App& app) { QVERIFY(app.library.setScore(brought, 8)); },
            [=](App& app) { QVERIFY(app.library.setScore(brought, std::nullopt)); });
        row(
            "note", [=](App& app) { QVERIFY(app.library.setNote(brought, u"Nota"_s)); },
            [=](App& app) { QVERIFY(app.library.setNote(brought, QString())); });
        row(
            "audio, and back to Ajustes [SF]",
            [=](App& app) { QVERIFY(app.library.setAudio(brought, api::Audio::Dub)); },
            [=](App& app) { QVERIFY(app.library.setAudio(brought, std::nullopt)); });
        row("the next ones, and none [SF]",
            run(u"UPDATE anime SET keep_ahead = 2 WHERE slug = 'uno-2'"_s),
            run(u"UPDATE anime SET keep_ahead = 0 WHERE slug = 'uno-2'"_s));
        row(
            "watched", [=](App& app) { QVERIFY(app.library.markWatched(brought, 1)); },
            [=](App& app) { QVERIFY(app.library.markUnwatched(brought, 1)); });
        row("played", [](App& app) { QVERIFY(app.library.markWatching(u"uno"_s, 1, 200'000)); });
        row(
            "playlist",
            [=](App& app) {
                QVERIFY(app.library.addToPlaylist(brought, {1}, library::UpNext::Place::Last));
            },
            [](App& app) { QVERIFY(app.repository.upNext().clear()); });
        row("chosen in AniList",
            run(u"INSERT INTO anilist_match(slug, state, manual, checked_at) VALUES ('uno-2', "
                "'excluded', 1, 1)"_s));
        row("download",
            run(u"INSERT INTO download(slug, number, anime_title, state, target_path, "
                "queue_order, created_at, updated_at) VALUES ('uno', 2, '', 'queued', "
                "'x', 1, 1, 1)"_s),
            run(u"UPDATE download SET state = 'cancelled'"_s));
        row("another file [SE]", [](App& app) {
            QVERIFY(
                app.repository.importEpisodeFile(u"uno"_s, 2, u"/own/Uno - 02.mp4"_s, 5, false));
            emit app.library.animeChanged(u"uno"_s);
        });
        row("in another franchise", [=](App& app) {
            QVERIFY(app.repository.createFranchise(u"Propia"_s, brought));
            emit app.library.listChanged();
        });
        row("out of its franchise", [=](App& app) {
            const auto franchise = app.repository.franchiseForSlug(brought);
            QVERIFY(app.repository.setFranchiseMember((*franchise)->id, brought, false));
            emit app.library.listChanged();
        });
        row("one of theirs in its franchise", [](App& app) {
            const auto franchise = app.repository.franchiseForSlug(u"uno"_s);
            QVERIFY(app.repository.setFranchiseMember((*franchise)->id, u"zeta"_s, true));
            emit app.library.listChanged();
        });
        row(
            "taken out", [=](App& app) { QVERIFY(app.library.remove(brought)); },
            [=](App& app) { QVERIFY(app.library.add(record(brought, u"Uno 2"_s))); });
        row("taken out, and undone", [=](App& app) {
            const auto change =
                app.library.change(brought, [&] { return app.library.remove(brought); });
            QTRY_COMPARE(app.view.linkedText(), QString());
            QVERIFY(change && app.library.undo(*change));
        });
    }
    void oneTouchedIsNotUndone() {
        QFETCH(const std::function<void(App&)>, act);
        QFETCH(const std::function<void(App&)>, back);
        Catalog catalog({{u"uno"_s, u"Uno"_s},
                         {u"uno-2"_s, u"Uno 2"_s},
                         {u"uno-3"_s, u"Uno 3"_s},
                         {u"otro"_s, u"Otro"_s},
                         {u"zeta"_s, u"Zeta"_s}});
        catalog.bothWays = true;
        catalog.sequels = {{u"uno"_s, u"uno-2"_s}, {u"uno-2"_s, u"uno-3"_s}};
        const auto folder = path(u"anime"_s);
        write(folder + u"/Uno - 01.mp4"_s, "video");
        {
            App app(data_, {}, catalog.url());
            app.library.setMaintenancePolicy({.franchiseExpansionSpacing = 0ms});
            QVERIFY(app.library.add(catalog.record(u"zeta"_s)));
            link(app, folder);
            QTRY_COMPARE(works(app), (QStringList{u"uno"_s, u"uno-2"_s, u"uno-3"_s, u"zeta"_s}));
            settle(app);
            app.view.refreshFiles(); // nobody has touched anything
            app.answered();
            QVERIFY((*backup::lastLink(data_)).added == 1);
            QVERIFY(!app.view.linkedText().isEmpty());

            act(app);
            settle(app);
            notOffered(app);
            if (back) {
                back(app);
                settle(app);
                notOffered(app);
            }
            QVERIFY(!(*app.repository.episode(u"uno"_s, 1))->filePath.isEmpty());
        }
        App app(data_, {}, catalog.url());
        app.view.refreshFiles();
        notOffered(app);
    }

    // Nor one touched while what was linked was being looked at.
    void oneTouchedMeanwhileIsNotUndone() {
        const Catalog catalog({{u"uno"_s, u"Uno"_s}});
        const auto folder = path(u"anime"_s);
        write(folder + u"/Uno - 01.mp4"_s, "video");
        App app(data_, {}, catalog.url());
        QSignalSpy linked(&app.view, &BackupView::linked);
        connect(&app.view, &BackupView::linked, &app.view, [&app] {
            QTest::qSleep(500); // it is looked at, and the answer waits
            QVERIFY(app.library.setScore(u"uno"_s, 8));
        });
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        app.view.linkFound(false);
        QTRY_COMPARE(linked.size(), 1);
        notOffered(app);
    }

    // It is as it was, whatever was there before. And what is done, or comes by itself, with the
    // works they had ends it as well: undone, the library would not be as it was.
    void whatTheyHadIsAsItWas_data() {
        using Act = std::function<void(App&)>;
        QTest::addColumn<QStringList>("had");
        QTest::addColumn<QStringList>("videos");
        QTest::addColumn<Act>("before");
        QTest::addColumn<Act>("after");
        const auto anime = [](const QString& slug, const QString& title) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = title;
            return anime;
        };
        const auto later = [anime](App& app) {
            QVERIFY(app.library.saveForLater(anime(u"zeta"_s, u"Zeta"_s)));
            QVERIFY(app.library.saveForLater(anime(u"zeta-2"_s, u"Zeta 2"_s)));
        };
        const auto remove = [](const QString& slug) {
            return [slug](App& app) { QVERIFY(app.library.remove(slug)); };
        };
        const auto mute = [](const QString& slug) {
            return [slug](App& app) {
                QVERIFY(app.library.setFlag(slug, library::Flag::Notify, false));
            };
        };
        const auto comes = [anime](App& app) {
            QVERIFY(app.library.addFound(anime(u"uno"_s, u"Uno"_s)));
        };
        const QStringList zeta{u"zeta"_s};
        const QStringList uno{u"Uno"_s};
        QTest::newRow("nothing there") << QStringList() << uno << Act() << Act();
        QTest::newRow("others there") << zeta << uno << Act() << Act();
        QTest::newRow("only episodes")
            << zeta << QStringList{u"Zeta"_s, u"Zeta 2"_s} << Act() << Act();
        QTest::newRow("the first of theirs") << QStringList{u"uno-2"_s} << uno << Act([](App& app) {
            app.library.setMaintenancePolicy({.franchiseExpansionSpacing = 1h});
        }) << Act();
        QTest::newRow("one muted before the one linked [SD]")
            << QStringList{u"uno"_s} << QStringList{u"Uno 3"_s} << Act([mute](App& app) {
                   mute(u"uno-2"_s)(app);
                   app.library.setMaintenancePolicy({.franchiseExpansionSpacing = 0ms});
                   QVERIFY(app.library.remove(u"uno-3"_s));
               })
            << Act();
        QTest::newRow("a franchise of theirs")
            << QStringList{u"uno"_s} << QStringList{u"Uno 2"_s} << Act([](App& app) {
                   QVERIFY(app.library.remove(u"uno-2"_s));
                   QVERIFY(app.library.remove(u"uno-3"_s));
                   QVERIFY(app.repository.createFranchise(u"Propia"_s, u"uno"_s));
               })
            << Act();

        QTest::newRow("their franchise for later [SA2]") << zeta << uno << Act() << Act(later);
        QTest::newRow("half their franchise out [SB]")
            << zeta << uno << Act() << Act(remove(u"zeta-2"_s));
        QTest::newRow("half of one linked too out")
            << zeta << QStringList{u"Uno"_s, u"Zeta 2"_s} << Act() << Act(remove(u"zeta"_s));
        QTest::newRow("one of them muted") << zeta << uno << Act() << Act(mute(u"zeta"_s));
        QTest::newRow("their franchise without its last one [B2]")
            << QStringList{u"dos"_s} << uno
            << Act([](App& app) { QVERIFY(app.repository.createFranchise(u"Propia"_s, u"dos"_s)); })
            << Act([](App& app) { QVERIFY(app.library.remove(u"dos"_s)); });
        // Another work brings them, not the one linked.
        QTest::newRow("others by themselves, and only episodes linked [B1]")
            << QStringList{u"dos"_s} << QStringList{u"Dos"_s} << Act() << Act(comes);
        QTest::newRow("others by themselves")
            << QStringList{u"dos"_s} << QStringList{u"Zeta"_s} << Act() << Act(comes);
        QTest::newRow("one linked that was out, out again [B3]")
            << zeta << uno << Act([anime](App& app) {
                   QVERIFY(app.library.remember(anime(u"uno"_s, u"Uno"_s)));
                   QVERIFY(app.library.remove(u"uno"_s));
               })
            << Act(remove(u"uno"_s));
        QTest::newRow("archived") << zeta << uno << Act() << Act([](App& app) {
            QVERIFY(app.library.archive(u"zeta"_s, true));
        });
        QTest::newRow("scored") << zeta << uno << Act() << Act([](App& app) {
            QVERIFY(app.library.setScore(u"zeta"_s, 9));
        });
        QTest::newRow("watched") << zeta << QStringList{u"Zeta"_s} << Act() << Act([](App& app) {
            QVERIFY(app.library.markWatched(u"zeta"_s, 1));
        });
        QTest::newRow("on its way") << zeta << uno << Act() << Act([](App& app) {
            QVERIFY(app.database->run(
                u"INSERT INTO download(slug, number, anime_title, state, target_path, queue_order, "
                "created_at, updated_at) VALUES ('zeta', 2, '', 'queued', 'x', 1, 1, 1)"_s));
            app.view.reviewLink(); // as AppController
        });
        QTest::newRow("a video gone")
            << zeta << QStringList{u"Zeta"_s} << Act() << Act([](App& app) {
                   QVERIFY(app.repository.clearEpisodeFile(u"zeta"_s, 1));
                   emit app.library.animeChanged(u"zeta"_s);
               });
    }
    void whatTheyHadIsAsItWas() {
        QFETCH(const QStringList, had);
        QFETCH(const QStringList, videos);
        QFETCH(const std::function<void(App&)>, before);
        QFETCH(const std::function<void(App&)>, after);
        Catalog catalog({{u"uno"_s, u"Uno"_s},
                         {u"uno-2"_s, u"Uno 2"_s},
                         {u"uno-3"_s, u"Uno 3"_s},
                         {u"dos"_s, u"Dos"_s},
                         {u"zeta"_s, u"Zeta"_s},
                         {u"zeta-2"_s, u"Zeta 2"_s}});
        catalog.bothWays = true;
        catalog.sequels = {
            {u"uno"_s, u"uno-2"_s}, {u"uno-2"_s, u"uno-3"_s}, {u"zeta"_s, u"zeta-2"_s}};
        for (const auto& name : videos)
            write(path(u"anime/%1 - 01.mp4"_s.arg(name)), "video");
        App app(data_, {}, catalog.url());
        app.library.setMaintenancePolicy({.franchiseExpansionSpacing = 0ms});
        for (const auto& slug : had)
            QVERIFY(app.library.add(catalog.record(slug)));
        settle(app);
        if (before)
            before(app);
        settle(app);
        const auto was = stateOf(app);
        link(app, path(u"anime"_s));
        settle(app);
        app.view.refreshFiles();
        app.answered();
        QVERIFY(!app.view.linkedText().isEmpty());
        if (after) {
            after(app);
            settle(app);
            notOffered(app);
            return;
        }
        undo(app);
        COMPARE_LIBRARY(stateOf(app), was);
        // Nor is it another once what is there is asked about again.
        for (const auto& slug : works(app))
            app.library.refresh(slug);
        settle(app);
        notOffered(app);
    }

    // As many videos as there are, of works that were there or not, with what their franchises
    // bring later.
    void manyAreOfferedAndUndone_data() {
        QTest::addColumn<int>("count");
        QTest::addColumn<bool>("there");
        for (const int count : {1, 3, 40}) {
            for (const bool there : {false, true})
                QTest::addRow("%d, %s", count, there ? "there" : "new") << count << there;
        }
    }
    void manyAreOfferedAndUndone() {
        QFETCH(const int, count);
        QFETCH(const bool, there);
        QHash<QString, QString> titles;
        for (int work = 1; work <= count; ++work) {
            titles.insert(u"obra-%1"_s.arg(work), u"Obra %1"_s.arg(work));
            titles.insert(u"sigue-%1"_s.arg(work), u"Sigue %1"_s.arg(work));
        }
        Catalog catalog(titles);
        catalog.bothWays = true;
        for (int work = 1; work <= count; ++work) {
            catalog.sequels.insert(u"obra-%1"_s.arg(work), u"sigue-%1"_s.arg(work));
            write(path(u"anime/Obra %1 - 01.mp4"_s.arg(work)), "video");
        }
        App app(data_, {}, catalog.url());
        app.library.setMaintenancePolicy({.franchiseExpansionSpacing = 0ms});
        for (int work = 1; there && work <= count; ++work)
            QVERIFY(app.library.add(catalog.record(u"obra-%1"_s.arg(work))));
        settle(app);
        const auto was = stateOf(app);
        link(app, path(u"anime"_s));
        settle(app);
        app.view.refreshFiles();
        app.answered();
        QVERIFY(!app.view.linkedText().isEmpty());
        QCOMPARE(works(app).size(), 2 * count);
        undo(app);
        COMPARE_LIBRARY(stateOf(app), was);
    }

    // Whatever happens around it, in any order: once undone, the library is as it was as linking
    // began, or it is not offered. And if nothing else happened, it is.
    void undoneItIsAsItWasOrNotOffered_data() {
        QTest::addColumn<int>("seed");
        const int seeds = std::max(24, qEnvironmentVariableIntValue("ANIMEHUB_WALKS"));
        const int first = qEnvironmentVariableIntValue("ANIMEHUB_WALK_SEED");
        for (int seed = first; seed < first + seeds; ++seed)
            QTest::addRow("%d", seed) << seed;
    }
    void undoneItIsAsItWasOrNotOffered() {
        QFETCH(const int, seed);
        std::mt19937 random(static_cast<unsigned>(seed));
        const auto below = [&random](qsizetype count) {
            return static_cast<qsizetype>(random() % static_cast<unsigned>(count));
        };
        QHash<QString, QString> titles;
        for (const auto& title :
             {u"Alfa"_s, u"Beta"_s, u"Gamma"_s, u"Delta"_s, u"Omega"_s, u"Sigma"_s, u"Kappa"_s})
            titles.insert(title.toLower(), title);
        auto slugs = titles.keys();
        slugs.sort();
        Catalog catalog(titles);
        catalog.bothWays = true;
        for (qsizetype next = 1; next < slugs.size(); ++next) {
            if (below(3) > 0)
                catalog.sequels.insert(slugs[below(4) == 0 ? below(next) : next - 1], slugs[next]);
        }
        App app(data_, {}, catalog.url());
        auto& library = app.library;
        library.setMaintenancePolicy({.franchiseExpansionSpacing = 0ms});

        QStringList said;
        const auto run = [&app](const QString& sql, const QVariantList& values = {}) {
            const auto done = app.database->run(sql, values);
            QVERIFY2(done, done ? "" : qPrintable(done.error().message));
            app.view.reviewLink(); // as AppController, for what the library says nothing of
        };
        const auto act = [&](const QString& when) {
            const auto slug = slugs[below(slugs.size())];
            const auto record = catalog.record(slug);
            // As it is undone, the work may go under it: then it says that it could not.
            const auto done = [&when](const auto& stored) {
                QVERIFY(stored || when == u"undoing");
            };
            const std::vector<std::pair<const char*, std::function<void()>>> acts{
                {"add", [&] { done(library.add(record)); }},
                {"comes by itself", [&] { done(library.addFound(record)); }},
                {"later", [&] { done(library.saveForLater(record)); }},
                {"score", [&] { done(library.setScore(slug, 7)); }},
                {"note", [&] { done(library.setNote(slug, u"Nota"_s)); }},
                {"favorite", [&] { done(library.setFlag(slug, library::Flag::Favorite, true)); }},
                {"mute", [&] { done(library.setFlag(slug, library::Flag::Notify, false)); }},
                {"unmute", [&] { done(library.setFlag(slug, library::Flag::Notify, true)); }},
                {"automatic",
                 [&] { done(library.setFlag(slug, library::Flag::AutoDownload, true)); }},
                {"audio", [&] { done(library.setAudio(slug, api::Audio::Dub)); }},
                {"no audio", [&] { done(library.setAudio(slug, std::nullopt)); }},
                {"archive", [&] { (void)library.archive(slug, true); }},
                {"from the archive", [&] { (void)library.archive(slug, false); }},
                {"watch", [&] { done(library.markWatched(slug, 1)); }},
                {"unwatch", [&] { done(library.markUnwatched(slug, 1)); }},
                {"playlist",
                 [&] { done(library.addToPlaylist(slug, {2}, library::UpNext::Place::Last)); }},
                {"empty playlist", [&] { done(app.repository.upNext().clear()); }},
                {"remove", [&] { done(library.remove(slug)); }},
                {"add and undo",
                 [&] {
                     const auto change = library.change(slug, [&] { return library.add(record); });
                     QVERIFY(change);
                     settle(app);
                     done(library.undo(*change));
                 }},
                {"remove and undo",
                 [&] {
                     const auto change = library.change(slug, [&] { return library.remove(slug); });
                     QVERIFY(change && library.undo(*change));
                 }},
                {"next ones",
                 [&] { run(u"UPDATE anime SET keep_ahead = 2 WHERE slug = ?"_s, {slug}); }},
                {"franchise",
                 [&] {
                     QVERIFY(app.repository.createFranchise(u"Propia"_s, slug));
                     emit library.listChanged();
                 }},
                {"into another franchise",
                 [&] {
                     const auto franchises = app.repository.franchises();
                     if (!franchises->isEmpty()) {
                         const auto id = franchises->at(below(franchises->size())).id;
                         (void)app.repository.setFranchiseMember(id, slug, below(2) == 0);
                     }
                     emit library.listChanged();
                 }},
                {"file",
                 [&] {
                     const auto file = path(u"own/%1 - 02.mp4"_s.arg(slug));
                     write(file, "video");
                     QVERIFY(app.repository.importEpisodeFile(slug, 2, file, 5, false));
                     emit library.animeChanged(slug);
                 }},
                {"file out",
                 [&] {
                     QVERIFY(app.repository.clearEpisodeFile(slug, 1));
                     emit library.animeChanged(slug);
                 }},
                {"download",
                 [&] {
                     run(u"INSERT OR IGNORE INTO download(slug, number, anime_title, state, "
                         u"target_path, queue_order, created_at, updated_at) VALUES (?, 3, '', ?, "
                         u"?, 1, 1, 1)"_s,
                         {slug, below(2) == 0 ? u"queued"_s : u"cancelled"_s,
                          QUuid::createUuid().toString()});
                 }},
                {"another season",
                 [&] {
                     catalog.sequels.insert(slug, slugs[below(slugs.size())]);
                     library.refresh(slug);
                 }},
                {"refresh", [&] { library.refresh(slug); }}};
            const auto& [what, how] = acts[static_cast<std::size_t>(below(acts.size()))];
            said.append(u"%1: %2 %3"_s.arg(when, QString::fromLatin1(what), slug));
            QVERIFY(library.remember(record));
            how();
        };

        for (auto acts = below(5); acts > 0; --acts) {
            act(u"before"_s);
            settle(app);
        }
        QStringList videos;
        for (const auto& slug : std::as_const(slugs)) {
            if (below(3) == 0 || (videos.isEmpty() && slug == slugs.last())) {
                videos.append(slug);
                write(path(u"anime/%1 - 01.mp4"_s.arg(titles.value(slug))), "video");
            }
        }
        const auto story = [&] {
            QStringList relations;
            for (const auto& [slug, next] : catalog.sequels.asKeyValueRange())
                relations.append(slug + u'>' + next);
            return u"\nseed %1: %2\n%3\n"_s.arg(seed).arg(relations.join(u' '), said.join(u'\n'));
        };
        app.view.searchIn(QUrl::fromLocalFile(path(u"anime"_s)));
        QTRY_VERIFY(!app.view.search().isEmpty());
        if (app.view.search().value(u"found"_s).toInt() == 0)
            return; // they had them all
        app.looked();
        auto was = stateOf(app);
        auto had = *app.repository.librarySlugs();
        said.append(u"links "_s + videos.join(u", "_s));
        const auto happened = said.size();
        bool during = below(2) == 0;
        const auto then = u" %1 de "_s.arg(below(2));
        connect(&app.view, &BackupView::activityChanged, &app.view, [&] {
            if (app.view.activity() == BackupView::Activity::Linking &&
                app.view.activityText().startsWith(u"Añadiendo"_s) &&
                app.view.activityText().contains(then) && std::exchange(during, false)) {
                // Said before what there is is looked at, it is of before too.
                const bool before = then.contains(u'0');
                act(u"linking"_s);
                if (before) {
                    was = stateOf(app);
                    had = *app.repository.librarySlugs();
                }
            }
        });
        QSignalSpy done(&app.view, &BackupView::linked);
        app.view.linkFound(below(2) == 0);
        QTRY_COMPARE(done.size(), 1);
        during = false;
        if (below(2) == 0)
            settle(app);
        for (auto acts = below(4); acts > 0; --acts) {
            act(u"after"_s);
            if (below(2) == 0)
                settle(app);
            if (below(2) == 0)
                app.looked();
        }
        settle(app);
        // Those that are not there too: what they answer comes when it comes.
        const auto quiet = [&] {
            return std::ranges::none_of(
                slugs, [&](const QString& slug) { return library.isRefreshing(slug); });
        };
        QTRY_VERIFY(quiet());
        app.view.refreshFiles();
        app.answered();
        const bool offered = !app.view.linkedText().isEmpty();
        QCOMPARE(QFileInfo::exists(QDir(app.data).filePath(u"last-link.json"_s)), offered);
        QVERIFY2(offered || said.size() > happened, qPrintable(story()));
        if (!offered) {
            notOffered(app);
            return;
        }
        const auto now = stateOf(app);
        // What came by itself between the last look and the one that counts is of before.
        QFile noted(QDir(app.data).filePath(u"last-link.json"_s));
        QVERIFY(noted.open(QIODevice::ReadOnly));
        QSet<QString> there;
        for (const auto& slug :
             QJsonDocument::fromJson(noted.readAll())[u"before"_s][u"library"_s].toArray())
            there.insert(slug.toString());
        noted.close();
        const bool known = there == had;
        // What is being asked about those that go does not bring them back.
        const bool asking = below(2) == 0;
        for (const auto& slug : works(app)) {
            if (asking && !had.contains(slug))
                library.refresh(slug);
        }
        app.view.undoLink();
        const bool meanwhile = below(3) == 0;
        if (meanwhile)
            act(u"undoing"_s);
        QTRY_COMPARE(app.view.linkedText(), QString());
        QTRY_VERIFY(app.idle());
        auto left = stateOf(app);
        if (asking || meanwhile) {
            QTRY_VERIFY(quiet());
            // Of works that are not there, how they go together is the catalog's.
            const auto relation = [](const QString& row) { return row.startsWith(u"relation "); };
            left = stateOf(app);
            left.removeIf(relation);
            was.removeIf(relation);
        }
        // Before or after it: that nothing broke is all there is to say.
        if (meanwhile || !known)
            return;
        QVERIFY2(left == was, qPrintable(story() + u"left:\n"_s + testing::missingFrom(left, was) +
                                         u"\nwas:\n"_s + testing::missingFrom(was, left) +
                                         u"\nlinked:\n"_s + testing::missingFrom(now, was)));
    }

    // Stopped half way, or without the catalog, the library stays as it was.
    void addsNothingWhenStopped() {
        Catalog catalog({{u"uno"_s, u"Uno"_s}, {u"dos"_s, u"Dos"_s}});
        const auto folder = path(u"anime"_s);
        write(folder + u"/Uno - 01.mp4"_s, "video");
        write(folder + u"/Dos - 01.mp4"_s, "video");
        {
            App app(data_, {}, catalog.url());
            // While the catalog is asked.
            app.view.searchIn(QUrl::fromLocalFile(folder));
            QTRY_VERIFY(app.view.activityText().startsWith(u"Buscando animes"_s));
            app.view.cancel();
            QVERIFY(app.idle());
            QVERIFY(app.view.search().isEmpty());
            QCOMPARE(app.view.problem(), QString());
            // While they are added: what was found is still there to add.
            app.view.searchIn(QUrl::fromLocalFile(folder));
            QTRY_VERIFY(!app.view.search().isEmpty());
            // With what there is before them already read, and its answer on its way.
            app.view.linkFound(false);
            QTest::qSleep(200);
            app.view.cancel();
            QTRY_VERIFY(app.idle());
            QVERIFY(app.repository.entries()->isEmpty());
            QCOMPARE(app.view.search().value(u"added"_s).toInt(), 2);
            const auto half = connect(&app.view, &BackupView::activityChanged, &app.view, [&app] {
                if (app.view.activityText() == u"Añadiendo animes… 1 de 2"_s)
                    app.view.cancel();
            });
            app.view.linkFound(false);
            QTRY_VERIFY(app.idle());
            disconnect(half);
            QVERIFY(app.repository.entries()->isEmpty());
            QCOMPARE(app.view.search().value(u"added"_s).toInt(), 2);
            QSignalSpy linked(&app.view, &BackupView::linked);
            app.view.linkFound(false);
            QTRY_COMPARE(linked.size(), 1);
            QCOMPARE(app.repository.entries()->size(), 2);
            QCOMPARE((*app.repository.episode(u"dos"_s, 1))->filePath, folder + u"/Dos - 01.mp4"_s);
        }
        const auto other = path(u"other"_s);
        QVERIFY(QDir().mkpath(other));
        App app(other); // nobody answers
        app.view.searchIn(QUrl::fromLocalFile(folder));
        QTRY_VERIFY(!app.view.search().isEmpty());
        QCOMPARE(app.view.problem(), u"Sin conexión: solo se reconocen los episodios de los animes "
                                     u"de tu biblioteca."_s);
        QCOMPARE(app.view.search().value(u"summary"_s).toString(),
                 u"Ningún episodio por enlazar en esta carpeta · 2 vídeos no reconocidos"_s);
    }

    // A folder that cannot be opened is no folder without episodes.
    void saysWhichFoldersItCouldNotRead() {
        App app(data_);
        app.add(u"uno"_s, u"Uno"_s, 2);
        for (const int number : {1, 2})
            QVERIFY(app.repository.setEpisodeFile(u"uno"_s, number,
                                                  path(u"viejo/Uno - 0%1.mp4"_s.arg(number)), 5));
        const auto folder = path(u"nuevo"_s);
        write(folder + u"/Uno/Uno - 01.mp4"_s, "video");
        for (const auto* name : {"b", "c", "d", "e"})
            write(folder + u'/' + QString::fromLatin1(name) + u"/x.mp4"_s, "x");
        const auto summary = [&app, &folder] {
            app.view.searchIn(QUrl::fromLocalFile(folder));
            return QTest::qWaitFor(
                       [&app] { return app.view.activity() == BackupView::Activity::None; })
                       ? app.view.search().value(u"summary"_s).toString()
                       : QString();
        };
        using Closed = std::unique_ptr<animehub::testing::ClosedFolder>;
        const auto close = [&folder](const QString& name) {
            return std::make_unique<animehub::testing::ClosedFolder>(folder + name);
        };
        std::vector<Closed> closed;
        closed.push_back(close(u"/b"_s));
        if (!closed.front()->isClosed())
            QSKIP("the administrator can read every folder");
        QCOMPARE(summary(),
                 u"No se pudo leer la carpeta b. En el resto: 1 episodio encontrado · 1 no "
                 u"está · 3 vídeos no reconocidos"_s);
        closed.push_back(close(u"/c"_s));
        closed.push_back(close(u"/Uno"_s));
        QCOMPARE(summary(), u"No se pudieron leer 3 carpetas: Uno, b y c. En el resto: ningún "
                            u"episodio por enlazar · 2 no están · 2 vídeos no reconocidos"_s);
        closed.push_back(close(u"/d"_s));
        closed.push_back(close(u"/e"_s));
        QCOMPARE(summary(),
                 u"No se pudieron leer 5 carpetas: Uno, b, c y 2 más. En el resto: ningún "
                 u"episodio por enlazar · 2 no están"_s);
        closed.clear();
        closed.push_back(close({}));
        QCOMPARE(summary(), QString()); // and nothing else
        QCOMPARE(app.view.problem(),
                 u"No se pudo leer la carpeta. Comprueba que tienes permiso para abrirla."_s);
    }

    void saysWhatARestoreDid() {
        App app(data_);
        QSignalSpy messages(&app.view, &BackupView::message);
        backup::RestoreOutcome outcome;
        app.view.announce(outcome);
        QCOMPARE(messages.size(), 0);
        outcome.state = backup::RestoreOutcome::State::Restored;
        outcome.restored.works = 185;
        outcome.restored.episodesSeen = 2310;
        app.view.announce(outcome);
        QCOMPARE(messages.last().first().toString(),
                 u"Biblioteca restaurada: 185 animes · 2.310 episodios vistos"_s);
        QCOMPARE(messages.last().last().toBool(), false);
        outcome.damagedLibrary = u"x"_s;
        app.view.announce(outcome);
        QVERIFY(messages.last().first().toString().endsWith(
            u". La anterior estaba dañada y se guardó aparte"));
        outcome.state = backup::RestoreOutcome::State::Failed;
        outcome.error = {backup::BackupIssue::LibraryBusy, {}, {}};
        app.view.announce(outcome);
        QVERIFY(messages.last().first().toString().startsWith(
            u"No se pudo restaurar la copia y tu biblioteca sigue como estaba. Otra ventana"));
        QCOMPARE(messages.last().last().toBool(), true);
        QVERIFY(messages.last().first().toString().endsWith(u"vuelve a intentarlo."));
        outcome.again = true;
        app.view.announce(outcome);
        QVERIFY(messages.last().first().toString().endsWith(
            u" Se volverá a intentar la próxima vez que se abra AnimeHub."));
    }

    void saysWhatADamagedLibraryCanBeReplacedWith() {
        backup::Rescue rescue;
        rescue.manifest.works = 12;
        rescue.manifest.episodesSeen = 1;
        rescue.manifest.createdAt = QDateTime(QDate(2026, 3, 4), QTime(5, 6));
        using From = backup::Rescue::From;
        for (const auto from : {From::Copy, From::BeforeUpdate, From::Damaged}) {
            rescue.from = from;
            const auto text = BackupView::rescueText(rescue);
            QVERIFY(text.contains(u"12 animes · 1 episodio visto"));
            QVERIFY(text.endsWith(u" El archivo dañado se guarda aparte."));
            QCOMPARE(text.contains(BackupView::momentText(rescue.manifest)), from != From::Damaged);
        }
    }

    void saysWhereAPortableLibraryIs() {
        App normal(data_);
        QCOMPARE(normal.view.portableText(), QString());
        const App portable(data_, data_);
        QVERIFY(portable.view.portableText().contains(QDir::toNativeSeparators(data_)));
        QVERIFY(portable.view.portableText().contains(u"cuentas y contraseñas"));
        QVERIFY(portable.view.portableText().contains(u"los mismos vídeos"));
    }
};

QTEST_GUILESS_MAIN(BackupViewTest)

#include "backup_view_test.moc"
