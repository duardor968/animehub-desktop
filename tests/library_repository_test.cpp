#include "api/api_json.h"
#include "http_test_server.h"
#include "library/library_repository.h"
#include "library/library_service.h"
#include "library_dump.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

using namespace animehub;
using namespace animehub::library;

namespace {

// The first schema as released, frozen here to check the migrations from it.
constexpr auto kVersionOne = R"sql(
CREATE TABLE anime (
    slug              TEXT PRIMARY KEY,
    title             TEXT NOT NULL,
    alternative_title TEXT NOT NULL DEFAULT '',
    synopsis          TEXT NOT NULL DEFAULT '',
    poster_url        TEXT NOT NULL DEFAULT '',
    backdrop_url      TEXT NOT NULL DEFAULT '',
    category          TEXT NOT NULL DEFAULT '',
    status            TEXT NOT NULL DEFAULT 'UNKNOWN',
    episode_count     INTEGER,
    genres            TEXT NOT NULL DEFAULT '',
    start_year        INTEGER,
    in_library        INTEGER NOT NULL DEFAULT 0,
    added_at          INTEGER,
    favorite          INTEGER NOT NULL DEFAULT 0,
    pending           INTEGER NOT NULL DEFAULT 0,
    notify            INTEGER NOT NULL DEFAULT 1,
    auto_download     INTEGER NOT NULL DEFAULT 0,
    last_activity_at  INTEGER,
    refreshed_at      INTEGER,
    episodes_synced_at INTEGER
) STRICT;

CREATE TABLE episode (
    slug         TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    number       REAL NOT NULL,
    title        TEXT NOT NULL DEFAULT '',
    image_url    TEXT NOT NULL DEFAULT '',
    published_at INTEGER,
    known_at     INTEGER NOT NULL,
    is_new       INTEGER NOT NULL DEFAULT 0,
    state        INTEGER NOT NULL DEFAULT 0,
    position_ms  INTEGER NOT NULL DEFAULT 0,
    duration_ms  INTEGER NOT NULL DEFAULT 0,
    state_at     INTEGER,
    file_path    TEXT,
    file_size    INTEGER,
    PRIMARY KEY (slug, number)
) STRICT;

CREATE TABLE download (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    slug         TEXT NOT NULL,
    number       REAL NOT NULL,
    anime_title  TEXT NOT NULL,
    audio        TEXT NOT NULL DEFAULT 'SUB',
    origin       TEXT NOT NULL DEFAULT 'manual',
    state        TEXT NOT NULL,
    provider     TEXT,
    source_id    TEXT,
    target_path  TEXT NOT NULL,
    bytes_done   INTEGER NOT NULL DEFAULT 0,
    bytes_total  INTEGER NOT NULL DEFAULT 0,
    error_code   TEXT,
    error_detail TEXT,
    attempts     INTEGER NOT NULL DEFAULT 0,
    retry_at     INTEGER,
    queue_order  INTEGER NOT NULL,
    created_at   INTEGER NOT NULL,
    updated_at   INTEGER NOT NULL,
    finished_at  INTEGER
) STRICT;

CREATE UNIQUE INDEX download_active_episode ON download(slug, number, audio)
    WHERE state NOT IN ('completed', 'cancelled');
CREATE UNIQUE INDEX download_active_target ON download(target_path COLLATE NOCASE)
    WHERE state NOT IN ('completed', 'cancelled');
CREATE INDEX episode_activity ON episode(slug, state, state_at);

INSERT INTO anime (slug, title, in_library, added_at, favorite, pending, notify)
    VALUES ('sousou-no-frieren', 'Sousou no Frieren', 1, 1000, 1, 1, 0);
INSERT INTO episode (slug, number, known_at, state, file_path, file_size)
    VALUES ('sousou-no-frieren', 1, 1000, 2, 'D:/Anime/Frieren - 01.mp4', 5000);
INSERT INTO download (slug, number, anime_title, state, target_path, queue_order, created_at,
                      updated_at)
    VALUES ('sousou-no-frieren', 2, 'Sousou no Frieren', 'paused', 'D:/Anime/Frieren - 02', 1,
            1000, 1000);
PRAGMA user_version = 1;
)sql";

AnimeRecord frieren() {
    AnimeRecord record;
    record.slug = QStringLiteral("sousou-no-frieren");
    record.title = QStringLiteral("Sousou no Frieren");
    record.alternativeTitle = QStringLiteral("Frieren: Beyond Journey's End");
    record.status = api::AnimeStatus::Finished;
    record.episodeCount = 4;
    record.genres = QStringLiteral("Aventura, Drama");
    return record;
}

template <class T> const char* why(const storage::Stored<T>& stored) {
    static QByteArray text;
    text = stored ? QByteArray() : stored.error().message.toUtf8();
    return text.constData();
}

QList<api::Episode> episodes(int count) {
    QList<api::Episode> list;
    for (int number = 1; number <= count; ++number) {
        list.append({.id = QString::number(number), .number = static_cast<double>(number)});
    }
    return list;
}

QByteArray fixture(const char* name) {
    QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/") + QLatin1StringView(name));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("missing fixture %s", name);
    }
    return file.readAll();
}

constexpr auto kOneEpisode =
    R"({"data":[{"id":"1","number":1,"title":null,"imageUrl":null,"publishedAt":null}],)"
    R"("meta":{"page":1,"perPage":50,"totalPages":1,"totalRecords":1,"firstNumber":1,)"
    R"("lastNumber":1}})";

api::Relation relationTo(const QString& slug, api::RelationKind kind = api::RelationKind::Sequel) {
    api::Relation relation;
    relation.kind = kind;
    relation.anime.slug = slug;
    relation.anime.title = slug;
    return relation;
}

// What the library's refresh of `slug` receives.
api::AnimeDetail detailOf(const QString& slug, const QList<api::Relation>& relations) {
    api::AnimeDetail detail;
    detail.slug = slug;
    detail.title = slug;
    detail.relations = relations;
    return detail;
}

QByteArray animeJsonWithRelations(const QString& slug, const QString& title,
                                  const QList<std::pair<QString, QString>>& outgoing,
                                  const QList<std::pair<QString, QString>>& incoming = {},
                                  const QString& status = QStringLiteral("FINISHED"),
                                  const QString& start_date = {}) {
    const auto makeRel = [](const QString& kind, const QString& target_slug) {
        return QJsonObject{
            {QStringLiteral("kind"), kind},
            {QStringLiteral("position"), 0},
            {QStringLiteral("anime"),
             QJsonObject{
                 {QStringLiteral("id"), target_slug},
                 {QStringLiteral("slug"), target_slug},
                 {QStringLiteral("title"), target_slug},
                 {QStringLiteral("synopsis"), QString()},
                 {QStringLiteral("posterUrl"), QJsonValue::Null},
                 {QStringLiteral("backdropUrl"), QJsonValue::Null},
                 {QStringLiteral("status"), QStringLiteral("FINISHED")},
                 {QStringLiteral("mature"), false},
             }},
        };
    };
    QJsonArray out_arr;
    for (const auto& [kind, target] : outgoing) {
        out_arr.append(makeRel(kind, target));
    }
    QJsonArray in_arr;
    for (const auto& [kind, target] : incoming) {
        in_arr.append(makeRel(kind, target));
    }
    QJsonObject data{
        {QStringLiteral("id"), slug},
        {QStringLiteral("slug"), slug},
        {QStringLiteral("title"), title},
        {QStringLiteral("synopsis"), QString()},
        {QStringLiteral("posterUrl"), QJsonValue::Null},
        {QStringLiteral("backdropUrl"), QJsonValue::Null},
        {QStringLiteral("status"), status},
        {QStringLiteral("mature"), false},
        {QStringLiteral("sourceUrl"), QStringLiteral("https://animeav1.com/media/") + slug},
        {QStringLiteral("genres"), QJsonArray{}},
        {QStringLiteral("relations"), out_arr},
        {QStringLiteral("incomingRelations"), in_arr},
    };
    if (!start_date.isEmpty()) {
        data.insert(QStringLiteral("startDate"), start_date);
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("data"), data}})
        .toJson(QJsonDocument::Compact);
}

// Two episodes as the API pages them, the second one new.
constexpr auto kTwoEpisodes =
    R"({"data":[{"id":"1","number":1,"title":null,"imageUrl":null,"publishedAt":null},)"
    R"({"id":"2","number":2,"title":null,"imageUrl":null,"publishedAt":null}],)"
    R"("meta":{"page":1,"perPage":50,"totalPages":1,"totalRecords":2,"firstNumber":1,)"
    R"("lastNumber":2}})";

// The schema-10 indexes, as sqlite_master names them.
const QStringList kNewIndexes{QStringLiteral("anime_library"), QStringLiteral("anime_poster"),
                              QStringLiteral("anime_backdrop"),
                              QStringLiteral("anime_relation_target"),
                              QStringLiteral("episode_image")};

// What schema 11 adds to tables that already existed.
const QStringList kNewColumns{
    QStringLiteral("anime.score"),      QStringLiteral("anime.note"),
    QStringLiteral("anime.audio"),      QStringLiteral("anime.watch_later"),
    QStringLiteral("anime.keep_ahead"), QStringLiteral("anime_relation.kind")};

// Undoes schemas 11 to 13, for a library as an earlier version left it.
void dropSinceSchemaEleven(storage::Database& database) {
    for (const auto* table : {"viewing", "up_next", "anilist_part", "anilist_match",
                              "anilist_pending", "anilist_account", "jd_pending_cancel"}) {
        QVERIFY(database.run(QStringLiteral("DROP TABLE %1").arg(QLatin1StringView(table))));
    }
    for (const auto& column : kNewColumns) {
        const auto parts = column.split(u'.');
        QVERIFY(
            database.run(QStringLiteral("ALTER TABLE %1 DROP COLUMN %2").arg(parts[0], parts[1])));
    }
}

QStringList indexesOf(const storage::Database& database) {
    QStringList names;
    if (auto query = database.run(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'index' ORDER BY name"))) {
        while (query->next()) {
            names.append(query->value(0).toString());
        }
    }
    return names;
}

QString queryPlan(const storage::Database& database, const QString& sql,
                  const QVariantList& bindings) {
    QStringList steps;
    if (auto query = database.run(QStringLiteral("EXPLAIN QUERY PLAN ") + sql, bindings)) {
        while (query->next()) {
            steps.append(query->value(3).toString());
        }
    }
    return steps.join(QStringLiteral(" | "));
}

// Every row of the tables a library keeps, as text: what a migration must leave as it was.
QStringList dump(const storage::Database& database) {
    QStringList rows;
    for (const auto* table : {"anime", "episode", "anime_relation", "franchise", "franchise_member",
                              "media_file", "episode_file", "download"}) {
        auto query = database.run(
            QStringLiteral("SELECT * FROM %1 ORDER BY 1, 2").arg(QLatin1StringView(table)));
        if (!query) {
            rows.append(
                QStringLiteral("%1: %2").arg(QLatin1StringView(table), query.error().message));
            continue;
        }
        while (query->next()) {
            QStringList values;
            for (int column = 0; column < query->record().count(); ++column) {
                if (kNewColumns.contains(QLatin1StringView(table) + u'.' +
                                         query->record().fieldName(column))) {
                    continue;
                }
                const auto value = query->value(column);
                values.append(value.isNull() ? QStringLiteral("NULL") : value.toString());
            }
            rows.append(QLatin1StringView(table) + u':' + values.join(u'|'));
        }
    }
    return rows;
}

} // namespace

class LibraryRepositoryTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<LibraryRepository> repository_;

    [[nodiscard]] int storedRelations() const {
        auto query = database_->run(QStringLiteral("SELECT COUNT(*) FROM anime_relation"));
        return query && query->next() ? query->value(0).toInt() : -1;
    }

    [[nodiscard]] bool inLibrary(const QString& slug) const {
        const auto record = repository_->anime(slug);
        return record && *record && (*record)->inLibrary;
    }

    // As the app puts them there.
    void join(const QString& slug) {
        auto record = frieren();
        record.slug = record.title = slug;
        QVERIFY(repository_->saveSnapshot(record));
        QVERIFY(repository_->setInLibrary(slug, true));
    }
    void group(qint64 franchise, const QString& slug) {
        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO franchise_member(franchise_id, slug) VALUES (?, ?)"),
            {franchise, slug}));
    }
    void relate(const QString& slug, const QString& next) {
        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO anime_relation(source_slug, target_slug) VALUES (?, ?)"),
            {slug, next}));
    }

private slots:
    void init() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().message));
        database_ = std::move(*opened);
        repository_ = std::make_unique<LibraryRepository>(*database_);
        const auto saved = repository_->saveSnapshot(frieren());
        QVERIFY2(saved, why(saved));
    }

    void cleanup() {
        repository_.reset();
        database_.reset();
    }

    void migratesToTheCurrentSchema() {
        QCOMPARE(database_->schemaVersion(), 13);
    }

    void migratesASchemaTwelveLibraryToSchemaThirteen() {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("schema12.sqlite3"));
        {
            auto old = storage::Database::create(path, 12);
            QVERIFY(old);
            QCOMPARE((*old)->schemaVersion(), 12);
            QVERIFY((*old)->run(
                QStringLiteral("INSERT INTO anime (slug, title, in_library) VALUES ('sg', "
                               "'Steins;Gate', 1)")));
            QVERIFY((*old)->run(QStringLiteral(
                "INSERT INTO download (slug, number, anime_title, state, target_path, "
                "queue_order, created_at, updated_at, engine, engine_job_id, engine_submission, "
                "engine_phase) VALUES ('sg', 22, 'Steins;Gate', 'failed', 'D:/Anime/SG - 22', 1, "
                "1000, 1000, 'jd_local', 77, 'sub-1', 'cancelling')")));
        }
        auto upgraded = storage::Database::open(path);
        QVERIFY2(upgraded, qPrintable(upgraded ? QString() : upgraded.error().message));
        QCOMPARE((*upgraded)->schemaVersion(), 13);
        QVERIFY(QFileInfo::exists(path + QStringLiteral(".schema-12.bak")));
        auto table = (*upgraded)->run(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' AND name = "
                           "'jd_pending_cancel'"));
        QVERIFY(table && table->next());
        auto kept = (*upgraded)->run(
            QStringLiteral("SELECT slug, number, engine_job_id FROM download WHERE slug = 'sg'"));
        QVERIFY(kept && kept->next());
        QCOMPARE(kept->value(1).toDouble(), 22.0);
        QCOMPARE(kept->value(2).toLongLong(), 77);
    }

    void fileReferenceLookupUsesTheReverseIndex() {
        const auto query =
            QStringLiteral("EXPLAIN QUERY PLAN DELETE FROM media_file WHERE path_key = ? AND NOT "
                           "EXISTS (SELECT 1 FROM episode_file WHERE file_id = media_file.id)");
        auto plan = database_->run(query, {QStringLiteral("c:/media/test.mkv")});
        QVERIFY(plan);
        QStringList steps;
        while (plan->next())
            steps.append(plan->value(3).toString());
        const auto text = steps.join(u'\n');
        QVERIFY2(text.contains(QStringLiteral(
                     "SEARCH episode_file USING COVERING INDEX episode_file_file_id")),
                 qPrintable(text));
        QVERIFY2(!text.contains(QStringLiteral("SCAN episode_file")), qPrintable(text));
    }

    void migratesAVersionOneLibrary_data() {
        QTest::addColumn<int>("version");
        QTest::newRow("version-one") << 1;
        QTest::newRow("version-three") << 3;
    }

    void migratesAVersionOneLibrary() {
        QFETCH(int, version);
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("library.sqlite3"));
        {
            auto raw = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("v1"));
            raw.setDatabaseName(path);
            QVERIFY(raw.open());
            {
                QSqlQuery query(raw);
                for (const auto& statement :
                     QString::fromUtf8(kVersionOne).split(u';', Qt::SkipEmptyParts)) {
                    if (!statement.trimmed().isEmpty()) {
                        QVERIFY2(query.exec(statement), qPrintable(query.lastError().text()));
                    }
                }
                if (version == 3) {
                    QVERIFY(query.exec(QStringLiteral("ALTER TABLE anime DROP COLUMN pending")));
                    QVERIFY(
                        query.exec(QStringLiteral("ALTER TABLE download ADD COLUMN paused_with_all "
                                                  "INTEGER NOT NULL DEFAULT 0")));
                    QVERIFY(query.exec(QStringLiteral("PRAGMA user_version = 3")));
                }
            }
            raw.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("v1"));

        auto opened = storage::Database::open(path);
        QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().message));
        const auto& database = **opened;
        QCOMPARE(database.schemaVersion(), 13);
        // The library as it was before the migration stays beside it.
        const auto copy = QStringLiteral("%1.schema-%2.bak").arg(path).arg(version);
        QVERIFY(QFileInfo::exists(copy));
        {
            auto saved =
                QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("copy"));
            saved.setDatabaseName(copy);
            QVERIFY(saved.open());
            QSqlQuery query(saved);
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version")) && query.next());
            QCOMPARE(query.value(0).toInt(), version);
            saved.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("copy"));
        auto columns = database.run(QStringLiteral("SELECT name FROM pragma_table_info('anime')"));
        QVERIFY(columns);
        QStringList names;
        while (columns->next()) {
            names.append(columns->value(0).toString());
        }
        QVERIFY(!names.contains(QStringLiteral("pending")));
        QVERIFY(names.contains(QStringLiteral("favorite")));

        // Everything else stays: flags, progress, files and the download queue, none of it
        // paused all together.
        const LibraryRepository repository(**opened);
        const auto entry = repository.entry(QStringLiteral("sousou-no-frieren"));
        QVERIFY(entry && *entry);
        QVERIFY((*entry)->inLibrary);
        QVERIFY((*entry)->favorite);
        QVERIFY(!(*entry)->notify);
        QCOMPARE((*entry)->watchedEpisodes, 1);
        QCOMPARE((*entry)->downloadedBytes, 5000);
        QCOMPARE(repository.episodeLocations(QStringLiteral("sousou-no-frieren"), 1)->size(), 1);
        auto queue =
            database.run(QStringLiteral("SELECT COUNT(*) FROM download WHERE paused_with_all = 0"));
        QVERIFY(queue && queue->next());
        QCOMPARE(queue->value(0).toInt(), 1);
    }

    void refusesALibraryFromANewerVersion() {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("library.sqlite3"));
        {
            auto opened = storage::Database::open(path);
            QVERIFY(opened);
            QVERIFY((*opened)->run(QStringLiteral("PRAGMA user_version = 99")));
        }
        auto reopened = storage::Database::open(path);
        QVERIFY(!reopened);
        QVERIFY(reopened.error().message.contains(u"newer"));
    }

    void keepsUserFlagsAndRicherMetadataOnRefresh() {
        QVERIFY(repository_->setInLibrary(QStringLiteral("sousou-no-frieren"), true));
        QVERIFY(repository_->setFlag(QStringLiteral("sousou-no-frieren"), Flag::Favorite, true));

        AnimeRecord summary; // what a catalog card carries: no genres, no alternative title
        summary.slug = QStringLiteral("sousou-no-frieren");
        summary.title = QStringLiteral("Sousou no Frieren (renamed)");
        summary.status = api::AnimeStatus::Finished;
        QVERIFY(repository_->saveSnapshot(summary));

        const auto stored = repository_->anime(QStringLiteral("sousou-no-frieren"));
        QVERIFY(stored && *stored);
        QCOMPARE((*stored)->title, QStringLiteral("Sousou no Frieren (renamed)"));
        QCOMPARE((*stored)->genres, QStringLiteral("Aventura, Drama"));
        QCOMPARE((*stored)->alternativeTitle, QStringLiteral("Frieren: Beyond Journey's End"));
        QCOMPARE((*stored)->episodeCount, 4);
        QVERIFY((*stored)->inLibrary);
        QVERIFY((*stored)->favorite);
        QVERIFY((*stored)->addedAt.isValid());
    }

    void removingFromTheLibraryDisablesAutomaticDownloads() {
        const auto slug = QStringLiteral("sousou-no-frieren");
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->setFlag(slug, Flag::AutoDownload, true));
        QVERIFY(repository_->setInLibrary(slug, false));
        const auto stored = repository_->anime(slug);
        QVERIFY(!(*stored)->inLibrary);
        QVERIFY(!(*stored)->autoDownload);
        QVERIFY(!repository_->setInLibrary(QStringLiteral("unknown"), true));
    }

    void reportsAndFlagsNewEpisodes() {
        const auto slug = QStringLiteral("sousou-no-frieren");
        auto first = repository_->syncEpisodes(slug, episodes(2), false);
        QVERIFY(first);
        QCOMPARE(first->size(), 2);

        auto second = repository_->syncEpisodes(slug, episodes(4), true);
        QVERIFY(second);
        QCOMPARE(*second, (QList<double>{3, 4}));

        auto stored = repository_->episodes(slug);
        QCOMPARE(stored->size(), 4);
        QVERIFY(!stored->at(0).isNew);
        QVERIFY(stored->at(3).isNew);

        QVERIFY(repository_->clearNew(slug));
        stored = repository_->episodes(slug);
        QVERIFY(std::ranges::none_of(*stored, &EpisodeRecord::isNew));
    }

    void resumesTheEpisodeInProgressElseTheNextUnwatched() {
        const auto slug = QStringLiteral("sousou-no-frieren");
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->syncEpisodes(slug, episodes(4), false));

        auto entry = repository_->entry(slug);
        QCOMPARE((*entry)->resumeNumber, 1.0);

        QVERIFY(repository_->setWatchedThrough(slug, 2));
        entry = repository_->entry(slug);
        QCOMPARE((*entry)->watchedEpisodes, 2);
        QCOMPARE((*entry)->resumeNumber, 3.0);

        QVERIFY(repository_->setWatchState(slug, 4, WatchState::Watching, 61'000, 1'440'000));
        QVERIFY(repository_->setWatchState(slug, 3, WatchState::Watching, 5'000, 1'440'000));
        entry = repository_->entry(slug);
        QCOMPARE((*entry)->resumeNumber, 3.0);
        QCOMPARE((*entry)->resumePositionMs, 5'000);
        const auto fourth = repository_->episode(slug, 4);
        QCOMPARE((*fourth)->state, WatchState::Unwatched); // one episode in progress at a time
        QCOMPARE((*fourth)->positionMs, 61'000);           // the one left keeps its minute
        // It goes on there when its turn comes, in the list and on its own; a mark clears it.
        QVERIFY(repository_->setWatchState(slug, 3, WatchState::Watched));
        entry = repository_->entry(slug);
        QCOMPARE((*entry)->resumeNumber, 4.0);
        QCOMPARE((*entry)->resumePositionMs, 61'000);
        QCOMPARE((*entry)->resumeDurationMs, 1'440'000);
        const auto listed = repository_->entries();
        const auto same = std::ranges::find(*listed, slug, &LibraryEntry::slug);
        QVERIFY(same != listed->cend());
        QCOMPARE(same->resumeNumber, 4.0);
        QCOMPARE(same->resumePositionMs, 61'000);
        QCOMPARE(same->resumeDurationMs, 1'440'000);
        QVERIFY(repository_->setWatchState(slug, 4, WatchState::Unwatched));
        QCOMPARE((*repository_->episode(slug, 4))->positionMs, 0);
        QCOMPARE((*repository_->entry(slug))->resumePositionMs, 0);
        QVERIFY(repository_->setWatchState(slug, 4, WatchState::Unwatched, 61'000)); // an undo
        QCOMPARE((*repository_->episode(slug, 4))->positionMs, 61'000);
        QVERIFY((*entry)->lastActivityAt.isValid());

        QVERIFY(repository_->setWatchedThrough(slug, 4));
        entry = repository_->entry(slug);
        QVERIFY(!(*entry)->resumeNumber);
        QVERIFY((*entry)->finished());

        QVERIFY(repository_->setAllUnwatched(slug));
        entry = repository_->entry(slug);
        QCOMPARE((*entry)->watchedEpisodes, 0);
        QVERIFY(!(*entry)->finished());
    }

    // Two minutes of an episode, or a twentieth of a short one.
    void whatCountsAsStarted() {
        QVERIFY(!library::countsAsStarted(15'400, 1'440'000));
        QVERIFY(!library::countsAsStarted(71'999, 1'440'000));
        QVERIFY(library::countsAsStarted(72'000, 1'440'000)); // 5 %
        QVERIFY(!library::countsAsStarted(119'999, 7'200'000));
        QVERIFY(library::countsAsStarted(120'000, 7'200'000));
        QVERIFY(library::countsAsStarted(9'000, 180'000)); // a short
        QVERIFY(!library::countsAsStarted(119'999, 0));    // its length unknown
        QVERIFY(library::countsAsStarted(120'000, 0));
    }

    // The ones left "in progress" by opening them, corrected once; then what is stored is what
    // the user or the player said.
    void falseStartsAreForgottenOnce() {
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        QList<api::Episode> list;
        for (const int number : {1, 2, 3}) {
            list.append({.id = QString::number(number), .number = double(number)});
        }
        QVERIFY(repository_->syncEpisodes(slug, list, false));
        auto other = frieren();
        other.slug = QStringLiteral("other");
        QVERIFY(repository_->saveSnapshot(other));
        QVERIFY(repository_->syncEpisodes(other.slug, list, false));
        auto real = frieren();
        real.slug = QStringLiteral("real");
        QVERIFY(repository_->saveSnapshot(real));
        QVERIFY(repository_->syncEpisodes(real.slug, list, false));
        QVERIFY(repository_->setWatchState(slug, 1, WatchState::Watched));
        QVERIFY(
            database_->run(QStringLiteral("UPDATE episode SET state_at = 1000 WHERE state = 2")));
        QVERIFY(repository_->setWatchState(slug, 2, WatchState::Watching, 15'400, 1'440'000));
        QVERIFY(repository_->setWatchState(other.slug, 1, WatchState::Watching, 1'200, 1'440'000));
        QVERIFY(repository_->setWatchState(real.slug, 1, WatchState::Watching, 140'000, 1'440'000));

        const auto forgotten = repository_->forgetFalseStartsOnce();
        QVERIFY(forgotten);
        QCOMPARE(*forgotten, 2);
        const auto episode = **repository_->episode(slug, 2);
        QCOMPARE(episode.state, WatchState::Unwatched);
        QCOMPARE(episode.positionMs, 0);
        QVERIFY(!episode.stateAt.isValid());
        // Its last activity is the episode really seen; without one, none.
        QCOMPARE((*repository_->anime(slug))->lastActivityAt.toMSecsSinceEpoch(), 1000);
        QVERIFY(!(*repository_->anime(other.slug))->lastActivityAt.isValid());
        QCOMPARE((*repository_->episode(real.slug, 1))->state, WatchState::Watching);
        QVERIFY((*repository_->anime(real.slug))->lastActivityAt.isValid());

        QVERIFY(repository_->setWatchState(slug, 2, WatchState::Watching, 15'400, 1'440'000));
        QCOMPARE(repository_->forgetFalseStartsOnce().value(), 0);
        QCOMPARE((*repository_->episode(slug, 2))->state, WatchState::Watching);
    }

    void keepsFractionalEpisodes() {
        const auto slug = QStringLiteral("sousou-no-frieren");
        QVERIFY(repository_->syncEpisodes(slug,
                                          {{.id = QStringLiteral("a"), .number = 12},
                                           {.id = QStringLiteral("b"), .number = 12.5}},
                                          false));
        QVERIFY(repository_->setWatchState(slug, 12.5, WatchState::Watched));
        QCOMPARE((*repository_->episode(slug, 12.5))->state, WatchState::Watched);
        QCOMPARE((*repository_->episode(slug, 12))->state, WatchState::Unwatched);
        QCOMPARE(formatEpisodeNumber(12.5), QStringLiteral("12.5"));
        QCOMPARE(formatEpisodeNumber(1180), QStringLiteral("1180"));
    }

    void tracksDownloadedFiles() {
        const auto slug = QStringLiteral("sousou-no-frieren");
        QVERIFY(repository_->setInLibrary(slug, true));
        // Absolute on every system; the files need not exist.
        const auto folder = QDir::rootPath() + QStringLiteral("Anime/");
        QVERIFY(repository_->setEpisodeFile(slug, 2, folder + QStringLiteral("Frieren - 02.mp4"),
                                            1234));
        QVERIFY(repository_->setEpisodeFile(slug, 3, folder + QStringLiteral("Frieren - 03.mp4"),
                                            1000));
        QCOMPARE((*repository_->entry(slug))->downloadedEpisodes, 2);
        QCOMPARE((*repository_->entry(slug))->downloadedBytes, 2234);
        const auto files = repository_->episodeFiles();
        QCOMPARE(files->size(), 2);
        QVERIFY(repository_->clearEpisodeFile(slug, 2));
        QCOMPARE((*repository_->entry(slug))->downloadedEpisodes, 1);
        QCOMPARE((*repository_->entry(slug))->downloadedBytes, 1000);
    }

    void movesFilesToTheRecycleBin() {
        const auto slug = QStringLiteral("sousou-no-frieren");
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->syncEpisodes(slug, episodes(4), false));
        QTemporaryDir dir;
        QStringList paths;
        for (int number = 1; number <= 4; ++number) {
            paths.append(dir.filePath(QStringLiteral("Frieren - %1.mp4").arg(number)));
            QFile file(paths.last());
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray(number * 100, 'x'));
            file.close();
            QVERIFY(repository_->setEpisodeFile(slug, number, paths.last(), number * 100));
        }
        QVERIFY(repository_->setWatchedThrough(slug, 2));

        // The real Recycle Bin stays out of the tests: a folder stands in for it, and episode 3
        // is in use.
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:9/"))});
        QTemporaryDir bin;
        QStringList moved;
        LibraryService service(
            *repository_, api, nullptr,
            [&](const QString& path,
                qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                if (path == paths[2]) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                moved.append(path);
                const auto trash_path = bin.filePath(QFileInfo(path).fileName());
                if (!QFile::rename(path, trash_path)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return trash_path;
            },
            [](const QString& trash_path, const QString& path) {
                return QFile::rename(trash_path, path);
            });
        QSignalSpy changed(&service, &LibraryService::animeChanged);

        const auto watched = service.trashWatched(slug);
        QVERIFY2(watched, why(watched));
        QCOMPARE(watched->count, 2);
        QCOMPARE(watched->bytes, 300);
        QCOMPARE(watched->failed, 0);
        QCOMPARE(moved, (QStringList{paths[0], paths[1]}));
        QVERIFY((*repository_->episode(slug, 1))->filePath.isEmpty());
        QVERIFY((*repository_->episode(slug, 2))->filePath.isEmpty());
        QCOMPARE((*repository_->entry(slug))->downloadedBytes, 700);
        QCOMPARE(changed.size(), 1);

        // Undone: the files and their episodes are back; one already gone from the bin stays out.
        const auto restored = service.restore(slug, watched->files);
        QVERIFY2(restored, why(restored));
        QCOMPARE(*restored, 2);
        QVERIFY(QFile::exists(paths[0]));
        QCOMPARE((*repository_->episode(slug, 1))->filePath, paths[0]);
        QCOMPARE((*repository_->entry(slug))->downloadedBytes, 1000);
        QCOMPARE(changed.size(), 2);
        const auto again_trashed = service.trashFiles(slug, {1});
        QVERIFY(QFile::remove(again_trashed->files.first().trashPath));
        QCOMPARE(*service.restore(slug, again_trashed->files), 0);
        QVERIFY((*repository_->episode(slug, 1))->filePath.isEmpty());
        moved.clear();
        QCOMPARE(service.trashWatched(slug)->count, 1);
        QCOMPARE(moved, QStringList{paths[1]});
        changed.clear();

        // Episode 4 was deleted outside AnimeHub: it only loses its path.
        QVERIFY(QFile::remove(paths[3]));
        const auto chosen = service.trashFiles(slug, {3, 4, 9});
        QVERIFY2(chosen, why(chosen));
        QCOMPARE(chosen->count, 0);
        QCOMPARE(chosen->bytes, 0);
        QCOMPARE(chosen->failed, 1);
        QCOMPARE((*repository_->episode(slug, 3))->filePath, paths[2]);
        QVERIFY((*repository_->episode(slug, 4))->filePath.isEmpty());
        QCOMPARE(moved.size(), 1);

        // Nothing left to move: nothing changes.
        const auto again = service.trashWatched(slug);
        QCOMPARE(again->count, 0);
        QCOMPARE(changed.size(), 1);
    }

    void archivesKeepFollowingAndRemovalLeavesPhysicalFiles() {
        const auto slug = frieren().slug;
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("episode.mkv"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("media");
        file.close();
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->setEpisodeFile(slug, 1, path, 5));
        QVERIFY(repository_->setWatchState(slug, 1, WatchState::Watched));
        QVERIFY(repository_->setArchived(slug, true));
        QCOMPARE(repository_->entries()->size(), 0);
        QCOMPARE(repository_->entries(true)->size(), 1);
        QCOMPARE(repository_->followedEntries()->size(), 1);
        QVERIFY((*repository_->anime(slug))->notify);
        QVERIFY(repository_->removePersonalRecord(slug));
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(repository_->followedEntries()->size(), 0);
        const auto record = repository_->episode(slug, 1);
        QCOMPARE((*record)->state, WatchState::Unwatched);
        QVERIFY(!(*record)->stateAt.isValid());
        QVERIFY((*record)->filePath.isEmpty());
        QVERIFY(repository_->episodeFiles()->isEmpty());
        auto files = database_->run(QStringLiteral("SELECT COUNT(*) FROM media_file"));
        QVERIFY(files && files->next());
        QCOMPARE(files->value(0).toInt(), 0);
    }

    void keepsTheScoreAndTheNoteThroughARefresh() {
        auto record = frieren();
        const auto slug = record.slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        const auto digest = [&] { return repository_->contentStamp(slug)->digest; };
        const auto before = digest();
        QVERIFY(repository_->setScore(slug, 10));
        const auto scored = digest();
        QVERIFY(scored != before); // the list and the page notice
        QVERIFY(repository_->setNote(slug, QStringLiteral("Con «comillas» y 'comillas'")));
        QVERIFY(digest() != scored);
        for (const int wrong : {-1, 0, 11}) {
            QVERIFY(!repository_->setScore(slug, wrong));
        }
        QVERIFY(!repository_->setScore(QStringLiteral("nobody"), 5));
        QVERIFY(!repository_->setNote(QStringLiteral("nobody"), QStringLiteral("x")));
        record.title = QStringLiteral("Frieren");
        QVERIFY(repository_->saveSnapshot(record)); // what a refresh writes
        auto saved = repository_->anime(slug);
        QVERIFY(saved && *saved);
        QCOMPARE((*saved)->score, std::optional(10));
        QCOMPARE((*saved)->note, QStringLiteral("Con «comillas» y 'comillas'"));
        QVERIFY(repository_->setScore(slug, std::nullopt));
        QVERIFY(repository_->setNote(slug, {}));
        saved = repository_->anime(slug);
        QVERIFY(!(*saved)->score);
        QCOMPARE((*saved)->note, QString());
    }

    // What leaves the library takes its history with it, the removed lines an undo could bring
    // back included.
    void removingAWorkTakesItsHistory() {
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->markEpisodes(slug, {1, 2}, true));
        QVERIFY(repository_->recordPlayback({.slug = slug, .number = 3, .positionMs = 0}));
        int removal = 0;
        repository_->history().clear(
            this, [&](const storage::Stored<int>& cleared) { removal = cleared.value_or(0); });
        QVERIFY(removal > 0);
        QVERIFY(repository_->markEpisodes(slug, {4}, true));
        QVERIFY(repository_->removePersonalRecord(slug));
        bool undone = false;
        repository_->history().undo(
            removal, this, [&](const storage::Stored<void>& result) { undone = bool(result); });
        QVERIFY(undone);
        auto left = database_->run(QStringLiteral("SELECT COUNT(*) FROM viewing"));
        QVERIFY(left && left->next());
        QCOMPARE(left->value(0).toInt(), 0);
    }

    void removedRecordStartsOverWhenAddedAgain() {
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->setFlag(slug, Flag::Favorite, true));
        QVERIFY(repository_->setFlag(slug, Flag::Notify, false));
        QVERIFY(repository_->setFlag(slug, Flag::AutoDownload, true));
        QVERIFY(repository_->setWatchState(slug, 1, WatchState::Watched));
        QVERIFY(repository_->setArchived(slug, true));
        for (const auto* sql :
             {"UPDATE anime SET score = 9, note = 'x', audio = 'DUB', watch_later = 1, keep_ahead "
              "= 3 WHERE slug = ?",
              "INSERT INTO viewing (slug, number, source, started_at, ended_at) VALUES (?, 1, "
              "'player', 1, 2)",
              "INSERT INTO up_next (slug, number, added_at) VALUES (?, 2, 1)"}) {
            QVERIFY(database_->run(QString::fromLatin1(sql), {slug}));
        }
        QVERIFY(repository_->removePersonalRecord(slug));
        auto left = database_->run(
            QStringLiteral("SELECT (SELECT COUNT(*) FROM viewing) + (SELECT COUNT(*) FROM up_next) "
                           "+ (SELECT COUNT(*) FROM anime WHERE score IS NOT NULL OR note <> '' OR "
                           "audio IS NOT NULL OR watch_later <> 0 OR keep_ahead <> 0)"));
        QVERIFY(left && left->next());
        QCOMPARE(left->value(0).toInt(), 0);

        // Added again, it is a new entry: notices on by default, nothing else kept.
        QVERIFY(repository_->setInLibrary(slug, true));
        const auto entry = repository_->entry(slug);
        QVERIFY(entry && *entry);
        QVERIFY((*entry)->inLibrary);
        QVERIFY((*entry)->notify);
        QVERIFY(!(*entry)->favorite);
        QVERIFY(!(*entry)->autoDownload);
        QVERIFY(!(*entry)->archived);
        QCOMPARE((*entry)->watchedEpisodes, 0);
        QCOMPARE(repository_->followedEntries()->size(), 1);
    }

    void importsMultipleCopiesWithoutInventingWatchDates() {
        const auto slug = frieren().slug;
        QTemporaryDir dir;
        const auto first = dir.filePath(QStringLiteral("episode.mkv"));
        const auto second = dir.filePath(QStringLiteral("copy.mkv"));
        QVERIFY(repository_->importEpisodeFile(slug, 1, first, 100, true));
        QVERIFY(repository_->importEpisodeFile(slug, 1, first.toUpper(), 100, false));
        QVERIFY(repository_->importEpisodeFile(slug, 1, second, 100, false));
        QCOMPARE(repository_->episodeLocations(slug, 1)->size(), 2);
        auto episode = repository_->episode(slug, 1);
        QCOMPARE((*episode)->state, WatchState::Watched);
        QVERIFY(!(*episode)->stateAt.isValid());
        QVERIFY(repository_->removeEpisodeFile(slug, 1, first));
        QCOMPARE(repository_->episodeLocations(slug, 1)->size(), 1);
        QCOMPARE((*repository_->episode(slug, 1))->state, WatchState::Watched);
        QCOMPARE((*repository_->episode(slug, 1))->filePath, second);
        QVERIFY(repository_->clearEpisodeFile(slug, 1));
        QCOMPARE((*repository_->episode(slug, 1))->state, WatchState::Watched);
        auto remaining_files = database_->run(QStringLiteral("SELECT COUNT(*) FROM media_file"));
        QVERIFY(remaining_files && remaining_files->next());
        QCOMPARE(remaining_files->value(0).toInt(), 0);
        remaining_files->finish();
        QVERIFY(repository_->setWatchState(slug, 2, WatchState::Watching, 4000, 8000));
        QVERIFY(repository_->importEpisodeFile(slug, 2, first, 100, false));
        QCOMPARE((*repository_->episode(slug, 2))->positionMs, 4000);
    }

    void explicitEditionCanMapOneFileToSeveralEpisodes() {
        const auto slug = frieren().slug;
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("double.mkv"));
        QVERIFY(repository_->setEpisodeFile(slug, 1, path, 500));
        QVERIFY(repository_->setEpisodeFile(slug, 2, path, 500));
        QVERIFY(repository_->removeEpisodeFile(slug, 1, path));
        QCOMPARE(repository_->episodeLocations(slug, 2)->size(), 1);
        QCOMPARE(repository_->episodeFiles()->size(), 1);
        QVERIFY(repository_->removeEpisodeFile(slug, 2, path));
        auto remaining_files = database_->run(QStringLiteral("SELECT COUNT(*) FROM media_file"));
        QVERIFY(remaining_files && remaining_files->next());
        QCOMPARE(remaining_files->value(0).toInt(), 0);
    }

    void selectsExistingCopyAndRestoresSharedEditionMappings() {
        const auto slug = frieren().slug;
        QTemporaryDir dir;
        const auto missing = dir.filePath(QStringLiteral("missing.mkv"));
        const auto path = dir.filePath(QStringLiteral("double.mkv"));
        const auto bin = dir.filePath(QStringLiteral("trashed.mkv"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("media");
        file.close();
        QVERIFY(repository_->setEpisodeFile(slug, 1, missing, 5));
        QVERIFY(repository_->setEpisodeFile(slug, 1, path, 5));
        QVERIFY(repository_->setEpisodeFile(slug, 2, path, 5));
        // Reading asks no disk: until somebody looked, it is the first one.
        QCOMPARE((*repository_->episode(slug, 1))->filePath, missing);
        QVERIFY(repository_->setAbsent({{missing, FileState::Deleted}}));
        QCOMPARE((*repository_->episode(slug, 1))->filePath, path);
        QCOMPARE(repository_->episodes(slug)->first().filePath, path);
        QCOMPARE(repository_->episodeStates({slug})->value(slug).first().filePath, path);
        QCOMPARE(repository_->episodeStates({slug})->value(slug).first().filePaths,
                 (QStringList{missing, path}));
        QCOMPARE(repository_->filesOf(slug)->size(), 2);
        QCOMPARE((*repository_->entry(slug))->downloadedBytes, 10);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:9/"))});
        LibraryService service(
            *repository_, api, nullptr,
            [&](const QString& original,
                qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                if (!QFile::rename(original, bin)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return bin;
            },
            [](const QString& original, const QString& destination) {
                return QFile::rename(original, destination);
            });
        QVERIFY(repository_->setWatchState(slug, 1, WatchState::Watched));
        const auto watched_only = service.trashWatched(slug);
        QVERIFY(watched_only);
        QCOMPARE(watched_only->count, 0);
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(repository_->episodeFileMappings(path)->size(), 2);
        const auto partial = service.trashFiles(slug, {1});
        QVERIFY(!partial);
        QVERIFY(partial.error().message.contains(QStringLiteral("fuera de la selección")));
        service.verifyFiles();
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(repository_->episodeFileMappings(path)->size(), 2);
        const auto trashed = service.trashFiles(slug, {1, 2});
        QVERIFY(trashed);
        QCOMPARE(trashed->count, 1);
        QCOMPARE(trashed->files.size(), 2);
        service.verifyFiles();
        QCOMPARE(*service.restore(slug, trashed->files), 1);
        QCOMPARE(repository_->episodeLocations(slug, 1)->size(), 1);
        QCOMPARE(repository_->episodeLocations(slug, 2)->size(), 1);
        QCOMPARE((*repository_->entry(slug))->downloadedBytes, 5);
        QCOMPARE((*repository_->episode(slug, 1))->state, WatchState::Watched);
        QCOMPARE((*repository_->episode(slug, 2))->state, WatchState::Unwatched);

        QVERIFY(repository_->setWatchState(slug, 2, WatchState::Watched));
        const auto all_watched = service.trashWatched(slug);
        QVERIFY(all_watched);
        QCOMPARE(all_watched->count, 1);
        QCOMPARE(all_watched->files.size(), 2);
        service.verifyFiles();
        QCOMPARE(*service.restore(slug, all_watched->files), 1);
        QCOMPARE(repository_->episodeFileMappings(path)->size(), 2);

        auto other = frieren();
        other.slug = QStringLiteral("another-edition");
        QVERIFY(repository_->saveSnapshot(other));
        QVERIFY(repository_->setEpisodeFile(other.slug, 1, path, 5));
        const auto cross_work = service.trashFiles(slug, {1, 2});
        QVERIFY(!cross_work);
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(repository_->episodeFileMappings(path)->size(), 3);
    }

    void manualFranchiseMembershipSurvivesRefresh() {
        // Frieren is the sequel of a followed anime in First.
        const auto slug = frieren().slug;
        auto anchor = frieren();
        anchor.slug = QStringLiteral("anchor");
        QVERIFY(repository_->saveSnapshot(anchor));
        QVERIFY(repository_->setInLibrary(anchor.slug, true));
        const auto first = repository_->createFranchise(QStringLiteral("First"), anchor.slug);
        const auto second = repository_->createFranchise(QStringLiteral("Second"));
        QVERIFY(first && second);
        const auto detail = detailOf(anchor.slug, {relationTo(slug)});
        QCOMPARE(repository_->discoverFranchiseRelations(detail)->added, QStringList{slug});
        QVERIFY(repository_->setFranchiseMember(*first, slug, false));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QCOMPARE(repository_->franchises()->first().members, QStringList{anchor.slug});
        QVERIFY(repository_->setFranchiseMember(*second, slug, true));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QVERIFY(repository_->saveSnapshot(frieren()));
        const auto groups = repository_->franchises();
        QCOMPARE(groups->at(0).id, *first);
        QCOMPARE(groups->at(0).members, QStringList{anchor.slug});
        QCOMPARE(groups->at(1).members, QStringList{slug});
        QVERIFY(repository_->setFranchiseMember(*first, slug, true));
        QCOMPARE(repository_->franchises()->at(0).members, (QStringList{anchor.slug, slug}));
        QVERIFY(repository_->franchises()->at(1).members.isEmpty());
    }
    void discoversIncomingAndOutgoingRelationsForArchivedFinishedGroups_data() {
        QTest::addColumn<bool>("incoming");
        QTest::newRow("old-outgoing-to-new") << false;
        QTest::newRow("old-incoming-from-new") << true;
    }

    void discoversIncomingAndOutgoingRelationsForArchivedFinishedGroups() {
        QFETCH(bool, incoming);
        const auto old = frieren().slug;
        QVERIFY(repository_->setInLibrary(old, true));
        QVERIFY(repository_->setArchived(old, true));
        const auto group = repository_->createFranchise(QStringLiteral("My group"));
        QVERIFY(group);
        QVERIFY(repository_->setFranchiseMember(*group, old, true));
        api::AnimeDetail detail;
        detail.slug = old;
        detail.title = frieren().title;
        detail.status = api::AnimeStatus::Finished;
        api::Relation relation;
        relation.kind = incoming ? api::RelationKind::Prequel : api::RelationKind::Sequel;
        relation.anime.slug = QStringLiteral("new-season");
        relation.anime.title = QStringLiteral("New season");
        relation.anime.status = api::AnimeStatus::Upcoming;
        if (incoming)
            detail.incomingRelations.append(relation);
        else
            detail.relations.append(relation);
        const auto discovered = repository_->discoverFranchiseRelations(detail);
        QVERIFY(discovered);
        QCOMPARE(discovered->added, QStringList{relation.anime.slug});
        const auto added = repository_->anime(relation.anime.slug);
        QVERIFY(added && *added);
        QVERIFY((*added)->inLibrary);
        QVERIFY((*added)->archived);
        QVERIFY((*added)->notify);
        QVERIFY(!(*added)->autoDownload);
        QVERIFY(repository_->episodes(relation.anime.slug)->isEmpty());
        QCOMPARE(repository_->franchises()->first().title, QStringLiteral("My group"));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QVERIFY(repository_->removePersonalRecord(relation.anime.slug));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QVERIFY(!(*repository_->anime(relation.anime.slug))->inLibrary);
        QVERIFY(repository_->setInLibrary(relation.anime.slug, true));
        QVERIFY((*repository_->anime(relation.anime.slug))->notify);
        QCOMPARE(repository_->discoverFranchiseRelations(detail)->added.size(), 1);
    }

    void newSeasonJoinsWithoutUndoingManualExclusion() {
        const auto old = frieren().slug;
        const auto season = QStringLiteral("new-season");
        QVERIFY(repository_->setInLibrary(old, true));
        const auto group = repository_->createFranchise(QStringLiteral("Personal"), old);
        QVERIFY(group);
        const auto detail = detailOf(old, {relationTo(season)});
        QCOMPARE(repository_->discoverFranchiseRelations(detail)->added, QStringList{season});
        QVERIFY(inLibrary(season));
        QVERIFY(repository_->setFranchiseMember(*group, season, false));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QCOMPARE(repository_->franchises()->first().members, QStringList{old});
    }

    void ambiguousOrMissingRelationsDoNotCreateMembership() {
        // A followed anime of its own, related to two personal franchises.
        auto other = frieren();
        other.slug = QStringLiteral("another-show");
        QVERIFY(repository_->saveSnapshot(other));
        auto crossover = frieren();
        crossover.slug = QStringLiteral("crossover");
        QVERIFY(repository_->saveSnapshot(crossover));
        const auto first = repository_->createFranchise(QStringLiteral("First"));
        const auto second = repository_->createFranchise(QStringLiteral("Second"));
        QVERIFY(first && second);
        QVERIFY(repository_->setInLibrary(frieren().slug, true));
        QVERIFY(repository_->setInLibrary(other.slug, true));
        QVERIFY(repository_->setInLibrary(crossover.slug, true));
        QVERIFY(repository_->setFranchiseMember(*first, frieren().slug, true));
        QVERIFY(repository_->setFranchiseMember(*second, other.slug, true));
        auto detail = detailOf(crossover.slug, {});
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        detail.relations = {relationTo(frieren().slug, api::RelationKind::Prequel),
                            relationTo(other.slug, api::RelationKind::SideStory)};
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        // Each link keeps what it is.
        auto kinds = database_->run(QStringLiteral(
            "SELECT group_concat(target_slug || ' ' || kind, ', ') FROM (SELECT * FROM "
            "anime_relation WHERE source_slug = 'crossover' ORDER BY target_slug)"));
        QVERIFY(kinds && kinds->next());
        QCOMPARE(kinds->value(0).toString(),
                 QStringLiteral("another-show SIDE_STORY, %1 PREQUEL").arg(frieren().slug));
        QCOMPARE(repository_->franchises()->size(), 2);
        QCOMPARE(repository_->franchises()->at(0).members, QStringList{frieren().slug});
        QCOMPARE(repository_->franchises()->at(1).members, QStringList{other.slug});
        // A non-followed neighboring group still prevents an automatic merge.
        QVERIFY(repository_->setFlag(other.slug, Flag::Notify, false));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QCOMPARE(repository_->franchises()->size(), 2);
        QCOMPARE(repository_->franchises()->at(0).members, QStringList{frieren().slug});
        QCOMPARE(repository_->franchises()->at(1).members, QStringList{other.slug});
    }

    void unfollowedAnimeAddsNothing() {
        // Its prequel is in a followed franchise and its side story is followed on its own.
        const auto old = frieren().slug;
        QVERIFY(repository_->setInLibrary(old, true));
        QVERIFY(repository_->createFranchise(QStringLiteral("Personal"), old));
        auto side = frieren();
        side.slug = QStringLiteral("side-story");
        QVERIFY(repository_->saveSnapshot(side));
        QVERIFY(repository_->setInLibrary(side.slug, true));
        const auto detail = detailOf(QStringLiteral("catalog-only"),
                                     {relationTo(old, api::RelationKind::Prequel),
                                      relationTo(side.slug, api::RelationKind::SideStory)});
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QVERIFY(!inLibrary(detail.slug));
        QCOMPARE(storedRelations(), 0);
        // In the library without notices or downloads, it is not followed either.
        QVERIFY(repository_->setInLibrary(detail.slug, true));
        QVERIFY(repository_->setFlag(detail.slug, Flag::Notify, false));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QCOMPARE(storedRelations(), 0);
        QCOMPARE(repository_->franchises()->first().members, QStringList{old});
    }

    void onlyInstallmentsJoin_data() {
        using api::RelationKind;
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("installment");
        QTest::newRow("prequel") << static_cast<int>(RelationKind::Prequel) << true;
        QTest::newRow("sequel") << static_cast<int>(RelationKind::Sequel) << true;
        QTest::newRow("side-story") << static_cast<int>(RelationKind::SideStory) << true;
        QTest::newRow("main-story") << static_cast<int>(RelationKind::MainStory) << true;
        QTest::newRow("full-story") << static_cast<int>(RelationKind::FullStory) << true;
        QTest::newRow("spin-off") << static_cast<int>(RelationKind::SpinOff) << false;
        QTest::newRow("summary") << static_cast<int>(RelationKind::Summary) << false;
        QTest::newRow("alternative") << static_cast<int>(RelationKind::Alternative) << false;
        QTest::newRow("alternative-setting")
            << static_cast<int>(RelationKind::AlternativeSetting) << false;
        QTest::newRow("other") << static_cast<int>(RelationKind::Other) << false;
    }

    void onlyInstallmentsJoin() {
        QFETCH(int, kind);
        QFETCH(bool, installment);
        const auto relation_kind = static_cast<api::RelationKind>(kind);
        // A followed franchise and a followed anime of its own, each related to one more.
        const auto old = frieren().slug;
        QVERIFY(repository_->setInLibrary(old, true));
        QVERIFY(repository_->createFranchise(QStringLiteral("Personal"), old));
        auto solo = frieren();
        solo.slug = QStringLiteral("solo");
        QVERIFY(repository_->saveSnapshot(solo));
        QVERIFY(repository_->setInLibrary(solo.slug, true));

        const auto joined = repository_->discoverFranchiseRelations(
            detailOf(old, {relationTo(QStringLiteral("related"), relation_kind)}));
        QVERIFY2(joined, why(joined));
        QCOMPARE(joined->added.size(), installment ? 1 : 0);
        QCOMPARE(repository_->entries(true)->size(), installment ? 3 : 2);
        QCOMPARE(repository_->franchises()->first().members.size(), installment ? 2 : 1);

        QVERIFY(repository_
                    ->discoverFranchiseRelations(detailOf(
                        solo.slug, {relationTo(QStringLiteral("solo-related"), relation_kind)}))
                    ->added.isEmpty());
        QVERIFY(!inLibrary(QStringLiteral("solo-related")));
        QCOMPARE(storedRelations(), installment ? 2 : 0);
    }

    void refreshDropsLinksThatNoLongerCount() {
        // Links stored when any relation counted.
        const auto old = frieren().slug;
        QVERIFY(repository_->setInLibrary(old, true));
        for (const auto& slug : {QStringLiteral("spin-off"), QStringLiteral("gone")}) {
            auto record = frieren();
            record.slug = slug;
            QVERIFY(repository_->saveSnapshot(record));
            QVERIFY(database_->run(QStringLiteral("INSERT INTO anime_relation(source_slug, "
                                                  "target_slug) VALUES (?, ?)"),
                                   {old, slug}));
        }
        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO anime_relation(source_slug, target_slug) VALUES (?, ?)"),
            {QStringLiteral("spin-off"), old}));
        // The provider still relates the spin-off both ways and no longer relates the other one.
        auto detail =
            detailOf(old, {relationTo(QStringLiteral("spin-off"), api::RelationKind::SpinOff)});
        detail.incomingRelations.append(
            relationTo(QStringLiteral("spin-off"), api::RelationKind::SpinOff));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QCOMPARE(storedRelations(), 0);
    }

    void removedWorkIsNotRediscoveredAndManualExclusionWins() {
        const auto old = frieren().slug;
        const auto season = QStringLiteral("removed-season");
        QVERIFY(repository_->setInLibrary(old, true));
        const auto group = repository_->createFranchise(QStringLiteral("Personal"), old);
        QVERIFY(group);
        const auto detail = detailOf(old, {relationTo(season)});
        QCOMPARE(repository_->discoverFranchiseRelations(detail)->added, QStringList{season});
        QVERIFY(repository_->removePersonalRecord(season));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QVERIFY(!inLibrary(season));
        QCOMPARE(repository_->franchises()->first().members, QStringList{old});
        // An explicit personal correction is allowed; its manual exclusion then wins.
        QVERIFY(repository_->setFranchiseMember(*group, season, true));
        QCOMPARE(repository_->franchises()->first().members, (QStringList{season, old}));
        QVERIFY(repository_->setFranchiseMember(*group, season, false));
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QCOMPARE(repository_->franchises()->first().members, QStringList{old});
    }

    void ambiguousRelationCreatesNothing() {
        // Two followed anime of their own share a sequel that is not in the library.
        const auto first = frieren().slug;
        auto other = frieren();
        other.slug = QStringLiteral("another-show");
        QVERIFY(repository_->saveSnapshot(other));
        QVERIFY(repository_->setInLibrary(first, true));
        QVERIFY(repository_->setInLibrary(other.slug, true));
        const auto sequel = QStringLiteral("shared-sequel");
        const auto memberships = [&] {
            auto query = database_->run(
                QStringLiteral("SELECT COUNT(*) FROM franchise_member WHERE slug = ?"), {sequel});
            return query && query->next() ? query->value(0).toInt() : -1;
        };
        // No franchise to join: none is created.
        for (const auto& slug : {first, other.slug})
            QVERIFY(repository_->discoverFranchiseRelations(detailOf(slug, {relationTo(sequel)}))
                        ->added.isEmpty());
        QCOMPARE(storedRelations(), 2);
        QVERIFY(!inLibrary(sequel));
        QVERIFY(repository_->franchises()->isEmpty());
        // A franchise each: it could join either, so it joins neither.
        const auto one = repository_->createFranchise(QStringLiteral("One"), first);
        const auto two = repository_->createFranchise(QStringLiteral("Two"), other.slug);
        QVERIFY(one && two);
        const auto detail = detailOf(first, {relationTo(sequel)});
        QVERIFY(repository_->discoverFranchiseRelations(detail)->added.isEmpty());
        QVERIFY(!inLibrary(sequel));
        QCOMPARE(memberships(), 0);
        QCOMPARE(repository_->franchises()->size(), 2);
        QCOMPARE(repository_->franchises()->at(0).members, QStringList{first});
        QCOMPARE(repository_->franchises()->at(1).members, QStringList{other.slug});
        // With one franchise left, the same refresh adds it there.
        QVERIFY(repository_->setFranchiseMember(*two, other.slug, false));
        QCOMPARE(repository_->discoverFranchiseRelations(detail)->added, QStringList{sequel});
        QCOMPARE(repository_->franchises()->at(0).members, (QStringList{sequel, first}));
    }

    void franchiseWithAnUnknownWorkIsNotCreated() {
        QVERIFY(
            !repository_->createFranchise(QStringLiteral("Bad member"), QStringLiteral("missing")));
        QVERIFY(repository_->franchises()->isEmpty());
    }

    void watcherChecksAtStartupAndOnlyAnnouncesUnknownEpisodes_data() {
        QTest::addColumn<bool>("known");
        QTest::newRow("new episode") << false;
        QTest::newRow("already in library") << true;
    }

    void watcherChecksAtStartupAndOnlyAnnouncesUnknownEpisodes() {
        QFETCH(bool, known);
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->syncEpisodes(slug, episodes(known ? 1 : 0), false));
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        auto home = fixture("home.json");
        home.replace("dark-machine-the-animation", slug.toUtf8()); // episode 1 in the feed
        server.json("/api/v1/home", home);
        server.json("/api/v1/anime/sousou-no-frieren", fixture("anime.json"));
        server.json("/api/v1/anime/sousou-no-frieren/episodes", kOneEpisode);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        QSignalSpy replies(&network, &QNetworkAccessManager::finished);
        QSignalSpy arrivals(&service, &LibraryService::newEpisodes);

        service.startWatching();
        QTRY_COMPARE_WITH_TIMEOUT(replies.size(), known ? 1 : 3, 3000);
        QCOMPARE(server.count("/api/v1/home"), 1);
        QCOMPARE(arrivals.size(), known ? 0 : 1);
        if (!known) {
            QCOMPARE(arrivals.first().at(0).toString(), slug);
            QCOMPARE(arrivals.first().at(1).value<QList<double>>(), QList<double>{1.0});
        }
        service.checkNow();
        QTRY_COMPARE_WITH_TIMEOUT(replies.size(), known ? 2 : 4, 3000);
        QCOMPARE(arrivals.size(), known ? 0 : 1);
    }

    void followedSlugsAndHasEpisodeMatchLibraryState() {
        const auto add = [&](const QString& slug, bool in_library, bool notify, bool auto_dl,
                             bool archived) {
            auto record = frieren();
            record.slug = slug;
            record.title = slug;
            QVERIFY(repository_->saveSnapshot(record));
            if (in_library) {
                QVERIFY(repository_->setInLibrary(slug, true));
                QVERIFY(repository_->setFlag(slug, Flag::Notify, notify));
                QVERIFY(repository_->setFlag(slug, Flag::AutoDownload, auto_dl));
                if (archived) {
                    QVERIFY(repository_->setArchived(slug, true));
                }
            }
        };
        add(QStringLiteral("notify-only"), true, true, false, false);
        add(QStringLiteral("autodl-only"), true, false, true, false);
        add(QStringLiteral("archived-followed"), true, true, false, true);
        add(QStringLiteral("unfollowed"), true, false, false, false);
        add(QStringLiteral("catalog-only"), false, true, false, false);

        const auto slugs = repository_->followedSlugs();
        QVERIFY2(slugs, why(slugs));
        QCOMPARE(*slugs,
                 (QSet<QString>{QStringLiteral("notify-only"), QStringLiteral("autodl-only"),
                                QStringLiteral("archived-followed")}));

        QCOMPARE(*repository_->hasEpisode(QStringLiteral("notify-only"), 1), false);
        QVERIFY(repository_->syncEpisodes(QStringLiteral("notify-only"),
                                          {{.id = QStringLiteral("1"), .number = 1},
                                           {.id = QStringLiteral("12.5"), .number = 12.5}},
                                          false));
        QCOMPARE(*repository_->hasEpisode(QStringLiteral("notify-only"), 1), true);
        QCOMPARE(*repository_->hasEpisode(QStringLiteral("notify-only"), 12.5), true);
        QCOMPARE(*repository_->hasEpisode(QStringLiteral("notify-only"), 2), false);
        QCOMPARE(*repository_->hasEpisode(QStringLiteral("missing-slug"), 1), false);
    }

    void bulkEntriesProgressMatchesSingleEntryQueries() {
        const auto root = QDir::rootPath() + QStringLiteral("Anime/");
        const auto seed = [&](const QString& slug, const QString& title, api::AnimeStatus status,
                              std::optional<int> count, bool archived = false) {
            AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.status = status;
            record.episodeCount = count;
            QVERIFY(repository_->saveSnapshot(record));
            QVERIFY(repository_->setInLibrary(slug, true));
            if (archived) {
                QVERIFY(repository_->setArchived(slug, true));
            }
        };

        // 1. Empty work with zero episodes.
        seed(QStringLiteral("empty-show"), QStringLiteral("Alpha Empty"), api::AnimeStatus::Airing,
             std::nullopt);

        // 2. Watching in progress with file on disk + missing episodes ahead + new flags.
        seed(QStringLiteral("watching-show"), QStringLiteral("Beta Watching"),
             api::AnimeStatus::Airing, 4);
        QVERIFY(repository_->syncEpisodes(QStringLiteral("watching-show"), episodes(2), false));
        QVERIFY(repository_->syncEpisodes(QStringLiteral("watching-show"), episodes(4), true));
        QVERIFY(
            repository_->setWatchState(QStringLiteral("watching-show"), 1, WatchState::Watched));
        QVERIFY(repository_->setWatchState(QStringLiteral("watching-show"), 2, WatchState::Watching,
                                           45'000, 1'440'000));
        QVERIFY(repository_->setEpisodeFile(QStringLiteral("watching-show"), 2,
                                            root + QStringLiteral("beta-2.mp4"), 1000));
        QVERIFY(repository_->setEpisodeFile(QStringLiteral("watching-show"), 4,
                                            root + QStringLiteral("beta-4.mp4"), 2000));

        // 3. Skipped whole episode behind last watched, plus a fractional recap before it.
        seed(QStringLiteral("skipped-show"), QStringLiteral("Gamma Skipped"),
             api::AnimeStatus::Airing, 4);
        QVERIFY(repository_->syncEpisodes(QStringLiteral("skipped-show"),
                                          {{.id = QStringLiteral("0.5"), .number = 0.5},
                                           {.id = QStringLiteral("1"), .number = 1},
                                           {.id = QStringLiteral("1.5"), .number = 1.5},
                                           {.id = QStringLiteral("2"), .number = 2},
                                           {.id = QStringLiteral("4"), .number = 4}},
                                          false));
        QVERIFY(repository_->setWatchState(QStringLiteral("skipped-show"), 4, WatchState::Watched));

        // 4. Only a fractional recap left unwatched behind last watched: no resume episode.
        seed(QStringLiteral("recap-only"), QStringLiteral("Delta Recap"), api::AnimeStatus::Airing,
             2);
        QVERIFY(repository_->syncEpisodes(QStringLiteral("recap-only"),
                                          {{.id = QStringLiteral("1.5"), .number = 1.5},
                                           {.id = QStringLiteral("2"), .number = 2}},
                                          false));
        QVERIFY(repository_->setWatchState(QStringLiteral("recap-only"), 2, WatchState::Watched));

        // 5. Finished show with all episodes watched and a shared multi-episode file.
        seed(QStringLiteral("finished-show"), QStringLiteral("Epsilon Finished"),
             api::AnimeStatus::Finished, 2, true);
        QVERIFY(repository_->syncEpisodes(QStringLiteral("finished-show"), episodes(2), false));
        QVERIFY(repository_->setWatchedThrough(QStringLiteral("finished-show"), 2));
        const auto shared = root + QStringLiteral("shared-1-2.mkv");
        QVERIFY(repository_->setEpisodeFile(QStringLiteral("finished-show"), 1, shared, 500));
        QVERIFY(repository_->setEpisodeFile(QStringLiteral("finished-show"), 2, shared, 500));
        QVERIFY(repository_->setEpisodeFile(QStringLiteral("finished-show"), 2,
                                            root + QStringLiteral("extra-2.mkv"), 250));

        // 6. The next episode, on disk with its still, and another without a file.
        seed(QStringLiteral("still-show"), QStringLiteral("Zeta Still"), api::AnimeStatus::Airing,
             2);
        auto pictured = episodes(2);
        for (auto& episode : pictured) {
            episode.imageUrl = QUrl(QStringLiteral("https://img.test/%1.webp").arg(episode.number));
        }
        QVERIFY(repository_->syncEpisodes(QStringLiteral("still-show"), pictured, false));
        QVERIFY(repository_->setEpisodeFile(QStringLiteral("still-show"), 1,
                                            root + QStringLiteral("zeta-1.mkv"), 100));

        const auto compareAll = [&](const QList<LibraryEntry>& bulk) {
            for (const auto& item : bulk) {
                const auto single = repository_->entry(item.slug);
                QVERIFY2(single && *single, qPrintable(item.slug));
                const auto& expected = **single;
                QCOMPARE(item.knownEpisodes, expected.knownEpisodes);
                QCOMPARE(item.watchedEpisodes, expected.watchedEpisodes);
                QCOMPARE(item.downloadedEpisodes, expected.downloadedEpisodes);
                QCOMPARE(item.downloadedBytes, expected.downloadedBytes);
                QCOMPARE(item.newEpisodes, expected.newEpisodes);
                QCOMPARE(item.resumeNumber, expected.resumeNumber);
                QCOMPARE(item.resumePositionMs, expected.resumePositionMs);
                QCOMPARE(item.resumeDurationMs, expected.resumeDurationMs);
                QCOMPARE(item.resumeOnDisk, expected.resumeOnDisk);
                QCOMPARE(item.unwatchedOnDisk, expected.unwatchedOnDisk);
                QCOMPARE(item.missingEpisodes, expected.missingEpisodes);
                QCOMPARE(item.finished(), expected.finished());
            }
        };

        const auto active = repository_->entries(false);
        QVERIFY2(active, why(active));
        QCOMPARE(active->size(), 5);
        compareAll(*active);

        const auto all = repository_->entries(true);
        QVERIFY2(all, why(all));
        QCOMPARE(all->size(), 6);
        compareAll(*all);

        const auto followed = repository_->followedEntries();
        QVERIFY2(followed, why(followed));
        QCOMPARE(followed->size(), 6);
        compareAll(*followed);

        // Spot-check key edge-case expectations explicitly.
        const auto bySlug = [&](const QString& slug) {
            const auto it = std::ranges::find(*all, slug, &LibraryEntry::slug);
            Q_ASSERT(it != all->end());
            return *it;
        };
        QVERIFY(bySlug(QStringLiteral("still-show")).resumeOnDisk);
        QCOMPARE(bySlug(QStringLiteral("still-show")).unwatchedOnDisk, 1);
        QCOMPARE(bySlug(QStringLiteral("watching-show")).resumeNumber, 2.0);
        QCOMPARE(bySlug(QStringLiteral("watching-show")).resumePositionMs, 45'000);
        QVERIFY(bySlug(QStringLiteral("watching-show")).resumeOnDisk);
        QCOMPARE(bySlug(QStringLiteral("watching-show")).unwatchedOnDisk, 2);
        QCOMPARE(bySlug(QStringLiteral("watching-show")).missingEpisodes, QList<double>{3.0});
        QCOMPARE(bySlug(QStringLiteral("watching-show")).newEpisodes, 2);
        QCOMPARE(bySlug(QStringLiteral("skipped-show")).resumeNumber, 1.0);
        QCOMPARE(bySlug(QStringLiteral("skipped-show")).missingEpisodes,
                 (QList<double>{1.0, 1.5, 2.0}));
        QVERIFY(!bySlug(QStringLiteral("recap-only")).resumeNumber.has_value());
        QVERIFY(bySlug(QStringLiteral("finished-show")).finished());
        QCOMPARE(bySlug(QStringLiteral("finished-show")).downloadedEpisodes, 2);
        QCOMPARE(bySlug(QStringLiteral("finished-show")).downloadedBytes, 750);
    }

    void sweepRefreshesPausedAnime() {
        auto paused = frieren();
        paused.slug = QStringLiteral("paused-show");
        paused.title = QStringLiteral("Paused Show");
        paused.status = api::AnimeStatus::Paused;
        QVERIFY(repository_->saveSnapshot(paused));
        QVERIFY(repository_->setInLibrary(paused.slug, true));

        auto done = frieren();
        done.slug = QStringLiteral("finished-show");
        done.title = QStringLiteral("Finished Show");
        done.status = api::AnimeStatus::Finished;
        QVERIFY(repository_->saveSnapshot(done));
        QVERIFY(repository_->setInLibrary(done.slug, true));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        auto paused_json = fixture("anime.json");
        paused_json.replace("sousou-no-frieren", "paused-show");
        server.json("/api/v1/anime/paused-show", paused_json);
        server.json("/api/v1/anime/paused-show/episodes", kOneEpisode);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);

        service.sweep();
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/paused-show"), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(paused.slug), 3000);
        QCOMPARE(server.count("/api/v1/anime/finished-show"), 0);
    }

    void verifyFilesAsyncPrunesDeletedFilesAndAnnouncesAffectedSlugs() {
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        QTemporaryDir dir;
        const auto kept = dir.filePath(QStringLiteral("ep1.mp4"));
        const auto gone = dir.filePath(QStringLiteral("ep2.mp4"));
        QFile file(kept);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("media");
        file.close();
        QVERIFY(repository_->setEpisodeFile(slug, 1, kept, 5));
        QVERIFY(repository_->setEpisodeFile(slug, 2, gone, 5));

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:9/"))});
        LibraryService service(*repository_, api);
        QSignalSpy changed(&service, &LibraryService::animeChanged);
        QSignalSpy listed(&service, &LibraryService::listChanged);

        service.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(changed.size(), 1, 3000);
        QCOMPARE(changed.first().first().toString(), slug);
        QCOMPARE(listed.size(), 1);
        QCOMPARE((*repository_->episode(slug, 1))->filePath, kept);
        QVERIFY((*repository_->episode(slug, 2))->filePath.isEmpty());
    }

    void openingAnAnimePageAddsNothing() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/sousou-no-frieren", fixture("anime.json"));
        server.json("/api/v1/anime/sousou-no-frieren/episodes", kOneEpisode);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        QSignalSpy members(&service, &LibraryService::newFranchiseMembers);
        // Not in the library, while its sequel is in a followed franchise.
        const auto detail = api::json::decodeAnime(fixture("anime.json"));
        QVERIFY(detail);
        const auto sequel = detail->relations.first().anime;
        QCOMPARE(detail->relations.first().kind, api::RelationKind::Sequel);
        QVERIFY(repository_->saveSnapshot(snapshotOf(sequel)));
        QVERIFY(repository_->setInLibrary(sequel.slug, true));
        QVERIFY(repository_->createFranchise(QStringLiteral("Frieren"), sequel.slug));

        service.refreshShown(detail->slug, &service, [](const auto&) {});
        QTRY_VERIFY(!service.isRefreshing(detail->slug));
        QCOMPARE(repository_->episodes(detail->slug)->size(), 1); // its page still gets episodes
        QVERIFY(!inLibrary(detail->slug));
        QCOMPARE(repository_->franchises()->first().members, QStringList{sequel.slug});
        QCOMPARE(storedRelations(), 0);
        QVERIFY(members.isEmpty());
    }

    void libraryRefreshAddsTheNewSeasonOfAFollowedFranchise() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/sousou-no-frieren", fixture("anime.json"));
        server.json("/api/v1/anime/sousou-no-frieren/episodes", kOneEpisode);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        QSignalSpy members(&service, &LibraryService::newFranchiseMembers);
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->createFranchise(QStringLiteral("Frieren"), slug));
        const auto detail = api::json::decodeAnime(fixture("anime.json"));
        QVERIFY(detail);
        const auto sequel = detail->relations.first().anime.slug;

        // Its page does not add the sequel either; the library's own refresh does.
        service.refreshShown(detail->slug, &service, [](const auto&) {});
        QTRY_VERIFY(!service.isRefreshing(slug));
        QVERIFY(!inLibrary(sequel));
        QVERIFY(members.isEmpty());

        service.refresh(slug);
        QTRY_COMPARE(members.size(), 1);
        QCOMPARE(members.first().first().toStringList(), QStringList{sequel});
        QTRY_VERIFY(!service.isRefreshing(slug));
        const auto added = repository_->anime(sequel);
        QVERIFY(added && *added);
        QVERIFY((*added)->inLibrary);
        QVERIFY((*added)->notify);
        QVERIFY(!(*added)->autoDownload);
        QCOMPARE(repository_->franchises()->first().members, (QStringList{slug, sequel}));
        QCOMPARE(server.count("/api/v1/anime/" + sequel.toUtf8() + "/episodes"), 0);
    }

    void linkedFollowedWorksFormAFranchiseNamedAfterTheFirst() {
        const auto work = [&](const QString& slug, const QString& title, std::optional<int> year) {
            auto record = frieren();
            record.slug = slug;
            record.title = title;
            record.startYear = year;
            return repository_->saveSnapshot(record) && repository_->setInLibrary(slug, true);
        };
        const auto link = [&](const QString& source, const QString& target) {
            return bool(database_->run(QStringLiteral("INSERT INTO anime_relation(source_slug, "
                                                      "target_slug) VALUES (?, ?)"),
                                       {source, target}));
        };
        // Three followed seasons, an unfollowed side story, an unexcluded sequel out of the
        // library (which now joins automatically), and a manually removed sequel (which stays out).
        QVERIFY(work(QStringLiteral("stone-wars"), QStringLiteral("Dr. Stone: Stone Wars"), 2021));
        QVERIFY(work(QStringLiteral("dr-stone"), QStringLiteral("Dr. Stone"), 2019));
        QVERIFY(work(QStringLiteral("new-world"), QStringLiteral("Dr. Stone: New World"), {}));
        QVERIFY(work(QStringLiteral("ryuusui"), QStringLiteral("Dr. Stone: Ryuusui"), 2022));
        QVERIFY(repository_->setFlag(QStringLiteral("ryuusui"), Flag::Notify, false));
        auto later = frieren();
        later.slug = QStringLiteral("science-future");
        later.title = QStringLiteral("Dr. Stone: Science Future");
        later.startYear = 2025;
        QVERIFY(repository_->saveSnapshot(later));
        auto removed = frieren();
        removed.slug = QStringLiteral("science-future-excluded");
        QVERIFY(repository_->saveSnapshot(removed));
        QVERIFY(repository_->setInLibrary(removed.slug, true));
        QVERIFY(repository_->removePersonalRecord(removed.slug)); // adds personal_exclusion
        QVERIFY(link(QStringLiteral("dr-stone"), QStringLiteral("stone-wars")));
        QVERIFY(link(QStringLiteral("new-world"), QStringLiteral("stone-wars")));
        QVERIFY(link(QStringLiteral("stone-wars"), QStringLiteral("ryuusui")));
        QVERIFY(link(QStringLiteral("new-world"), QStringLiteral("science-future")));
        QVERIFY(link(QStringLiteral("new-world"), QStringLiteral("science-future-excluded")));

        const auto grouped = repository_->groupLinkedWorks();
        QVERIFY2(grouped, why(grouped));
        QCOMPARE(grouped->created, 1);
        QCOMPARE(grouped->admitted, QStringList{later.slug});
        const auto groups = repository_->franchises();
        QCOMPARE(groups->size(), 1);
        QCOMPARE(groups->first().title, QStringLiteral("Dr. Stone"));
        QCOMPARE(groups->first().members,
                 (QStringList{QStringLiteral("dr-stone"), QStringLiteral("new-world"),
                              QStringLiteral("science-future"), QStringLiteral("stone-wars")}));
        QVERIFY(inLibrary(later.slug));
        QVERIFY(!(*repository_->anime(later.slug))->refreshedAt.isValid());
        QVERIFY(!inLibrary(removed.slug));
        QCOMPARE(repository_->groupLinkedWorks()->created, 0);
    }

    void worksTakenOutByHandOrNextToAFranchiseStayAsTheyAre() {
        for (const auto& slug : {QStringLiteral("a1"), QStringLiteral("a2"), QStringLiteral("b1"),
                                 QStringLiteral("b2"), QStringLiteral("grouped")}) {
            auto record = frieren();
            record.slug = slug;
            QVERIFY(repository_->saveSnapshot(record));
            QVERIFY(repository_->setInLibrary(slug, true));
        }
        const auto group =
            repository_->createFranchise(QStringLiteral("Personal"), QStringLiteral("grouped"));
        QVERIFY(group);
        QVERIFY(repository_->setFranchiseMember(*group, QStringLiteral("a1"), true));
        QVERIFY(repository_->setFranchiseMember(*group, QStringLiteral("a1"), false));
        for (const auto& [source, target] :
             {std::pair{QStringLiteral("a1"), QStringLiteral("a2")},
              std::pair{QStringLiteral("b1"), QStringLiteral("b2")},
              std::pair{QStringLiteral("b2"), QStringLiteral("grouped")}}) {
            QVERIFY(database_->run(QStringLiteral("INSERT INTO anime_relation(source_slug, "
                                                  "target_slug) VALUES (?, ?)"),
                                   {source, target}));
        }
        QCOMPARE(repository_->groupLinkedWorks()->created, 0);
        QCOMPARE(repository_->franchises()->size(), 1);
        QCOMPARE(repository_->franchises()->first().members,
                 QStringList{QStringLiteral("grouped")});
    }

    void libraryRefreshGroupsTheFollowedSeasonsOfAWork() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/sousou-no-frieren", fixture("anime.json"));
        server.json("/api/v1/anime/sousou-no-frieren/episodes", kOneEpisode);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        QSignalSpy members(&service, &LibraryService::newFranchiseMembers);
        const auto detail = api::json::decodeAnime(fixture("anime.json"));
        QVERIFY(detail);
        // Both seasons are followed on their own.
        const auto sequel = detail->relations.first().anime;
        QVERIFY(repository_->saveSnapshot(snapshotOf(sequel)));
        QVERIFY(repository_->setInLibrary(sequel.slug, true));
        QVERIFY(repository_->setInLibrary(detail->slug, true));

        service.refresh(detail->slug);
        QTRY_VERIFY(!service.isRefreshing(detail->slug));
        const auto groups = repository_->franchises();
        QCOMPARE(groups->size(), 1);
        QCOMPARE(groups->first().title, detail->title);
        QCOMPARE(groups->first().members, (QStringList{detail->slug, sequel.slug}));
        QVERIFY(members.isEmpty()); // nothing joined the library
    }

    void sweepRotatesStaleFinishedAnimeOldestFirstAcrossRestarts() {
        const auto now_ms = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
        const auto days_ago = [now_ms](qint64 days) {
            return now_ms - days * 24LL * 3600LL * 1000LL;
        };
        const auto seed = [&](const QString& slug, const QString& title, qint64 refreshed_ms,
                              bool archived = false, bool notify = true) {
            auto record = frieren();
            record.slug = slug;
            record.title = title;
            record.status = api::AnimeStatus::Finished;
            record.posterUrl = QUrl(QStringLiteral("https://old.example/%1.webp").arg(slug));
            QVERIFY(repository_->saveSnapshot(record));
            QVERIFY(repository_->setInLibrary(slug, true));
            if (!notify)
                QVERIFY(repository_->setFlag(slug, Flag::Notify, false));
            if (archived)
                QVERIFY(repository_->setArchived(slug, true));
            QVERIFY(
                database_->run(QStringLiteral("UPDATE anime SET refreshed_at = ? WHERE slug = ?"),
                               {refreshed_ms, slug}));
        };
        // Mix of standalone finished anime (not in any franchise), unfollowed finished anime,
        // an archived stale anime, and a fresh finished anime that must be skipped.
        seed(QStringLiteral("oldest-standalone"), QStringLiteral("Zeta Standalone"), days_ago(30));
        seed(QStringLiteral("second-unfollowed"), QStringLiteral("Beta Unfollowed"), days_ago(20),
             false, false);
        seed(QStringLiteral("third-stale"), QStringLiteral("Alpha Third"), days_ago(10));
        seed(QStringLiteral("archived-stale"), QStringLiteral("Archived Stale"), days_ago(40),
             true);
        seed(QStringLiteral("fresh-finished"), QStringLiteral("Fresh Finished"), days_ago(1));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        const auto register_show = [&](const QString& slug) {
            auto body = fixture("anime.json");
            body.replace("sousou-no-frieren", slug.toUtf8());
            body.replace("supabase.duardo.dev", "supabase.asrlabs.space");
            server.json("/api/v1/anime/" + slug.toUtf8(), body);
            server.json("/api/v1/anime/" + slug.toUtf8() + "/episodes", kOneEpisode);
        };
        for (const auto& slug :
             {QStringLiteral("oldest-standalone"), QStringLiteral("second-unfollowed"),
              QStringLiteral("third-stale"), QStringLiteral("archived-stale"),
              QStringLiteral("fresh-finished")}) {
            register_show(slug);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        const LibraryService::MaintenancePolicy fast{
            .sweepSpacing = std::chrono::milliseconds{0},
            .finishedSweepSpacing = std::chrono::milliseconds{0},
            .finishedRefreshAge = std::chrono::hours(24 * 7),
            .finishedSweepBatch = 2,
        };

        // First "session": refreshes the 2 oldest non-archived finished anime (even standalone &
        // unfollowed), skipping the archived one for later and never touching the fresh one.
        {
            LibraryService service(*repository_, api);
            service.setMaintenancePolicy(fast);
            service.sweep();
            QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/oldest-standalone"), 1, 3000);
            QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/second-unfollowed"), 1, 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(QStringLiteral("oldest-standalone")),
                                     3000);
            QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(QStringLiteral("second-unfollowed")),
                                     3000);
            QCOMPARE(server.count("/api/v1/anime/third-stale"), 0);
            QCOMPARE(server.count("/api/v1/anime/archived-stale"), 0);
            QCOMPARE(server.count("/api/v1/anime/fresh-finished"), 0);
            QVERIFY((*repository_->anime(QStringLiteral("oldest-standalone")))
                        ->posterUrl.toString()
                        .contains(QStringLiteral("supabase.asrlabs.space")));
        }

        // Brand-new LibraryService simulates an app restart: persisted `refreshed_at` ensures
        // rotation advances to `third-stale` and `archived-stale` instead of repeating the first 2.
        {
            LibraryService restarted(*repository_, api);
            restarted.setMaintenancePolicy(fast);
            restarted.sweep();
            QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/third-stale"), 1, 3000);
            QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/archived-stale"), 1, 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!restarted.isRefreshing(QStringLiteral("third-stale")), 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!restarted.isRefreshing(QStringLiteral("archived-stale")),
                                     3000);
            QCOMPARE(server.count("/api/v1/anime/oldest-standalone"), 1);
            QCOMPARE(server.count("/api/v1/anime/second-unfollowed"), 1);
            QCOMPARE(server.count("/api/v1/anime/fresh-finished"), 0);
        }
    }

    void repairMediaUrlRefreshesBrokenLibraryPosterAndDeduplicates() {
        const QUrl dead_poster(
            QStringLiteral("https://supabase.duardo.dev/storage/v1/object/public/covers/1.webp"));
        const QUrl non_library_poster(
            QStringLiteral("https://supabase.duardo.dev/storage/v1/object/public/covers/2.webp"));

        auto owned = frieren();
        owned.slug = QStringLiteral("noblesse");
        owned.title = QStringLiteral("Noblesse");
        owned.posterUrl = dead_poster;
        QVERIFY(repository_->saveSnapshot(owned));
        QVERIFY(repository_->setInLibrary(owned.slug, true));

        auto unowned = frieren();
        unowned.slug = QStringLiteral("unowned-show");
        unowned.title = QStringLiteral("Unowned Show");
        unowned.posterUrl = non_library_poster;
        QVERIFY(repository_->saveSnapshot(unowned));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        auto body = fixture("anime.json");
        body.replace("sousou-no-frieren", "noblesse");
        body.replace("supabase.duardo.dev", "supabase.asrlabs.space");
        server.json("/api/v1/anime/noblesse", body);
        server.json("/api/v1/anime/noblesse/episodes", kOneEpisode);
        server.json("/api/v1/anime/unowned-show", body);
        server.json("/api/v1/anime/unowned-show/episodes", kOneEpisode);

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({.mediaRepairInterval = std::chrono::milliseconds{0}});
        QSignalSpy changed(&service, &LibraryService::animeChanged);
        QSignalSpy listed(&service, &LibraryService::listChanged);

        // Non-library snapshots are ignored.
        service.repairMediaUrl(non_library_poster);
        // Broken library poster triggers one refresh and updates stored poster + backdrop URLs.
        service.repairMediaUrl(dead_poster);
        service.repairMediaUrl(dead_poster); // deduplicated while in flight
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/noblesse"), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(owned.slug), 3000);
        // The repaired work is announced once; its sequel joining the library reshapes the list.
        QCOMPARE(
            std::ranges::count_if(
                changed, [&](const QList<QVariant>& args) { return args.first() == owned.slug; }),
            1);
        QVERIFY(!listed.isEmpty());

        const auto updated = repository_->anime(owned.slug);
        QVERIFY(updated && *updated);
        QVERIFY(
            (*updated)->posterUrl.toString().contains(QStringLiteral("supabase.asrlabs.space")));
        QVERIFY(
            (*updated)->backdropUrl.toString().contains(QStringLiteral("supabase.asrlabs.space")));
        QCOMPARE(server.count("/api/v1/anime/unowned-show"), 0);

        // Even if the API returned a still-broken URL, the same slug is not re-fetched again in
        // this session.
        service.repairMediaUrl((*updated)->posterUrl);
        QTest::qWait(50);
        QCOMPARE(server.count("/api/v1/anime/noblesse"), 1);
    }

    void repairMediaUrlRepairsEpisodeThumbnailFromPageOne() {
        auto show = frieren();
        show.slug = QStringLiteral("long-runner");
        show.title = QStringLiteral("Long Runner");
        show.posterUrl = QUrl(QStringLiteral("https://supabase.asrlabs.space/poster.webp"));
        QVERIFY(repository_->saveSnapshot(show));
        QVERIFY(repository_->setInLibrary(show.slug, true));

        // 105 known episodes so normal `episodesStart` would start at page 2 (105 / 50 = 2).
        QList<api::Episode> initial = episodes(105);
        const QUrl dead_thumb(QStringLiteral("https://supabase.duardo.dev/ep1.webp"));
        const QUrl fixed_thumb(QStringLiteral("https://supabase.asrlabs.space/ep1.webp"));
        initial[0].imageUrl = dead_thumb;
        QVERIFY(repository_->syncEpisodes(show.slug, initial, false));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        auto body = fixture("anime.json");
        body.replace("sousou-no-frieren", "long-runner");
        body.replace("supabase.duardo.dev", "supabase.asrlabs.space");
        server.json("/api/v1/anime/long-runner", body);
        QList<QByteArray> queries;
        server.route(
            "GET", "/api/v1/anime/long-runner/episodes",
            [&](const testing::HttpTestServer::Request& request) {
                queries.append(request.query);
                return testing::HttpTestServer::Response{
                    .status = 200,
                    .body = QByteArray(R"({"data":[{"id":"1","number":1,"title":"Ep 1",)"
                                       R"("imageUrl":"https://supabase.asrlabs.space/ep1.webp",)"
                                       R"("publishedAt":null}],"meta":{"page":1,"perPage":50,)"
                                       R"("totalPages":1,"totalRecords":1,"firstNumber":1,)"
                                       R"("lastNumber":1}})"),
                };
            });

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({.mediaRepairInterval = std::chrono::milliseconds{0}});

        service.repairMediaUrl(dead_thumb);
        QTRY_VERIFY_WITH_TIMEOUT(!queries.isEmpty(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(show.slug), 3000);
        QCOMPARE(queries.first(), QByteArray("page=1"));
        const auto ep1 = repository_->episode(show.slug, 1);
        QVERIFY(ep1 && *ep1);
        QCOMPARE((*ep1)->imageUrl, fixed_thumb);
    }

    void repairMediaUrlTripsCircuitBreakerWhenOfflineAndRecoversAfterCooldown() {
        QList<QUrl> dead_urls;
        for (int i = 1; i <= 5; ++i) {
            auto show = frieren();
            show.slug = QStringLiteral("offline-show-%1").arg(i);
            show.title = QStringLiteral("Offline Show %1").arg(i);
            show.posterUrl = QUrl(QStringLiteral("https://old.example/offline-%1.webp").arg(i));
            QVERIFY(repository_->saveSnapshot(show));
            QVERIFY(repository_->setInLibrary(show.slug, true));
            dead_urls.append(show.posterUrl);
        }

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        bool online = false;
        QSet<QString> requested_slugs;
        for (int i = 1; i <= 5; ++i) {
            const auto slug = QStringLiteral("offline-show-%1").arg(i);
            auto body = fixture("anime.json");
            body.replace("sousou-no-frieren", slug.toUtf8());
            body.replace("supabase.duardo.dev", "supabase.asrlabs.space");
            server.route("GET", "/api/v1/anime/" + slug.toUtf8(),
                         [&, slug, body](const testing::HttpTestServer::Request&) {
                             requested_slugs.insert(slug);
                             if (!online) {
                                 return testing::HttpTestServer::Response{.drop = true};
                             }
                             return testing::HttpTestServer::Response{.status = 200, .body = body};
                         });
            server.json("/api/v1/anime/" + slug.toUtf8() + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .mediaRepairInterval = std::chrono::milliseconds{0},
            .mediaRepairCooldown = std::chrono::milliseconds{120},
            .maxConcurrentMediaRepairs = 1,
        });
        QSignalSpy failed(&service, &LibraryService::refreshFailed);

        for (const auto& url : dead_urls) {
            service.repairMediaUrl(url);
        }
        // Two consecutive transport failures trip the circuit breaker; the other 3 never fire.
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 2, 3000);
        QTest::qWait(50);
        QCOMPARE(failed.size(), 2);
        QCOMPARE(requested_slugs.size(), 2);
        QVERIFY(!requested_slugs.contains(QStringLiteral("offline-show-5")));

        // Once back online and past the cooldown, a previously skipped slug repairs cleanly.
        online = true;
        QTest::qWait(150);
        service.repairMediaUrl(dead_urls.last());
        QTRY_VERIFY_WITH_TIMEOUT(requested_slugs.contains(QStringLiteral("offline-show-5")), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(QStringLiteral("offline-show-5")), 3000);
        QVERIFY((*repository_->anime(QStringLiteral("offline-show-5")))
                    ->posterUrl.toString()
                    .contains(QStringLiteral("supabase.asrlabs.space")));
    }

    void repairMediaUrlMarksNotFoundHandledWithoutTrippingBreaker() {
        const QUrl missing_url(QStringLiteral("https://old.example/missing.webp"));
        const QUrl healthy_url(QStringLiteral("https://old.example/healthy.webp"));

        auto missing = frieren();
        missing.slug = QStringLiteral("gone-show");
        missing.title = QStringLiteral("Gone Show");
        missing.posterUrl = missing_url;
        QVERIFY(repository_->saveSnapshot(missing));
        QVERIFY(repository_->setInLibrary(missing.slug, true));

        auto healthy = frieren();
        healthy.slug = QStringLiteral("healthy-show");
        healthy.title = QStringLiteral("Healthy Show");
        healthy.posterUrl = healthy_url;
        QVERIFY(repository_->saveSnapshot(healthy));
        QVERIFY(repository_->setInLibrary(healthy.slug, true));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/gone-show", R"({"status":404,"detail":"Not found"})", 404);
        auto healthy_body = fixture("anime.json");
        healthy_body.replace("sousou-no-frieren", "healthy-show");
        healthy_body.replace("supabase.duardo.dev", "supabase.asrlabs.space");
        server.json("/api/v1/anime/healthy-show", healthy_body);
        server.json("/api/v1/anime/healthy-show/episodes", kOneEpisode);

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .mediaRepairInterval = std::chrono::milliseconds{0},
            .maxConcurrentMediaRepairs = 1,
        });

        service.repairMediaUrl(missing_url);
        service.repairMediaUrl(healthy_url);
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/gone-show"), 1, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/healthy-show"), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(healthy.slug), 3000);
        QVERIFY((*repository_->anime(healthy.slug))
                    ->posterUrl.toString()
                    .contains(QStringLiteral("supabase.asrlabs.space")));

        // Retrying the 404 URL in the same session does not loop.
        service.repairMediaUrl(missing_url);
        QTest::qWait(50);
        QCOMPARE(server.count("/api/v1/anime/gone-show"), 1);
    }

    void listsOnlyTheLibrary() {
        auto other = frieren();
        other.slug = QStringLiteral("cowboy-bebop");
        other.title = QStringLiteral("Cowboy Bebop");
        QVERIFY(repository_->saveSnapshot(other));
        QVERIFY(repository_->setInLibrary(QStringLiteral("cowboy-bebop"), true));
        const auto entries = repository_->entries();
        QCOMPARE(entries->size(), 1);
        QCOMPARE(entries->first().slug, QStringLiteral("cowboy-bebop"));
    }

    void relationStubSnapshotDoesNotStampRefreshedAt() {
        const auto root_slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(root_slug, true));
        QVERIFY(repository_->createFranchise(QStringLiteral("Frieren"), root_slug));

        // An existing neighbor that already had a full refresh (detail + episodes synced) must keep
        // its refreshed_at; a legacy pre-v0.7.0 non-library stub (refreshed_at stamped, episodes
        // never synced) is cleared on admission so BFS visits it immediately.
        auto already_refreshed = frieren();
        already_refreshed.slug = QStringLiteral("existing-side");
        already_refreshed.title = QStringLiteral("Existing Side");
        QVERIFY(repository_->saveSnapshot(already_refreshed, true));
        QVERIFY(repository_->syncEpisodes(already_refreshed.slug, episodes(1), false));
        const auto existing_before = (*repository_->anime(already_refreshed.slug))->refreshedAt;
        QVERIFY(existing_before.isValid());

        auto legacy_stub = frieren();
        legacy_stub.slug = QStringLiteral("legacy-unsynced-side");
        legacy_stub.title = QStringLiteral("Legacy Unsynced Side");
        QVERIFY(repository_->saveSnapshot(legacy_stub, true));
        QVERIFY((*repository_->anime(legacy_stub.slug))->refreshedAt.isValid());

        const auto detail =
            detailOf(root_slug, {relationTo(QStringLiteral("brand-new-sequel")),
                                 relationTo(already_refreshed.slug, api::RelationKind::SideStory),
                                 relationTo(legacy_stub.slug, api::RelationKind::SideStory)});
        const auto discovered = repository_->discoverFranchiseRelations(detail);
        QVERIFY2(discovered, why(discovered));
        QVERIFY(discovered->added.contains(QStringLiteral("brand-new-sequel")));
        QVERIFY(discovered->added.contains(legacy_stub.slug));

        // Full detail subject gets refreshed_at; newly discovered and legacy unsynced stubs stay
        // unrefreshed!
        QVERIFY((*repository_->anime(root_slug))->refreshedAt.isValid());
        const auto stub = repository_->anime(QStringLiteral("brand-new-sequel"));
        QVERIFY(stub && *stub);
        QVERIFY(!(*stub)->refreshedAt.isValid());
        QVERIFY(!(*repository_->anime(legacy_stub.slug))->refreshedAt.isValid());
        // Already-refreshed synced neighbor preserves its timestamp.
        QCOMPARE((*repository_->anime(already_refreshed.slug))->refreshedAt, existing_before);
        // Unrefreshed members query returns only the unexpanded stubs.
        const auto unrefreshed = repository_->unrefreshedFranchiseMembers(root_slug);
        QVERIFY(unrefreshed);
        QCOMPARE(*unrefreshed, (QStringList{QStringLiteral("brand-new-sequel"), legacy_stub.slug}));
    }

    void bfsFranchiseExpansionWalksFourSeasonChainAndRespectsExclusionsAndCycles() {
        // Chain S4 -> S3 -> S2 <-> S1 (with cycle S1 <-> S2), plus S4 -> S5 excluded by user.
        auto s4 = frieren();
        s4.slug = QStringLiteral("kingdom-s4");
        s4.title = QStringLiteral("Kingdom 4th Season");
        QVERIFY(repository_->saveSnapshot(s4, false));
        QVERIFY(repository_->setInLibrary(s4.slug, true));
        QVERIFY(repository_->createFranchise(QStringLiteral("Kingdom"), s4.slug));

        auto s5 = frieren();
        s5.slug = QStringLiteral("kingdom-s5");
        s5.title = QStringLiteral("Kingdom 5th Season");
        QVERIFY(repository_->saveSnapshot(s5, false));
        QVERIFY(repository_->setInLibrary(s5.slug, true));
        QVERIFY(repository_->removePersonalRecord(s5.slug)); // adds to personal_exclusion

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/kingdom-s4",
                    animeJsonWithRelations(
                        QStringLiteral("kingdom-s4"), QStringLiteral("Kingdom 4th Season"),
                        {{QStringLiteral("PREQUEL"), QStringLiteral("kingdom-s3")},
                         {QStringLiteral("SEQUEL"), QStringLiteral("kingdom-s5")}}));
        server.json("/api/v1/anime/kingdom-s3",
                    animeJsonWithRelations(
                        QStringLiteral("kingdom-s3"), QStringLiteral("Kingdom 3rd Season"),
                        {{QStringLiteral("PREQUEL"), QStringLiteral("kingdom-s2")},
                         {QStringLiteral("SEQUEL"), QStringLiteral("kingdom-s4")}}));
        server.json("/api/v1/anime/kingdom-s2",
                    animeJsonWithRelations(
                        QStringLiteral("kingdom-s2"), QStringLiteral("Kingdom 2nd Season"),
                        {{QStringLiteral("PREQUEL"), QStringLiteral("kingdom-s1")},
                         {QStringLiteral("SEQUEL"), QStringLiteral("kingdom-s3")}}));
        server.json(
            "/api/v1/anime/kingdom-s1",
            animeJsonWithRelations(QStringLiteral("kingdom-s1"), QStringLiteral("Kingdom"),
                                   {{QStringLiteral("SEQUEL"), QStringLiteral("kingdom-s2")}}));
        for (const auto& slug : {"kingdom-s4", "kingdom-s3", "kingdom-s2", "kingdom-s1"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .franchiseExpansionSpacing = std::chrono::milliseconds{10},
            .maxFranchiseExpansionSlugs = 64,
        });

        service.refresh(s4.slug);

        // One BFS wave discovers and refreshes S4 -> S3 -> S2 -> S1 completely!
        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("kingdom-s1")) &&
                (*repository_->anime(QStringLiteral("kingdom-s1")))->refreshedAt.isValid() &&
                !service.isRefreshing(QStringLiteral("kingdom-s1")),
            5000);
        // Wait briefly to guarantee cycles (S1 <-> S2 <-> S3 <-> S4) do not keep looping.
        QTest::qWait(80);

        for (const auto& slug : {QStringLiteral("kingdom-s4"), QStringLiteral("kingdom-s3"),
                                 QStringLiteral("kingdom-s2"), QStringLiteral("kingdom-s1")}) {
            const auto rec = repository_->anime(slug);
            QVERIFY(rec && *rec);
            QVERIFY2((*rec)->inLibrary, qPrintable(slug));
            QVERIFY2((*rec)->refreshedAt.isValid(), qPrintable(slug));
            QCOMPARE(server.count("/api/v1/anime/" + slug.toUtf8()), 1);
        }
        // Excluded S5 was NEVER re-admitted or fetched!
        QVERIFY(!inLibrary(s5.slug));
        QCOMPARE(server.count("/api/v1/anime/kingdom-s5"), 0);
        const auto groups = repository_->franchises();
        QCOMPARE(groups->size(), 1);
        QCOMPARE(groups->first().members,
                 (QStringList{QStringLiteral("kingdom-s1"), QStringLiteral("kingdom-s2"),
                              QStringLiteral("kingdom-s3"), QStringLiteral("kingdom-s4")}));
    }

    void sweepPrioritizesUnexpandedStubsAndCancelsPreviousSweepQueue() {
        const auto now_ms = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
        const auto days_ago = [now_ms](qint64 days) {
            return now_ms - days * 24LL * 3600LL * 1000LL;
        };
        const auto seed = [&](const QString& slug, std::optional<qint64> refreshed_ms,
                              bool archived = false) {
            auto record = frieren();
            record.slug = slug;
            record.title = slug;
            record.status = api::AnimeStatus::Finished;
            QVERIFY(repository_->saveSnapshot(record, false));
            QVERIFY(repository_->setInLibrary(slug, true));
            if (archived) {
                QVERIFY(repository_->setArchived(slug, true));
            }
            if (refreshed_ms) {
                QVERIFY(database_->run(
                    QStringLiteral("UPDATE anime SET refreshed_at = ? WHERE slug = ?"),
                    {*refreshed_ms, slug}));
            }
        };

        // Unexpanded archived stub (NULL), zero-timestamp stub (0), and older stale finished anime.
        seed(QStringLiteral("stub-null-archived"), std::nullopt, true);
        seed(QStringLiteral("stub-zero"), 0, false);
        seed(QStringLiteral("stale-older"), days_ago(30), false);
        seed(QStringLiteral("stale-newer"), days_ago(15), false);

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        QStringList fetch_order;
        for (const auto& slug : {QStringLiteral("stub-null-archived"), QStringLiteral("stub-zero"),
                                 QStringLiteral("stale-older"), QStringLiteral("stale-newer")}) {
            const QByteArray body = animeJsonWithRelations(slug, slug, {});
            server.route("GET", "/api/v1/anime/" + slug.toUtf8(),
                         [&, slug, body](const testing::HttpTestServer::Request&) {
                             fetch_order.append(slug);
                             return testing::HttpTestServer::Response{.status = 200, .body = body};
                         });
            server.json("/api/v1/anime/" + slug.toUtf8() + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .sweepSpacing = std::chrono::milliseconds{25},
            .finishedSweepSpacing = std::chrono::milliseconds{25},
            .finishedRefreshAge = std::chrono::hours(24 * 7),
            .finishedSweepBatch = 1,
        });

        // Re-invoking sweep() immediately cancels the first sweep's pending queue so nothing
        // duplicates or overlaps.
        service.sweep();
        service.sweep();

        QTRY_COMPARE_WITH_TIMEOUT(fetch_order.size(), 3, 3000);
        QTest::qWait(80);
        QCOMPARE(fetch_order.size(), 3);
        // Both unexpanded stubs (non-archived stub-zero, then archived stub-null-archived) run
        // BEFORE normal 7-day stale rotation (stale-older, batch=1).
        QCOMPARE(fetch_order,
                 (QStringList{QStringLiteral("stub-zero"), QStringLiteral("stub-null-archived"),
                              QStringLiteral("stale-older")}));
        QCOMPARE(server.count("/api/v1/anime/stale-newer"), 0);
    }

    void relocateFilesRunsAtomicallyStandaloneViaSavepoint() {
        const auto slug = frieren().slug;
        const auto root = QDir::rootPath() + QStringLiteral("Anime/");
        const auto old_dir = root + QStringLiteral("old-folder");
        const auto new_dir = root + QStringLiteral("new-folder");
        const auto old_file = old_dir + QStringLiteral("/ep1.mp4");
        const auto new_file = new_dir + QStringLiteral("/ep1.mp4");
        QVERIFY(repository_->setEpisodeFile(slug, 1, old_file, 100));

        // Fail halfway through (after media_file is updated, before episode is updated):
        // standalone relocateFiles() MUST roll back media_file atomically!
        QVERIFY(database_->run(QStringLiteral(
            "CREATE TRIGGER fail_episode_relocate BEFORE UPDATE OF file_path ON episode BEGIN "
            "SELECT RAISE(ABORT, 'simulated failure'); END")));
        const auto failed = repository_->relocateFiles(old_dir, new_dir);
        QVERIFY(!failed);
        QCOMPARE(repository_->episodeLocations(slug, 1)->first().path, old_file);
        QCOMPARE((*repository_->episode(slug, 1))->filePath, old_file);

        // Once the failure is gone, standalone relocateFiles() commits cleanly.
        QVERIFY(database_->run(QStringLiteral("DROP TRIGGER fail_episode_relocate")));
        const auto moved = repository_->relocateFiles(old_dir, new_dir);
        QVERIFY2(moved, why(moved));
        QCOMPARE(*moved, 1);
        QCOMPARE(repository_->episodeLocations(slug, 1)->first().path, new_file);
        QCOMPARE((*repository_->episode(slug, 1))->filePath, new_file);
    }

    void bfsExpandsFullChainFromSingleStandaloneFollowedAnimeAndUpdatesTitle() {
        // Chain S1 <-> S2 <-> S3 <-> S4 <-> S5 <-> S6 with NO pre-existing franchise.
        // Adding ONLY S6 (a single standalone followed anime) must immediately create a franchise,
        // promote S5, walk S5..S1 in one BFS wave, converge the auto-franchise title to S1 (2020),
        // and emit a single per-franchise notification once the wave settles.
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/chain-s6",
                    animeJsonWithRelations(
                        QStringLiteral("chain-s6"), QStringLiteral("Chain S6"),
                        {{QStringLiteral("PREQUEL"), QStringLiteral("chain-s5")}}, {},
                        QStringLiteral("FINISHED"), QStringLiteral("2026-04-01T00:00:00.000Z")));
        server.json("/api/v1/anime/chain-s5",
                    animeJsonWithRelations(QStringLiteral("chain-s5"), QStringLiteral("Chain S5"),
                                           {{QStringLiteral("PREQUEL"), QStringLiteral("chain-s4")},
                                            {QStringLiteral("SEQUEL"), QStringLiteral("chain-s6")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2025-04-01T00:00:00.000Z")));
        server.json("/api/v1/anime/chain-s4",
                    animeJsonWithRelations(QStringLiteral("chain-s4"), QStringLiteral("Chain S4"),
                                           {{QStringLiteral("PREQUEL"), QStringLiteral("chain-s3")},
                                            {QStringLiteral("SEQUEL"), QStringLiteral("chain-s5")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2024-04-01T00:00:00.000Z")));
        server.json("/api/v1/anime/chain-s3",
                    animeJsonWithRelations(QStringLiteral("chain-s3"), QStringLiteral("Chain S3"),
                                           {{QStringLiteral("PREQUEL"), QStringLiteral("chain-s2")},
                                            {QStringLiteral("SEQUEL"), QStringLiteral("chain-s4")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2023-04-01T00:00:00.000Z")));
        server.json("/api/v1/anime/chain-s2",
                    animeJsonWithRelations(QStringLiteral("chain-s2"), QStringLiteral("Chain S2"),
                                           {{QStringLiteral("PREQUEL"), QStringLiteral("chain-s1")},
                                            {QStringLiteral("SEQUEL"), QStringLiteral("chain-s3")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2022-04-01T00:00:00.000Z")));
        server.json("/api/v1/anime/chain-s1",
                    animeJsonWithRelations(QStringLiteral("chain-s1"), QStringLiteral("Chain S1"),
                                           {{QStringLiteral("SEQUEL"), QStringLiteral("chain-s2")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2020-04-01T00:00:00.000Z")));
        for (const auto& slug :
             {"chain-s6", "chain-s5", "chain-s4", "chain-s3", "chain-s2", "chain-s1"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .franchiseExpansionSpacing = std::chrono::milliseconds{10},
            .maxFranchiseExpansionSlugs = 64,
        });
        QSignalSpy notified(&service, &LibraryService::newFranchiseMembers);

        auto s6 = frieren();
        s6.slug = QStringLiteral("chain-s6");
        s6.title = QStringLiteral("Chain S6");
        s6.startYear = 2026;
        QVERIFY(service.add(s6));

        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("chain-s1")) &&
                (*repository_->anime(QStringLiteral("chain-s1")))->refreshedAt.isValid() &&
                !service.isRefreshing(QStringLiteral("chain-s1")) && notified.size() == 1,
            5000);
        QTest::qWait(80);

        const auto groups = repository_->franchises();
        QCOMPARE(groups->size(), 1);
        QCOMPARE(groups->first().title, QStringLiteral("Chain S1"));
        QCOMPARE(groups->first().members,
                 (QStringList{QStringLiteral("chain-s1"), QStringLiteral("chain-s2"),
                              QStringLiteral("chain-s3"), QStringLiteral("chain-s4"),
                              QStringLiteral("chain-s5"), QStringLiteral("chain-s6")}));
        QCOMPARE(notified.size(), 1);
        auto added = notified.first().first().toStringList();
        added.sort();
        QCOMPARE(added, (QStringList{QStringLiteral("chain-s1"), QStringLiteral("chain-s2"),
                                     QStringLiteral("chain-s3"), QStringLiteral("chain-s4"),
                                     QStringLiteral("chain-s5")}));
    }

    void standaloneLegacyCachedNeighborsHealOnSweepAndEmitOneNoticePerFranchise() {
        // Exact reproducer of Duardo's v0.7.0 DB: two standalone followed anime with pre-v0.7.0
        // cached non-library prequels (in_library = 0, refreshed_at stamped, episodes_synced_at
        // NULL), plus a manually created franchise whose custom title must never be overwritten.
        auto k5 = frieren();
        k5.slug = QStringLiteral("kanojo-5th");
        k5.title = QStringLiteral("Kanojo, Okarishimasu 5th Season");
        k5.startYear = 2026;
        QVERIFY(repository_->saveSnapshot(k5, true));
        QVERIFY(repository_->setInLibrary(k5.slug, true));

        auto k4 = frieren();
        k4.slug = QStringLiteral("kanojo-4th");
        k4.title = QStringLiteral("Kanojo, Okarishimasu 4th Season");
        k4.startYear = 2025;
        QVERIFY(
            repository_->saveSnapshot(k4, true)); // legacy stub: refreshed_at set, episodes NULL

        auto t2 = frieren();
        t2.slug = QStringLiteral("tensei-ken-2");
        t2.title = QStringLiteral("Tensei shitara Ken deshita II");
        t2.startYear = 2026;
        QVERIFY(repository_->saveSnapshot(t2, true));
        QVERIFY(repository_->setInLibrary(t2.slug, true));

        auto t1 = frieren();
        t1.slug = QStringLiteral("tensei-ken-1");
        t1.title = QStringLiteral("Tensei shitara Ken deshita");
        t1.startYear = 2022;
        QVERIFY(repository_->saveSnapshot(t1, true)); // legacy stub

        // Manual custom-named franchise (must keep its custom title even when an earlier prequel
        // joins).
        auto custom_s2 = frieren();
        custom_s2.slug = QStringLiteral("custom-s2");
        custom_s2.title = QStringLiteral("Custom Show S2");
        custom_s2.startYear = 2025;
        QVERIFY(repository_->saveSnapshot(custom_s2, true));
        QVERIFY(repository_->setInLibrary(custom_s2.slug, true));
        QVERIFY(repository_->createFranchise(QStringLiteral("Mi nombre manual"), custom_s2.slug));

        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO anime_relation(source_slug, target_slug) VALUES (?, ?)"),
            {k5.slug, k4.slug}));
        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO anime_relation(source_slug, target_slug) VALUES (?, ?)"),
            {t2.slug, t1.slug}));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json(
            "/api/v1/anime/kanojo-4th",
            animeJsonWithRelations(
                QStringLiteral("kanojo-4th"), QStringLiteral("Kanojo, Okarishimasu 4th Season"),
                {{QStringLiteral("PREQUEL"), QStringLiteral("kanojo-1st")},
                 {QStringLiteral("SEQUEL"), QStringLiteral("kanojo-5th")}},
                {}, QStringLiteral("FINISHED"), QStringLiteral("2025-07-05T00:00:00.000Z")));
        server.json("/api/v1/anime/kanojo-1st",
                    animeJsonWithRelations(
                        QStringLiteral("kanojo-1st"), QStringLiteral("Kanojo, Okarishimasu"),
                        {{QStringLiteral("SEQUEL"), QStringLiteral("kanojo-4th")}}, {},
                        QStringLiteral("FINISHED"), QStringLiteral("2020-07-11T00:00:00.000Z")));
        server.json("/api/v1/anime/tensei-ken-1",
                    animeJsonWithRelations(
                        QStringLiteral("tensei-ken-1"),
                        QStringLiteral("Tensei shitara Ken deshita"),
                        {{QStringLiteral("SEQUEL"), QStringLiteral("tensei-ken-2")}}, {},
                        QStringLiteral("FINISHED"), QStringLiteral("2022-10-05T00:00:00.000Z")));
        server.json("/api/v1/anime/custom-s2",
                    animeJsonWithRelations(
                        QStringLiteral("custom-s2"), QStringLiteral("Custom Show S2"),
                        {{QStringLiteral("PREQUEL"), QStringLiteral("custom-s1")}}, {},
                        QStringLiteral("FINISHED"), QStringLiteral("2025-01-01T00:00:00.000Z")));
        server.json("/api/v1/anime/custom-s1",
                    animeJsonWithRelations(
                        QStringLiteral("custom-s1"), QStringLiteral("Custom Show S1"),
                        {{QStringLiteral("SEQUEL"), QStringLiteral("custom-s2")}}, {},
                        QStringLiteral("FINISHED"), QStringLiteral("2018-01-01T00:00:00.000Z")));
        for (const auto& slug :
             {"kanojo-4th", "kanojo-1st", "tensei-ken-1", "custom-s2", "custom-s1"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .sweepSpacing = std::chrono::milliseconds{10},
            .finishedSweepSpacing = std::chrono::milliseconds{10},
            .franchiseExpansionSpacing = std::chrono::milliseconds{10},
        });
        QSignalSpy notified(&service, &LibraryService::newFranchiseMembers);

        service.sweep();

        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("kanojo-1st")) &&
                (*repository_->anime(QStringLiteral("kanojo-1st")))->refreshedAt.isValid() &&
                (*repository_->anime(QStringLiteral("tensei-ken-1")))->refreshedAt.isValid() &&
                notified.size() == 2,
            5000);
        QTest::qWait(80);

        // Two franchises expanded -> two separate notifications (one per franchise).
        QCOMPARE(notified.size(), 2);
        QList<QStringList> batches;
        for (const auto& sig : notified) {
            auto list = sig.first().toStringList();
            list.sort();
            batches.append(list);
        }
        QVERIFY(batches.contains(
            QStringList{QStringLiteral("kanojo-1st"), QStringLiteral("kanojo-4th")}));
        QVERIFY(batches.contains(QStringList{QStringLiteral("tensei-ken-1")}));

        // Auto-franchise titles converged to earliest seasons!
        const auto kanojo_group = repository_->franchiseForSlug(k5.slug);
        QVERIFY(kanojo_group && *kanojo_group);
        QCOMPARE((*kanojo_group)->title, QStringLiteral("Kanojo, Okarishimasu"));
        QCOMPARE((*kanojo_group)->members,
                 (QStringList{QStringLiteral("kanojo-1st"), QStringLiteral("kanojo-4th"),
                              QStringLiteral("kanojo-5th")}));

        const auto tensei_group = repository_->franchiseForSlug(t2.slug);
        QVERIFY(tensei_group && *tensei_group);
        QCOMPARE((*tensei_group)->title, QStringLiteral("Tensei shitara Ken deshita"));

        // Manual franchise retains its custom title even when an earlier prequel joins.
        service.refresh(custom_s2.slug);
        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("custom-s1")) &&
                (*repository_->anime(QStringLiteral("custom-s1")))->refreshedAt.isValid(),
            3000);
        const auto custom_group = repository_->franchiseForSlug(custom_s2.slug);
        QVERIFY(custom_group && *custom_group);
        QCOMPARE((*custom_group)->title, QStringLiteral("Mi nombre manual"));
    }

    void configurableSpinOffsAndAlternativesRescanAndKeepSummaryExcluded() {
        auto root = frieren();
        root.slug = QStringLiteral("base-show");
        root.title = QStringLiteral("Base Show");
        root.startYear = 2020;
        QVERIFY(repository_->saveSnapshot(root, true));
        QVERIFY(repository_->setInLibrary(root.slug, true));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/base-show",
                    animeJsonWithRelations(
                        QStringLiteral("base-show"), QStringLiteral("Base Show"),
                        {{QStringLiteral("SPIN_OFF"), QStringLiteral("base-spinoff")},
                         {QStringLiteral("ALTERNATIVE"), QStringLiteral("base-alt")},
                         {QStringLiteral("ALTERNATIVE_SETTING"), QStringLiteral("base-alt-world")},
                         {QStringLiteral("SUMMARY"), QStringLiteral("base-recap")},
                         {QStringLiteral("OTHER"), QStringLiteral("base-cm")}},
                        {}, QStringLiteral("FINISHED"),
                        QStringLiteral("2020-01-01T00:00:00.000Z")));
        for (const auto& slug : {"base-spinoff", "base-alt", "base-alt-world"}) {
            server.json(QByteArray("/api/v1/anime/") + slug,
                        animeJsonWithRelations(QString::fromLatin1(slug), QString::fromLatin1(slug),
                                               {}, {}, QStringLiteral("FINISHED"),
                                               QStringLiteral("2023-01-01T00:00:00.000Z")));
        }
        for (const auto& slug : {"base-show", "base-spinoff", "base-alt", "base-alt-world"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .sweepSpacing = std::chrono::milliseconds{10},
            .finishedSweepSpacing = std::chrono::milliseconds{10},
            .rescanSpacing = std::chrono::milliseconds{10},
            .franchiseExpansionSpacing = std::chrono::milliseconds{10},
        });

        // Default (both false): neither spin-off nor alternatives join.
        service.refresh(root.slug);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(root.slug), 3000);
        QTest::qWait(50);
        QVERIFY(!inLibrary(QStringLiteral("base-spinoff")));
        QVERIFY(!inLibrary(QStringLiteral("base-alt")));
        QVERIFY(!inLibrary(QStringLiteral("base-alt-world")));
        QVERIFY(!inLibrary(QStringLiteral("base-recap")));
        QVERIFY(!inLibrary(QStringLiteral("base-cm")));

        // Enable ONLY spin-offs -> rescan admits spin-off, leaves alternatives out.
        service.setRelationPolicy({.includeSpinOffs = true, .includeAlternatives = false});
        service.rescanForNewRelations();
        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("base-spinoff")) &&
                (*repository_->anime(QStringLiteral("base-spinoff")))->refreshedAt.isValid() &&
                !service.isRefreshing(QStringLiteral("base-spinoff")),
            3000);
        QTest::qWait(50);
        QVERIFY(!inLibrary(QStringLiteral("base-alt")));
        QVERIFY(!inLibrary(QStringLiteral("base-alt-world")));

        // Enable alternatives too -> rescan admits both ALTERNATIVE and ALTERNATIVE_SETTING,
        // while SUMMARY and OTHER stay excluded.
        service.setRelationPolicy({.includeSpinOffs = true, .includeAlternatives = true});
        service.rescanForNewRelations();
        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("base-alt")) && inLibrary(QStringLiteral("base-alt-world")) &&
                (*repository_->anime(QStringLiteral("base-alt")))->refreshedAt.isValid() &&
                (*repository_->anime(QStringLiteral("base-alt-world")))->refreshedAt.isValid(),
            3000);
        QVERIFY(!inLibrary(QStringLiteral("base-recap")));
        QVERIFY(!inLibrary(QStringLiteral("base-cm")));

        // Turning both back OFF keeps already admitted items untouched.
        service.setRelationPolicy({.includeSpinOffs = false, .includeAlternatives = false});
        service.refresh(root.slug);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(root.slug), 3000);
        QVERIFY(inLibrary(QStringLiteral("base-spinoff")));
        QVERIFY(inLibrary(QStringLiteral("base-alt")));
        QVERIFY(inLibrary(QStringLiteral("base-alt-world")));
    }

    void rateLimited429BacksOffAndCompletesBfsWithoutDroppingNodes() {
        auto s3 = frieren();
        s3.slug = QStringLiteral("rl-s3");
        s3.title = QStringLiteral("RL S3");
        s3.startYear = 2025;
        QVERIFY(repository_->saveSnapshot(s3, false));
        QVERIFY(repository_->setInLibrary(s3.slug, true));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/rl-s3",
                    animeJsonWithRelations(QStringLiteral("rl-s3"), QStringLiteral("RL S3"),
                                           {{QStringLiteral("PREQUEL"), QStringLiteral("rl-s2")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2025-01-01T00:00:00.000Z")));
        int s2_calls = 0;
        const QByteArray s2_body = animeJsonWithRelations(
            QStringLiteral("rl-s2"), QStringLiteral("RL S2"),
            {{QStringLiteral("PREQUEL"), QStringLiteral("rl-s1")},
             {QStringLiteral("SEQUEL"), QStringLiteral("rl-s3")}},
            {}, QStringLiteral("FINISHED"), QStringLiteral("2023-01-01T00:00:00.000Z"));
        server.route("GET", "/api/v1/anime/rl-s2", [&](const testing::HttpTestServer::Request&) {
            if (++s2_calls == 1) {
                return testing::HttpTestServer::Response{
                    .status = 429,
                    .body = R"({"status":429,"detail":"Rate limit exceeded"})",
                    .headers = {{"Retry-After", "1"}},
                };
            }
            return testing::HttpTestServer::Response{.status = 200, .body = s2_body};
        });
        server.json("/api/v1/anime/rl-s1",
                    animeJsonWithRelations(QStringLiteral("rl-s1"), QStringLiteral("RL S1"),
                                           {{QStringLiteral("SEQUEL"), QStringLiteral("rl-s2")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2021-01-01T00:00:00.000Z")));
        for (const auto& slug : {"rl-s3", "rl-s2", "rl-s1"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .franchiseExpansionSpacing = std::chrono::milliseconds{10},
            .defaultRateLimitBackoff = std::chrono::seconds{1},
        });

        service.refresh(s3.slug);

        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("rl-s1")) &&
                (*repository_->anime(QStringLiteral("rl-s1")))->refreshedAt.isValid() &&
                !service.isRefreshing(QStringLiteral("rl-s1")),
            5000);
        QCOMPARE(s2_calls, 2);
        const auto group = repository_->franchiseForSlug(s3.slug);
        QVERIFY(group && *group);
        QCOMPARE((*group)->title, QStringLiteral("RL S1"));
        QCOMPARE((*group)->members, (QStringList{QStringLiteral("rl-s1"), QStringLiteral("rl-s2"),
                                                 QStringLiteral("rl-s3")}));
    }

    void finishedDripRefreshesAllStaleOver24hOldestFirstAndSkipsFresh() {
        const auto now_ms = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
        const auto hours_ago = [now_ms](qint64 hours) { return now_ms - hours * 3600LL * 1000LL; };
        const auto seed = [&](const QString& slug, qint64 refreshed_ms) {
            auto record = frieren();
            record.slug = slug;
            record.title = slug;
            record.status = api::AnimeStatus::Finished;
            QVERIFY(repository_->saveSnapshot(record, true));
            QVERIFY(repository_->setInLibrary(slug, true));
            QVERIFY(
                database_->run(QStringLiteral("UPDATE anime SET refreshed_at = ? WHERE slug = ?"),
                               {refreshed_ms, slug}));
        };
        seed(QStringLiteral("stale-30h"), hours_ago(30));
        seed(QStringLiteral("stale-26h"), hours_ago(26));
        seed(QStringLiteral("fresh-12h"), hours_ago(12));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        QStringList order;
        for (const auto& slug : {QStringLiteral("stale-30h"), QStringLiteral("stale-26h"),
                                 QStringLiteral("fresh-12h")}) {
            const auto body = animeJsonWithRelations(slug, slug, {});
            server.route("GET", "/api/v1/anime/" + slug.toUtf8(),
                         [&, slug, body](const testing::HttpTestServer::Request&) {
                             order.append(slug);
                             return testing::HttpTestServer::Response{.status = 200, .body = body};
                         });
            server.json("/api/v1/anime/" + slug.toUtf8() + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .sweepSpacing = std::chrono::milliseconds{10},
            .finishedSweepSpacing = std::chrono::milliseconds{15},
            .finishedRefreshAge = std::chrono::hours(24),
            .finishedSweepBatch = 0, // unlimited smooth drip
        });

        service.sweep();
        QTRY_COMPARE_WITH_TIMEOUT(order.size(), 2, 3000);
        QTest::qWait(60);
        QCOMPARE(order, (QStringList{QStringLiteral("stale-30h"), QStringLiteral("stale-26h")}));
        QCOMPARE(server.count("/api/v1/anime/fresh-12h"), 0);
    }

    void resetLegacyRelationStubsOnceHealsPreBfsAutoMembersWithoutTouchingManualOrSynced() {
        const auto now_ms = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
        // Seed a franchise with:
        // 1) manual member with episodes_synced_at = NULL (must keep its refreshed_at)
        // 2) auto-added (manual = 0) synced member with episodes_synced_at set (must keep
        // refreshed_at) 3) legacy v0.6.2 auto-added (manual = 0) stub with refreshed_at = now &
        // episodes_synced_at = NULL
        auto manual_member = frieren();
        manual_member.slug = QStringLiteral("legacy-manual");
        manual_member.title = QStringLiteral("Legacy Manual");
        QVERIFY(repository_->saveSnapshot(manual_member, true));
        QVERIFY(repository_->setInLibrary(manual_member.slug, true));
        const auto fid = repository_->createFranchise(QStringLiteral("Legacy"), manual_member.slug);
        QVERIFY(fid);

        auto synced_auto = frieren();
        synced_auto.slug = QStringLiteral("legacy-synced-auto");
        synced_auto.title = QStringLiteral("Legacy Synced Auto");
        QVERIFY(repository_->saveSnapshot(synced_auto, true));
        QVERIFY(repository_->setInLibrary(synced_auto.slug, true));
        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO franchise_member(franchise_id, slug, included, manual) "
                           "VALUES (?, ?, 1, 0)"),
            {*fid, synced_auto.slug}));
        QVERIFY(
            database_->run(QStringLiteral("UPDATE anime SET episodes_synced_at = ? WHERE slug = ?"),
                           {now_ms, synced_auto.slug}));

        auto legacy_stub = frieren();
        legacy_stub.slug = QStringLiteral("legacy-stub");
        legacy_stub.title = QStringLiteral("Legacy Stub");
        QVERIFY(repository_->saveSnapshot(legacy_stub, true));
        QVERIFY(repository_->setInLibrary(legacy_stub.slug, true));
        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO franchise_member(franchise_id, slug, included, manual) "
                           "VALUES (?, ?, 1, 0)"),
            {*fid, legacy_stub.slug}));

        const auto first_reset = repository_->resetLegacyRelationStubsOnce();
        QVERIFY2(first_reset, why(first_reset));
        QCOMPARE(*first_reset, 1);
        QVERIFY((*repository_->anime(manual_member.slug))->refreshedAt.isValid());
        QVERIFY((*repository_->anime(synced_auto.slug))->refreshedAt.isValid());
        QVERIFY(!(*repository_->anime(legacy_stub.slug))->refreshedAt.isValid());

        // Second call is a no-op (tracked in `maintenance`), even if refreshed_at is stamped later.
        QVERIFY(database_->run(QStringLiteral("UPDATE anime SET refreshed_at = ? WHERE slug = ?"),
                               {now_ms, legacy_stub.slug}));
        const auto second_reset = repository_->resetLegacyRelationStubsOnce();
        QVERIFY2(second_reset, why(second_reset));
        QCOMPARE(*second_reset, 0);
        QVERIFY((*repository_->anime(legacy_stub.slug))->refreshedAt.isValid());
    }

    void unfollowedInLibraryWorkStaysOutDuringAutoFranchiseSecondPass() {
        // S2 (followed) links to S1 (non-library -> joins new auto-franchise) AND to `unfollowed`
        // (already in_library=1 with notify=0, auto_download=0 -> must stay out even during the
        // second-pass discoverFranchiseRelations() inside LibraryService::store()).
        auto s2 = frieren();
        s2.slug = QStringLiteral("uf-s2");
        s2.title = QStringLiteral("UF S2");
        s2.startYear = 2024;
        QVERIFY(repository_->saveSnapshot(s2, true));
        QVERIFY(repository_->setInLibrary(s2.slug, true));

        auto unfollowed = frieren();
        unfollowed.slug = QStringLiteral("uf-muted");
        unfollowed.title = QStringLiteral("UF Muted");
        unfollowed.startYear = 2023;
        QVERIFY(repository_->saveSnapshot(unfollowed, true));
        QVERIFY(repository_->setInLibrary(unfollowed.slug, true));
        QVERIFY(repository_->setFlag(unfollowed.slug, Flag::Notify, false));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json(
            "/api/v1/anime/uf-s2",
            animeJsonWithRelations(QStringLiteral("uf-s2"), QStringLiteral("UF S2"),
                                   {{QStringLiteral("PREQUEL"), QStringLiteral("uf-s1")},
                                    {QStringLiteral("SIDE_STORY"), QStringLiteral("uf-muted")}},
                                   {}, QStringLiteral("FINISHED"),
                                   QStringLiteral("2024-01-01T00:00:00.000Z")));
        server.json("/api/v1/anime/uf-s1",
                    animeJsonWithRelations(QStringLiteral("uf-s1"), QStringLiteral("UF S1"),
                                           {{QStringLiteral("SEQUEL"), QStringLiteral("uf-s2")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2022-01-01T00:00:00.000Z")));
        for (const auto& slug : {"uf-s2", "uf-s1"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({.franchiseExpansionSpacing = std::chrono::milliseconds{10}});

        service.refresh(s2.slug);
        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("uf-s1")) &&
                (*repository_->anime(QStringLiteral("uf-s1")))->refreshedAt.isValid() &&
                !service.isRefreshing(QStringLiteral("uf-s1")),
            3000);
        QTest::qWait(50);

        const auto group = repository_->franchiseForSlug(s2.slug);
        QVERIFY(group && *group);
        QCOMPARE((*group)->members,
                 (QStringList{QStringLiteral("uf-s1"), QStringLiteral("uf-s2")}));
        QVERIFY(!(*repository_->franchiseForSlug(unfollowed.slug)).has_value());
    }

    void autoDownloadOnlySeedExpandsFullMultiHopChain() {
        // S3 has notify=0, auto_download=1 (followed!). Promoted S2 inherits notify=0,
        // auto_download=0, yet BFS must continue through S2 to discover S1 and converge the title.
        auto s3 = frieren();
        s3.slug = QStringLiteral("ad-s3");
        s3.title = QStringLiteral("AD S3");
        s3.startYear = 2026;
        QVERIFY(repository_->saveSnapshot(s3, false));
        QVERIFY(repository_->setInLibrary(s3.slug, true));
        QVERIFY(repository_->setFlag(s3.slug, Flag::Notify, false));
        QVERIFY(repository_->setFlag(s3.slug, Flag::AutoDownload, true));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/ad-s3",
                    animeJsonWithRelations(QStringLiteral("ad-s3"), QStringLiteral("AD S3"),
                                           {{QStringLiteral("PREQUEL"), QStringLiteral("ad-s2")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2026-01-01T00:00:00.000Z")));
        server.json("/api/v1/anime/ad-s2",
                    animeJsonWithRelations(QStringLiteral("ad-s2"), QStringLiteral("AD S2"),
                                           {{QStringLiteral("PREQUEL"), QStringLiteral("ad-s1")},
                                            {QStringLiteral("SEQUEL"), QStringLiteral("ad-s3")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2024-01-01T00:00:00.000Z")));
        server.json("/api/v1/anime/ad-s1",
                    animeJsonWithRelations(QStringLiteral("ad-s1"), QStringLiteral("AD S1"),
                                           {{QStringLiteral("SEQUEL"), QStringLiteral("ad-s2")}},
                                           {}, QStringLiteral("FINISHED"),
                                           QStringLiteral("2022-01-01T00:00:00.000Z")));
        for (const auto& slug : {"ad-s3", "ad-s2", "ad-s1"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({.franchiseExpansionSpacing = std::chrono::milliseconds{10}});

        service.refresh(s3.slug);
        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("ad-s1")) &&
                (*repository_->anime(QStringLiteral("ad-s1")))->refreshedAt.isValid() &&
                !service.isRefreshing(QStringLiteral("ad-s1")),
            4000);

        const auto group = repository_->franchiseForSlug(s3.slug);
        QVERIFY(group && *group);
        QCOMPARE((*group)->title, QStringLiteral("AD S1"));
        QCOMPARE((*group)->members, (QStringList{QStringLiteral("ad-s1"), QStringLiteral("ad-s2"),
                                                 QStringLiteral("ad-s3")}));
        // Promoted installments must never auto-enable auto_download.
        QVERIFY(!(*repository_->anime(QStringLiteral("ad-s2")))->autoDownload);
        QVERIFY(!(*repository_->anime(QStringLiteral("ad-s1")))->autoDownload);
    }

    void rateLimited429OnEpisodesForUnvisitedSweepItemRetriesAndSyncsEpisodes() {
        auto stub = frieren();
        stub.slug = QStringLiteral("ep-429");
        stub.title = QStringLiteral("EP 429");
        QVERIFY(repository_->saveSnapshot(stub, false)); // unvisited: refreshed_at NULL
        QVERIFY(repository_->setInLibrary(stub.slug, true));

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/ep-429", animeJsonWithRelations(stub.slug, stub.title, {}));
        int ep_calls = 0;
        server.route(
            "GET", "/api/v1/anime/ep-429/episodes", [&](const testing::HttpTestServer::Request&) {
                if (++ep_calls == 1) {
                    return testing::HttpTestServer::Response{
                        .status = 429,
                        .body = R"({"status":429,"detail":"Rate limit exceeded"})",
                        .headers = {{"Retry-After", "1"}},
                    };
                }
                return testing::HttpTestServer::Response{.status = 200, .body = kOneEpisode};
            });

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .sweepSpacing = std::chrono::milliseconds{10},
            .finishedSweepSpacing = std::chrono::milliseconds{10},
            .franchiseExpansionSpacing = std::chrono::milliseconds{10},
            .defaultRateLimitBackoff = std::chrono::seconds{1},
        });

        service.sweep();
        QTRY_VERIFY_WITH_TIMEOUT(
            ep_calls == 2 && (*repository_->anime(stub.slug))->episodesSyncedAt.isValid(), 4000);
        QCOMPARE(repository_->episodes(stub.slug)->size(), 1);
    }

    void rescanUpgradesQueuedFinishedItemsAndShortensDripTimer() {
        const auto now_ms = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
        const auto stale_ms = now_ms - 30LL * 3600LL * 1000LL;
        for (const auto& slug : {QStringLiteral("drip-a"), QStringLiteral("drip-b")}) {
            auto rec = frieren();
            rec.slug = slug;
            rec.title = slug;
            rec.status = api::AnimeStatus::Finished;
            QVERIFY(repository_->saveSnapshot(rec, true));
            QVERIFY(repository_->setInLibrary(slug, true));
            QVERIFY(
                database_->run(QStringLiteral("UPDATE anime SET refreshed_at = ? WHERE slug = ?"),
                               {stale_ms, slug}));
        }

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/drip-a",
                    animeJsonWithRelations(QStringLiteral("drip-a"), QStringLiteral("drip-a"), {}));
        server.json("/api/v1/anime/drip-b",
                    animeJsonWithRelations(
                        QStringLiteral("drip-b"), QStringLiteral("drip-b"),
                        {{QStringLiteral("SPIN_OFF"), QStringLiteral("drip-b-spinoff")}}));
        server.json("/api/v1/anime/drip-b-spinoff",
                    animeJsonWithRelations(QStringLiteral("drip-b-spinoff"),
                                           QStringLiteral("drip-b-spinoff"), {}));
        for (const auto& slug : {"drip-a", "drip-b", "drip-b-spinoff"}) {
            server.json(QByteArray("/api/v1/anime/") + slug + "/episodes", kOneEpisode);
        }

        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .sweepSpacing = std::chrono::milliseconds{10},
            .finishedSweepSpacing = std::chrono::seconds(60), // very long drip timer
            .rescanSpacing = std::chrono::milliseconds{15},
            .finishedRefreshAge = std::chrono::hours(24),
            .finishedSweepBatch = 0,
            .franchiseExpansionSpacing = std::chrono::milliseconds{15},
        });

        // sweep() dispatches drip-a immediately and arms the 60 s timer for drip-b.
        service.sweep();
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/drip-a"), 1, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(QStringLiteral("drip-a")), 2000);
        QCOMPARE(server.count("/api/v1/anime/drip-b"), 0);

        // Enabling spin-offs & calling rescanForNewRelations() MUST promote drip-b out of Finished
        // and shorten the 60 s timer so drip-b + drip-b-spinoff complete within < 2 s!
        service.setRelationPolicy({.includeSpinOffs = true, .includeAlternatives = false});
        service.rescanForNewRelations();
        QTRY_VERIFY_WITH_TIMEOUT(
            inLibrary(QStringLiteral("drip-b-spinoff")) &&
                (*repository_->anime(QStringLiteral("drip-b-spinoff")))->refreshedAt.isValid(),
            3000);
    }

    // RED ZONE: the user's library, opened by this version for the first time.
    void migratesASchemaNineLibraryKeepingEveryRowAndAddingTheIndexes() {
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("library.sqlite3"));
        QStringList before;
        {
            auto opened = storage::Database::open(path);
            QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().message));
            auto& database = **opened;
            LibraryRepository repository(database);
            // A followed franchise of two seasons, one archived, with progress, files and a
            // download; a related work outside the library; episodes with thumbnails.
            for (const auto& [slug, title, year] :
                 {std::tuple{QStringLiteral("frieren"), QStringLiteral("Sousou no Frieren"), 2023},
                  std::tuple{QStringLiteral("frieren-2"), QStringLiteral("Sousou no Frieren 2"),
                             2026},
                  std::tuple{QStringLiteral("frieren-recap"), QStringLiteral("Frieren Recap"),
                             2024}}) {
                auto record = frieren();
                record.slug = slug;
                record.title = title;
                record.startYear = year;
                record.posterUrl = QUrl(QStringLiteral("https://cdn.example/posters/") + slug);
                record.backdropUrl = QUrl(QStringLiteral("https://cdn.example/backdrops/") + slug);
                QVERIFY(repository.saveSnapshot(record, true));
            }
            QVERIFY(repository.setInLibrary(QStringLiteral("frieren"), true));
            QVERIFY(repository.setInLibrary(QStringLiteral("frieren-2"), true));
            QVERIFY(repository.setArchived(QStringLiteral("frieren"), true));
            QVERIFY(repository.setFlag(QStringLiteral("frieren-2"), Flag::Favorite, true));
            QList<api::Episode> list;
            for (int number = 1; number <= 28; ++number) {
                list.append(
                    {.id = QString::number(number),
                     .number = static_cast<double>(number),
                     .title = QStringLiteral("Episodio %1").arg(number),
                     .imageUrl =
                         QUrl(QStringLiteral("https://cdn.example/thumbs/%1.webp").arg(number))});
            }
            QVERIFY(repository.syncEpisodes(QStringLiteral("frieren"), list, false));
            QVERIFY(repository.syncEpisodes(QStringLiteral("frieren-2"), list.mid(0, 4), true));
            QVERIFY(repository.setWatchedThrough(QStringLiteral("frieren"), 12));
            QVERIFY(repository.setWatchState(QStringLiteral("frieren"), 13, WatchState::Watching,
                                             61'000, 1'440'000));
            QVERIFY(repository.setEpisodeFile(QStringLiteral("frieren"), 13,
                                              dir.filePath(QStringLiteral("Frieren - 13.mp4")),
                                              734'003'200));
            for (const auto* target : {"frieren-2", "frieren-recap"}) {
                QVERIFY(database.run(QStringLiteral("INSERT INTO anime_relation (source_slug, "
                                                    "target_slug) VALUES ('frieren', ?)"),
                                     {QString::fromLatin1(target)}));
            }
            const auto franchise = repository.createFranchise(QStringLiteral("Sousou no Frieren"));
            QVERIFY(franchise);
            QVERIFY(repository.setFranchiseMember(*franchise, QStringLiteral("frieren"), true));
            QVERIFY(repository.setFranchiseMember(*franchise, QStringLiteral("frieren-2"), true));
            QVERIFY(database.run(
                QStringLiteral("INSERT INTO download (slug, number, anime_title, state, "
                               "target_path, queue_order, created_at, updated_at) VALUES (?, ?, "
                               "?, 'paused', ?, 1, 1000, 1000)"),
                {QStringLiteral("frieren-2"), 3, QStringLiteral("Sousou no Frieren 2"),
                 dir.filePath(QStringLiteral("Frieren 2 - 03"))}));
            // Back to schema 9 as 0.7.1 left it: its tables, without what came later.
            dropSinceSchemaEleven(database);
            for (const auto& index : kNewIndexes) {
                QVERIFY(database.run(QStringLiteral("DROP INDEX %1").arg(index)));
            }
            QVERIFY(database.run(QStringLiteral("PRAGMA user_version = 9")));
            before = dump(database);
        }
        QVERIFY(before.size() > 40);
        const auto copy = path + QStringLiteral(".schema-9.bak");
        QVERIFY(!QFileInfo::exists(copy));
        // An update cut while it wrote the copy: what it left is not taken for one.
        QFile partial(copy + QStringLiteral(".tmp"));
        QVERIFY(partial.open(QIODevice::WriteOnly) && partial.write("SQLite format 3") > 0);
        partial.close();

        auto opened = storage::Database::open(path);
        QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().message));
        auto& database = **opened;
        QCOMPARE(database.schemaVersion(), 13);
        QCOMPARE(dump(database), before);
        const auto indexes = indexesOf(database);
        for (const auto& index : kNewIndexes) {
            QVERIFY2(indexes.contains(index), qPrintable(index));
        }
        // The library as it was stays beside it, at its own version and with every row.
        QVERIFY(QFileInfo::exists(copy));
        QVERIFY(!QFileInfo::exists(partial.fileName()));
        {
            auto raw = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("nine"));
            raw.setDatabaseName(copy);
            QVERIFY(raw.open());
            QSqlQuery query(raw);
            QVERIFY(query.exec(QStringLiteral("PRAGMA user_version")) && query.next());
            QCOMPARE(query.value(0).toInt(), 9);
            query.finish();
            raw.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("nine"));
        {
            auto saved = storage::Database::open(copy);
            QVERIFY(saved);
            // Opening the copy migrates the copy; its rows are what the library had.
            QCOMPARE(dump(**saved), before);
        }
        // The history starts with what was watched, when it was; nothing in progress.
        auto viewings = database.run(QStringLiteral(
            "SELECT v.number, v.source, v.ended_at = e.state_at, v.ended_at - v.started_at = "
            "v.watched_ms, v.finished FROM viewing v JOIN episode e USING (slug, number) WHERE "
            "v.slug = 'frieren' ORDER BY v.id"));
        QVERIFY(viewings);
        for (int number = 1; number <= 12; ++number) {
            QVERIFY(viewings->next());
            QCOMPARE(viewings->value(0).toDouble(), static_cast<double>(number));
            QCOMPARE(viewings->value(1).toString(), QStringLiteral("imported"));
            QVERIFY(viewings->value(2).toBool() && viewings->value(3).toBool());
            QVERIFY(viewings->value(4).toBool());
        }
        QVERIFY(!viewings->next());
        auto fresh = database.run(QStringLiteral(
            "SELECT COUNT(*) FROM anime WHERE score IS NULL AND note = '' AND audio IS NULL AND "
            "watch_later = 0 AND keep_ahead = 0"));
        QVERIFY(fresh && fresh->next());
        QVERIFY(fresh->value(0).toInt() > 2);
        LibraryRepository repository(database);
        // Followed as before, with nothing in "Ver más tarde" nor an audio of its own. The episode
        // left at 1:01 of 24:00 was only opened.
        QCOMPARE(repository.followedSlugs()->size(), 2);
        const auto upgraded = repository.entries(true);
        QVERIFY(upgraded);
        for (const auto& kept : *upgraded) {
            QVERIFY(kept.followed() && !kept.watchLater && !kept.audio);
        }
        QCOMPARE(repository.forgetFalseStartsOnce().value(), 1);
        const auto entry = repository.entry(QStringLiteral("frieren"));
        QVERIFY(entry && *entry);
        QVERIFY((*entry)->archived);
        QCOMPARE((*entry)->watchedEpisodes, 12);
        QCOMPARE((*entry)->resumeNumber, std::optional<double>(13));
        QCOMPARE(repository.franchises()->size(), 1);
        QCOMPARE(repository.franchises()->first().members,
                 (QStringList{QStringLiteral("frieren"), QStringLiteral("frieren-2")}));
    }

#ifdef Q_OS_WIN
    // Another program (an antivirus, a sync client) holds the copy being made before an update:
    // a moment of it is waited for; more says so, and leaves the library as it was. Elsewhere an
    // open file can be renamed and removed.
    void preMigrationCopyHeldByAnotherProgram() {
        const auto old_library = [](const QString& path) {
            auto opened = storage::Database::open(path);
            QVERIFY(opened);
            dropSinceSchemaEleven(**opened);
            for (const auto& index : kNewIndexes) {
                QVERIFY((*opened)->run(QStringLiteral("DROP INDEX %1").arg(index)));
            }
            QVERIFY((*opened)->run(QStringLiteral("PRAGMA user_version = 9")));
        };
        QTemporaryDir dir;
        const auto path = dir.filePath(QStringLiteral("library.sqlite3"));
        const auto copy = path + QStringLiteral(".schema-9.bak");
        const auto partial = copy + QStringLiteral(".tmp");
        old_library(path);
        {
            // What an earlier attempt left, held for good. Qt opens files without letting others
            // rename or remove them.
            QFile held(partial);
            QVERIFY(held.open(QIODevice::ReadWrite) && held.write("SQLite format 3") > 0 &&
                    held.flush());
            QElapsedTimer clock;
            clock.start();
            const auto opened = storage::Database::open(path);
            QVERIFY(!opened);
            QVERIFY2(opened.error().message.contains(QStringLiteral("is busy")),
                     qPrintable(opened.error().message));
            QVERIFY2(clock.elapsed() >= 1000 && clock.elapsed() < 4000,
                     qPrintable(QString::number(clock.elapsed())));
            QVERIFY(!QFileInfo::exists(copy));

            // Held only for a moment.
            std::unique_ptr<QThread> release(QThread::create([&held] {
                QThread::msleep(300);
                held.close();
            }));
            release->start();
            const auto later = storage::Database::open(path);
            QVERIFY(release->wait());
            QVERIFY2(later, why(later));
            QCOMPARE((*later)->schemaVersion(), 13);
            QVERIFY(QFileInfo::exists(copy));
            QVERIFY(!QFileInfo::exists(partial));
        }
        // Held between being written and being named: whoever opens it as soon as it appears.
        const auto hold_new = [&](int milliseconds) {
            return std::unique_ptr<QThread>(QThread::create([partial, milliseconds] {
                QFile held(partial);
                while (!held.open(QIODevice::ReadOnly)) {
                    if (QThread::currentThread()->isInterruptionRequested()) {
                        return;
                    }
                }
                QThread::msleep(milliseconds);
            }));
        };
        for (const bool for_good : {false, true}) {
            QVERIFY(QFile::remove(path) && QFile::remove(copy));
            old_library(path);
            auto holder = hold_new(for_good ? 5000 : 300);
            holder->start();
            const auto opened = storage::Database::open(path);
            holder->requestInterruption();
            QCOMPARE(QFileInfo::exists(copy), !for_good);
            QCOMPARE(QFileInfo::exists(partial), for_good);
            if (for_good) {
                QVERIFY(!opened);
                QVERIFY2(opened.error().message.contains(QStringLiteral("is busy")),
                         qPrintable(opened.error().message));
            } else {
                QVERIFY2(opened, why(opened));
                QCOMPARE((*opened)->schemaVersion(), 13);
            }
            QVERIFY(holder->wait());
        }
        // Free again: the next start makes the copy and updates.
        const auto opened = storage::Database::open(path);
        QVERIFY2(opened, why(opened));
        QCOMPARE((*opened)->schemaVersion(), 13);
        QVERIFY(QFileInfo::exists(copy));
        QVERIFY(!QFileInfo::exists(partial));
    }
#endif

    // The lookups a background refresh and a broken image run use the schema-10 indexes.
    void indexesServeTheHotLookups() {
        const auto plans = QList<std::pair<QString, QString>>{
            {QStringLiteral("SELECT slug FROM anime WHERE in_library = 1 AND archived = 0"),
             QStringLiteral("anime_library")},
            {QStringLiteral("SELECT source_slug FROM anime_relation WHERE target_slug = ?"),
             QStringLiteral("anime_relation_target")},
            // As LibraryRepository::mediaOwners asks: by the URL, the library filter after it.
            {QStringLiteral("SELECT slug FROM anime WHERE +in_library = 1 AND (poster_url = ? OR "
                            "backdrop_url = ?)"),
             QStringLiteral("anime_backdrop")},
            {QStringLiteral("SELECT e.slug FROM episode e JOIN anime a ON a.slug = e.slug WHERE "
                            "+a.in_library = 1 AND e.image_url = ?"),
             QStringLiteral("episode_image")},
        };
        for (const auto& [sql, index] : plans) {
            const auto bindings = QVariantList(sql.count(u'?'), QStringLiteral("x"));
            const auto plan = queryPlan(*database_, sql, bindings);
            qInfo("%s\n    -> %s", qPrintable(sql), qPrintable(plan));
            QVERIFY2(plan.contains(index), qPrintable(plan));
        }
    }

    void unchangedRefreshSaysNothingAndAChangedOneNamesItsWork() {
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/sousou-no-frieren", fixture("anime.json"));
        server.json("/api/v1/anime/sousou-no-frieren/episodes", kOneEpisode);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        const auto refresh = [&] {
            service.refresh(slug);
            QVERIFY(service.isRefreshing(slug));
            QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(slug), 3000);
        };
        // The first answer brings what the snapshot lacked: the work changed.
        refresh();
        QSignalSpy changed(&service, &LibraryService::animeChanged);
        QSignalSpy listed(&service, &LibraryService::listChanged);
        QSignalSpy refreshed(&service, &LibraryService::refreshed);

        refresh();
        QCOMPARE(changed.size(), 0);
        QCOMPARE(listed.size(), 0);
        QCOMPARE(refreshed.size(), 1); // a page showing it still learns the refresh ended

        server.json("/api/v1/anime/sousou-no-frieren/episodes", kTwoEpisodes);
        refresh();
        QCOMPARE(changed.size(), 1);
        QCOMPARE(changed.first().first().toString(), slug);
        QCOMPARE(listed.size(), 0);
        QCOMPARE(refreshed.size(), 1); // announced once: animeChanged says it
    }

    // Refreshing a work also stores what its answer says of the related ones: each library work
    // that changed is announced then, once, as its own refresh later finds nothing new.
    void refreshAnnouncesTheRelatedWorksItUpdates() {
        const auto one = QStringLiteral("season-1");
        const auto two = QStringLiteral("season-2");
        const auto outside = QStringLiteral("recap");
        for (const auto& slug : {one, two, outside}) {
            auto record = frieren();
            record.slug = slug;
            record.title = slug;
            record.status = api::AnimeStatus::Airing;
            QVERIFY(repository_->saveSnapshot(record));
        }
        for (const auto& slug : {one, two}) {
            QVERIFY(repository_->setInLibrary(slug, true));
        }
        // The person took it out: linked, stored and never in the library.
        QVERIFY(repository_->removePersonalRecord(outside));
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        const auto serve = [&server](const QString& slug, const QString& title,
                                     const QList<QJsonObject>& related) {
            auto detail = QJsonDocument::fromJson(animeJsonWithRelations(slug, title, {})).object();
            auto data = detail.value(QStringLiteral("data")).toObject();
            QJsonArray relations;
            for (const auto& anime : related) {
                relations.append(QJsonObject{{QStringLiteral("kind"), QStringLiteral("SEQUEL")},
                                             {QStringLiteral("position"), 0},
                                             {QStringLiteral("anime"), anime}});
            }
            data.insert(QStringLiteral("relations"), relations);
            detail.insert(QStringLiteral("data"), data);
            server.json("/api/v1/anime/" + slug.toUtf8(),
                        QJsonDocument(detail).toJson(QJsonDocument::Compact));
            server.json("/api/v1/anime/" + slug.toUtf8() + "/episodes", kOneEpisode);
        };
        const auto summary = [](const QString& slug, const QString& title, const QString& poster) {
            return QJsonObject{{QStringLiteral("id"), slug},
                               {QStringLiteral("slug"), slug},
                               {QStringLiteral("title"), title},
                               {QStringLiteral("synopsis"), QJsonValue::Null},
                               {QStringLiteral("posterUrl"), poster},
                               {QStringLiteral("backdropUrl"), QJsonValue::Null},
                               {QStringLiteral("status"), QStringLiteral("FINISHED")},
                               {QStringLiteral("mature"), false}};
        };
        const auto poster = QStringLiteral("https://cdn.example/season-1-b.webp");
        serve(two, two,
              {summary(one, QStringLiteral("Season 1"), poster),
               summary(outside, QStringLiteral("Recap"), poster)});
        serve(one, QStringLiteral("Season 1"), {});
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        QStringList changed;
        QObject::connect(&service, &LibraryService::animeChanged, &service,
                         [&changed](const QString& slug) { changed.append(slug); });
        const auto refresh = [&](const QString& slug) {
            changed.clear();
            service.refresh(slug);
            QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(slug), 3000);
        };

        refresh(two);
        const auto stored = repository_->anime(one);
        QVERIFY(stored && *stored);
        QCOMPARE((*stored)->title, QStringLiteral("Season 1"));
        QCOMPARE((*stored)->status, api::AnimeStatus::Finished);
        QCOMPARE((*stored)->posterUrl, QUrl(poster));
        QCOMPARE(changed.count(one), 1);
        QCOMPARE(changed.count(two), 1);
        // Stored too, but not in the library: no one shows it.
        QCOMPARE((*repository_->anime(outside))->title, QStringLiteral("Recap"));
        QVERIFY(!inLibrary(outside));
        QCOMPARE(changed.size(), 2);

        // The same answer again changes nothing.
        refresh(two);
        QCOMPARE(changed, QStringList{});
    }

    void refreshOfAWorkOutsideTheLibrarySaysNothing() {
        const auto slug = frieren().slug;
        QVERIFY(!inLibrary(slug));
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/anime/sousou-no-frieren", fixture("anime.json"));
        server.json("/api/v1/anime/sousou-no-frieren/episodes", kTwoEpisodes);
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        QSignalSpy changed(&service, &LibraryService::animeChanged);
        QSignalSpy listed(&service, &LibraryService::listChanged);

        service.refresh(slug);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(slug), 3000);
        QCOMPARE(repository_->episodes(slug)->size(), 2); // stored all the same
        QCOMPARE(changed.size(), 0);
        QCOMPARE(listed.size(), 0);
    }

    // The finished drip of 0.7.1 keeps its cadence; a tick that finds nothing new says nothing.
    void finishedDripAnnouncesOnlyTheWorkThatChanged() {
        const auto stale = [&](const QString& slug) {
            const auto day_ago = QDateTime::currentDateTimeUtc().addDays(-2).toMSecsSinceEpoch();
            QVERIFY(
                database_->run(QStringLiteral("UPDATE anime SET refreshed_at = ? WHERE slug = ?"),
                               {day_ago, slug}));
        };
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        const QStringList slugs{QStringLiteral("drip-a"), QStringLiteral("drip-b")};
        for (const auto& slug : slugs) {
            auto record = frieren();
            record.slug = slug;
            record.title = slug;
            QVERIFY(repository_->saveSnapshot(record, true));
            QVERIFY(repository_->setInLibrary(slug, true));
            server.json("/api/v1/anime/" + slug.toUtf8(), animeJsonWithRelations(slug, slug, {}));
            server.json("/api/v1/anime/" + slug.toUtf8() + "/episodes", kOneEpisode);
        }
        QNetworkAccessManager network;
        api::ApiClient api(network, {.baseUrl = server.url(QStringLiteral("/api/v1/"))});
        LibraryService service(*repository_, api);
        service.setMaintenancePolicy({
            .sweepSpacing = std::chrono::milliseconds{10},
            .finishedSweepSpacing = std::chrono::milliseconds{15},
            .finishedRefreshAge = std::chrono::hours(24),
            .finishedSweepBatch = 0,
        });
        const auto drip = [&](int requests) {
            for (const auto& slug : slugs) {
                stale(slug);
            }
            service.sweep();
            QTRY_COMPARE_WITH_TIMEOUT(server.count("/api/v1/anime/drip-b"), requests, 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!service.isRefreshing(QStringLiteral("drip-b")), 3000);
            QTest::qWait(50);
        };
        drip(1); // the server's copy replaces the snapshot's
        QSignalSpy changed(&service, &LibraryService::animeChanged);
        QSignalSpy listed(&service, &LibraryService::listChanged);

        drip(2);
        QCOMPARE(server.count("/api/v1/anime/drip-a"), 2);
        QCOMPARE(changed.size(), 0);
        QCOMPARE(listed.size(), 0);

        server.json("/api/v1/anime/drip-b/episodes", kTwoEpisodes);
        drip(3);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(changed.first().first().toString(), QStringLiteral("drip-b"));
        QCOMPARE(listed.size(), 0);
    }

    void resyncingTheSameEpisodesWritesNothing() {
        const auto slug = frieren().slug;
        QList<api::Episode> list;
        for (int number = 1; number <= 50; ++number) {
            list.append({.id = QString::number(number),
                         .number = static_cast<double>(number),
                         .title = QStringLiteral("Episodio %1").arg(number)});
        }
        QVERIFY(repository_->syncEpisodes(slug, list, false));
        const auto digest = repository_->contentStamp(slug)->digest;
        const auto statements = database_->statementCount();
        const auto again = repository_->syncEpisodes(slug, list, true);
        QVERIFY(again);
        QVERIFY(again->isEmpty());
        // One read of what is stored and the sync time; no episode written again.
        QVERIFY2(database_->statementCount() - statements <= 3,
                 qPrintable(QString::number(database_->statementCount() - statements)));
        QCOMPARE(repository_->contentStamp(slug)->digest, digest);

        list[4].title = QStringLiteral("Otro título");
        list.append({.id = QStringLiteral("51"), .number = 51});
        const auto changed = repository_->syncEpisodes(slug, list, true);
        QVERIFY(changed);
        QCOMPARE(*changed, QList<double>{51});
        QCOMPARE((*repository_->episode(slug, 5))->title, QStringLiteral("Otro título"));
        QVERIFY((*repository_->episode(slug, 51))->isNew);
        QVERIFY(!(*repository_->episode(slug, 5))->isNew);
    }

    void rememberingRelatedWorksKeepsWhatIsSaved() {
        auto known = frieren();
        known.title = QStringLiteral("Otro título");
        auto related = frieren();
        related.slug = QStringLiteral("frieren-2");
        related.title = QStringLiteral("Sousou no Frieren 2");
        const auto added = repository_->rememberNew({known, related, AnimeRecord{}});
        QVERIFY2(added, why(added));
        QCOMPARE(*added, 1);
        QCOMPARE((*repository_->anime(frieren().slug))->title, frieren().title);
        QCOMPARE((*repository_->anime(QStringLiteral("frieren-2")))->title, related.title);
        QVERIFY(!inLibrary(QStringLiteral("frieren-2")));
    }

    void markingEverythingUnwatchedIsActivity() {
        const auto slug = frieren().slug;
        QVERIFY(repository_->setInLibrary(slug, true));
        QVERIFY(repository_->syncEpisodes(slug, episodes(3), false));
        QVERIFY(repository_->setWatchedThrough(slug, 3));
        QVERIFY(database_->run(
            QStringLiteral("UPDATE anime SET last_activity_at = 1000 WHERE slug = ?"), {slug}));
        const auto started = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();

        QVERIFY(repository_->setAllUnwatched(slug));
        auto query = database_->run(
            QStringLiteral("SELECT last_activity_at FROM anime WHERE slug = ?"), {slug});
        QVERIFY(query && query->next());
        QVERIFY2(query->value(0).toLongLong() >= started, qPrintable(query->value(0).toString()));
        QCOMPARE((*repository_->entry(slug))->watchedEpisodes, 0);
    }

    void franchisesListTheirIncludedMembersInOneRead() {
        for (const auto* slug : {"b-one", "b-two", "a-one", "lonely"}) {
            auto record = frieren();
            record.slug = QString::fromLatin1(slug);
            record.title = record.slug;
            QVERIFY(repository_->saveSnapshot(record));
        }
        const auto b = repository_->createFranchise(QStringLiteral("beta"));
        const auto a = repository_->createFranchise(QStringLiteral("Alpha"));
        const auto empty = repository_->createFranchise(QStringLiteral("gamma"));
        QVERIFY(a && b && empty);
        QVERIFY(repository_->setFranchiseMember(*b, QStringLiteral("b-two"), true));
        QVERIFY(repository_->setFranchiseMember(*b, QStringLiteral("b-one"), true));
        QVERIFY(repository_->setFranchiseMember(*a, QStringLiteral("a-one"), true));
        QVERIFY(repository_->setFranchiseMember(*b, QStringLiteral("b-two"), false));
        const auto statements = database_->statementCount();
        const auto list = repository_->franchises();
        QVERIFY(list);
        QCOMPARE(database_->statementCount() - statements, 1);
        QCOMPARE(list->size(), 3);
        QCOMPARE(list->at(0).title, QStringLiteral("Alpha"));
        QCOMPARE(list->at(0).members, QStringList{QStringLiteral("a-one")});
        QCOMPARE(list->at(1).title, QStringLiteral("beta"));
        QCOMPARE(list->at(1).members, QStringList{QStringLiteral("b-one")});
        QCOMPARE(list->at(2).title, QStringLiteral("gamma"));
        QVERIFY(list->at(2).members.isEmpty());
    }

    // The library as it is, and whether it is still so but for those works and what they brought.
    LibraryImage image() const {
        return *repository_->image();
    }
    bool only(const LibraryImage& before, const QStringList& added) const {
        return *repository_->onlyAdded(before, added);
    }

    // Whatever is said of a work, be it one that was there, one that joined or one that is only
    // remembered; once it is as it was, it is only as it was if nothing keeps that it was done.
    void anyChangeIsSeen() {
        const auto there = QStringLiteral("there");
        const auto joined = QStringLiteral("joined");
        const auto known = QStringLiteral("known");
        join(there);
        join(QStringLiteral("other"));
        join(known);
        QVERIFY(repository_->setInLibrary(known, false));
        QVERIFY(repository_->setWatchState(there, 1, WatchState::Watched));
        const auto before = image();
        join(joined);
        QVERIFY(repository_->syncEpisodes(joined, episodes(2), false));
        QVERIFY(only(before, {joined}));
        QVERIFY(!only(before, {}));
        const auto run = [&](const QString& sql, const QVariantList& values = {}) {
            const auto done = database_->run(sql, values);
            QVERIFY2(done, done ? "" : qPrintable(done.error().message));
        };
        // There and back, by the row alone.
        for (const auto& slug : {there, joined, known}) {
            for (const auto& [column, value] : {std::pair{"favorite", QVariant(1)},
                                                {"score", 7},
                                                {"note", QStringLiteral("Note")},
                                                {"audio", QStringLiteral("DUB")},
                                                {"watch_later", 1},
                                                {"keep_ahead", 2},
                                                {"auto_download", 1},
                                                {"last_activity_at", 5}}) {
                if (slug == joined && qstrcmp(column, "auto_download") == 0) {
                    continue; // by hand it leaves its mark, below; by itself it goes with it
                }
                const auto now = QStringLiteral("SELECT %1 FROM anime WHERE slug = ?")
                                     .arg(QLatin1StringView(column));
                const auto set = QStringLiteral("UPDATE anime SET %1 = ? WHERE slug = ?")
                                     .arg(QLatin1StringView(column));
                auto rows = database_->run(now, {slug});
                QVERIFY(rows && rows->next());
                const auto had = rows->value(0);
                rows->finish();
                run(set, {value, slug});
                QVERIFY2(!only(before, {joined}), column);
                run(set, {had, slug});
                QVERIFY2(only(before, {joined}), column);
            }
        }
        struct Act {
            const char* name;
            QString act;
            QString back;
        };
        for (const auto& [name, act, back] :
             {Act{"watched", QStringLiteral("UPDATE episode SET state = 2 WHERE slug = 'joined'"),
                  QStringLiteral("UPDATE episode SET state = 0 WHERE slug = 'joined'")},
              {"not watched", QStringLiteral("UPDATE episode SET state = 0 WHERE slug = 'there'"),
               QStringLiteral("UPDATE episode SET state = 2 WHERE slug = 'there'")},
              {"played",
               QStringLiteral("INSERT INTO viewing(id, slug, number, source, started_at, ended_at) "
                              "VALUES (9, 'there', 1, 'player', 1, 2)"),
               QStringLiteral("DELETE FROM viewing WHERE id = 9")},
              {"playlist",
               QStringLiteral("INSERT INTO up_next(position, slug, number, added_at) VALUES (1, "
                              "'joined', 1, 1)"),
               QStringLiteral("DELETE FROM up_next")},
              {"rule", QStringLiteral("INSERT INTO maintenance VALUES ('keep_ahead.bin/there', 1)"),
               QStringLiteral("DELETE FROM maintenance WHERE name = 'keep_ahead.bin/there'")},
              {"refused",
               QStringLiteral("INSERT INTO maintenance VALUES ('keep_ahead.skip/there/1', 1)"),
               QStringLiteral("DELETE FROM maintenance WHERE name = 'keep_ahead.skip/there/1'")},
              {"AniList",
               QStringLiteral("INSERT INTO anilist_match(slug, state, manual, checked_at) VALUES "
                              "('there', 'missing', 1, 1)"),
               QStringLiteral("DELETE FROM anilist_match")},
              {"download",
               QStringLiteral("INSERT INTO download(slug, number, anime_title, state, target_path, "
                              "queue_order, created_at, updated_at) VALUES ('joined', 1, '', "
                              "'queued', 'x', 1, 1, 1)"),
               QStringLiteral("DELETE FROM download")},
              {"relation",
               QStringLiteral("INSERT INTO anime_relation(source_slug, target_slug) VALUES "
                              "('there', 'other')"),
               QStringLiteral("DELETE FROM anime_relation")},
              {"out", QStringLiteral("INSERT INTO personal_exclusion VALUES ('known')"),
               QStringLiteral("DELETE FROM personal_exclusion WHERE slug = 'known'")},
              {"archived", QStringLiteral("UPDATE anime SET archived = 1 WHERE slug = 'there'"),
               QStringLiteral("UPDATE anime SET archived = 0 WHERE slug = 'there'")}}) {
            run(act);
            QVERIFY2(!only(before, {joined}), name);
            run(back);
            QVERIFY2(only(before, {joined}), name);
        }
        // What the catalog and AniList say by themselves is not the person's.
        run(QStringLiteral("UPDATE anime SET title = 'Another', synopsis = 'Another'"));
        run(QStringLiteral("INSERT INTO anilist_match(slug, state, checked_at) VALUES ('there', "
                           "'missing', 1)"));
        QVERIFY(only(before, {joined}));
        // By hand, done and taken back: it was done.
        QVERIFY(repository_->setFlag(joined, Flag::Notify, false));
        QVERIFY(repository_->setFlag(joined, Flag::Notify, true));
        QVERIFY(!only(before, {joined}));
        QVERIFY(repository_->setInLibrary(joined, false));
        QVERIFY(only(before, {joined}));
        // Gone, one that was there.
        QVERIFY(repository_->removePersonalRecord(there));
        QVERIFY(!only(before, {joined}));
    }

    // One of the works added is theirs already: it stays with those of its franchise, and the
    // others go.
    void whatIsTheirsStaysWithItsFranchise() {
        const auto name = [](const QString& saga, int season) {
            return QStringLiteral("%1-%2").arg(saga).arg(season);
        };
        const auto a = QStringLiteral("a");
        const auto b = QStringLiteral("b");
        const auto c = QStringLiteral("c");
        QStringList added{QStringLiteral("mine")}; // before the others joined
        join(added.first());
        const auto before = image().around;
        for (const auto& saga : {a, b, c}) {
            added += {name(saga, 1), name(saga, 2)};
            for (const int season : {1, 2}) {
                join(name(saga, season));
            }
            relate(name(saga, 1), name(saga, 2));
        }
        QVERIFY(repository_->groupLinkedWorks());
        QCOMPARE(repository_->franchises()->size(), 3);
        QVERIFY(repository_->setNote(name(a, 1), QStringLiteral("Note")));
        QVERIFY(repository_->importEpisodeFile(name(b, 2), 1, QStringLiteral("/b.mp4"), 5, false));
        auto out = *repository_->takeOut(added, before);
        out.sort();
        QCOMPARE(out, (QStringList{name(c, 1), name(c, 2)}));
        QCOMPARE(repository_->franchises()->size(), 2);
        QCOMPARE(*repository_->takeOut(added, before), QStringList());
        QCOMPARE(repository_->librarySlugs()->size(), 5);
    }

    // A work joins, and with it others of theirs that are one after another: undone, all of it is
    // as it was, name, members and relations.
    void puttingBackLeavesWhatWasThere() {
        const auto s = [](const char* slug) { return QString::fromLatin1(slug); };
        for (const auto* slug : {"first", "second", "after", "near"}) {
            join(s(slug));
        }
        join(s("linked"));
        QVERIFY(repository_->removePersonalRecord(s("linked")));
        QVERIFY(database_->run(
            QStringLiteral("UPDATE anime SET notify = 0, archived = 1 WHERE slug = 'linked'")));
        const auto theirs = repository_->createFranchise(s("Before"));
        const auto other = repository_->createFranchise(s("near"));
        QVERIFY(theirs && other);
        QVERIFY(repository_->setFranchiseMember(*theirs, s("first"), true)); // by hand
        group(*theirs, s("second"));
        group(*other, s("near"));
        relate(s("first"), s("linked"));
        const auto said = testing::everythingIn(*database_);
        const auto before = image();
        QVERIFY(repository_->join(s("linked"), LibraryRepository::By::App));
        QVERIFY(database_->run(QStringLiteral(
            "INSERT INTO episode(slug, number, known_at, is_new) VALUES ('linked', 1, 1, 1)")));
        join(s("brought"));
        for (const auto* slug : {"linked", "after", "brought"}) {
            group(*theirs, s(slug));
        }
        relate(s("linked"), s("brought"));
        relate(s("brought"), s("after"));
        QVERIFY(database_->run(QStringLiteral("UPDATE franchise SET title = 'linked' WHERE id = ?"),
                               {*theirs}));
        QVERIFY(only(before, {s("linked")}));
        // One that nobody linked brought another: that one is not of linking.
        QVERIFY(!only(before, {}));
        join(s("stranger"));
        QVERIFY(!only(before, {s("linked")}));
        group(*other, s("stranger"));
        QVERIFY(!only(before, {s("linked")}));
        QVERIFY(only(before, {s("linked"), s("stranger")}));
        const auto back = repository_->putBack(before);
        QVERIFY2(back, back ? "" : qPrintable(back.error().message));
        auto out = *back;
        out.sort();
        QCOMPARE(out, (QStringList{s("brought"), s("linked"), s("stranger")}));
        QCOMPARE(database_->run(QStringLiteral("SELECT 1 FROM episode WHERE is_new = 1"))->next(),
                 false);
        QVERIFY(!repository_->changeLog().joined(s("linked"))->has_value());
        // The episodes and the works it has heard of since are the catalog's.
        QVERIFY(database_->run(QStringLiteral("DELETE FROM episode")));
        QVERIFY(database_->run(
            QStringLiteral("DELETE FROM anime WHERE slug IN ('brought', 'stranger')")));
        COMPARE_LIBRARY(testing::everythingIn(*database_), said);
        QVERIFY(only(before, {}));
    }

    // Another connection writes between what a transaction reads and what it writes: it waits.
    void aTransactionWritesWhatItHasRead() {
        QTemporaryDir folder;
        const auto path = folder.filePath(QStringLiteral("library.sqlite3"));
        const auto mine = storage::Database::open(path);
        const auto other = storage::Database::open(path);
        QVERIFY(mine && other);
        QVERIFY((*other)->run(QStringLiteral("PRAGMA busy_timeout = 0")));
        const auto write = QStringLiteral("INSERT INTO maintenance(name, done_at) VALUES (?, 1)");
        const auto done = (*mine)->transaction([&]() -> storage::Stored<void> {
            auto read = (*mine)->run(QStringLiteral("SELECT name FROM maintenance"));
            if (!read) {
                return std::unexpected(read.error());
            }
            read->next();
            read->finish();
            const auto between = (*other)->run(write, {QStringLiteral("other")});
            if (between || !between.error().busy()) {
                return std::unexpected(storage::StorageError{QStringLiteral("it did not wait")});
            }
            auto written = (*mine)->run(write, {QStringLiteral("mine")});
            return written ? storage::Stored<void>() : std::unexpected(written.error());
        });
        QVERIFY2(done, done ? "" : qPrintable(done.error().message));
        QVERIFY((*other)->run(write, {QStringLiteral("other")}));
    }

    // Theirs from before are put in a franchise, or parted from one, by anything but what joined.
    void theirFranchisesAreTheirs() {
        const auto one = QStringLiteral("one");
        const auto two = QStringLiteral("two");
        const auto linked = QStringLiteral("linked");
        join(one);
        join(two);
        const auto mine = repository_->createFranchise(QStringLiteral("Mine"), one);
        QVERIFY(mine);
        join(QStringLiteral("three"));
        group(*mine, QStringLiteral("three"));
        relate(one, QStringLiteral("three"));
        const auto before = image();
        group(*mine, two); // by itself, and by nothing that joined
        QVERIFY(!only(before, {}));
        QVERIFY(database_->run(QStringLiteral("DELETE FROM franchise_member WHERE slug = 'two'")));
        QVERIFY(only(before, {}));
        join(linked);
        group(*mine, linked);
        QVERIFY(only(before, {linked}));
        group(*mine, two); // the one that joined is of it
        QVERIFY(only(before, {linked}));
        const auto apart = repository_->createFranchise(two);
        QVERIFY(apart);
        QVERIFY(!only(before, {linked}));
        QVERIFY(database_->run(QStringLiteral("DELETE FROM franchise WHERE id = ?"), {*apart}));
        QVERIFY(only(before, {linked}));
        // One the app had put there, and how it knew.
        QVERIFY(
            database_->run(QStringLiteral("DELETE FROM franchise_member WHERE slug = 'three'")));
        QVERIFY(!only(before, {linked}));
        group(*mine, QStringLiteral("three"));
        QVERIFY(database_->run(QStringLiteral("DELETE FROM anime_relation")));
        QVERIFY(!only(before, {linked}));
        relate(one, QStringLiteral("three"));
        QVERIFY(only(before, {linked}));
        // Left out of it by hand.
        QVERIFY(repository_->setFranchiseMember(*mine, one, false));
        QVERIFY(!only(before, {linked}));
        QVERIFY(repository_->setFranchiseMember(*mine, one, true));
        QVERIFY(only(before, {linked}));
        QVERIFY(repository_->setFranchiseMember(*mine, two, true));
        QVERIFY(!only(before, {linked}));
        QVERIFY(database_->run(QStringLiteral("DELETE FROM franchise WHERE id = ?"), {*mine}));
        QVERIFY(!only(before, {linked}));
        // One that had no works left.
        const auto empty = repository_->createFranchise(two);
        QVERIFY(empty && database_->run(QStringLiteral("DELETE FROM franchise_member")));
        const auto again = image();
        QVERIFY(only(again, {}));
        QVERIFY(database_->run(QStringLiteral("DELETE FROM franchise WHERE id = ?"), {*empty}));
        QVERIFY(!only(again, {}));
    }

    // It is done where the window is drawn: what it costs is the franchise's, not the library's.
    void takingOutAFranchiseLooksAtNoOther() {
        for (int other = 0; other < 300; ++other) {
            join(QStringLiteral("other-%1").arg(other));
        }
        const auto before = image().around;
        constexpr int kSeasons = 40;
        QStringList added;
        for (int season = 0; season < kSeasons; ++season) {
            added.append(QStringLiteral("season-%1").arg(season));
            join(added.last());
            if (season > 0) {
                relate(QStringLiteral("season-%1").arg(season - 1),
                       QStringLiteral("season-%1").arg(season));
            }
        }
        QVERIFY(repository_->groupLinkedWorks());
        const auto statements = database_->statementCount();
        const auto out = repository_->takeOut(added.first(1), before);
        const auto cost = database_->statementCount() - statements;
        QVERIFY(out);
        QCOMPARE(out->size(), kSeasons);
        QCOMPARE(repository_->librarySlugs()->size(), 300);
        QVERIFY(repository_->franchises()->isEmpty());
        QVERIFY2(cost < 3 * kSeasons, qPrintable(QString::number(cost)));
    }
};

QTEST_GUILESS_MAIN(LibraryRepositoryTest)
#include "library_repository_test.moc"
