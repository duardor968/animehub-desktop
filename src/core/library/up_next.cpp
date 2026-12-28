#include "up_next.h"

#include <algorithm>
#include <functional>

namespace animehub::library {
namespace {

using storage::Database;
using storage::nowMs;
using storage::StorageError;

// Between two neighbours when they are put: there is room for one in the middle some twenty times
// before everything is spread out again.
constexpr qint64 kStep = 1 << 20;

const auto kNotThere = QStringLiteral("the episode is not in the playlist");

std::unexpected<StorageError> failed(const StorageError& error) {
    return std::unexpected(error);
}

// The first statement of a change. A transaction that begins by reading cannot write once another
// connection did meanwhile; this one waits its turn first.
Stored<void> hold(const Database& database) {
    auto held = database.run(QStringLiteral("UPDATE up_next SET position = position WHERE FALSE"));
    if (!held) {
        return failed(held.error());
    }
    return {};
}

Stored<QList<UpNextBackup::Entry>> orderOf(const Database& database) {
    auto query = database.run(
        QStringLiteral("SELECT slug, number, added_at FROM up_next ORDER BY position"));
    if (!query) {
        return failed(query.error());
    }
    QList<UpNextBackup::Entry> order;
    while (query->next()) {
        order.append(
            {.key = {.slug = query->value(0).toString(), .number = query->value(1).toDouble()},
             .addedAt = query->value(2).toLongLong()});
    }
    return order;
}

// The position of `key`, or none.
Stored<std::optional<qint64>> positionOf(const Database& database, const EpisodeKey& key) {
    auto query =
        database.run(QStringLiteral("SELECT position FROM up_next WHERE slug = ? AND number = ?"),
                     {key.slug, key.number});
    if (!query) {
        return failed(query.error());
    }
    return query->next() ? std::optional(query->value(0).toLongLong()) : std::nullopt;
}

// Writes `order`: all of it, evenly spaced. Past the last position in use, in order, so that no
// two rows ever have the same one on the way.
Stored<void> spread(const Database& database, const QList<UpNextBackup::Entry>& order) {
    auto last = database.run(QStringLiteral("SELECT COALESCE(MAX(position), 0) FROM up_next"));
    if (!last || !last->next()) {
        return failed(last ? storage::failure(last->lastError()) : last.error());
    }
    auto position = last->value(0).toLongLong();
    last->finish();
    auto write = database.prepare(QStringLiteral(
        "INSERT INTO up_next (position, slug, number, added_at) VALUES (?, ?, ?, ?) ON "
        "CONFLICT(slug, number) DO UPDATE SET position = excluded.position"));
    if (!write) {
        return failed(write.error());
    }
    for (const auto& entry : order) {
        position += kStep;
        if (auto written = database.execute(
                *write, {position, entry.key.slug, entry.key.number, entry.addedAt});
            !written) {
            return written;
        }
    }
    return {};
}

// A free position just before `next`, or after all without it; `key` is about to leave its own.
// None when its neighbours leave no room.
Stored<std::optional<qint64>> roomBefore(const Database& database, const EpisodeKey& key,
                                         const std::optional<EpisodeKey>& next) {
    std::optional<qint64> after;
    if (next) {
        const auto found = positionOf(database, *next);
        if (!found) {
            return failed(found.error());
        }
        if (!*found) {
            return failed({.message = kNotThere});
        }
        after = *found;
    }
    auto query = database.run(
        QStringLiteral("SELECT MAX(position) FROM up_next WHERE position < ? AND NOT (slug = ? "
                       "AND number = ?)"),
        {after.value_or(std::numeric_limits<qint64>::max()), key.slug, key.number});
    if (!query || !query->next()) {
        return failed(query ? storage::failure(query->lastError()) : query.error());
    }
    const auto before =
        query->value(0).isNull() ? std::nullopt : std::optional(query->value(0).toLongLong());
    if (!before) {
        return after ? *after - kStep : kStep;
    }
    if (!after) {
        return *before + kStep;
    }
    const auto middle = *before + ((*after - *before) / 2);
    return middle > *before ? std::optional(middle) : std::nullopt;
}

// `key`, new or already there, goes before `next`.
Stored<void> place(const Database& database, const EpisodeKey& key,
                   const std::optional<EpisodeKey>& next) {
    auto room = roomBefore(database, key, next);
    if (room && !*room) {
        const auto order = orderOf(database);
        if (!order) {
            return failed(order.error());
        }
        if (auto spaced = spread(database, *order); !spaced) {
            return spaced;
        }
        room = roomBefore(database, key, next);
    }
    if (!room) {
        return failed(room.error());
    }
    auto placed = database.run(
        QStringLiteral("INSERT INTO up_next (position, slug, number, added_at) VALUES (?, ?, ?, "
                       "?) ON CONFLICT(slug, number) DO UPDATE SET position = excluded.position"),
        {room->value(), key.slug, key.number, nowMs()});
    if (!placed) {
        return failed(placed.error());
    }
    return {};
}

Stored<UpNextBackup> backUpWhere(const Database& database,
                                 const std::function<bool(const EpisodeKey&)>& goes) {
    auto order = orderOf(database);
    if (!order) {
        return failed(order.error());
    }
    UpNextBackup backup;
    for (const auto& entry : std::as_const(*order)) {
        if (goes(entry.key)) {
            backup.chosen.insert(entry.key);
        }
    }
    if (!backup.empty()) {
        backup.order = std::move(*order);
    }
    return backup;
}

// `chosen`: a condition on `u`, the playlist's rows.
Stored<QList<UpNextEpisode>> read(const Database& database, const QString& chosen,
                                  const QVariantList& bindings) {
    // Apart from the rows: once for each work, whatever how many of its episodes are in.
    auto lengths = database.run(
        QStringLiteral("SELECT e.slug, AVG(e.duration_ms) FROM episode e WHERE e.duration_ms > 0 "
                       "AND e.slug IN (SELECT u.slug FROM up_next u WHERE %1) GROUP BY e.slug")
            .arg(chosen),
        bindings);
    if (!lengths) {
        return failed(lengths.error());
    }
    QHash<QString, qint64> usual;
    while (lengths->next()) {
        usual.insert(lengths->value(0).toString(), lengths->value(1).toLongLong());
    }
    lengths->finish();
    // One row for each copy on disk, together.
    auto query = database.run(QStringLiteral(R"sql(
SELECT u.slug, u.number, a.title, a.poster_url, COALESCE(e.title, ''), COALESCE(e.image_url, ''),
       a.category = 'Película',
       a.episode_count = 1 OR (a.episode_count IS NULL AND a.status = 'FINISHED' AND
                               (SELECT COUNT(*) FROM episode k WHERE k.slug = a.slug) = 1),
       COALESCE(e.state, 0), COALESCE(e.position_ms, 0), COALESCE(e.duration_ms, 0), m.path
FROM up_next u
JOIN anime a ON a.slug = u.slug AND a.archived = 0
LEFT JOIN episode e ON e.slug = u.slug AND e.number = u.number
LEFT JOIN episode_file f ON f.slug = u.slug AND f.number = u.number
LEFT JOIN media_file m ON m.id = f.file_id
WHERE %1
ORDER BY u.position, m.id
)sql")
                                  .arg(chosen),
                              bindings);
    if (!query) {
        return failed(query.error());
    }
    QList<UpNextEpisode> episodes;
    while (query->next()) {
        const EpisodeKey key{.slug = query->value(0).toString(),
                             .number = query->value(1).toDouble()};
        if (episodes.isEmpty() || episodes.last().key != key) {
            episodes.append({.key = key,
                             .title = query->value(2).toString(),
                             .posterUrl = QUrl(query->value(3).toString()),
                             .episodeTitle = query->value(4).toString(),
                             .imageUrl = QUrl(query->value(5).toString()),
                             .film = query->value(6).toBool(),
                             .single = query->value(7).toBool(),
                             .state = static_cast<WatchState>(query->value(8).toInt()),
                             .positionMs = query->value(9).toLongLong(),
                             .durationMs = query->value(10).toLongLong(),
                             .usualMs = usual.value(key.slug)});
        }
        if (!query->value(11).isNull()) {
            episodes.last().files.append(query->value(11).toString());
        }
    }
    return episodes;
}

} // namespace

Stored<QList<UpNextEpisode>> UpNext::episodes() const {
    return read(database_, QStringLiteral("TRUE"), {});
}

Stored<QList<UpNextEpisode>> UpNext::episodesOf(const QString& slug) const {
    return read(database_, QStringLiteral("u.slug = ?"), {slug});
}

Stored<bool> UpNext::contains(const EpisodeKey& key) const {
    return positionOf(database_, key).transform([](const std::optional<qint64>& position) {
        return position.has_value();
    });
}

Stored<void> UpNext::put(const EpisodeKey& key, Place where) {
    return put(QList<EpisodeKey>{key}, where);
}

Stored<void> UpNext::put(const QList<EpisodeKey>& keys, Place where) {
    return database_.transaction([&]() -> Stored<void> {
        if (auto held = hold(database_); !held) {
            return held;
        }
        std::optional<EpisodeKey> next; // the first of the others: they go before it
        if (where == Place::First) {
            const auto order = orderOf(database_);
            if (!order) {
                return failed(order.error());
            }
            for (qsizetype i = 0; i < order->size() && !next; ++i) {
                if (!keys.contains(order->at(i).key)) {
                    next = order->at(i).key;
                }
            }
        }
        for (const auto& key : keys) {
            if (auto placed = place(database_, key, next); !placed) {
                return placed;
            }
        }
        return {};
    });
}

Stored<void> UpNext::move(const EpisodeKey& key, const std::optional<EpisodeKey>& next) {
    return database_.transaction([&]() -> Stored<void> {
        if (auto held = hold(database_); !held) {
            return held;
        }
        const auto there = positionOf(database_, key);
        if (!there) {
            return failed(there.error());
        }
        if (!*there) {
            return failed({.message = kNotThere});
        }
        if (next == key) {
            return {};
        }
        return place(database_, key, next);
    });
}

Stored<UpNextBackup> UpNext::remove(const EpisodeKey& key) {
    UpNextBackup backup;
    auto removed = database_.transaction([&]() -> Stored<void> {
        if (auto held = hold(database_); !held) {
            return held;
        }
        auto taken = backUpWhere(database_, [&key](const EpisodeKey& each) { return each == key; });
        if (!taken) {
            return failed(taken.error());
        }
        backup = std::move(*taken);
        return leave(database_, key.slug, key.number, key.number);
    });
    if (!removed) {
        return failed(removed.error());
    }
    return backup;
}

Stored<UpNextBackup> UpNext::clear() {
    UpNextBackup backup;
    auto cleared = database_.transaction([&]() -> Stored<void> {
        if (auto held = hold(database_); !held) {
            return held;
        }
        auto taken = backUpWhere(database_, [](const EpisodeKey&) { return true; });
        if (!taken) {
            return failed(taken.error());
        }
        backup = std::move(*taken);
        if (auto gone = database_.run(QStringLiteral("DELETE FROM up_next")); !gone) {
            return failed(gone.error());
        }
        return {};
    });
    if (!cleared) {
        return failed(cleared.error());
    }
    return backup;
}

Stored<UpNextBackup> UpNext::backUp(const QString& slug) const {
    return backUpWhere(database_, [&slug](const EpisodeKey& key) { return key.slug == slug; });
}

Stored<UpNextBackup> UpNext::backUp(const QString& slug, const QList<double>& numbers) const {
    return backUpWhere(database_, [&](const EpisodeKey& key) {
        return key.slug == slug && numbers.contains(key.number);
    });
}

Stored<void> UpNext::restore(const UpNextBackup& backup) {
    return database_.transaction([&]() -> Stored<void> {
        if (auto held = hold(database_); !held) {
            return held;
        }
        return putBack(database_, backup);
    });
}

Stored<void> UpNext::putBack(const Database& database, const UpNextBackup& backup) {
    if (backup.empty()) {
        return {};
    }
    auto now = orderOf(database);
    if (!now) {
        return failed(now.error());
    }
    now->removeIf(
        [&backup](const UpNextBackup::Entry& entry) { return backup.chosen.contains(entry.key); });
    QSet<EpisodeKey> there;
    for (const auto& entry : std::as_const(*now)) {
        there.insert(entry.key);
    }
    std::optional<EpisodeKey> before;
    for (const auto& entry : backup.order) {
        if (backup.chosen.contains(entry.key)) {
            const auto at = before ? std::ranges::find(*now, *before, &UpNextBackup::Entry::key) + 1
                                   : now->begin();
            now->insert(at, entry);
        } else if (!there.contains(entry.key)) {
            continue; // it left on its own since
        }
        before = entry.key;
    }
    return spread(database, *now);
}

Stored<void> UpNext::leave(const Database& database, const QString& slug, double first, double last,
                           bool only_new) {
    auto sql = QStringLiteral("DELETE FROM up_next WHERE slug = ? AND number BETWEEN ? AND ?");
    if (only_new) {
        sql += QStringLiteral(" AND NOT EXISTS (SELECT 1 FROM episode e WHERE e.slug = "
                              "up_next.slug AND e.number = up_next.number AND e.state = 2)");
    }
    if (auto gone = database.run(sql, {slug, first, last}); !gone) {
        return failed(gone.error());
    }
    return {};
}

} // namespace animehub::library
