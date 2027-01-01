#include "database.h"

#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <system_error>

namespace animehub::storage {
namespace {

// Each step moves the schema from version `index` to `index + 1`. Steps are append-only.
constexpr std::array kMigrations = {
    R"sql(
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
)sql",
    // An anime not started yet is already "pending": the flag goes.
    R"sql(
ALTER TABLE anime DROP COLUMN pending;
)sql",
    // Resuming all brings back only what pausing all stopped, not what was paused on its own.
    R"sql(
ALTER TABLE download ADD COLUMN paused_with_all INTEGER NOT NULL DEFAULT 0;
)sql",
    R"sql(
ALTER TABLE anime ADD COLUMN archived INTEGER NOT NULL DEFAULT 0;
ALTER TABLE episode ADD COLUMN source_episode_id TEXT NOT NULL DEFAULT '';
CREATE TABLE franchise (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    title TEXT NOT NULL
) STRICT;
CREATE TABLE franchise_member (
    franchise_id INTEGER NOT NULL REFERENCES franchise(id) ON DELETE CASCADE,
    slug TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    included INTEGER NOT NULL DEFAULT 1,
    manual INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY(franchise_id, slug)
) STRICT;
CREATE UNIQUE INDEX franchise_one_membership ON franchise_member(slug) WHERE included = 1;
CREATE TABLE media_file (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    path TEXT NOT NULL,
    path_key TEXT NOT NULL UNIQUE,
    size INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE TABLE episode_file (
    slug TEXT NOT NULL,
    number REAL NOT NULL,
    file_id INTEGER NOT NULL REFERENCES media_file(id) ON DELETE CASCADE,
    PRIMARY KEY(slug, number, file_id),
    FOREIGN KEY(slug, number) REFERENCES episode(slug, number) ON DELETE CASCADE
) STRICT;
ALTER TABLE download ADD COLUMN engine TEXT NOT NULL DEFAULT 'native';
ALTER TABLE download ADD COLUMN engine_endpoint TEXT NOT NULL DEFAULT '';
ALTER TABLE download ADD COLUMN engine_device TEXT NOT NULL DEFAULT '';
ALTER TABLE download ADD COLUMN engine_job_id INTEGER NOT NULL DEFAULT 0;
ALTER TABLE download ADD COLUMN engine_link_ids TEXT NOT NULL DEFAULT '[]';
ALTER TABLE download ADD COLUMN engine_submission TEXT NOT NULL DEFAULT '';
ALTER TABLE download ADD COLUMN engine_phase TEXT NOT NULL DEFAULT '';
ALTER TABLE download ADD COLUMN engine_destination TEXT NOT NULL DEFAULT '';
ALTER TABLE download ADD COLUMN remote_request_id TEXT NOT NULL DEFAULT '';
CREATE UNIQUE INDEX download_remote_episode ON download(remote_request_id, number, audio)
    WHERE remote_request_id <> '';
CREATE TABLE download_request_receipt (
    remote_request_id TEXT NOT NULL,
    number REAL NOT NULL,
    audio TEXT NOT NULL,
    slug TEXT NOT NULL,
    task_id INTEGER NOT NULL,
    PRIMARY KEY(remote_request_id, number, audio)
) STRICT;
)sql",
    R"sql(
CREATE TABLE anime_relation (
    source_slug TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    target_slug TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    PRIMARY KEY(source_slug, target_slug)
) STRICT;
CREATE TABLE franchise_candidate (
    slug TEXT PRIMARY KEY REFERENCES anime(slug) ON DELETE CASCADE,
    reason TEXT NOT NULL
) STRICT;
CREATE TABLE personal_exclusion (
    slug TEXT PRIMARY KEY REFERENCES anime(slug) ON DELETE CASCADE
) STRICT;
)sql",
    R"sql(
CREATE INDEX episode_file_file_id ON episode_file(file_id);
)sql",
    // Related works are no longer proposed for review.
    R"sql(
DROP TABLE franchise_candidate;
)sql",
    // One-time tasks over the user's files, such as naming work folders by title, done once.
    R"sql(
CREATE TABLE maintenance (
    name    TEXT PRIMARY KEY,
    done_at INTEGER NOT NULL
) STRICT;
)sql",
    // Forced downloads bypass the global queue pause, schedule window, and normal slot cap.
    R"sql(
ALTER TABLE download ADD COLUMN forced INTEGER NOT NULL DEFAULT 0;
)sql",
    // The library list, a work's incoming relations and a broken image's owners are looked up
    // without reading every row.
    R"sql(
CREATE INDEX anime_library ON anime(in_library, archived);
CREATE INDEX anime_poster ON anime(poster_url);
CREATE INDEX anime_backdrop ON anime(backdrop_url);
CREATE INDEX anime_relation_target ON anime_relation(target_slug);
CREATE INDEX episode_image ON episode(image_url);
)sql",
    // The person's own record of a work (score, note, audio, saved for later, how many episodes to
    // keep downloaded), what each relation is, the history and the play queue. The history starts
    // with what is already watched: one viewing per episode, when it was marked or finished.
    R"sql(
ALTER TABLE anime ADD COLUMN score INTEGER CHECK (score BETWEEN 1 AND 10);
ALTER TABLE anime ADD COLUMN note TEXT NOT NULL DEFAULT '';
ALTER TABLE anime ADD COLUMN audio TEXT CHECK (audio IN ('SUB', 'DUB'));
ALTER TABLE anime ADD COLUMN watch_later INTEGER NOT NULL DEFAULT 0;
ALTER TABLE anime ADD COLUMN keep_ahead INTEGER NOT NULL DEFAULT 0;
ALTER TABLE anime_relation ADD COLUMN kind TEXT NOT NULL DEFAULT '';
CREATE TABLE viewing (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    slug       TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    number     REAL NOT NULL,
    source     TEXT NOT NULL CHECK (source IN ('player', 'marked', 'imported')),
    started_at INTEGER NOT NULL,
    ended_at   INTEGER NOT NULL,
    watched_ms INTEGER NOT NULL DEFAULT 0,
    finished   INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE INDEX viewing_ended ON viewing(ended_at);
CREATE INDEX viewing_episode ON viewing(slug, number);
INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, finished)
    SELECT slug, number, 'imported', state_at - duration_ms, state_at, duration_ms, 1
    FROM episode WHERE state = 2 AND state_at IS NOT NULL ORDER BY state_at, slug, number;
CREATE TABLE up_next (
    position INTEGER PRIMARY KEY,
    slug     TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    number   REAL NOT NULL,
    added_at INTEGER NOT NULL,
    UNIQUE (slug, number)
) STRICT;
)sql",
    // AniList, for whoever connects it: which works each anime is there and how far it was told
    // about, whose list it is, and the anime whose changes it does not have yet.
    R"sql(
CREATE TABLE anilist_match (
    slug          TEXT PRIMARY KEY REFERENCES anime(slug) ON DELETE CASCADE,
    state         TEXT NOT NULL CHECK (state IN ('linked', 'doubtful', 'missing', 'excluded')),
    manual        INTEGER NOT NULL DEFAULT 0,
    candidates    TEXT NOT NULL DEFAULT '[]',
    sent_progress INTEGER,
    sent_score    INTEGER,
    checked_at    INTEGER NOT NULL
) STRICT;
CREATE TABLE anilist_part (
    slug     TEXT NOT NULL REFERENCES anilist_match(slug) ON DELETE CASCADE,
    part     INTEGER NOT NULL,
    media_id INTEGER NOT NULL,
    title    TEXT NOT NULL DEFAULT '',
    format   TEXT NOT NULL DEFAULT '',
    year     INTEGER NOT NULL DEFAULT 0,
    episodes INTEGER NOT NULL DEFAULT 0,
    page     TEXT NOT NULL DEFAULT '',
    PRIMARY KEY (slug, part)
) STRICT;
CREATE TABLE anilist_pending (
    slug      TEXT PRIMARY KEY REFERENCES anime(slug) ON DELETE CASCADE,
    wanted    TEXT NOT NULL,
    queued_at INTEGER NOT NULL,
    refused   INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE TABLE anilist_account (
    id       INTEGER PRIMARY KEY CHECK (id = 1),
    user_id  INTEGER NOT NULL,
    name     TEXT NOT NULL,
    expired  INTEGER NOT NULL DEFAULT 0
) STRICT;
)sql",
    // Handed-over JDownloader jobs cancelled while JDownloader was unreachable: drained silently
    // once JDownloader reconnects without remaining in the visible download queue.
    R"sql(
CREATE TABLE jd_pending_cancel (
    id                 INTEGER PRIMARY KEY AUTOINCREMENT,
    engine             TEXT NOT NULL,
    engine_endpoint    TEXT NOT NULL DEFAULT '',
    engine_device      TEXT NOT NULL DEFAULT '',
    engine_job_id      INTEGER NOT NULL,
    engine_link_ids    TEXT NOT NULL DEFAULT '[]',
    engine_destination TEXT NOT NULL DEFAULT '',
    created_at         INTEGER NOT NULL,
    UNIQUE(engine, engine_endpoint, engine_device, engine_job_id)
) STRICT;
)sql",
};

// Tries `attempt` for a moment: an antivirus or a sync program may hold a file just written.
bool insist(const std::function<bool()>& attempt) {
    using namespace std::chrono_literals;
    const QDeadlineTimer limit(1500ms);
    while (!attempt()) {
        if (limit.hasExpired()) {
            return false;
        }
        QThread::sleep(50ms);
    }
    return true;
}

// Leaves a whole copy of the library at `copy`, named so only once it is whole: one cut halfway
// would pass for a good one ever after.
Stored<void> copyTo(const Database& database, const QString& copy) {
    const auto held = [&copy](const QString& reason) {
        return std::unexpected(
            StorageError{QStringLiteral("the library's copy is busy (%1): %2").arg(copy, reason)});
    };
    const auto partial = copy + QStringLiteral(".tmp");
    if (QFile left(partial); !insist([&left] { return !left.exists() || left.remove(); })) {
        return held(left.errorString());
    }
    if (auto saved = database.run(QStringLiteral("VACUUM INTO ?"), {partial}); !saved) {
        QFile::remove(partial); // a full disk needs its room
        return std::unexpected(saved.error());
    }
    // Not QFile::rename(): when it cannot, it copies the file under its new name bit by bit.
    std::error_code error;
    if (!insist([&] {
            std::filesystem::rename(QFileInfo(partial).filesystemFilePath(),
                                    QFileInfo(copy).filesystemFilePath(), error);
            return !error;
        })) {
        return held(QString::fromLocal8Bit(error.message()));
    }
    return {};
}

} // namespace

StorageError failure(const QSqlError& error) {
    return {.message = error.text().trimmed(), .code = error.nativeErrorCode().toInt()};
}

qint64 nowMs() {
    return QDateTime::currentMSecsSinceEpoch();
}

Database::Database(QString connection_name) : connection_name_(std::move(connection_name)) {}

Database::~Database() {
    {
        auto db = QSqlDatabase::database(connection_name_, false);
        if (db.isOpen()) {
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connection_name_);
}

Stored<std::unique_ptr<Database>> Database::connect(const QString& path) {
    const auto name = QStringLiteral("animehub-") + QUuid::createUuid().toString(QUuid::Id128);
    std::unique_ptr<Database> database(new Database(name));
    auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
    db.setDatabaseName(path);
    db.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=5000"));
    if (!db.open()) {
        return std::unexpected(failure(db.lastError()));
    }
    for (const auto* pragma :
         {"PRAGMA foreign_keys = ON", "PRAGMA journal_mode = WAL", "PRAGMA synchronous = NORMAL"}) {
        if (auto result = database->run(QString::fromLatin1(pragma)); !result) {
            return std::unexpected(result.error());
        }
    }
    return database;
}

Stored<std::unique_ptr<Database>> Database::create(const QString& path, int schema) {
    auto database = connect(path);
    if (database) {
        if (auto migrated = (*database)->migrate(schema); !migrated) {
            return std::unexpected(migrated.error());
        }
    }
    return database;
}

Stored<std::unique_ptr<Database>> Database::open(const QString& path) {
    auto opened = connect(path);
    if (!opened) {
        return opened;
    }
    auto& database = *opened;
    // A library about to change schema is copied first, once per version: an update must never
    // leave it unrecoverable. Its own migrations are transactional; this covers the rest.
    const int version = database->schemaVersion();
    if (version > 0 && version < static_cast<int>(kMigrations.size()) &&
        path != QStringLiteral(":memory:")) {
        const auto copy = QStringLiteral("%1.schema-%2.bak").arg(path).arg(version);
        if (!QFileInfo::exists(copy)) {
            if (auto saved = copyTo(*database, copy); !saved) {
                return std::unexpected(saved.error());
            }
        }
    }
    if (auto migrated = database->migrate(static_cast<int>(kMigrations.size())); !migrated) {
        return std::unexpected(migrated.error());
    }
    return opened;
}

QSqlDatabase Database::connection() const {
    return QSqlDatabase::database(connection_name_, false);
}

int Database::schemaVersion() const {
    auto result = run(QStringLiteral("PRAGMA user_version"));
    return result && result->next() ? result->value(0).toInt() : -1;
}

Stored<QSqlQuery> Database::run(const QString& sql, const QVariantList& bindings) const {
    QSqlQuery query(connection());
    if (!query.prepare(sql)) {
        return std::unexpected(failure(query.lastError()));
    }
    for (const auto& value : bindings) {
        query.addBindValue(value);
    }
    ++statements_;
    if (!query.exec()) {
        return std::unexpected(failure(query.lastError()));
    }
    return query;
}

Stored<QSqlQuery> Database::prepare(const QString& sql) const {
    QSqlQuery query(connection());
    if (!query.prepare(sql)) {
        return std::unexpected(failure(query.lastError()));
    }
    return query;
}

Stored<void> Database::execute(QSqlQuery& query, const QVariantList& bindings) const {
    for (qsizetype index = 0; index < bindings.size(); ++index) {
        query.bindValue(static_cast<int>(index), bindings.at(index));
    }
    ++statements_;
    if (!query.exec()) {
        return std::unexpected(failure(query.lastError()));
    }
    return {};
}

Stored<void> Database::transaction(const std::function<Stored<void>()>& body) {
    // It waits here for whoever else is writing. Begun as a read, its first write would fail at
    // once if another connection had written since what it read.
    return within(QStringLiteral("BEGIN IMMEDIATE"), body);
}

Stored<void> Database::moment(const std::function<Stored<void>()>& body) {
    return within(QStringLiteral("BEGIN"), body);
}

Stored<void> Database::within(const QString& how, const std::function<Stored<void>()>& body) {
    auto db = connection();
    ++transactions_;
    QSqlQuery begin(db);
    if (!begin.exec(how)) {
        return std::unexpected(failure(begin.lastError()));
    }
    auto result = body();
    if (!result) {
        db.rollback();
        return result;
    }
    if (!db.commit()) {
        auto error = failure(db.lastError());
        db.rollback();
        return std::unexpected(std::move(error));
    }
    return {};
}

Stored<void> Database::migrate(int target) {
    auto stored = run(QStringLiteral("PRAGMA user_version"));
    if (!stored || !stored->next()) {
        return std::unexpected(stored ? failure(stored->lastError()) : stored.error());
    }
    const int version = stored->value(0).toInt();
    stored->finish();
    if (version > static_cast<int>(kMigrations.size())) {
        return std::unexpected(
            StorageError{QStringLiteral("the library was written by a newer AnimeHub (schema %1)")
                             .arg(version)});
    }
    const auto last = std::min(static_cast<std::size_t>(target), kMigrations.size());
    for (auto step = static_cast<std::size_t>(version); step < last; ++step) {
        auto applied = transaction([&]() -> Stored<void> {
            const auto statements =
                QString::fromUtf8(kMigrations[step]).split(u';', Qt::SkipEmptyParts);
            for (const auto& statement : statements) {
                if (statement.trimmed().isEmpty()) {
                    continue;
                }
                if (auto result = run(statement); !result) {
                    return std::unexpected(result.error());
                }
            }
            if (step == 3) {
                // Use the same Unicode case folding and lexical normalization as new imports.
                auto files = run(
                    QStringLiteral("SELECT slug, number, file_path, COALESCE(file_size, 0) FROM "
                                   "episode WHERE file_path IS NOT NULL AND file_path <> ''"));
                if (!files)
                    return std::unexpected(files.error());
                while (files->next()) {
                    const auto path =
                        QDir::cleanPath(QDir::fromNativeSeparators(files->value(2).toString()));
                    const auto key = path.toCaseFolded();
                    auto file = run(QStringLiteral("INSERT OR IGNORE INTO media_file(path, "
                                                   "path_key, size) VALUES (?, ?, ?)"),
                                    {path, key, files->value(3)});
                    if (!file)
                        return std::unexpected(file.error());
                    auto mapping =
                        run(QStringLiteral("INSERT INTO episode_file(slug, number, file_id) SELECT "
                                           "?, ?, id FROM media_file WHERE path_key = ?"),
                            {files->value(0), files->value(1), key});
                    if (!mapping)
                        return std::unexpected(mapping.error());
                }
                files->finish();
            }
            if (auto result = run(QStringLiteral("PRAGMA user_version = %1").arg(step + 1));
                !result) {
                return std::unexpected(result.error());
            }
            return {};
        });
        if (!applied) {
            return applied;
        }
    }
    return {};
}

} // namespace animehub::storage
