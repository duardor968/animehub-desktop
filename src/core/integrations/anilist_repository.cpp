#include "anilist_repository.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <array>
#include <utility>

namespace animehub::integrations::anilist {
namespace {

using storage::nowMs;

constexpr std::array kStates{
    std::pair{MatchState::Linked, "linked"}, std::pair{MatchState::Doubtful, "doubtful"},
    std::pair{MatchState::Missing, "missing"}, std::pair{MatchState::Excluded, "excluded"}};

const QStringList kStartOver{
    QStringLiteral("DELETE FROM anilist_pending"),
    QStringLiteral("UPDATE anilist_match SET sent_progress = NULL, sent_score = NULL")};

QString nameOf(MatchState state) {
    for (const auto& [value, name] : kStates) {
        if (value == state) {
            return QString::fromLatin1(name);
        }
    }
    return QStringLiteral("missing");
}

MatchState stateFrom(const QString& name) {
    for (const auto& [value, known] : kStates) {
        if (name == QLatin1StringView(known)) {
            return value;
        }
    }
    return MatchState::Missing;
}

QJsonObject write(const Media& media) {
    return {{QStringLiteral("id"), media.id},
            {QStringLiteral("title"), media.title},
            {QStringLiteral("format"), media.format},
            {QStringLiteral("year"), media.year},
            {QStringLiteral("episodes"), media.episodes},
            {QStringLiteral("page"), media.page.toString()},
            {QStringLiteral("poster"), media.poster.toString()}};
}

QString write(const QList<Candidate>& candidates) {
    QJsonArray list;
    for (const auto& candidate : candidates) {
        QJsonArray parts;
        for (const auto& media : candidate) {
            parts.append(write(media));
        }
        list.append(parts);
    }
    return QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact));
}

QList<Candidate> readCandidates(const QString& text) {
    QList<Candidate> candidates;
    for (const auto& value : QJsonDocument::fromJson(text.toUtf8()).array()) {
        Candidate parts;
        for (const auto& part : value.toArray()) {
            const auto object = part.toObject();
            parts.append({.id = object.value(u"id").toInt(),
                          .title = object.value(u"title").toString(),
                          .format = object.value(u"format").toString(),
                          .year = object.value(u"year").toInt(),
                          .episodes = object.value(u"episodes").toInt(),
                          .page = QUrl(object.value(u"page").toString()),
                          .poster = QUrl(object.value(u"poster").toString())});
        }
        if (!parts.isEmpty()) {
            candidates.append(parts);
        }
    }
    return candidates;
}

// "12/8": watched up to the twelfth, and an 8.
QString write(const Reach& reach) {
    return QStringLiteral("%1/%2").arg(reach.watched).arg(reach.score);
}

template <class T> std::optional<T> optional(const QVariant& value) {
    return value.isNull() ? std::nullopt : std::optional<T>(value.value<T>());
}

template <class T> QVariant variant(const std::optional<T>& value) {
    return value ? QVariant::fromValue(*value) : QVariant();
}

Stored<void> done(const Stored<QSqlQuery>& query) {
    if (!query) {
        return std::unexpected(query.error());
    }
    return {};
}

} // namespace

Stored<QList<LocalWork>> Repository::queryWorks(const QString& condition,
                                                const QVariantList& bindings) const {
    auto query = database_.run(QStringLiteral(R"sql(
SELECT a.slug, a.title, a.alternative_title, a.category, a.start_year, a.episode_count, a.status,
       a.poster_url, a.score, COUNT(e.number), MIN(e.number), MAX(e.number),
       MAX(CASE WHEN e.state = 2 THEN e.number END)
FROM anime a LEFT JOIN episode e ON e.slug = a.slug AND e.number = CAST(e.number AS INTEGER)
WHERE a.in_library = 1 AND %1
GROUP BY a.slug ORDER BY a.added_at, a.slug
)sql")
                                   .arg(condition),
                               bindings);
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<LocalWork> works;
    while (query->next()) {
        works.append({.slug = query->value(0).toString(),
                      .title = {.title = query->value(1).toString(),
                                .alternativeTitle = query->value(2).toString(),
                                .category = query->value(3).toString(),
                                .startYear = optional<int>(query->value(4)),
                                .episodeCount = optional<int>(query->value(5)),
                                .wholeEpisodes = query->value(9).toInt(),
                                .finished = query->value(6).toString() == u"FINISHED"},
                      .posterUrl = QUrl(query->value(7).toString()),
                      .score = optional<int>(query->value(8)),
                      .firstNumber = optional<int>(query->value(10)),
                      .lastNumber = optional<int>(query->value(11)),
                      .watchedThrough = optional<int>(query->value(12))});
    }
    return works;
}

Stored<QList<LocalWork>> Repository::works() const {
    return queryWorks(QStringLiteral("1"), {});
}

Stored<std::optional<LocalWork>> Repository::work(const QString& slug) const {
    auto works = queryWorks(QStringLiteral("a.slug = ?"), {slug});
    if (!works) {
        return std::unexpected(works.error());
    }
    return works->isEmpty() ? std::optional<LocalWork>() : std::optional(works->takeFirst());
}

Stored<QHash<QString, Match>> Repository::queryMatches(const QString& condition,
                                                       const QVariantList& bindings) const {
    auto rows =
        database_.run(QStringLiteral("SELECT slug, state, manual, candidates, checked_at, "
                                     "sent_progress, sent_score FROM anilist_match WHERE ") +
                          condition,
                      bindings);
    if (!rows) {
        return std::unexpected(rows.error());
    }
    QHash<QString, Match> matches;
    while (rows->next()) {
        Match match{.slug = rows->value(0).toString(),
                    .state = stateFrom(rows->value(1).toString()),
                    .manual = rows->value(2).toBool(),
                    .candidates = readCandidates(rows->value(3).toString()),
                    .checkedAt = rows->value(4).toLongLong()};
        if (!rows->value(5).isNull()) {
            match.sent = Reach{.watched = rows->value(5).toInt(), .score = rows->value(6).toInt()};
        }
        matches.insert(match.slug, match);
    }
    auto parts = database_.run(QStringLiteral("SELECT slug, media_id, title, format, year, "
                                              "episodes, page FROM anilist_part WHERE %1 "
                                              "ORDER BY slug, part")
                                   .arg(condition),
                               bindings);
    if (!parts) {
        return std::unexpected(parts.error());
    }
    while (parts->next()) {
        if (const auto match = matches.find(parts->value(0).toString()); match != matches.end()) {
            match->parts.append({.id = parts->value(1).toInt(),
                                 .title = parts->value(2).toString(),
                                 .format = parts->value(3).toString(),
                                 .year = parts->value(4).toInt(),
                                 .episodes = parts->value(5).toInt(),
                                 .page = QUrl(parts->value(6).toString())});
        }
    }
    return matches;
}

Stored<QHash<QString, Match>> Repository::matches() const {
    return queryMatches(QStringLiteral("1"), {});
}

Stored<std::optional<Match>> Repository::match(const QString& slug) const {
    auto matches = queryMatches(QStringLiteral("slug = ?"), {slug});
    if (!matches) {
        return std::unexpected(matches.error());
    }
    return matches->contains(slug) ? std::optional(matches->take(slug)) : std::optional<Match>();
}

Stored<void> Repository::saveMatch(const Match& match) {
    return database_.transaction([&]() -> Stored<void> {
        // Replaced whole, with its parts.
        if (auto old = removeMatch(match.slug); !old) {
            return old;
        }
        const auto sent = match.sent.value_or(Reach{});
        if (auto row = database_.run(
                QStringLiteral("INSERT INTO anilist_match (slug, state, manual, candidates, "
                               "sent_progress, sent_score, checked_at) VALUES (?, ?, ?, ?, ?, ?, "
                               "?)"),
                {match.slug, nameOf(match.state), match.manual ? 1 : 0, write(match.candidates),
                 match.sent ? QVariant(sent.watched) : QVariant(),
                 match.sent ? QVariant(sent.score) : QVariant(), match.checkedAt});
            !row) {
            return std::unexpected(row.error());
        }
        int number = 0;
        for (const auto& media : match.parts) {
            auto row = database_.run(
                QStringLiteral("INSERT INTO anilist_part (slug, part, media_id, title, format, "
                               "year, episodes, page) VALUES (?, ?, ?, ?, ?, ?, ?, ?)"),
                {match.slug, ++number, media.id, media.title, media.format, media.year,
                 media.episodes, media.page.toString()});
            if (!row) {
                return std::unexpected(row.error());
            }
        }
        return {};
    });
}

Stored<void> Repository::saveSent(const QHash<QString, Reach>& sent) {
    return database_.transaction([&]() -> Stored<void> {
        for (const auto& [slug, reach] : sent.asKeyValueRange()) {
            auto saved = database_.run(QStringLiteral("UPDATE anilist_match SET sent_progress = ?, "
                                                      "sent_score = ? WHERE slug = ?"),
                                       {reach.watched, reach.score, slug});
            if (!saved) {
                return std::unexpected(saved.error());
            }
        }
        return {};
    });
}

Stored<void> Repository::removeMatch(const QString& slug) {
    return done(database_.run(QStringLiteral("DELETE FROM anilist_match WHERE slug = ?"), {slug}));
}

Stored<void> Repository::forgetRemoved() {
    return database_.transaction([&]() -> Stored<void> {
        for (const auto* table : {"anilist_match", "anilist_pending"}) {
            auto gone = database_.run(
                QStringLiteral("DELETE FROM %1 WHERE slug IN (SELECT slug FROM anime WHERE "
                               "in_library = 0)")
                    .arg(QLatin1StringView(table)));
            if (!gone) {
                return std::unexpected(gone.error());
            }
        }
        return {};
    });
}

Stored<QStringList> Repository::unmatched() const {
    auto query = database_.run(
        QStringLiteral("SELECT slug FROM anime WHERE in_library = 1 AND slug NOT IN (SELECT slug "
                       "FROM anilist_match) ORDER BY added_at, slug"));
    if (!query) {
        return std::unexpected(query.error());
    }
    QStringList slugs;
    while (query->next()) {
        slugs.append(query->value(0).toString());
    }
    return slugs;
}

Stored<void> Repository::enqueue(const Pending& pending) {
    // It keeps its place: what waited longest goes first. The same change again is the same one,
    // refused or not.
    return done(database_.run(
        QStringLiteral("INSERT INTO anilist_pending (slug, wanted, queued_at) VALUES (?, ?, ?) "
                       "ON CONFLICT (slug) DO UPDATE SET wanted = excluded.wanted, refused = 0 "
                       "WHERE wanted <> excluded.wanted"),
        {pending.slug, write(pending.wanted), nowMs()}));
}

Stored<std::optional<Pending>> Repository::nextPending() const {
    auto query =
        database_.run(QStringLiteral("SELECT slug, wanted FROM anilist_pending WHERE refused = 0 "
                                     "ORDER BY queued_at, slug LIMIT 1"));
    if (!query) {
        return std::unexpected(query.error());
    }
    if (!query->next()) {
        return std::optional<Pending>();
    }
    const auto wanted = query->value(1).toString().split(u'/');
    return std::optional(
        Pending{.slug = query->value(0).toString(),
                .wanted = {.watched = wanted.value(0).toInt(), .score = wanted.value(1).toInt()}});
}

Stored<QSet<QString>> Repository::pendingSlugs() const {
    auto query = database_.run(QStringLiteral("SELECT slug FROM anilist_pending"));
    if (!query) {
        return std::unexpected(query.error());
    }
    QSet<QString> slugs;
    while (query->next()) {
        slugs.insert(query->value(0).toString());
    }
    return slugs;
}

Stored<int> Repository::pendingCount() const {
    auto query =
        database_.run(QStringLiteral("SELECT COUNT(*) FROM anilist_pending WHERE refused = 0"));
    if (!query) {
        return std::unexpected(query.error());
    }
    return query->next() ? query->value(0).toInt() : 0;
}

Stored<QStringList> Repository::refused() const {
    auto query = database_.run(
        QStringLiteral("SELECT slug FROM anilist_pending WHERE refused = 1 ORDER BY queued_at"));
    if (!query) {
        return std::unexpected(query.error());
    }
    QStringList slugs;
    while (query->next()) {
        slugs.append(query->value(0).toString());
    }
    return slugs;
}

Stored<void> Repository::refuse(const Pending& pending) {
    return done(database_.run(QStringLiteral("UPDATE anilist_pending SET refused = 1 WHERE slug = "
                                             "? AND wanted = ?"),
                              {pending.slug, write(pending.wanted)}));
}

Stored<void> Repository::retryRefused() {
    return done(database_.run(QStringLiteral("UPDATE anilist_pending SET refused = 0")));
}

Stored<void> Repository::dequeue(const Pending& pending) {
    return done(
        database_.run(QStringLiteral("DELETE FROM anilist_pending WHERE slug = ? AND wanted = ?"),
                      {pending.slug, write(pending.wanted)}));
}

Stored<void> Repository::dropPending(const QString& slug) {
    return done(
        database_.run(QStringLiteral("DELETE FROM anilist_pending WHERE slug = ?"), {slug}));
}

Stored<std::optional<Account>> Repository::account() const {
    auto query =
        database_.run(QStringLiteral("SELECT user_id, name, expired FROM anilist_account"));
    if (!query) {
        return std::unexpected(query.error());
    }
    if (!query->next()) {
        return std::optional<Account>();
    }
    return std::optional(Account{.userId = query->value(0).toLongLong(),
                                 .name = query->value(1).toString(),
                                 .expired = query->value(2).toBool()});
}

Stored<void> Repository::saveAccount(const Account& account) {
    return done(database_.run(
        QStringLiteral("INSERT OR REPLACE INTO anilist_account (id, user_id, name, expired) "
                       "VALUES (1, ?, ?, ?)"),
        {account.userId, account.name, account.expired ? 1 : 0}));
}

Stored<void> Repository::runAll(const QStringList& statements) {
    return database_.transaction([&]() -> Stored<void> {
        for (const auto& sql : statements) {
            if (auto result = database_.run(sql); !result) {
                return std::unexpected(result.error());
            }
        }
        return {};
    });
}

Stored<void> Repository::startOver() {
    return runAll(kStartOver);
}

Stored<void> Repository::forgetAccount() {
    return runAll(kStartOver + QStringList{QStringLiteral("DELETE FROM anilist_account")});
}

Stored<QList<EpisodeBefore>> Repository::bringProgress(const QHash<QString, int>& through) {
    QList<EpisodeBefore> before;
    auto brought = database_.transaction([&]() -> Stored<void> {
        for (const auto& [slug, number] : through.asKeyValueRange()) {
            auto episodes = database_.run(
                QStringLiteral("SELECT number, state, position_ms, state_at, is_new FROM episode "
                               "WHERE slug = ? AND number <= ? AND state <> 2 ORDER BY number"),
                {slug, number});
            if (!episodes) {
                return std::unexpected(episodes.error());
            }
            while (episodes->next()) {
                before.append({.slug = slug,
                               .number = episodes->value(0).toDouble(),
                               .state = episodes->value(1).toInt(),
                               .positionMs = episodes->value(2).toLongLong(),
                               .stateAt = optional<qint64>(episodes->value(3)),
                               .isNew = episodes->value(4).toBool()});
            }
            episodes->finish();
            if (auto marked = database_.run(
                    QStringLiteral("UPDATE episode SET state = 2, position_ms = 0, state_at = "
                                   "NULL, is_new = 0 WHERE slug = ? AND number <= ? AND state <> "
                                   "2"),
                    {slug, number});
                !marked) {
                return std::unexpected(marked.error());
            }
        }
        return {};
    });
    if (!brought) {
        return std::unexpected(brought.error());
    }
    return before;
}

Stored<void> Repository::undoProgress(const QList<EpisodeBefore>& before) {
    return database_.transaction([&]() -> Stored<void> {
        for (const auto& episode : before) {
            auto restored = database_.run(
                QStringLiteral("UPDATE episode SET state = ?, position_ms = ?, state_at = ?, "
                               "is_new = ? WHERE slug = ? AND number = ? AND state = 2 AND "
                               "state_at IS NULL"),
                {episode.state, episode.positionMs, variant(episode.stateAt), episode.isNew ? 1 : 0,
                 episode.slug, episode.number});
            if (!restored) {
                return std::unexpected(restored.error());
            }
        }
        return {};
    });
}

} // namespace animehub::integrations::anilist
