#include "library_repository.h"

#include "util/file_names.h"
#include "work_folders.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QSqlRecord>
#include <QTimeZone>

#include <algorithm>
#include <cmath>
#include <limits>

namespace animehub::library {
namespace {

using storage::nowMs;
using storage::StorageError;

QVariant nullable(const QDateTime& value) {
    return value.isValid() ? QVariant(value.toMSecsSinceEpoch())
                           : QVariant(QMetaType::fromType<qint64>());
}

QVariant nullable(std::optional<int> value) {
    return value ? QVariant(*value) : QVariant(QMetaType::fromType<int>());
}

QDateTime timeAt(const QVariant& value) {
    return value.isNull() ? QDateTime()
                          : QDateTime::fromMSecsSinceEpoch(value.toLongLong(), QTimeZone::UTC);
}

std::optional<int> optionalInt(const QVariant& value) {
    return value.isNull() ? std::nullopt : std::optional<int>(value.toInt());
}

constexpr auto kAnimeColumns =
    "slug, title, alternative_title, synopsis, poster_url, backdrop_url, category, status, "
    "episode_count, genres, start_year, in_library, added_at, favorite, notify, auto_download, "
    "last_activity_at, refreshed_at, episodes_synced_at, archived, score, note, audio, "
    "watch_later";

// What AnimeRecord::followed() says, of the row `anime` names.
QString followedSql(const QString& anime = QStringLiteral("anime")) {
    return QStringLiteral("(%1.in_library = 1 AND %1.watch_later = 0 AND "
                          "(%1.notify = 1 OR %1.auto_download = 1))")
        .arg(anime);
}

std::optional<api::Audio> audioFrom(const QVariant& value) {
    if (value.isNull()) {
        return std::nullopt;
    }
    return value.toString() == u"DUB" ? api::Audio::Dub : api::Audio::Sub;
}

AnimeRecord readAnime(const QSqlQuery& query) {
    AnimeRecord record;
    record.slug = query.value(0).toString();
    record.title = query.value(1).toString();
    record.alternativeTitle = query.value(2).toString();
    record.synopsis = query.value(3).toString();
    record.posterUrl = QUrl(query.value(4).toString());
    record.backdropUrl = QUrl(query.value(5).toString());
    record.category = query.value(6).toString();
    record.status = api::statusFromKey(query.value(7).toString());
    record.episodeCount = optionalInt(query.value(8));
    record.genres = query.value(9).toString();
    record.startYear = optionalInt(query.value(10));
    record.inLibrary = query.value(11).toBool();
    record.addedAt = timeAt(query.value(12));
    record.favorite = query.value(13).toBool();
    record.notify = query.value(14).toBool();
    record.autoDownload = query.value(15).toBool();
    record.lastActivityAt = timeAt(query.value(16));
    record.refreshedAt = timeAt(query.value(17));
    record.episodesSyncedAt = timeAt(query.value(18));
    record.archived = query.value(19).toBool();
    record.score = optionalInt(query.value(20));
    record.note = query.value(21).toString();
    record.audio = audioFrom(query.value(22));
    record.watchLater = query.value(23).toBool();
    return record;
}

EpisodeRecord readEpisode(const QSqlQuery& query) {
    EpisodeRecord record;
    record.number = query.value(0).toDouble();
    record.title = query.value(1).toString();
    record.imageUrl = QUrl(query.value(2).toString());
    record.publishedAt = timeAt(query.value(3));
    record.isNew = query.value(4).toBool();
    record.state = static_cast<WatchState>(std::clamp(query.value(5).toInt(), 0, 2));
    record.positionMs = query.value(6).toLongLong();
    record.durationMs = query.value(7).toLongLong();
    record.stateAt = timeAt(query.value(8));
    record.filePath = query.value(9).toString();
    record.fileSize = query.value(10).toLongLong();
    record.sourceEpisodeId = query.value(11).toString();
    return record;
}

constexpr auto kEpisodeColumns =
    "number, title, image_url, published_at, is_new, state, "
    "position_ms, duration_ms, state_at, file_path, file_size, source_episode_id";

QString columnFor(Flag flag) {
    switch (flag) {
    case Flag::Favorite:
        return QStringLiteral("favorite");
    case Flag::Notify:
        return QStringLiteral("notify");
    case Flag::AutoDownload:
        return QStringLiteral("auto_download");
    }
    return {};
}

// Seasons, films and side stories of the same work always link; spin-offs and alternative
// versions/settings join only when enabled in `policy`. Summaries and "other" promos never join.
bool isIncludedRelation(api::RelationKind kind, RelationPolicy policy) {
    using api::RelationKind;
    switch (kind) {
    case RelationKind::Prequel:
    case RelationKind::Sequel:
    case RelationKind::SideStory:
    case RelationKind::MainStory:
    case RelationKind::FullStory:
        return true;
    case RelationKind::SpinOff:
        return policy.includeSpinOffs;
    case RelationKind::Alternative:
    case RelationKind::AlternativeSetting:
        return policy.includeAlternatives;
    case RelationKind::Summary:
    case RelationKind::Other:
        break;
    }
    return false;
}

struct UnwatchedRow {
    double number = 0;
    int state = 0;
    qint64 positionMs = 0;
    qint64 durationMs = 0;
    bool hasStateAt = false;
    qint64 stateAt = 0;
    bool hasFile = false;
};

void applyUnwatched(LibraryEntry& entry, std::optional<double> last_watched,
                    const QList<UnwatchedRow>& rows) {
    const UnwatchedRow* best_watching = nullptr;
    for (const auto& row : rows) {
        if (row.state != static_cast<int>(WatchState::Watching)) {
            continue;
        }
        if (!best_watching || (row.hasStateAt && (!best_watching->hasStateAt ||
                                                  row.stateAt > best_watching->stateAt))) {
            best_watching = &row;
        }
    }
    const auto resumeAt = [&entry](const UnwatchedRow& row) {
        entry.resumeNumber = row.number;
        if (row.positionMs > 0 || row.state == static_cast<int>(WatchState::Watching)) {
            entry.resumePositionMs = row.positionMs;
            entry.resumeDurationMs = row.durationMs;
        }
    };
    if (best_watching) {
        resumeAt(*best_watching);
    } else {
        const double threshold = last_watched.value_or(-1.0);
        for (const auto& row : rows) {
            if (row.state == static_cast<int>(WatchState::Unwatched) && row.number > threshold) {
                resumeAt(row);
                break;
            }
        }
        if (!entry.resumeNumber && !entry.finished()) {
            // Nothing past the last watched episode, yet the series is not seen: it goes on at
            // the first whole episode skipped. A recap like 17.5 is not one.
            for (const auto& row : rows) {
                if (row.state == static_cast<int>(WatchState::Unwatched) &&
                    std::isfinite(row.number) && row.number == std::trunc(row.number)) {
                    resumeAt(row);
                    break;
                }
            }
        }
    }
    if (!entry.resumeNumber) {
        return;
    }
    for (const auto& row : rows) {
        if (row.number < *entry.resumeNumber) {
            continue;
        }
        if (row.hasFile) {
            if (row.number == *entry.resumeNumber) {
                entry.resumeOnDisk = true;
            }
            ++entry.unwatchedOnDisk;
        } else {
            entry.missingEpisodes.append(row.number);
        }
    }
}

QString normalizedPath(const QString& path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

QString pathKey(const QString& path) {
    return normalizedPath(path).toCaseFolded();
}

template <typename Episode>
void applyBestLocation(const QList<EpisodeLocation>& locations, const QSet<QString>& absent,
                       Episode& episode) {
    episode.filePath.clear();
    episode.fileSize = 0;
    if (locations.isEmpty()) {
        return;
    }
    // Several stored copies of one episode: the first one that was not missed, and no disk is
    // asked here, for one may take seconds to answer.
    const auto there = std::ranges::find_if(locations, [&absent](const EpisodeLocation& location) {
        return !absent.contains(location.path);
    });
    const auto& best = there != locations.end() ? *there : locations.first();
    episode.filePath = best.path;
    episode.fileSize = best.size;
}

} // namespace

LibraryRepository::LibraryRepository(storage::Database& database)
    : database_(database), history_(database), up_next_(database), change_log_(database) {}

Stored<void> LibraryRepository::saveSnapshot(const AnimeRecord& snapshot, bool mark_refreshed) {
    if (auto written = writeSnapshot(snapshot, mark_refreshed); !written) {
        return std::unexpected(written.error());
    }
    return {};
}

Stored<bool> LibraryRepository::writeSnapshot(const AnimeRecord& s, bool mark_refreshed) {
    const QVariant refreshed_at =
        mark_refreshed ? QVariant(nowMs()) : QVariant(QMetaType::fromType<qint64>());
    const auto result =
        database_.run(QStringLiteral(R"sql(
INSERT INTO anime (slug, title, alternative_title, synopsis, poster_url, backdrop_url, category,
                   status, episode_count, genres, start_year, refreshed_at)
VALUES (?, ?, COALESCE(?, ''), COALESCE(?, ''), COALESCE(?, ''), COALESCE(?, ''),
        COALESCE(?, ''), ?, ?, COALESCE(?, ''), ?, ?)
ON CONFLICT(slug) DO UPDATE SET
    title = excluded.title,
    alternative_title = COALESCE(NULLIF(excluded.alternative_title, ''), alternative_title),
    synopsis = COALESCE(NULLIF(excluded.synopsis, ''), synopsis),
    poster_url = COALESCE(NULLIF(excluded.poster_url, ''), poster_url),
    backdrop_url = COALESCE(NULLIF(excluded.backdrop_url, ''), backdrop_url),
    category = COALESCE(NULLIF(excluded.category, ''), category),
    status = excluded.status,
    episode_count = COALESCE(excluded.episode_count, episode_count),
    genres = COALESCE(NULLIF(excluded.genres, ''), genres),
    start_year = COALESCE(excluded.start_year, start_year),
    refreshed_at = COALESCE(excluded.refreshed_at, refreshed_at)
WHERE excluded.refreshed_at IS NOT NULL
   OR title <> excluded.title
   OR status <> excluded.status
   OR alternative_title <> COALESCE(NULLIF(excluded.alternative_title, ''), alternative_title)
   OR synopsis <> COALESCE(NULLIF(excluded.synopsis, ''), synopsis)
   OR poster_url <> COALESCE(NULLIF(excluded.poster_url, ''), poster_url)
   OR backdrop_url <> COALESCE(NULLIF(excluded.backdrop_url, ''), backdrop_url)
   OR category <> COALESCE(NULLIF(excluded.category, ''), category)
   OR genres <> COALESCE(NULLIF(excluded.genres, ''), genres)
   OR episode_count IS NOT COALESCE(excluded.episode_count, episode_count)
   OR start_year IS NOT COALESCE(excluded.start_year, start_year)
)sql"),
                      {s.slug, s.title, s.alternativeTitle, s.synopsis, s.posterUrl.toString(),
                       s.backdropUrl.toString(), s.category, api::statusKey(s.status),
                       nullable(s.episodeCount), s.genres, nullable(s.startYear), refreshed_at});
    if (!result) {
        return std::unexpected(result.error());
    }
    return result->numRowsAffected() > 0;
}

Stored<int> LibraryRepository::rememberNew(const QList<AnimeRecord>& snapshots) {
    int added = 0;
    const auto stored = database_.transaction([&]() -> Stored<void> {
        auto insert = database_.prepare(QStringLiteral(R"sql(
INSERT INTO anime (slug, title, alternative_title, synopsis, poster_url, backdrop_url, category,
                   status, episode_count, genres, start_year)
VALUES (?, ?, COALESCE(?, ''), COALESCE(?, ''), COALESCE(?, ''), COALESCE(?, ''),
        COALESCE(?, ''), ?, ?, COALESCE(?, ''), ?)
ON CONFLICT(slug) DO NOTHING
)sql"));
        if (!insert) {
            return std::unexpected(insert.error());
        }
        for (const auto& s : snapshots) {
            if (s.slug.isEmpty()) {
                continue;
            }
            if (auto done = database_.execute(
                    *insert,
                    {s.slug, s.title, s.alternativeTitle, s.synopsis, s.posterUrl.toString(),
                     s.backdropUrl.toString(), s.category, api::statusKey(s.status),
                     nullable(s.episodeCount), s.genres, nullable(s.startYear)});
                !done) {
                return done;
            }
            added += std::max(0, insert->numRowsAffected());
        }
        return {};
    });
    if (!stored) {
        return std::unexpected(stored.error());
    }
    return added;
}

namespace {

// One value of a digest: its text, or a mark for NULL, then a separator no text holds.
void addToDigest(QCryptographicHash& hash, const QVariant& value) {
    if (value.isNull()) {
        hash.addData(QByteArrayView("\x1e"));
    } else {
        hash.addData(value.toString().toUtf8());
    }
    hash.addData(QByteArrayView("\x1f"));
}

} // namespace

Stored<ContentStamp> LibraryRepository::contentStamp(const QString& slug) const {
    // Everything a page or the list shows of the anime; when it was last refreshed is not.
    auto anime = database_.run(
        QStringLiteral("SELECT title, alternative_title, synopsis, poster_url, backdrop_url, "
                       "category, status, episode_count, genres, start_year, in_library, added_at, "
                       "favorite, notify, auto_download, last_activity_at, archived, score, note, "
                       "audio, watch_later FROM anime WHERE slug = ?"),
        {slug});
    if (!anime) {
        return std::unexpected(anime.error());
    }
    if (!anime->next()) {
        return ContentStamp{};
    }
    QCryptographicHash hash(QCryptographicHash::Sha1);
    const int anime_columns = anime->record().count();
    for (int column = 0; column < anime_columns; ++column) {
        addToDigest(hash, anime->value(column));
    }
    const bool in_library = anime->value(10).toBool();
    anime->finish();
    auto episodes = database_.run(
        QStringLiteral("SELECT number, title, image_url, published_at, is_new, state, position_ms, "
                       "duration_ms, state_at, file_path, file_size, source_episode_id FROM "
                       "episode WHERE slug = ? ORDER BY number"),
        {slug});
    if (!episodes) {
        return std::unexpected(episodes.error());
    }
    const int episode_columns = episodes->record().count();
    while (episodes->next()) {
        for (int column = 0; column < episode_columns; ++column) {
            addToDigest(hash, episodes->value(column));
        }
        hash.addData(QByteArrayView("\x1d"));
    }
    episodes->finish();
    // What it goes on with. A sequel outside the library announces nothing itself.
    auto story = database_.run(
        QStringLiteral(
            "SELECT r.source_slug, r.target_slug, r.kind, CASE WHEN o.in_library = 0 THEN "
            "o.title || char(31) || o.status || char(31) || o.poster_url END FROM anime_relation r "
            "JOIN anime o ON o.slug = CASE WHEN r.source_slug = ? THEN r.target_slug ELSE "
            "r.source_slug END WHERE (r.source_slug = ? OR r.target_slug = ?) AND r.kind IN "
            "('SEQUEL', 'PREQUEL') ORDER BY r.source_slug, r.target_slug"),
        {slug, slug, slug});
    if (!story) {
        return std::unexpected(story.error());
    }
    while (story->next()) {
        for (int column = 0; column < 4; ++column) {
            addToDigest(hash, story->value(column));
        }
    }
    return ContentStamp{.inLibrary = in_library, .digest = hash.result()};
}

Stored<QByteArray> LibraryRepository::franchiseStamp() const {
    auto query = database_.run(QStringLiteral(
        "SELECT f.id, f.title, m.slug FROM franchise f LEFT JOIN franchise_member m ON "
        "m.franchise_id = f.id AND m.included = 1 ORDER BY f.id, m.slug"));
    if (!query) {
        return std::unexpected(query.error());
    }
    QCryptographicHash hash(QCryptographicHash::Sha1);
    while (query->next()) {
        for (int column = 0; column < 3; ++column) {
            addToDigest(hash, query->value(column));
        }
    }
    return hash.result();
}

Stored<LibraryRepository::Place> LibraryRepository::placeOf(const QString& slug) const {
    auto row = database_.run(
        QStringLiteral("SELECT in_library, %1 FROM anime WHERE slug = ?").arg(followedSql()),
        {slug});
    if (!row) {
        return std::unexpected(row.error());
    }
    return row->next()
               ? Place{.inLibrary = row->value(0).toBool(), .followed = row->value(1).toBool()}
               : Place{};
}

Stored<void> LibraryRepository::moving(const QString& slug, By by,
                                       const std::function<Stored<void>()>& act) {
    const auto was = placeOf(slug);
    if (!was) {
        return std::unexpected(was.error());
    }
    if (auto done = act(); !done) {
        return done;
    }
    const auto is = placeOf(slug);
    if (!is) {
        return std::unexpected(is.error());
    }
    if (auto marked = by == By::Person ? markByHand(slug) : Stored<void>(); !marked) {
        return marked;
    }
    const bool begins = (is->inLibrary && !was->inLibrary) || (is->followed && !was->followed);
    return begins ? change_log_.join(slug, change_log_.now()) : Stored<void>();
}

Stored<void> LibraryRepository::join(const QString& slug, By by) {
    return database_.transaction(
        [&] { return moving(slug, by, [&] { return setInLibrary(slug, true); }); });
}

Stored<void> LibraryRepository::markByHand(const QString& slug) {
    auto marked = database_.run(
        QStringLiteral("INSERT OR IGNORE INTO maintenance(name, done_at) SELECT 'by_hand/' || "
                       "slug, ? FROM anime WHERE slug = ? AND in_library = 1"),
        {nowMs(), slug});
    return marked ? Stored<void>() : std::unexpected(marked.error());
}

Stored<void> LibraryRepository::setInLibrary(const QString& slug, bool in_library) {
    if (in_library) {
        auto clear =
            database_.run(QStringLiteral("DELETE FROM personal_exclusion WHERE slug = ?"), {slug});
        if (!clear)
            return std::unexpected(clear.error());
    }
    const auto result =
        in_library
            ? database_.run(
                  QStringLiteral(
                      "UPDATE anime SET in_library = 1, archived = 0, added_at = COALESCE("
                      "CASE WHEN in_library = 1 THEN added_at END, ?) "
                      "WHERE slug = ?"),
                  {nowMs(), slug})
            : database_.run(QStringLiteral("UPDATE anime SET in_library = 0, auto_download = 0, "
                                           "watch_later = 0, added_at = NULL WHERE slug = ?"),
                            {slug});
    if (!result) {
        return std::unexpected(result.error());
    }
    if (result->numRowsAffected() == 0) {
        return std::unexpected(StorageError{QStringLiteral("unknown anime %1").arg(slug)});
    }
    if (in_library) {
        return {};
    }
    const auto unmarked = database_.run(
        QStringLiteral("DELETE FROM maintenance WHERE name = 'by_hand/' || ?"), {slug});
    return unmarked ? Stored<void>() : std::unexpected(unmarked.error());
}

Stored<void> LibraryRepository::setFlag(const QString& slug, Flag flag, bool value) {
    return database_.transaction([&] {
        return moving(slug, By::Person, [&]() -> Stored<void> {
            const auto result = database_.run(
                QStringLiteral("UPDATE anime SET %1 = ? WHERE slug = ?").arg(columnFor(flag)),
                {value ? 1 : 0, slug});
            if (!result) {
                return std::unexpected(result.error());
            }
            if (result->numRowsAffected() == 0) {
                return std::unexpected(StorageError{QStringLiteral("unknown anime %1").arg(slug)});
            }
            return {};
        });
    });
}

Stored<void> LibraryRepository::setScore(const QString& slug, std::optional<int> score) {
    if (score && (*score < 1 || *score > 10)) {
        return std::unexpected(StorageError{QStringLiteral("invalid score %1").arg(*score)});
    }
    const auto result = database_.run(QStringLiteral("UPDATE anime SET score = ? WHERE slug = ?"),
                                      {nullable(score), slug});
    if (!result) {
        return std::unexpected(result.error());
    }
    if (result->numRowsAffected() == 0) {
        return std::unexpected(StorageError{QStringLiteral("unknown anime %1").arg(slug)});
    }
    return {};
}

Stored<void> LibraryRepository::setNote(const QString& slug, const QString& note) {
    // A null QString would be stored as NULL, which the column does not take.
    const auto result = database_.run(
        QStringLiteral("UPDATE anime SET note = COALESCE(?, '') WHERE slug = ?"), {note, slug});
    if (!result) {
        return std::unexpected(result.error());
    }
    if (result->numRowsAffected() == 0) {
        return std::unexpected(StorageError{QStringLiteral("unknown anime %1").arg(slug)});
    }
    return {};
}

Stored<void> LibraryRepository::setWatchLater(const QString& slug, bool value) {
    return database_.transaction([&] {
        return moving(slug, By::Person, [&]() -> Stored<void> {
            auto result = database_.run(
                QStringLiteral(
                    "UPDATE anime SET watch_later = ? WHERE slug = ? AND in_library = 1"),
                {value ? 1 : 0, slug});
            if (!result) {
                return std::unexpected(result.error());
            }
            if (result->numRowsAffected() == 0) {
                return std::unexpected(StorageError{QStringLiteral("unknown personal anime")});
            }
            return {};
        });
    });
}

Stored<void> LibraryRepository::setAudio(const QString& slug, std::optional<api::Audio> audio) {
    const auto value = !audio                      ? QVariant(QMetaType::fromType<QString>())
                       : *audio == api::Audio::Dub ? QVariant(QStringLiteral("DUB"))
                                                   : QVariant(QStringLiteral("SUB"));
    auto result =
        database_.run(QStringLiteral("UPDATE anime SET audio = ? WHERE slug = ?"), {value, slug});
    if (!result) {
        return std::unexpected(result.error());
    }
    if (result->numRowsAffected() == 0) {
        return std::unexpected(StorageError{QStringLiteral("unknown anime %1").arg(slug)});
    }
    return {};
}

Stored<std::optional<AnimeRecord>> LibraryRepository::anime(const QString& slug) const {
    auto query = database_.run(
        QStringLiteral("SELECT %1 FROM anime WHERE slug = ?").arg(QLatin1StringView(kAnimeColumns)),
        {slug});
    if (!query) {
        return std::unexpected(query.error());
    }
    if (!query->next()) {
        return std::optional<AnimeRecord>();
    }
    return std::optional<AnimeRecord>(readAnime(*query));
}

Stored<void> LibraryRepository::setAbsent(const FileStates& absent) {
    QSet<QString> lost;
    absent_ = QSet<QString>(absent.keyBegin(), absent.keyEnd());
    for (const auto& [path, state] : absent.asKeyValueRange()) {
        if (state == FileState::Lost) {
            lost.insert(path);
        }
    }
    if (lost == lost_) {
        return {};
    }
    lost_ = lost;
    return database_.transaction([&]() -> Stored<void> {
        for (const auto* sql : {"CREATE TEMP TABLE IF NOT EXISTS lost_file(path TEXT PRIMARY KEY)",
                                "DELETE FROM temp.lost_file"}) {
            if (const auto done = database_.run(QString::fromLatin1(sql)); !done) {
                return std::unexpected(done.error());
            }
        }
        return database_
            .run(QStringLiteral("INSERT INTO temp.lost_file SELECT value FROM json_each(?)"),
                 {QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(lost.values()))
                                        .toJson(QJsonDocument::Compact))})
            .transform([](const QSqlQuery&) {});
    });
}

// Whether the file `m` is one the library knows where to find.
QString LibraryRepository::notLost() const {
    return lost_.isEmpty() ? QString()
                           : QStringLiteral("AND m.path NOT IN (SELECT path FROM temp.lost_file)");
}

// Whether the row of `episode` has a file.
QString LibraryRepository::fileOf(const char* episode) const {
    return QStringLiteral("EXISTS(SELECT 1 FROM episode_file f %2 WHERE f.slug = %1.slug AND "
                          "f.number = %1.number)")
        .arg(QLatin1StringView(episode),
             lost_.isEmpty()
                 ? QString()
                 : QStringLiteral("JOIN media_file m ON m.id = f.file_id ") + notLost());
}

Stored<LibraryEntry> LibraryRepository::withProgress(LibraryEntry entry) const {
    auto counts = database_.run(QStringLiteral(R"sql(
SELECT COUNT(*),
       COALESCE(SUM(state = 2), 0),
       COALESCE(SUM(%1), 0),
       COALESCE(SUM(is_new), 0),
       MAX(CASE WHEN state = 2 THEN number END),
       (SELECT COALESCE(SUM(size), 0) FROM media_file m WHERE id IN
           (SELECT file_id FROM episode_file WHERE slug = ?) %2)
FROM episode WHERE slug = ?
)sql")
                                    .arg(fileOf("episode"), notLost()),
                                {entry.slug, entry.slug});
    if (!counts) {
        return std::unexpected(counts.error());
    }
    counts->next();
    entry.knownEpisodes = counts->value(0).toInt();
    entry.watchedEpisodes = counts->value(1).toInt();
    entry.downloadedEpisodes = counts->value(2).toInt();
    entry.newEpisodes = counts->value(3).toInt();
    const auto last_watched = counts->value(4);
    entry.downloadedBytes = counts->value(5).toLongLong();

    auto watching = database_.run(QStringLiteral("SELECT number, position_ms, duration_ms FROM "
                                                 "episode WHERE slug = ? AND state = 1 "
                                                 "ORDER BY state_at DESC LIMIT 1"),
                                  {entry.slug});
    if (!watching) {
        return std::unexpected(watching.error());
    }
    if (watching->next()) {
        entry.resumeNumber = watching->value(0).toDouble();
        entry.resumePositionMs = watching->value(1).toLongLong();
        entry.resumeDurationMs = watching->value(2).toLongLong();
    } else {
        auto next =
            database_.run(QStringLiteral("SELECT MIN(number) FROM episode WHERE slug = ? "
                                         "AND state = 0 AND number > ?"),
                          {entry.slug, last_watched.isNull() ? -1.0 : last_watched.toDouble()});
        if (!next) {
            return std::unexpected(next.error());
        }
        if (next->next() && !next->value(0).isNull()) {
            entry.resumeNumber = next->value(0).toDouble();
        } else if (!entry.finished()) {
            // Nothing past the last watched episode, yet the series is not seen: it goes on at
            // the first whole episode skipped. A recap like 17.5 is not one.
            auto skipped = database_.run(QStringLiteral("SELECT MIN(number) FROM episode WHERE "
                                                        "slug = ? AND state = 0 AND number = "
                                                        "CAST(number AS INTEGER)"),
                                         {entry.slug});
            if (!skipped) {
                return std::unexpected(skipped.error());
            }
            if (skipped->next() && !skipped->value(0).isNull()) {
                entry.resumeNumber = skipped->value(0).toDouble();
            }
        }
    }
    if (!entry.resumeNumber) {
        return entry;
    }
    auto ahead = database_.run(QStringLiteral(R"sql(
SELECT number, %1, position_ms, duration_ms
FROM episode WHERE slug = ? AND state <> 2 AND number >= ? ORDER BY number
)sql")
                                   .arg(fileOf("episode")),
                               {entry.slug, *entry.resumeNumber});
    if (!ahead) {
        return std::unexpected(ahead.error());
    }
    while (ahead->next()) {
        const auto number = ahead->value(0).toDouble();
        if (number == *entry.resumeNumber && ahead->value(2).toLongLong() > 0) {
            // In progress, or left halfway for another one.
            entry.resumePositionMs = ahead->value(2).toLongLong();
            entry.resumeDurationMs = ahead->value(3).toLongLong();
        }
        if (ahead->value(1).toBool()) {
            if (number == *entry.resumeNumber) {
                entry.resumeOnDisk = true;
            }
            ++entry.unwatchedOnDisk;
        } else {
            entry.missingEpisodes.append(number);
        }
    }
    return entry;
}

Stored<QList<LibraryEntry>> LibraryRepository::entries(bool include_archived) const {
    return queryEntries(include_archived ? QStringLiteral("in_library = 1")
                                         : QStringLiteral("in_library = 1 AND archived = 0"));
}

Stored<QList<LibraryEntry>> LibraryRepository::followedEntries() const {
    return queryEntries(followedSql());
}

Stored<QSet<QString>> LibraryRepository::followedSlugs() const {
    return querySlugs(followedSql());
}

Stored<QSet<QString>> LibraryRepository::librarySlugs() const {
    return querySlugs(QStringLiteral("in_library = 1"));
}

Stored<QSet<QString>> LibraryRepository::querySlugs(const QString& predicate) const {
    auto query = database_.run(QStringLiteral("SELECT slug FROM anime WHERE ") + predicate);
    if (!query) {
        return std::unexpected(query.error());
    }
    QSet<QString> slugs;
    while (query->next()) {
        slugs.insert(query->value(0).toString());
    }
    return slugs;
}

Stored<QList<MediaOwner>> LibraryRepository::mediaOwners(const QUrl& url) const {
    const auto text = url.toString();
    if (text.isEmpty()) {
        return QList<MediaOwner>{};
    }
    // Found by the URL's indexes; `+` keeps the planner off the library index, which nearly
    // every row matches.
    auto query = database_.run(QStringLiteral(R"sql(
SELECT slug, MAX(from_episode) FROM (
    SELECT slug, 0 AS from_episode FROM anime
    WHERE +in_library = 1 AND (poster_url = ? OR backdrop_url = ?)
    UNION ALL
    SELECT e.slug, 1 AS from_episode FROM episode e
    JOIN anime a ON a.slug = e.slug
    WHERE +a.in_library = 1 AND e.image_url = ?
)
GROUP BY slug
ORDER BY slug
)sql"),
                               {text, text, text});
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<MediaOwner> owners;
    while (query->next()) {
        owners.append(
            {.slug = query->value(0).toString(), .fromEpisode = query->value(1).toBool()});
    }
    return owners;
}

Stored<bool> LibraryRepository::hasEpisode(const QString& slug, double number) const {
    auto query =
        database_.run(QStringLiteral("SELECT 1 FROM episode WHERE slug = ? AND number = ? LIMIT 1"),
                      {slug, number});
    if (!query) {
        return std::unexpected(query.error());
    }
    return query->next();
}

Stored<QList<LibraryEntry>> LibraryRepository::queryEntries(const QString& predicate) const {
    auto query = database_.run(QStringLiteral("SELECT %1 FROM anime WHERE %2 "
                                              "ORDER BY title COLLATE NOCASE")
                                   .arg(QLatin1StringView(kAnimeColumns), predicate));
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<LibraryEntry> entries;
    QHash<QString, qsizetype> by_slug;
    while (query->next()) {
        LibraryEntry entry;
        static_cast<AnimeRecord&>(entry) = readAnime(*query);
        by_slug.insert(entry.slug, entries.size());
        entries.append(std::move(entry));
    }
    query->finish();
    if (entries.isEmpty()) {
        return entries;
    }

    // Aggregate episode counts and last watched number per anime in one bulk query.
    auto counts = database_.run(QStringLiteral(R"sql(
SELECT e.slug,
       COUNT(*),
       COALESCE(SUM(e.state = 2), 0),
       COALESCE(SUM(%2), 0),
       COALESCE(SUM(e.is_new), 0),
       MAX(CASE WHEN e.state = 2 THEN e.number END)
FROM episode e
WHERE e.slug IN (SELECT slug FROM anime WHERE %1)
GROUP BY e.slug
)sql")
                                    .arg(predicate, fileOf("e")));
    if (!counts) {
        return std::unexpected(counts.error());
    }
    QHash<QString, double> last_watched;
    while (counts->next()) {
        const auto slug = counts->value(0).toString();
        const auto found = by_slug.constFind(slug);
        if (found == by_slug.cend()) {
            continue;
        }
        auto& entry = entries[*found];
        entry.knownEpisodes = counts->value(1).toInt();
        entry.watchedEpisodes = counts->value(2).toInt();
        entry.downloadedEpisodes = counts->value(3).toInt();
        entry.newEpisodes = counts->value(4).toInt();
        if (!counts->value(5).isNull()) {
            last_watched.insert(slug, counts->value(5).toDouble());
        }
    }
    counts->finish();

    // Sum distinct media files per anime so shared multi-episode files count once per work.
    auto bytes = database_.run(QStringLiteral(R"sql(
SELECT d.slug, COALESCE(SUM(m.size), 0)
FROM (SELECT DISTINCT ef.slug, ef.file_id
      FROM episode_file ef
      WHERE ef.slug IN (SELECT slug FROM anime WHERE %1)) d
JOIN media_file m ON m.id = d.file_id %2
GROUP BY d.slug
)sql")
                                   .arg(predicate, notLost()));
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    while (bytes->next()) {
        const auto found = by_slug.constFind(bytes->value(0).toString());
        if (found != by_slug.cend()) {
            entries[*found].downloadedBytes = bytes->value(1).toLongLong();
        }
    }
    bytes->finish();

    // Stream remaining unwatched/in-progress episodes grouped by slug to compute resume state.
    auto unwatched = database_.run(QStringLiteral(R"sql(
SELECT e.slug,
       e.number,
       e.state,
       e.position_ms,
       e.duration_ms,
       e.state_at,
       %2
FROM episode e
WHERE e.slug IN (SELECT slug FROM anime WHERE %1)
  AND e.state <> 2
ORDER BY e.slug, e.number
)sql")
                                       .arg(predicate, fileOf("e")));
    if (!unwatched) {
        return std::unexpected(unwatched.error());
    }
    QString current_slug;
    QList<UnwatchedRow> current_rows;
    const auto flush_slug = [&] {
        if (current_slug.isEmpty()) {
            return;
        }
        if (const auto found = by_slug.constFind(current_slug); found != by_slug.cend()) {
            const auto last = last_watched.constFind(current_slug);
            applyUnwatched(entries[*found],
                           last != last_watched.cend() ? std::optional<double>(*last)
                                                       : std::nullopt,
                           current_rows);
        }
        current_rows.clear();
    };
    while (unwatched->next()) {
        const auto slug = unwatched->value(0).toString();
        if (slug != current_slug) {
            flush_slug();
            current_slug = slug;
        }
        const auto state_at = unwatched->value(5);
        current_rows.append(UnwatchedRow{.number = unwatched->value(1).toDouble(),
                                         .state = unwatched->value(2).toInt(),
                                         .positionMs = unwatched->value(3).toLongLong(),
                                         .durationMs = unwatched->value(4).toLongLong(),
                                         .hasStateAt = !state_at.isNull(),
                                         .stateAt = state_at.isNull() ? 0 : state_at.toLongLong(),
                                         .hasFile = unwatched->value(6).toBool()});
    }
    flush_slug();
    return entries;
}

Stored<std::optional<LibraryEntry>> LibraryRepository::entry(const QString& slug) const {
    auto record = anime(slug);
    if (!record) {
        return std::unexpected(record.error());
    }
    if (!*record) {
        return std::optional<LibraryEntry>();
    }
    LibraryEntry entry;
    static_cast<AnimeRecord&>(entry) = **record;
    auto complete = withProgress(std::move(entry));
    if (!complete) {
        return std::unexpected(complete.error());
    }
    return std::optional<LibraryEntry>(std::move(*complete));
}

namespace {

// The works that follow the bound one (twice): its sequels, and those that name it their prequel.
constexpr auto kSequelsOf =
    "slug IN (SELECT target_slug FROM anime_relation WHERE source_slug = ? AND kind = 'SEQUEL' "
    "UNION SELECT source_slug FROM anime_relation WHERE target_slug = ? AND kind = 'PREQUEL')";

} // namespace

Stored<QList<StoryWork>> LibraryRepository::queryStoryWorks(const QString& predicate,
                                                            const QVariantList& bindings) const {
    auto query = database_.run(
        QStringLiteral(
            "SELECT slug, title, poster_url, backdrop_url, status, start_year, episode_count, "
            "in_library, archived, watch_later, episodes_synced_at IS NOT NULL, EXISTS(SELECT 1 "
            "FROM personal_exclusion p WHERE p.slug = anime.slug), (SELECT COUNT(*) FROM episode e "
            "WHERE e.slug = anime.slug), (SELECT COUNT(*) FROM episode e WHERE e.slug = "
            "anime.slug AND e.state = 2), EXISTS(SELECT 1 FROM episode e WHERE e.slug = "
            "anime.slug AND e.state = 1 AND e.position_ms > 0) FROM anime WHERE ") +
            predicate + QStringLiteral(" ORDER BY slug"),
        bindings);
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<StoryWork> works;
    while (query->next()) {
        works.append({.slug = query->value(0).toString(),
                      .title = query->value(1).toString(),
                      .posterUrl = QUrl(query->value(2).toString()),
                      .backdropUrl = QUrl(query->value(3).toString()),
                      .status = api::statusFromKey(query->value(4).toString()),
                      .startYear = optionalInt(query->value(5)),
                      .episodeCount = optionalInt(query->value(6)),
                      .inLibrary = query->value(7).toBool(),
                      .archived = query->value(8).toBool(),
                      .watchLater = query->value(9).toBool(),
                      .excluded = query->value(11).toBool(),
                      .synced = query->value(10).toBool(),
                      .knownEpisodes = query->value(12).toInt(),
                      .watchedEpisodes = query->value(13).toInt(),
                      .inProgress = query->value(14).toBool()});
    }
    return works;
}

Stored<QList<StoryWork>> LibraryRepository::sequelsOf(const QString& slug) const {
    return queryStoryWorks(QLatin1StringView(kSequelsOf), {slug, slug});
}

Stored<QList<StoryWork>> LibraryRepository::storyWorks(const QStringList& slugs) const {
    if (slugs.isEmpty()) {
        return QList<StoryWork>{};
    }
    QVariantList bindings;
    for (const auto& slug : slugs) {
        bindings.append(slug);
    }
    return queryStoryWorks(QStringLiteral("slug IN (%1)")
                               .arg(QStringList(slugs.size(), QStringLiteral("?")).join(u',')),
                           bindings);
}

Stored<SequelLinks> LibraryRepository::sequelLinks() const {
    auto edges = database_.run(QStringLiteral(
        "SELECT source_slug, target_slug FROM anime_relation WHERE kind = 'SEQUEL' UNION SELECT "
        "target_slug, source_slug FROM anime_relation WHERE kind = 'PREQUEL'"));
    if (!edges) {
        return std::unexpected(edges.error());
    }
    SequelLinks links;
    while (edges->next()) {
        links.sequels[edges->value(0).toString()].append(edges->value(1).toString());
    }
    edges->finish();
    const auto outside = queryStoryWorks(
        QStringLiteral("in_library = 0 AND slug IN (SELECT target_slug FROM anime_relation WHERE "
                       "kind = 'SEQUEL' UNION SELECT source_slug FROM anime_relation WHERE kind = "
                       "'PREQUEL')"),
        {});
    if (!outside) {
        return std::unexpected(outside.error());
    }
    for (const auto& work : *outside) {
        links.outside.insert(work.slug, work);
    }
    return links;
}

Stored<QList<StoredFile>> LibraryRepository::queryStoredFiles(const QString& predicate,
                                                              const QVariantList& bindings) const {
    auto query = database_.run(
        QStringLiteral("SELECT f.id, f.path, f.size, m.slug, m.number, e.state FROM media_file f "
                       "JOIN episode_file m ON m.file_id = f.id JOIN episode e ON e.slug = m.slug "
                       "AND e.number = m.number ") +
            predicate + QStringLiteral(" ORDER BY f.id, m.slug, m.number"),
        bindings);
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<StoredFile> files;
    qint64 last = -1;
    while (query->next()) {
        if (const auto id = query->value(0).toLongLong(); id != last) {
            last = id;
            files.append({.path = query->value(1).toString(),
                          .size = query->value(2).toLongLong(),
                          .id = id});
        }
        files.last().episodes.append(
            {.slug = query->value(3).toString(),
             .number = query->value(4).toDouble(),
             .watched = query->value(5).toInt() == static_cast<int>(WatchState::Watched)});
    }
    return files;
}

Stored<QStringList> LibraryRepository::filesOf(const QString& slug) const {
    auto query = database_.run(
        QStringLiteral("SELECT DISTINCT f.path FROM episode_file e JOIN media_file f ON f.id = "
                       "e.file_id WHERE e.slug = ?"),
        {slug});
    if (!query) {
        return std::unexpected(query.error());
    }
    QStringList files;
    while (query->next()) {
        files.append(query->value(0).toString());
    }
    return files;
}

Stored<QList<StoredFile>> LibraryRepository::storedFiles() const {
    return queryStoredFiles({}, {});
}

Stored<std::optional<StoredFile>> LibraryRepository::storedFile(const QString& path) const {
    const auto files = queryStoredFiles(QStringLiteral("WHERE f.path_key = ?"), {pathKey(path)});
    if (!files) {
        return std::unexpected(files.error());
    }
    return files->isEmpty() ? std::nullopt : std::optional(files->first());
}

Stored<QList<double>> LibraryRepository::syncEpisodes(const QString& slug,
                                                      const QList<api::Episode>& episodes,
                                                      bool flag_new, QList<api::Episode>* held) {
    QList<double> added;
    QList<api::Episode> news;
    auto stored = database_.transaction([&]() -> Stored<void> {
        // What is stored, read once: an episode the list brings unchanged is not written again.
        struct Known {
            QString title;
            QString image;
            QVariant published;
            QString id;
        };
        QHash<double, Known> known;
        auto rows = database_.run(QStringLiteral("SELECT number, title, image_url, published_at, "
                                                 "source_episode_id FROM episode WHERE slug = ?"),
                                  {slug});
        if (!rows) {
            return std::unexpected(rows.error());
        }
        while (rows->next()) {
            known.insert(rows->value(0).toDouble(), {.title = rows->value(1).toString(),
                                                     .image = rows->value(2).toString(),
                                                     .published = rows->value(3),
                                                     .id = rows->value(4).toString()});
        }
        rows->finish();
        auto upsert = database_.prepare(QStringLiteral(R"sql(
INSERT INTO episode (slug, number, title, image_url, published_at, known_at, is_new, source_episode_id)
VALUES (?, ?, COALESCE(?, ''), COALESCE(?, ''), ?, ?, ?, COALESCE(?, ''))
ON CONFLICT(slug, number) DO UPDATE SET
    title = excluded.title,
    image_url = excluded.image_url,
    published_at = COALESCE(excluded.published_at, published_at),
    source_episode_id = COALESCE(NULLIF(excluded.source_episode_id, ''), source_episode_id)
)sql"));
        if (!upsert) {
            return std::unexpected(upsert.error());
        }
        const auto now = nowMs();
        std::optional<qint64> news_from;
        if (flag_new) {
            const auto from = change_log_.newsFrom(slug);
            if (!from) {
                return std::unexpected(from.error());
            }
            news_from = *from;
        }
        for (const auto& episode : episodes) {
            const bool is_news =
                news_from &&
                (*news_from == 0 || (episode.publishedAt.isValid() &&
                                     episode.publishedAt.toMSecsSinceEpoch() >= *news_from));
            const auto image = episode.imageUrl.toString();
            const auto published = nullable(episode.publishedAt);
            const auto current = known.find(episode.number);
            const bool is_known = current != known.end();
            if (held != nullptr && is_news && !is_known) {
                news.append(episode);
                continue;
            }
            // The same values the upsert below would leave: nothing to write.
            if (is_known && current->title == episode.title && current->image == image &&
                (published.isNull() ||
                 (!current->published.isNull() &&
                  current->published.toLongLong() == published.toLongLong())) &&
                (episode.id.isEmpty() || current->id == episode.id)) {
                continue;
            }
            if (auto written = database_.execute(
                    *upsert, {slug, episode.number, episode.title, image, published, now,
                              is_news && !is_known ? 1 : 0, episode.id});
                !written) {
                return written;
            }
            const Known now_stored{
                .title = episode.title,
                .image = image,
                .published = published.isNull() && is_known ? current->published : published,
                .id = episode.id.isEmpty() && is_known ? current->id : episode.id};
            if (is_known) {
                *current = now_stored;
            } else {
                known.insert(episode.number, now_stored);
                if (is_news || !flag_new) {
                    added.append(episode.number);
                }
            }
        }
        if (held != nullptr) {
            return {};
        }
        auto synced = database_.run(
            QStringLiteral("UPDATE anime SET episodes_synced_at = ? WHERE slug = ?"), {now, slug});
        if (!synced) {
            return std::unexpected(synced.error());
        }
        return {};
    });
    if (!stored) {
        return std::unexpected(stored.error());
    }
    if (held != nullptr) {
        *held += news;
    }
    return added;
}

Stored<QList<EpisodeRecord>> LibraryRepository::episodes(const QString& slug) const {
    auto query = database_.run(QStringLiteral("SELECT %1 FROM episode WHERE slug = ? ORDER BY "
                                              "number")
                                   .arg(QLatin1StringView(kEpisodeColumns)),
                               {slug});
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<EpisodeRecord> episodes;
    while (query->next()) {
        episodes.append(readEpisode(*query));
    }
    query->finish();
    if (episodes.isEmpty()) {
        return episodes;
    }
    auto files = database_.run(
        QStringLiteral("SELECT e.number, f.path, f.size FROM episode_file e JOIN media_file f ON "
                       "f.id = e.file_id WHERE e.slug = ? ORDER BY e.number, f.id"),
        {slug});
    if (!files) {
        return std::unexpected(files.error());
    }
    QList<std::pair<double, QList<EpisodeLocation>>> grouped_files;
    while (files->next()) {
        const auto number = files->value(0).toDouble();
        EpisodeLocation location{files->value(1).toString(), files->value(2).toLongLong()};
        if (grouped_files.isEmpty() || grouped_files.last().first != number) {
            grouped_files.append({number, {std::move(location)}});
        } else {
            grouped_files.last().second.append(std::move(location));
        }
    }
    qsizetype file_index = 0;
    for (auto& record : episodes) {
        while (file_index < grouped_files.size() &&
               grouped_files[file_index].first < record.number) {
            ++file_index;
        }
        if (file_index < grouped_files.size() && grouped_files[file_index].first == record.number) {
            applyBestLocation(grouped_files[file_index].second, absent_, record);
        } else {
            record.filePath.clear();
            record.fileSize = 0;
        }
    }
    return episodes;
}

Stored<QHash<QString, QList<EpisodeState>>>
LibraryRepository::episodeStates(const QStringList& slugs) const {
    QHash<QString, QList<EpisodeState>> works;
    if (slugs.isEmpty()) {
        return works;
    }
    const auto chosen = QStringList(slugs.size(), QStringLiteral("?")).join(u',');
    const QVariantList bindings(slugs.cbegin(), slugs.cend());
    auto query = database_.run(
        QStringLiteral("SELECT slug, number, state, state_at FROM episode WHERE slug IN (%1) "
                       "ORDER BY slug, number")
            .arg(chosen),
        bindings);
    if (!query) {
        return std::unexpected(query.error());
    }
    while (query->next()) {
        works[query->value(0).toString()].append(
            {.number = query->value(1).toDouble(),
             .state = static_cast<WatchState>(std::clamp(query->value(2).toInt(), 0, 2)),
             .stateAt = timeAt(query->value(3))});
    }
    query->finish();
    auto files = database_.run(
        QStringLiteral("SELECT e.slug, e.number, f.path, f.size FROM episode_file e JOIN "
                       "media_file f ON f.id = e.file_id WHERE e.slug IN (%1) ORDER BY f.id")
            .arg(chosen),
        bindings);
    if (!files) {
        return std::unexpected(files.error());
    }
    QHash<QString, QHash<double, QList<EpisodeLocation>>> locations;
    while (files->next()) {
        locations[files->value(0).toString()][files->value(1).toDouble()].append(
            {files->value(2).toString(), files->value(3).toLongLong()});
    }
    for (const auto& [slug, stored] : std::as_const(locations).asKeyValueRange()) {
        const auto work = works.find(slug);
        if (work == works.end()) {
            continue;
        }
        for (auto& episode : *work) {
            if (const auto own = stored.constFind(episode.number); own != stored.cend()) {
                applyBestLocation(*own, absent_, episode);
                episode.filePaths.reserve(own->size());
                for (const auto& location : *own) {
                    episode.filePaths.append(location.path);
                }
            }
        }
    }
    return works;
}

Stored<std::optional<EpisodeRecord>> LibraryRepository::episode(const QString& slug,
                                                                double number) const {
    auto query = database_.run(QStringLiteral("SELECT %1 FROM episode WHERE slug = ? AND "
                                              "number = ?")
                                   .arg(QLatin1StringView(kEpisodeColumns)),
                               {slug, number});
    if (!query) {
        return std::unexpected(query.error());
    }
    if (!query->next()) {
        return std::optional<EpisodeRecord>();
    }
    auto record = readEpisode(*query);
    if (auto best = selectBestFile(slug, record); !best) {
        return std::unexpected(best.error());
    }
    return std::optional<EpisodeRecord>(std::move(record));
}

Stored<void> LibraryRepository::ensureEpisode(const QString& slug, double number) {
    auto result = database_.run(QStringLiteral("INSERT OR IGNORE INTO episode (slug, number, "
                                               "known_at) VALUES (?, ?, ?)"),
                                {slug, number, nowMs()});
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

Stored<void> LibraryRepository::touch(const QString& slug) {
    auto result = database_.run(
        QStringLiteral("UPDATE anime SET last_activity_at = ? WHERE slug = ?"), {nowMs(), slug});
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

// A work saved for later that is started is followed like any other.
Stored<void> LibraryRepository::leaveWatchLater(const QString& slug) {
    auto later = database_.run(
        QStringLiteral("SELECT 1 FROM anime WHERE slug = ? AND watch_later = 1"), {slug});
    if (!later) {
        return std::unexpected(later.error());
    }
    if (!later->next()) {
        return {};
    }
    later->finish();
    return moving(slug, By::Person, [&]() -> Stored<void> {
        auto result = database_.run(
            QStringLiteral("UPDATE anime SET watch_later = 0 WHERE slug = ?"), {slug});
        return result ? Stored<void>() : std::unexpected(result.error());
    });
}

Stored<void> LibraryRepository::setWatchState(const QString& slug, double number, WatchState state,
                                              qint64 position_ms, qint64 duration_ms) {
    return database_.transaction([&]() -> Stored<void> {
        if (state == WatchState::Watched) {
            if (auto left = UpNext::leave(database_, slug, number, number); !left) {
                return left;
            }
        }
        if (auto written = writeWatchState(slug, number, state, position_ms, duration_ms);
            !written) {
            return written;
        }
        return touch(slug);
    });
}

Stored<void> LibraryRepository::writeWatchState(const QString& slug, double number,
                                                WatchState state, qint64 position_ms,
                                                qint64 duration_ms) {
    if (auto ensured = ensureEpisode(slug, number); !ensured) {
        return ensured;
    }
    if (state != WatchState::Unwatched) {
        if (auto started = leaveWatchLater(slug); !started) {
            return started;
        }
    }
    auto result = database_.run(
        QStringLiteral("UPDATE episode SET state = ?, position_ms = ?, duration_ms = "
                       "CASE WHEN ? > 0 THEN ? ELSE duration_ms END, state_at = ?, is_new = 0 "
                       "WHERE slug = ? AND number = ?"),
        {static_cast<int>(state),
         state == WatchState::Watched ? 0 : std::max<qint64>(position_ms, 0), duration_ms,
         duration_ms, nowMs(), slug, number});
    if (!result) {
        return std::unexpected(result.error());
    }
    if (state == WatchState::Watching) {
        // Only one episode of an anime is "in progress" at a time. The one left for it keeps its
        // minute, for when it is played again.
        auto others = database_.run(
            QStringLiteral("UPDATE episode SET state = 0 WHERE slug = ? AND state = 1 AND "
                           "number <> ?"),
            {slug, number});
        if (!others) {
            return std::unexpected(others.error());
        }
    }
    return {};
}

Stored<void> LibraryRepository::markEpisodes(const QString& slug, const QList<double>& numbers,
                                             bool watched) {
    auto stored = database_.transaction([&]() -> Stored<void> {
        const auto now = nowMs();
        for (const auto number : numbers) {
            if (auto ensured = ensureEpisode(slug, number); !ensured) {
                return ensured;
            }
            if (auto kept = watched ? history_.mark(slug, number, number, now)
                                    : history_.unmark(slug, number, number);
                !kept) {
                return kept;
            }
            if (watched) {
                if (auto left = UpNext::leave(database_, slug, number, number); !left) {
                    return left;
                }
            }
            if (auto written = writeWatchState(
                    slug, number, watched ? WatchState::Watched : WatchState::Unwatched, 0, 0);
                !written) {
                return written;
            }
        }
        return touch(slug);
    });
    if (stored) {
        for (const auto number : numbers) {
            history_.said(slug, number, number, watched);
        }
    }
    return stored;
}

Stored<void> LibraryRepository::setWatchedThrough(const QString& slug, double number) {
    auto stored = database_.transaction([&]() -> Stored<void> {
        if (auto ensured = ensureEpisode(slug, number); !ensured) {
            return ensured;
        }
        const auto now = nowMs();
        if (auto marked = history_.mark(slug, std::numeric_limits<double>::lowest(), number, now);
            !marked) {
            return marked;
        }
        if (auto started = leaveWatchLater(slug); !started) {
            return started;
        }
        if (auto left =
                UpNext::leave(database_, slug, std::numeric_limits<double>::lowest(), number, true);
            !left) {
            return left;
        }
        auto result = database_.run(
            QStringLiteral("UPDATE episode SET state = 2, position_ms = 0, state_at = ?, "
                           "is_new = 0 WHERE slug = ? AND number <= ? AND state <> 2"),
            {now, slug, number});
        if (!result) {
            return std::unexpected(result.error());
        }
        return touch(slug);
    });
    if (stored) {
        history_.said(slug, std::numeric_limits<double>::lowest(), number, true);
    }
    return stored;
}

Stored<void> LibraryRepository::setUnwatchedFrom(const QString& slug, double number) {
    auto stored = database_.transaction([&]() -> Stored<void> {
        if (auto unmarked = history_.unmark(slug, number, std::numeric_limits<double>::max());
            !unmarked) {
            return unmarked;
        }
        auto result = database_.run(QStringLiteral("UPDATE episode SET state = 0, position_ms = 0, "
                                                   "state_at = ? WHERE slug = ? AND number >= ?"),
                                    {nowMs(), slug, number});
        if (!result) {
            return std::unexpected(result.error());
        }
        return touch(slug); // like any other change of what is watched
    });
    if (stored) {
        history_.said(slug, number, std::numeric_limits<double>::max(), false);
    }
    return stored;
}

Stored<void> LibraryRepository::setAllUnwatched(const QString& slug) {
    return setUnwatchedFrom(slug, std::numeric_limits<double>::lowest());
}

Stored<void> LibraryRepository::setEpisodeFile(const QString& slug, double number,
                                               const QString& path, qint64 size, qint64 id) {
    return database_.transaction(
        [&]() -> Stored<void> { return storeEpisodeFile(slug, number, path, size, id); });
}

Stored<void> LibraryRepository::setEpisodeFiles(const QList<EpisodeVideo>& videos) {
    return database_.transaction([&]() -> Stored<void> {
        for (const auto& video : videos) {
            if (auto stored = storeEpisodeFile(video.slug, video.number, video.path, video.size, 0);
                !stored) {
                return stored;
            }
        }
        return {};
    });
}

Stored<void> LibraryRepository::clearEpisodeFile(const QString& slug, double number) {
    return database_.transaction([&]() -> Stored<void> {
        const auto locations = episodeLocations(slug, number);
        if (!locations)
            return std::unexpected(locations.error());
        auto result =
            database_.run(QStringLiteral("DELETE FROM episode_file WHERE slug = ? AND number = ?"),
                          {slug, number});
        if (!result)
            return std::unexpected(result.error());
        for (const auto& location : *locations) {
            if (auto pruned = pruneUnreferencedFile(location.path); !pruned)
                return pruned;
        }
        return updateLegacyFile(slug, number);
    });
}

Stored<void> LibraryRepository::clearNew(const QString& slug) {
    auto result = database_.run(
        QStringLiteral("UPDATE episode SET is_new = 0 WHERE slug = ? AND is_new = 1"), {slug});
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

Stored<QList<std::tuple<QString, double, QString>>> LibraryRepository::episodeFiles() const {
    auto query = database_.run(QStringLiteral("SELECT e.slug, e.number, f.path FROM episode_file e "
                                              "JOIN media_file f ON f.id = e.file_id"));
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<std::tuple<QString, double, QString>> files;
    while (query->next()) {
        files.append(
            {query->value(0).toString(), query->value(1).toDouble(), query->value(2).toString()});
    }
    return files;
}

Stored<bool> LibraryRepository::isExcluded(const QString& slug) const {
    auto found =
        database_.run(QStringLiteral("SELECT 1 FROM personal_exclusion WHERE slug = ?"), {slug});
    return found ? Stored<bool>(found->next()) : std::unexpected(found.error());
}

Stored<void> LibraryRepository::setArchived(const QString& slug, bool archived) {
    return database_.transaction([&]() -> Stored<void> {
        auto result = database_.run(
            QStringLiteral("UPDATE anime SET archived = ? WHERE slug = ? AND in_library = 1"),
            {archived ? 1 : 0, slug});
        if (!result)
            return std::unexpected(result.error());
        if (!result->numRowsAffected())
            return std::unexpected(StorageError{QStringLiteral("unknown personal anime")});
        return markByHand(slug);
    });
}

Stored<void> LibraryRepository::removePersonalRecord(const QString& slug) {
    auto stored = database_.transaction([&]() -> Stored<void> {
        auto excluded =
            database_.run(QStringLiteral("INSERT OR IGNORE INTO personal_exclusion(slug) SELECT "
                                         "slug FROM anime WHERE slug = ?"),
                          {slug});
        if (!excluded)
            return std::unexpected(excluded.error());
        for (const auto& sql :
             {QStringLiteral(
                  "DELETE FROM franchise WHERE EXISTS (SELECT 1 FROM franchise_member target WHERE "
                  "target.franchise_id = franchise.id AND target.slug = ? AND NOT EXISTS (SELECT 1 "
                  "FROM franchise_member other WHERE other.franchise_id = franchise.id AND "
                  "other.included = 1 AND other.slug <> target.slug))"),
              QStringLiteral("DELETE FROM franchise_member WHERE slug = ?"),
              QStringLiteral("DELETE FROM episode_file WHERE slug = ?"),
              QStringLiteral("DELETE FROM viewing WHERE slug = ?"),
              QStringLiteral("DELETE FROM up_next WHERE slug = ?"),
              QStringLiteral("DELETE FROM maintenance WHERE name = 'by_hand/' || ?"),
              QStringLiteral(
                  "UPDATE episode SET state = 0, position_ms = 0, duration_ms = 0, state_at = "
                  "NULL, is_new = 0, file_path = NULL, file_size = NULL WHERE slug = ?"),
              // Back to an anime never added: added again, it notifies like any other.
              QStringLiteral(
                  "UPDATE anime SET in_library = 0, archived = 0, favorite = 0, notify = 1, "
                  "auto_download = 0, added_at = NULL, last_activity_at = NULL, score = NULL, "
                  "note = '', audio = NULL, watch_later = 0, keep_ahead = 0 WHERE slug = ?")}) {
            auto result = database_.run(sql, {slug});
            if (!result)
                return std::unexpected(result.error());
        }
        if (auto ended = change_log_.endJoin(slug); !ended)
            return ended;
        auto cleaned =
            database_.run(QStringLiteral("DELETE FROM media_file WHERE NOT EXISTS (SELECT 1 FROM "
                                         "episode_file WHERE file_id = media_file.id)"));
        if (!cleaned)
            return std::unexpected(cleaned.error());
        return {};
    });
    if (stored) {
        history_.forget(slug);
    }
    return stored;
}

Stored<qint64> LibraryRepository::createFranchise(const QString& title) {
    if (title.trimmed().isEmpty())
        return std::unexpected(StorageError{QStringLiteral("empty franchise title")});
    auto result =
        database_.run(QStringLiteral("INSERT INTO franchise(title) VALUES (?)"), {title.trimmed()});
    if (!result)
        return std::unexpected(result.error());
    return result->lastInsertId().toLongLong();
}

Stored<QList<FranchiseRecord>> LibraryRepository::franchises() const {
    auto result = database_.run(QStringLiteral(
        "SELECT f.id, f.title, m.slug FROM franchise f LEFT JOIN franchise_member m ON "
        "m.franchise_id = f.id AND m.included = 1 ORDER BY f.title COLLATE NOCASE, f.id, m.slug"));
    if (!result)
        return std::unexpected(result.error());
    QList<FranchiseRecord> records;
    while (result->next()) {
        const auto id = result->value(0).toLongLong();
        if (records.isEmpty() || records.last().id != id) {
            records.append({.id = id, .title = result->value(1).toString()});
        }
        if (!result->value(2).isNull()) {
            records.last().members.append(result->value(2).toString());
        }
    }
    return records;
}

Stored<std::optional<FranchiseRecord>>
LibraryRepository::franchiseForSlug(const QString& slug) const {
    auto query = database_.run(QStringLiteral(R"sql(
SELECT f.id, f.title
FROM franchise f
JOIN franchise_member m ON m.franchise_id = f.id
WHERE m.slug = ? AND m.included = 1
LIMIT 1
)sql"),
                               {slug});
    if (!query)
        return std::unexpected(query.error());
    if (!query->next())
        return std::optional<FranchiseRecord>();
    FranchiseRecord record{.id = query->value(0).toLongLong(), .title = query->value(1).toString()};
    auto members =
        database_.run(QStringLiteral("SELECT slug FROM franchise_member WHERE franchise_id = ? "
                                     "AND included = 1 ORDER BY slug"),
                      {record.id});
    if (!members)
        return std::unexpected(members.error());
    while (members->next())
        record.members.append(members->value(0).toString());
    return std::optional<FranchiseRecord>(std::move(record));
}

Stored<void> LibraryRepository::syncAutoFranchiseTitle(qint64 franchise_id) {
    // Only auto-created franchises (every member added automatically, never manually created or
    // edited) follow the earliest installment's title as BFS discovers earlier prequels.
    auto manual = database_.run(
        QStringLiteral("SELECT 1 FROM franchise_member WHERE franchise_id = ? AND manual = 1 "
                       "LIMIT 1"),
        {franchise_id});
    if (!manual)
        return std::unexpected(manual.error());
    if (manual->next())
        return {};
    manual->finish();

    auto members = database_.run(QStringLiteral(R"sql(
SELECT a.start_year, a.title
FROM franchise_member m
JOIN anime a ON a.slug = m.slug
WHERE m.franchise_id = ? AND m.included = 1 AND a.in_library = 1
)sql"),
                                 {franchise_id});
    if (!members)
        return std::unexpected(members.error());
    struct Candidate {
        std::optional<int> year;
        QString title;
    };
    std::optional<Candidate> earliest;
    while (members->next()) {
        Candidate current{optionalInt(members->value(0)), members->value(1).toString().trimmed()};
        if (current.title.isEmpty())
            continue;
        if (!earliest) {
            earliest = std::move(current);
            continue;
        }
        const bool better = (current.year.has_value() != earliest->year.has_value())
                                ? current.year.has_value()
                            : (current.year != earliest->year)
                                ? (*current.year < *earliest->year)
                                : (current.title.compare(earliest->title, Qt::CaseInsensitive) < 0);
        if (better)
            earliest = std::move(current);
    }
    members->finish();
    if (!earliest)
        return {};
    auto updated =
        database_.run(QStringLiteral("UPDATE franchise SET title = ? WHERE id = ? AND title <> ?"),
                      {earliest->title, franchise_id, earliest->title});
    if (!updated)
        return std::unexpected(updated.error());
    return {};
}

Stored<void> LibraryRepository::setFranchiseMember(qint64 id, const QString& slug, bool included) {
    return database_.transaction([&]() { return writeFranchiseMember(id, slug, included); });
}

Stored<std::optional<LibraryRepository::FranchiseMember>>
LibraryRepository::franchiseMember(qint64 id, const QString& slug) const {
    auto query = database_.run(QStringLiteral("SELECT included, manual FROM franchise_member "
                                              "WHERE franchise_id = ? AND slug = ?"),
                               {id, slug});
    if (!query)
        return std::unexpected(query.error());
    if (!query->next())
        return std::nullopt;
    return FranchiseMember{.included = query->value(0).toBool(),
                           .manual = query->value(1).toBool()};
}

Stored<void> LibraryRepository::restoreFranchiseMember(qint64 id, const QString& slug,
                                                       std::optional<FranchiseMember> before) {
    return database_.transaction([&]() -> Stored<void> {
        if (!before) {
            auto gone = database_.run(
                QStringLiteral("DELETE FROM franchise_member WHERE franchise_id = ? AND slug = ?"),
                {id, slug});
            return gone ? Stored<void>{} : std::unexpected(gone.error());
        }
        if (before->included) {
            auto exclude = database_.run(
                QStringLiteral("UPDATE franchise_member SET included = 0, manual = 1 "
                               "WHERE slug = ? AND franchise_id <> ? AND included = 1"),
                {slug, id});
            if (!exclude)
                return std::unexpected(exclude.error());
        }
        auto result = database_.run(
            QStringLiteral("INSERT INTO franchise_member(franchise_id, slug, included, manual) "
                           "VALUES (?, ?, ?, ?) ON CONFLICT(franchise_id, slug) DO UPDATE SET "
                           "included = excluded.included, manual = excluded.manual"),
            {id, slug, before->included ? 1 : 0, before->manual ? 1 : 0});
        return result ? Stored<void>{} : std::unexpected(result.error());
    });
}

Stored<void> LibraryRepository::writeFranchiseMember(qint64 id, const QString& slug,
                                                     bool included) {
    if (included) {
        auto clear =
            database_.run(QStringLiteral("DELETE FROM personal_exclusion WHERE slug = ?"), {slug});
        if (!clear)
            return std::unexpected(clear.error());
        auto exclude =
            database_.run(QStringLiteral("UPDATE franchise_member SET included = 0, manual = 1 "
                                         "WHERE slug = ? AND franchise_id <> ?"),
                          {slug, id});
        if (!exclude)
            return std::unexpected(exclude.error());
    }
    auto result = database_.run(
        QStringLiteral("INSERT INTO franchise_member(franchise_id, slug, included, manual) "
                       "VALUES (?, ?, ?, 1) ON CONFLICT(franchise_id, slug) DO UPDATE SET "
                       "included = excluded.included, manual = 1"),
        {id, slug, included ? 1 : 0});
    if (!result)
        return std::unexpected(result.error());
    return {};
}

Stored<qint64> LibraryRepository::createFranchise(const QString& title,
                                                  const QString& initial_slug) {
    qint64 id = 0;
    auto result = database_.transaction([&]() -> Stored<void> {
        auto created = createFranchise(title);
        if (!created)
            return std::unexpected(created.error());
        id = *created;
        return writeFranchiseMember(id, initial_slug, true);
    });
    if (!result)
        return std::unexpected(result.error());
    return id;
}

Stored<DiscoveredRelations>
LibraryRepository::discoverFranchiseRelations(const api::AnimeDetail& detail,
                                              RelationPolicy policy) {
    DiscoveredRelations found;
    const auto applied = database_.transaction([&]() -> Stored<void> {
        if (auto snapshot = saveSnapshot(snapshotOf(detail)); !snapshot)
            return snapshot;
        // Only the relations of an anime the user follows (or an included member of a franchise
        // that has at least one followed member, so BFS continues through promoted installments
        // of an auto-download-only seed) reach the library.
        auto followed = database_.run(
            QStringLiteral("SELECT 1 FROM anime a WHERE a.slug = ? AND a.in_library = 1 AND "
                           "(%1 OR EXISTS ("
                           "SELECT 1 FROM franchise_member m1 "
                           "JOIN franchise_member m2 ON m2.franchise_id = m1.franchise_id "
                           "AND m2.included = 1 "
                           "JOIN anime a2 ON a2.slug = m2.slug "
                           "WHERE m1.slug = a.slug AND m1.included = 1 AND %2))")
                .arg(followedSql(QStringLiteral("a")), followedSql(QStringLiteral("a2"))),
            {detail.slug});
        if (!followed)
            return std::unexpected(followed.error());
        if (!followed->next())
            return {};
        followed->finish();
        const auto neighborsSql =
            QStringLiteral("SELECT target_slug FROM anime_relation WHERE source_slug = ? UNION "
                           "SELECT source_slug FROM anime_relation WHERE target_slug = ?");
        QStringList affected{detail.slug};
        const auto neighbors = [&]() -> Stored<void> {
            auto query = database_.run(neighborsSql, {detail.slug, detail.slug});
            if (!query)
                return std::unexpected(query.error());
            while (query->next())
                affected.append(query->value(0).toString());
            return {};
        };
        // Neighbors it no longer links to are evaluated again too: they may now belong to just
        // one group.
        if (auto former = neighbors(); !former)
            return former;
        // The detail lists every link it starts and the kind of each one it receives; only
        // relation kinds enabled by `policy` are kept.
        auto outgoing = database_.run(
            QStringLiteral("DELETE FROM anime_relation WHERE source_slug = ?"), {detail.slug});
        if (!outgoing)
            return std::unexpected(outgoing.error());
        for (const auto& relation : detail.incomingRelations) {
            auto incoming = database_.run(
                QStringLiteral(
                    "DELETE FROM anime_relation WHERE source_slug = ? AND target_slug = ?"),
                {relation.anime.slug, detail.slug});
            if (!incoming)
                return std::unexpected(incoming.error());
        }
        const auto link = [&](const api::Relation& relation, bool incoming) -> Stored<void> {
            if (relation.anime.slug.isEmpty() || relation.anime.slug == detail.slug ||
                !isIncludedRelation(relation.kind, policy))
                return {};
            // Neighbor summaries do not carry their own relations; never stamp refreshed_at
            // so newly discovered stubs stay eligible for immediate BFS expansion and sweep.
            const auto written = writeSnapshot(snapshotOf(relation.anime), false);
            if (!written)
                return std::unexpected(written.error());
            if (*written && !found.changed.contains(relation.anime.slug)) {
                auto listed =
                    database_.run(QStringLiteral("SELECT in_library FROM anime WHERE slug = ?"),
                                  {relation.anime.slug});
                if (!listed)
                    return std::unexpected(listed.error());
                if (listed->next() && listed->value(0).toBool())
                    found.changed.append(relation.anime.slug);
            }
            auto edge = database_.run(
                QStringLiteral(
                    "INSERT OR IGNORE INTO anime_relation(source_slug, target_slug, kind) "
                    "VALUES (?, ?, ?)"),
                {incoming ? relation.anime.slug : detail.slug,
                 incoming ? detail.slug : relation.anime.slug, api::relationKey(relation.kind)});
            if (!edge)
                return std::unexpected(edge.error());
            return {};
        };
        for (const auto& relation : detail.relations) {
            if (auto saved = link(relation, false); !saved)
                return saved;
        }
        for (const auto& relation : detail.incomingRelations) {
            if (auto saved = link(relation, true); !saved)
                return saved;
        }
        if (auto current = neighbors(); !current)
            return current;
        affected.removeDuplicates();
        struct Admission {
            QString slug;
            qint64 group;
            bool archived;
            bool notify;
        };
        QList<Admission> admissions;
        // Evaluate every work before admitting any: iteration order cannot change the outcome.
        // A work related to several groups, or to none, stays as it is.
        for (const auto& slug : affected) {
            auto excluded = database_.run(
                QStringLiteral(
                    "SELECT 1 FROM personal_exclusion WHERE slug = ? UNION ALL SELECT 1 FROM "
                    "franchise_member WHERE slug = ? AND manual = 1 AND included = 0 LIMIT 1"),
                {slug, slug});
            if (!excluded)
                return std::unexpected(excluded.error());
            if (excluded->next())
                continue;
            auto owner = database_.run(
                QStringLiteral("SELECT 1 FROM franchise_member WHERE slug = ? AND included = 1"),
                {slug});
            if (!owner)
                return std::unexpected(owner.error());
            if (owner->next())
                continue;
            // Explicitly unfollowed in-library works stay out of automatic franchise admission, and
            // so do those saved for later.
            auto unfollowed_in_library = database_.run(
                QStringLiteral("SELECT 1 FROM anime WHERE slug = ? AND in_library = 1 AND NOT ") +
                    followedSql(),
                {slug});
            if (!unfollowed_in_library)
                return std::unexpected(unfollowed_in_library.error());
            if (unfollowed_in_library->next())
                continue;
            auto groups = database_.run(
                QStringLiteral(
                    "SELECT DISTINCT m.franchise_id FROM franchise_member m JOIN anime a ON "
                    "a.slug = m.slug WHERE m.included = 1 AND a.in_library = 1 AND m.slug IN (%1) "
                    "AND EXISTS (SELECT 1 FROM franchise_member mf JOIN anime af ON af.slug = "
                    "mf.slug WHERE mf.franchise_id = m.franchise_id AND mf.included = 1 AND "
                    "%2)")
                    .arg(neighborsSql, followedSql(QStringLiteral("af"))),
                {slug, slug});
            if (!groups)
                return std::unexpected(groups.error());
            QList<qint64> ids;
            while (groups->next())
                ids.append(groups->value(0).toLongLong());
            if (ids.size() != 1)
                continue;
            // A second un-followed personal group is still a conflict, never a merge.
            auto allGroups = database_.run(
                QStringLiteral("SELECT COUNT(DISTINCT m.franchise_id) FROM franchise_member m "
                               "JOIN anime a ON a.slug = m.slug WHERE m.included = 1 AND "
                               "a.in_library = 1 AND m.slug IN (%1)")
                    .arg(neighborsSql),
                {slug, slug});
            if (!allGroups)
                return std::unexpected(allGroups.error());
            allGroups->next();
            if (allGroups->value(0).toInt() != 1)
                continue;
            auto continuity = database_.run(
                QStringLiteral(
                    "SELECT MIN(a.archived), MAX(a.notify AND NOT a.watch_later) FROM anime a JOIN "
                    "franchise_member m ON m.slug = a.slug WHERE m.franchise_id "
                    "= ? AND m.included = 1 AND a.in_library = 1"),
                {ids.first()});
            if (!continuity)
                return std::unexpected(continuity.error());
            continuity->next();
            admissions.append(
                {slug, ids.first(), continuity->value(0).toBool(), continuity->value(1).toBool()});
        }
        QSet<qint64> touched_franchises;
        for (const auto& admission : admissions) {
            auto member = database_.run(
                QStringLiteral("INSERT INTO franchise_member(franchise_id, slug, included, manual) "
                               "VALUES (?, ?, 1, 0) ON CONFLICT(franchise_id, slug) DO UPDATE SET "
                               "included = 1 WHERE manual = 0"),
                {admission.group, admission.slug});
            if (!member)
                return std::unexpected(member.error());
            const auto admitted = moving(admission.slug, By::App, [&]() -> Stored<void> {
                auto personal = database_.run(
                    QStringLiteral(
                        "UPDATE anime SET archived = CASE WHEN in_library = 1 THEN archived ELSE ? "
                        "END, notify = CASE WHEN in_library = 1 THEN notify ELSE ? END, added_at = "
                        "COALESCE(added_at, ?), refreshed_at = CASE WHEN in_library = 0 AND "
                        "episodes_synced_at IS NULL THEN NULL ELSE refreshed_at END, in_library = "
                        "1 WHERE slug = ?"),
                    {admission.archived ? 1 : 0, admission.notify ? 1 : 0, nowMs(),
                     admission.slug});
                return personal ? Stored<void>() : std::unexpected(personal.error());
            });
            if (!admitted)
                return admitted;
            touched_franchises.insert(admission.group);
            found.added.append(admission.slug);
            found.changed.removeAll(admission.slug);
        }
        auto subject_franchise = database_.run(
            QStringLiteral("SELECT franchise_id FROM franchise_member WHERE slug = ? AND "
                           "included = 1 LIMIT 1"),
            {detail.slug});
        if (!subject_franchise)
            return std::unexpected(subject_franchise.error());
        if (subject_franchise->next())
            touched_franchises.insert(subject_franchise->value(0).toLongLong());
        subject_franchise->finish();
        for (const qint64 franchise_id : touched_franchises) {
            if (auto synced = syncAutoFranchiseTitle(franchise_id); !synced)
                return synced;
        }
        return {};
    });
    if (!applied)
        return std::unexpected(applied.error());
    return found;
}

Stored<GroupLinkedResult> LibraryRepository::groupLinkedWorks() {
    GroupLinkedResult result;
    const auto applied = database_.transaction([&]() -> Stored<void> {
        struct Work {
            std::optional<int> year;
            QString title;
            bool seed = false;
            bool archived = false;
            bool notify = false;
        };
        // Seeds: ungrouped followed works already in the library.
        auto followed = database_.run(
            QStringLiteral(
                "SELECT slug, start_year, title, archived, notify FROM anime a WHERE %1 "
                "AND NOT EXISTS (SELECT 1 FROM "
                "personal_exclusion p WHERE p.slug = a.slug) AND NOT EXISTS (SELECT 1 FROM "
                "franchise_member m WHERE m.slug = a.slug AND (m.included = 1 OR m.manual = 1)) "
                "ORDER BY slug")
                .arg(followedSql(QStringLiteral("a"))));
        if (!followed)
            return std::unexpected(followed.error());
        QHash<QString, Work> free;
        QStringList seed_order;
        while (followed->next()) {
            const auto slug = followed->value(0).toString();
            free.insert(slug, {.year = optionalInt(followed->value(1)),
                               .title = followed->value(2).toString(),
                               .seed = true,
                               .archived = followed->value(3).toBool(),
                               .notify = followed->value(4).toBool()});
            seed_order.append(slug);
        }
        // Unexcluded non-library works cached via `anime_relation` can join a new franchise seeded
        // by at least one followed work (even a single standalone followed season). Explicitly
        // unfollowed in-library works (`in_library = 1, notify = 0, auto_download = 0`) and those
        // saved for later are neither seeds nor candidates and stay untouched.
        auto non_library = database_.run(QStringLiteral(
            "SELECT slug, start_year, title FROM anime a WHERE in_library = 0 AND NOT EXISTS "
            "(SELECT 1 FROM personal_exclusion p WHERE p.slug = a.slug) AND NOT EXISTS (SELECT 1 "
            "FROM franchise_member m WHERE m.slug = a.slug AND (m.included = 1 OR m.manual = 1)) "
            "ORDER BY slug"));
        if (!non_library)
            return std::unexpected(non_library.error());
        while (non_library->next()) {
            const auto slug = non_library->value(0).toString();
            free.insert(slug, {.year = optionalInt(non_library->value(1)),
                               .title = non_library->value(2).toString(),
                               .seed = false});
        }
        auto members =
            database_.run(QStringLiteral("SELECT slug FROM franchise_member WHERE included = 1"));
        if (!members)
            return std::unexpected(members.error());
        QSet<QString> grouped;
        while (members->next())
            grouped.insert(members->value(0).toString());
        auto edges =
            database_.run(QStringLiteral("SELECT source_slug, target_slug FROM anime_relation"));
        if (!edges)
            return std::unexpected(edges.error());
        QHash<QString, QStringList> links;
        QSet<QString> near_group;
        while (edges->next()) {
            const auto source = edges->value(0).toString();
            const auto target = edges->value(1).toString();
            if (free.contains(source) && free.contains(target)) {
                links[source].append(target);
                links[target].append(source);
            } else if (free.contains(source) && grouped.contains(target)) {
                near_group.insert(source);
            } else if (free.contains(target) && grouped.contains(source)) {
                near_group.insert(target);
            }
        }
        QSet<QString> seen;
        const auto now = nowMs();
        for (const auto& start : seed_order) {
            if (seen.contains(start) || !links.contains(start))
                continue;
            QStringList component;
            QStringList pending{start};
            seen.insert(start);
            while (!pending.isEmpty()) {
                const auto slug = pending.takeLast();
                component.append(slug);
                for (const auto& next : links.value(slug)) {
                    if (!seen.contains(next)) {
                        seen.insert(next);
                        pending.append(next);
                    }
                }
            }
            // Joining an existing franchise is discovery's call, never a new group's.
            if (std::ranges::any_of(component,
                                    [&](const QString& slug) { return near_group.contains(slug); }))
                continue;
            const auto first = std::ranges::min(component, [&](const QString& a, const QString& b) {
                const auto x = free.value(a);
                const auto y = free.value(b);
                const auto x_title = x.title.trimmed();
                const auto y_title = y.title.trimmed();
                if (x_title.isEmpty() != y_title.isEmpty())
                    return !x_title.isEmpty();
                if (x.year.has_value() != y.year.has_value())
                    return x.year.has_value();
                if (x.year != y.year)
                    return *x.year < *y.year;
                return x_title.compare(y_title, Qt::CaseInsensitive) < 0;
            });
            const auto first_title = free.value(first).title.trimmed();
            const auto id = createFranchise(first_title.isEmpty() ? first : first_title);
            if (!id)
                return std::unexpected(id.error());
            bool all_seeds_archived = true;
            bool any_seed_notify = false;
            for (const auto& slug : component) {
                const auto& work = free.value(slug);
                if (!work.seed)
                    continue;
                all_seeds_archived = all_seeds_archived && work.archived;
                any_seed_notify = any_seed_notify || work.notify;
            }
            for (const auto& slug : component) {
                auto member = database_.run(
                    QStringLiteral("INSERT INTO franchise_member(franchise_id, slug, included, "
                                   "manual) VALUES (?, ?, 1, 0)"),
                    {*id, slug});
                if (!member)
                    return std::unexpected(member.error());
                result.createdMembers.append(slug);
                if (!free.value(slug).seed) {
                    // Promote linked non-library installment into the library, clearing stale
                    // pre-BFS `refreshed_at` stubs so BFS fetches their detail & episodes ASAP.
                    const auto promoted = moving(slug, By::App, [&]() -> Stored<void> {
                        auto written = database_.run(
                            QStringLiteral(
                                "UPDATE anime SET archived = ?, notify = ?, auto_download = 0, "
                                "added_at = COALESCE(added_at, ?), refreshed_at = CASE WHEN "
                                "episodes_synced_at IS NULL THEN NULL ELSE refreshed_at END, "
                                "in_library = 1 WHERE slug = ?"),
                            {all_seeds_archived ? 1 : 0, any_seed_notify ? 1 : 0, now, slug});
                        return written ? Stored<void>() : std::unexpected(written.error());
                    });
                    if (!promoted)
                        return promoted;
                    result.admitted.append(slug);
                }
            }
            ++result.created;
        }
        return {};
    });
    if (!applied)
        return std::unexpected(applied.error());
    return result;
}

Stored<QStringList> LibraryRepository::franchiseMembers(const QString& slug) const {
    auto query = database_.run(QStringLiteral(R"sql(
SELECT m2.slug
FROM franchise_member m1
JOIN franchise_member m2 ON m2.franchise_id = m1.franchise_id AND m2.included = 1
JOIN anime a ON a.slug = m2.slug
WHERE m1.slug = ? AND m1.included = 1 AND a.in_library = 1
ORDER BY m2.slug
)sql"),
                               {slug});
    if (!query)
        return std::unexpected(query.error());
    QStringList result;
    while (query->next())
        result.append(query->value(0).toString());
    return result;
}

Stored<QStringList> LibraryRepository::franchiseMembers(qint64 franchise_id) const {
    auto query = database_.run(QStringLiteral(R"sql(
SELECT m.slug
FROM franchise_member m
JOIN anime a ON a.slug = m.slug
WHERE m.franchise_id = ? AND m.included = 1 AND a.in_library = 1
ORDER BY m.slug
)sql"),
                               {franchise_id});
    if (!query)
        return std::unexpected(query.error());
    QStringList result;
    while (query->next())
        result.append(query->value(0).toString());
    return result;
}

Stored<QStringList> LibraryRepository::unrefreshedFranchiseMembers(const QString& slug) const {
    auto query = database_.run(QStringLiteral(R"sql(
SELECT m2.slug
FROM franchise_member m1
JOIN franchise_member m2 ON m2.franchise_id = m1.franchise_id AND m2.included = 1
JOIN anime a ON a.slug = m2.slug
WHERE m1.slug = ? AND m1.included = 1
  AND a.in_library = 1
  AND (a.refreshed_at IS NULL OR a.refreshed_at <= 0)
ORDER BY m2.slug
)sql"),
                               {slug});
    if (!query)
        return std::unexpected(query.error());
    QStringList result;
    while (query->next())
        result.append(query->value(0).toString());
    return result;
}

Stored<int> LibraryRepository::once(const QString& name, const std::function<Stored<int>()>& work) {
    auto marker = database_.run(QStringLiteral("SELECT 1 FROM maintenance WHERE name = ?"), {name});
    if (!marker) {
        return std::unexpected(marker.error());
    }
    if (marker->next()) {
        return 0;
    }
    marker->finish();
    int changed = 0;
    const auto applied = database_.transaction([&]() -> Stored<void> {
        const auto done = work();
        if (!done) {
            return std::unexpected(done.error());
        }
        changed = *done;
        auto marked =
            database_.run(QStringLiteral("INSERT INTO maintenance(name, done_at) VALUES (?, ?)"),
                          {name, storage::nowMs()});
        if (!marked) {
            return std::unexpected(marked.error());
        }
        return {};
    });
    if (!applied) {
        return std::unexpected(applied.error());
    }
    return changed;
}

Stored<int> LibraryRepository::resetLegacyRelationStubsOnce() {
    return once(QStringLiteral("reset-legacy-relation-stubs"), [this]() -> Stored<int> {
        auto updated = database_.run(QStringLiteral(R"sql(
UPDATE anime
SET refreshed_at = NULL
WHERE in_library = 1
  AND episodes_synced_at IS NULL
  AND refreshed_at IS NOT NULL
  AND slug IN (SELECT slug FROM franchise_member WHERE manual = 0)
)sql"));
        if (!updated) {
            return std::unexpected(updated.error());
        }
        return std::max(0, updated->numRowsAffected());
    });
}

Stored<int> LibraryRepository::forgetFalseStartsOnce() {
    return once(QStringLiteral("forget-false-starts"), [this]() -> Stored<int> {
        auto watching = database_.run(
            QStringLiteral("SELECT slug, number, position_ms, duration_ms FROM episode WHERE "
                           "state = 1"));
        if (!watching) {
            return std::unexpected(watching.error());
        }
        QList<std::pair<QString, double>> opened;
        while (watching->next()) {
            if (!countsAsStarted(watching->value(2).toLongLong(),
                                 watching->value(3).toLongLong())) {
                opened.append({watching->value(0).toString(), watching->value(1).toDouble()});
            }
        }
        watching->finish();
        for (const auto& [slug, number] : opened) {
            auto episode = database_.run(
                QStringLiteral("UPDATE episode SET state = 0, position_ms = 0, state_at = NULL "
                               "WHERE slug = ? AND number = ?"),
                {slug, number});
            if (!episode) {
                return std::unexpected(episode.error());
            }
            // Its last activity is the last episode really seen, if any.
            auto activity = database_.run(
                QStringLiteral("UPDATE anime SET last_activity_at = (SELECT MAX(state_at) FROM "
                               "episode WHERE episode.slug = anime.slug AND state <> 0) WHERE "
                               "slug = ?"),
                {slug});
            if (!activity) {
                return std::unexpected(activity.error());
            }
        }
        return static_cast<int>(opened.size());
    });
}

Stored<void> LibraryRepository::storeEpisodeFile(const QString& slug, double number,
                                                 const QString& path, qint64 size, qint64 id) {
    if (path.trimmed().isEmpty() || !QFileInfo(path).isAbsolute() || size < 0)
        return std::unexpected(StorageError{QStringLiteral("invalid media path or size")});
    if (auto ensured = ensureEpisode(slug, number); !ensured)
        return ensured;
    auto file =
        database_.run(QStringLiteral("INSERT INTO media_file(id, path, path_key, size) VALUES ("
                                     "(SELECT ? WHERE NOT EXISTS (SELECT 1 FROM media_file WHERE "
                                     "id = ?)), ?, ?, ?) ON CONFLICT(path_key) DO UPDATE SET "
                                     "size = excluded.size"),
                      {id > 0 ? QVariant(id) : QVariant(QMetaType::fromType<qint64>()), id,
                       normalizedPath(path), pathKey(path), size});
    if (!file)
        return std::unexpected(file.error());
    auto mapping =
        database_.run(QStringLiteral("INSERT OR IGNORE INTO episode_file(slug, number, file_id) "
                                     "SELECT ?, ?, id FROM media_file WHERE path_key = ?"),
                      {slug, number, pathKey(path)});
    if (!mapping)
        return std::unexpected(mapping.error());
    return updateLegacyFile(slug, number);
}

Stored<QList<EpisodeLocation>> LibraryRepository::episodeLocations(const QString& slug,
                                                                   double number) const {
    auto query = database_.run(
        QStringLiteral(
            "SELECT f.path, f.size, f.id FROM episode_file e JOIN media_file f ON f.id = "
            "e.file_id WHERE e.slug = ? AND e.number = ? ORDER BY f.id"),
        {slug, number});
    if (!query)
        return std::unexpected(query.error());
    QList<EpisodeLocation> result;
    while (query->next())
        result.append({query->value(0).toString(), query->value(1).toLongLong(),
                       query->value(2).toLongLong()});
    return result;
}

Stored<void> LibraryRepository::selectBestFile(const QString& slug, EpisodeRecord& episode) const {
    auto locations = episodeLocations(slug, episode.number);
    if (!locations)
        return std::unexpected(locations.error());
    applyBestLocation(*locations, absent_, episode);
    return {};
}

Stored<void> LibraryRepository::updateLegacyFile(const QString& slug, double number) {
    EpisodeRecord record;
    record.number = number;
    if (auto best = selectBestFile(slug, record); !best)
        return best;
    auto result = database_.run(
        QStringLiteral(
            "UPDATE episode SET file_path = ?, file_size = ? WHERE slug = ? AND number = ?"),
        {record.filePath.isEmpty() ? QVariant(QMetaType::fromType<QString>())
                                   : QVariant(record.filePath),
         record.filePath.isEmpty() ? QVariant(QMetaType::fromType<qint64>())
                                   : QVariant(record.fileSize),
         slug, number});
    if (!result)
        return std::unexpected(result.error());
    return {};
}

Stored<void> LibraryRepository::pruneUnreferencedFile(const QString& path) {
    auto cleanup =
        database_.run(QStringLiteral("DELETE FROM media_file WHERE path_key = ? AND NOT EXISTS "
                                     "(SELECT 1 FROM episode_file WHERE file_id = media_file.id)"),
                      {pathKey(path)});
    if (!cleanup)
        return std::unexpected(cleanup.error());
    return {};
}

Stored<bool> LibraryRepository::sharesFiles(const QString& slug) const {
    auto query = database_.run(
        QStringLiteral("SELECT EXISTS(SELECT 1 FROM episode_file mine JOIN episode_file other ON "
                       "other.file_id = mine.file_id JOIN episode e ON e.slug = other.slug AND "
                       "e.number = other.number WHERE mine.slug = ? AND (e.slug <> mine.slug OR "
                       "e.state <> 2))"),
        {slug});
    if (!query) {
        return std::unexpected(query.error());
    }
    query->next();
    return query->value(0).toBool();
}

Stored<QList<std::tuple<QString, double>>>
LibraryRepository::episodeFileMappings(const QString& path) const {
    auto query = database_.run(
        QStringLiteral("SELECT e.slug, e.number FROM episode_file e JOIN media_file f ON f.id = "
                       "e.file_id WHERE f.path_key = ? ORDER BY e.slug, e.number"),
        {pathKey(path)});
    if (!query)
        return std::unexpected(query.error());
    QList<std::tuple<QString, double>> result;
    while (query->next())
        result.append({query->value(0).toString(), query->value(1).toDouble()});
    return result;
}

Stored<void> LibraryRepository::removeEpisodeFile(const QString& slug, double number,
                                                  const QString& path) {
    return database_.transaction([&] { return dropEpisodeFile(slug, number, path); });
}

Stored<void> LibraryRepository::dropEpisodeFile(const QString& slug, double number,
                                                const QString& path) {
    auto result = database_.run(
        QStringLiteral("DELETE FROM episode_file WHERE slug = ? AND number = ? AND file_id IN "
                       "(SELECT id FROM media_file WHERE path_key = ?)"),
        {slug, number, pathKey(path)});
    if (!result)
        return std::unexpected(result.error());
    if (auto pruned = pruneUnreferencedFile(path); !pruned)
        return pruned;
    return updateLegacyFile(slug, number);
}

Stored<void> LibraryRepository::importEpisodeFile(const QString& slug, double number,
                                                  const QString& path, qint64 size, bool watched) {
    return database_.transaction([&]() -> Stored<void> {
        if (auto stored = storeEpisodeFile(slug, number, path, size); !stored)
            return stored;
        if (watched) {
            auto state = database_.run(
                QStringLiteral("UPDATE episode SET state = 2, state_at = NULL, position_ms = 0, "
                               "is_new = 0 WHERE slug = ? AND number = ? AND state = 0"),
                {slug, number});
            if (!state)
                return std::unexpected(state.error());
        }
        return {};
    });
}

Stored<QString> LibraryRepository::workFolder(const QString& directory, const QString& slug,
                                              const QString& title, bool on_disk) const {
    return library::workFolder(database_, directory, slug, title, on_disk);
}

Stored<bool> LibraryRepository::holdsOthers(const QString& folder, const QString& slug) const {
    return library::holdsOthers(database_, folder, slug);
}

Stored<int> LibraryRepository::relocateFiles(const QString& from, const QString& to) {
    const auto source = normalizedPath(from);
    const auto target = normalizedPath(to);
    const auto moved = [&](const QString& path) {
        const auto clean = normalizedPath(path);
        return util::isInside(clean, source) ? target + clean.mid(source.size()) : QString();
    };
    // SAVEPOINT works safely both standalone (starting an implicit transaction) and nested
    // inside a caller's transaction (such as migrateWorkFolders).
    if (auto sp = database_.run(QStringLiteral("SAVEPOINT relocate_files")); !sp)
        return std::unexpected(sp.error());
    const auto rollback = [&] {
        static_cast<void>(database_.run(QStringLiteral("ROLLBACK TO SAVEPOINT relocate_files")));
        static_cast<void>(database_.run(QStringLiteral("RELEASE SAVEPOINT relocate_files")));
    };
    auto files = database_.run(QStringLiteral("SELECT id, path FROM media_file"));
    if (!files) {
        rollback();
        return std::unexpected(files.error());
    }
    QList<std::pair<qint64, QString>> renamed;
    while (files->next()) {
        if (const auto path = moved(files->value(1).toString()); !path.isEmpty())
            renamed.append({files->value(0).toLongLong(), path});
    }
    files->finish();
    for (const auto& [id, path] : renamed) {
        auto updated = database_.run(
            QStringLiteral("UPDATE media_file SET path = ?, path_key = ? WHERE id = ?"),
            {path, pathKey(path), id});
        if (!updated) {
            rollback();
            return std::unexpected(updated.error());
        }
    }
    auto episodes = database_.run(
        QStringLiteral("SELECT slug, number, file_path FROM episode WHERE file_path IS NOT NULL"));
    if (!episodes) {
        rollback();
        return std::unexpected(episodes.error());
    }
    QList<std::tuple<QString, double, QString>> legacy;
    while (episodes->next()) {
        if (const auto path = moved(episodes->value(2).toString()); !path.isEmpty())
            legacy.append({episodes->value(0).toString(), episodes->value(1).toDouble(), path});
    }
    episodes->finish();
    for (const auto& [slug, number, path] : legacy) {
        auto updated = database_.run(
            QStringLiteral("UPDATE episode SET file_path = ? WHERE slug = ? AND number = ?"),
            {path, slug, number});
        if (!updated) {
            rollback();
            return std::unexpected(updated.error());
        }
    }
    if (auto released = database_.run(QStringLiteral("RELEASE SAVEPOINT relocate_files"));
        !released) {
        rollback();
        return std::unexpected(released.error());
    }
    return static_cast<int>(renamed.size());
}

} // namespace animehub::library
