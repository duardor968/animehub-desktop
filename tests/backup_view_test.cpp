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
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>

#include <algorithm>
#include <memory>
#include <vector>

using namespace animehub;
using namespace animehub::app;
using namespace Qt::StringLiterals;

// What Ajustes › Copia de seguridad says and lets the person do.
class BackupViewTest : public QObject {
    Q_OBJECT

    struct App {
        QNetworkAccessManager network;
        AppSettings settings;
        std::unique_ptr<storage::Database> database;
        library::LibraryRepository repository;
        api::ApiClient api;
        library::LibraryService library;
        backup::BackupService service;
        BackupView view;

        explicit App(const QString& data, const QString& portable = {},
                     const QUrl& url = QUrl(u"http://127.0.0.1:1/"_s))
            : settings(backup::settingsPath(data), data + u"/downloads"_s),
              database(std::move(*storage::Database::open(backup::libraryPath(data)))),
              repository(*database),
              api(network, {.baseUrl = url, .cacheDirectory = data + u"/cache"_s}),
              library(repository, api), service(data),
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
    };

    // An API with these anime, by slug, of three episodes each, one a page.
    struct Catalog {
        testing::HttpTestServer server;
        QHash<QString, QString> titles;
        QHash<QString, QString> sequels; // by the anime they follow
        QSet<QString> closed;            // their pages do not answer
        QSet<QString> broken;            // what is asked and gets an error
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
                    auto relation = anime[u"relations"_s].toArray().first().toObject();
                    QJsonArray relations;
                    if (const auto next = sequels.value(slug); !next.isEmpty()) {
                        relation[u"anime"_s] =
                            with(relation[u"anime"_s].toObject(), next, titles.value(next));
                        relations.append(relation);
                    }
                    anime[u"relations"_s] = relations;
                    body[u"data"_s] = anime;
                    return closed.contains(slug) ? reply({}, 503) : reply(body);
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
        QCOMPARE(damaged.value(u"content"_s).toString(), u"Se recupera lo que se pueda leer"_s);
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
        const auto works = [](App& app) {
            QStringList slugs;
            const auto entries = app.repository.entries();
            for (const auto& entry : *entries)
                slugs.append(entry.slug);
            slugs.sort();
            return slugs;
        };
        const auto import = [&folder, &works](App& app) {
            QSignalSpy linked(&app.view, &BackupView::linked);
            app.view.searchIn(QUrl::fromLocalFile(folder));
            QTRY_VERIFY(!app.view.search().isEmpty());
            app.view.linkFound(true);
            QTRY_COMPARE(linked.size(), 1);
            QTRY_VERIFY(!app.view.linkedText().isEmpty());
            QTRY_VERIFY(works(app).contains(u"uno-despues"_s));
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
            app.view.undoLink();
            QTRY_COMPARE(app.view.linkedText(), QString());
            QCOMPARE(works(app), QStringList{u"antes"_s});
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

            import(app);
            QVERIFY(app.library.setScore(u"uno"_s, 8));
            QVERIFY(app.library.markWatched(u"dos"_s, 3));
            app.view.undoLink();
            QTRY_COMPARE(app.view.linkedText(), QString());
            QCOMPARE(works(app), (QStringList{u"antes"_s, u"dos"_s, u"uno"_s, u"uno-despues"_s}));
            QVERIFY((*app.repository.episode(u"uno"_s, 1))->filePath.isEmpty());

            // Taken out and put back by hand since, it is theirs.
            import(app);
            QCOMPARE(app.view.linkedText(), u"4 episodios enlazados y 1 anime añadido"_s + from);
            QVERIFY(app.library.remove(u"tres"_s));
            app.add(u"tres"_s, u"Tres"_s, 0);
            app.view.undoLink();
            QTRY_COMPARE(app.view.linkedText(), QString());
            QVERIFY(works(app).contains(u"tres"_s));
        }
    }

    // What it took to the library, and no more: neither the seasons their franchise brings pass for
    // somebody else's, nor what the person adds meanwhile, or later, for one of them.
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
        const auto works = [](App& app) {
            QStringList slugs;
            const auto entries = app.repository.entries();
            for (const auto& entry : *entries)
                slugs.append(entry.slug);
            slugs.sort();
            return slugs;
        };
        const auto record = [&catalog](const QString& slug) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = catalog.titles.value(slug);
            return anime;
        };
        const auto import = [&folder](App& app) {
            QSignalSpy linked(&app.view, &BackupView::linked);
            if (app.view.search().isEmpty())
                app.view.searchIn(QUrl::fromLocalFile(folder));
            QTRY_VERIFY(!app.view.search().isEmpty());
            app.view.linkFound(false);
            QTRY_COMPARE(linked.size(), 1);
            QTRY_VERIFY(!app.view.linkedText().isEmpty());
        };
        const auto undo = [](App& app) {
            app.view.undoLink();
            QTRY_COMPARE(app.view.linkedText(), QString());
        };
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

        // Added by hand meanwhile: one of those found, before its turn, and one of none.
        write(video(u"Tres - 01"_s), "video");
        write(video(u"Zeta 2 - 01"_s), "video");
        const auto middle = connect(&app.view, &BackupView::activityChanged, &app.view, [&] {
            if (app.view.activityText().startsWith(u"Añadiendo animes… 1 de"_s)) {
                QVERIFY(app.library.add(record(u"zeta"_s)));
                QVERIFY(app.library.add(record(u"aparte"_s)));
                QVERIFY(app.library.add(record(u"tres"_s)));
            }
        });
        import(app);
        disconnect(middle);
        // «Zeta 2» came with «Zeta», which is not the linking's either.
        QCOMPARE(app.view.linkedText(), u"4 episodios enlazados y 2 animes añadidos"_s + from);
        QTRY_COMPARE(works(app), (QStringList{u"aparte"_s, u"dos"_s, u"tres"_s, u"tres-2"_s,
                                              u"uno-2"_s, u"uno-3"_s, u"zeta"_s, u"zeta-2"_s}));
        undo(app);
        QCOMPARE(works(app),
                 (QStringList{u"aparte"_s, u"tres"_s, u"tres-2"_s, u"zeta"_s, u"zeta-2"_s}));

        // By hand once linked, what one of them had brought: it stays, with those it brings.
        import(app);
        QCOMPARE(app.view.linkedText(), u"4 episodios enlazados y 2 animes añadidos"_s + from);
        QTRY_VERIFY(works(app).contains(u"uno-3"_s));
        QVERIFY(app.library.remove(u"uno-3"_s));
        QVERIFY(app.library.add(record(u"uno-3"_s)));
        undo(app);
        QCOMPARE(works(app), (QStringList{u"aparte"_s, u"tres"_s, u"tres-2"_s, u"uno-2"_s,
                                          u"uno-3"_s, u"zeta"_s, u"zeta-2"_s}));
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
