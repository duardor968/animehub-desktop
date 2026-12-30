// What the person changes of a work by hand, and taking it back: LibraryRepository::change and
// undo.
#include "library_repository.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlRecord>

#include <algorithm>
#include <array>
#include <ranges>

namespace animehub::library {
namespace {

// The person's columns of a work. The first ones say whether it is there and followed; what the
// person does to it afterwards keeps them as they are.
constexpr std::array kPersonal = {"in_library", "archived", "added_at",      "watch_later",
                                  "favorite",   "notify",   "auto_download", "score",
                                  "note",       "audio",    "keep_ahead",    "last_activity_at"};
// Of a work nobody has touched, as one never stored.
QVariantList untouched() {
    const QVariant none;
    return {0, 0, none, 0, 0, 1, 0, none, QStringLiteral(""), none, 0, none};
}
constexpr qsizetype kInLibrary = 0;
constexpr qsizetype kWatchLater = 3;
constexpr qsizetype kExisting = 4;
// Of those, what only a work in progress has. Its notices are a setting of any of them, and what
// was watched of it is told by its episodes.
constexpr std::array<qsizetype, 2> kGoingOn = {6, 10};

// The columns of an episode the person's marks write.
constexpr std::array kEpisode = {"state", "position_ms", "state_at", "duration_ms", "is_new"};
constexpr qsizetype kState = 0;
constexpr qsizetype kIsNew = 4;
constexpr qsizetype kStateColumns = 3; // what a playback writes too

// Of an episode `e`: nothing else of the library holds it, and it can go without taking that along.
constexpr auto kLoose =
    "NOT EXISTS (SELECT 1 FROM episode_file f WHERE f.slug = e.slug AND f.number = e.number) AND "
    "NOT EXISTS (SELECT 1 FROM up_next u WHERE u.slug = e.slug AND u.number = e.number) AND "
    "NOT EXISTS (SELECT 1 FROM download d WHERE d.slug = e.slug AND d.number = e.number)";

constexpr auto kMark = "source <> 'player' AND watched_ms = 0";
constexpr std::array kMarkColumns = {"number",   "source",     "started_at",
                                     "ended_at", "watched_ms", "finished"};

template <std::size_t Size>
QString named(const std::array<const char*, Size>& columns, QLatin1StringView after = {}) {
    QStringList names;
    for (const auto* column : columns) {
        names.append(QLatin1StringView(column) + after);
    }
    return names.join(QStringLiteral(", "));
}

QVariantList valuesOf(const QSqlQuery& query, int first = 0) {
    QVariantList values;
    for (int column = first; column < query.record().count(); ++column) {
        values.append(query.value(column));
    }
    return values;
}

// For `IN (SELECT value FROM json_each(?))`.
QString listOf(const QStringList& slugs) {
    return QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(slugs)).toJson(QJsonDocument::Compact));
}

// Left in progress, and another one of the work started since: it only stopped being the one.
bool gaveWay(const QVariantList& now, const QVariantList& left) {
    return !now.isEmpty() && !left.isEmpty() &&
           left[kState].toInt() == static_cast<int>(WatchState::Watching) &&
           now[kState].toInt() == static_cast<int>(WatchState::Unwatched) &&
           now.sliced(kState + 1, kStateColumns - 1) == left.sliced(kState + 1, kStateColumns - 1);
}

} // namespace

const QLatin1StringView LibraryRepository::kUntouched(R"sql(
a.favorite = 0 AND a.score IS NULL AND a.note = '' AND a.audio IS NULL AND a.watch_later = 0 AND
a.keep_ahead = 0 AND a.auto_download = 0 AND a.last_activity_at IS NULL AND
NOT EXISTS (SELECT 1 FROM episode e WHERE e.slug = a.slug AND (e.state <> 0 OR e.position_ms > 0)) AND
NOT EXISTS (SELECT 1 FROM viewing v WHERE v.slug = a.slug) AND
NOT EXISTS (SELECT 1 FROM up_next u WHERE u.slug = a.slug) AND
NOT EXISTS (SELECT 1 FROM franchise_member m WHERE m.slug = a.slug AND m.manual = 1) AND
NOT EXISTS (SELECT 1 FROM maintenance h WHERE h.name = 'by_hand/' || a.slug) AND
NOT EXISTS (SELECT 1 FROM download d WHERE d.slug = a.slug AND
            d.state NOT IN ('completed', 'cancelled'))
)sql");

bool WorkChange::moved() const {
    return before.anime.first(std::min(before.anime.size(), kExisting)) !=
           after.anime.first(std::min(after.anime.size(), kExisting));
}

Stored<WorkChange::Rows> LibraryRepository::rowsOf(const QString& slug) const {
    WorkChange::Rows rows;
    auto anime = database_.run(
        QStringLiteral("SELECT %1 FROM anime WHERE slug = ?").arg(named(kPersonal)), {slug});
    if (!anime) {
        return std::unexpected(anime.error());
    }
    if (anime->next()) {
        rows.anime = valuesOf(*anime);
    }
    anime->finish();
    auto episodes = database_.run(
        QStringLiteral("SELECT number, %1 FROM episode WHERE slug = ?").arg(named(kEpisode)),
        {slug});
    if (!episodes) {
        return std::unexpected(episodes.error());
    }
    while (episodes->next()) {
        rows.episodes.insert(episodes->value(0).toDouble(), valuesOf(*episodes, 1));
    }
    episodes->finish();
    auto marks = database_.run(QStringLiteral("SELECT id, %1 FROM viewing WHERE slug = ? AND %2")
                                   .arg(named(kMarkColumns), QLatin1StringView(kMark)),
                               {slug});
    if (!marks) {
        return std::unexpected(marks.error());
    }
    while (marks->next()) {
        rows.marks.insert(marks->value(0).toLongLong(), valuesOf(*marks, 1));
    }
    marks->finish();
    auto rest = database_.run(
        QStringLiteral("SELECT EXISTS(SELECT 1 FROM personal_exclusion WHERE slug = ?), "
                       "(SELECT COUNT(*) FROM episode_file WHERE slug = ?), "
                       "EXISTS(SELECT 1 FROM maintenance WHERE name = 'by_hand/' || ?)"),
        {slug, slug, slug});
    if (!rest) {
        return std::unexpected(rest.error());
    }
    rest->next();
    rows.excluded = rest->value(0).toBool();
    rows.files = rest->value(1).toInt();
    rows.byHand = rest->value(2).toBool();
    rest->finish();
    auto downloads = database_.run(QStringLiteral("SELECT id FROM download WHERE slug = ? AND "
                                                  "state NOT IN ('completed', 'cancelled')"),
                                   {slug});
    if (!downloads) {
        return std::unexpected(downloads.error());
    }
    while (downloads->next()) {
        rows.downloads.insert(downloads->value(0).toLongLong());
    }
    downloads->finish();
    auto playlist = up_next_.backUp(slug);
    if (!playlist) {
        return std::unexpected(playlist.error());
    }
    rows.upNext = std::move(*playlist);
    return rows;
}

Stored<WorkChange::Around> LibraryRepository::around() const {
    WorkChange::Around around;
    auto works = database_.run(QStringLiteral("SELECT slug FROM anime WHERE in_library = 1"));
    if (!works) {
        return std::unexpected(works.error());
    }
    while (works->next()) {
        around.library.insert(works->value(0).toString());
    }
    works->finish();
    auto excluded = database_.run(QStringLiteral("SELECT slug FROM personal_exclusion"));
    if (!excluded) {
        return std::unexpected(excluded.error());
    }
    while (excluded->next()) {
        around.excluded.insert(excluded->value(0).toString());
    }
    excluded->finish();
    auto franchises = database_.run(QStringLiteral("SELECT id, title FROM franchise"));
    if (!franchises) {
        return std::unexpected(franchises.error());
    }
    while (franchises->next()) {
        around.franchises.insert(franchises->value(0).toLongLong(),
                                 franchises->value(1).toString());
    }
    franchises->finish();
    auto members = database_.run(QStringLiteral("SELECT franchise_id, slug FROM franchise_member"));
    if (!members) {
        return std::unexpected(members.error());
    }
    while (members->next()) {
        around.members.insert({members->value(0).toLongLong(), members->value(1).toString()});
    }
    members->finish();
    auto relations =
        database_.run(QStringLiteral("SELECT source_slug, target_slug FROM anime_relation"));
    if (!relations) {
        return std::unexpected(relations.error());
    }
    while (relations->next()) {
        around.relations.insert({relations->value(0).toString(), relations->value(1).toString()});
    }
    return around;
}

Stored<WorkChange> LibraryRepository::change(const QString& slug,
                                             const std::function<Stored<void>()>& act) {
    WorkChange change{.slug = slug};
    auto before = rowsOf(slug);
    if (!before) {
        return std::unexpected(before.error());
    }
    change.before = std::move(*before);
    const auto followed = followedSlugs();
    if (!followed) {
        return std::unexpected(followed.error());
    }
    const auto joined = change_log_.joined(slug);
    if (!joined) {
        return std::unexpected(joined.error());
    }
    change.joined = joined->has_value();
    if (followed->contains(slug)) {
        const auto since = change_log_.since(slug);
        if (!since) {
            return std::unexpected(since.error());
        }
        change.since = since->value_or(change_log_.now());
    } else {
        auto around = this->around();
        if (!around) {
            return std::unexpected(around.error());
        }
        change.around = std::move(*around);
    }
    if (auto done = act(); !done) {
        return std::unexpected(done.error());
    }
    auto after = rowsOf(slug);
    if (!after) {
        return std::unexpected(after.error());
    }
    change.after = std::move(*after);
    if (change.around) {
        const auto now = followedSlugs();
        if (!now) {
            return std::unexpected(now.error());
        }
        if (!now->contains(slug)) {
            change.around.reset();
        }
    }
    return change;
}

// What a person expects of undoing: the library as if the work had never joined it, but for what
// they did by hand meanwhile. So another stays when it was there before; when it is the person's,
// who did something to it or put it there; and when one of those, or another that stays with them,
// brings it, as its refresh would. The rest of what the work and its franchise added goes.
Stored<QStringList> LibraryRepository::cameWith(const QString& work,
                                                const WorkChange::Around& before) const {
    // All that the relations reach from it.
    auto relations = database_.prepare(
        QStringLiteral("SELECT target_slug FROM anime_relation WHERE source_slug = ? UNION SELECT "
                       "source_slug FROM anime_relation WHERE target_slug = ?"));
    if (!relations) {
        return std::unexpected(relations.error());
    }
    QStringList reached{work};
    QSet<QString> seen{work};
    QHash<QString, QStringList> links;
    for (qsizetype next = 0; next < reached.size(); ++next) {
        const auto slug = reached[next];
        if (auto done = database_.execute(*relations, {slug, slug}); !done) {
            return std::unexpected(done.error());
        }
        while (relations->next()) {
            const auto other = relations->value(0).toString();
            links[slug].append(other);
            if (!seen.contains(other)) {
                seen.insert(other);
                reached.append(other);
            }
        }
        relations->finish();
    }
    auto rows = database_.run(
        QStringLiteral(
            "SELECT a.slug, a.in_library, %1, a.watch_later, a.notify = 1 OR a.auto_download = 1 "
            "FROM anime a WHERE a.slug IN (SELECT value FROM json_each(?)) AND (a.in_library = 1 "
            "OR a.slug IN (SELECT slug FROM personal_exclusion))")
            .arg(kUntouched + QStringLiteral(" AND NOT EXISTS (SELECT 1 FROM episode_file f WHERE "
                                             "f.slug = a.slug)")),
        {listOf(reached)});
    if (!rows) {
        return std::unexpected(rows.error());
    }
    QSet<QString> came;
    QSet<QString> bring; // the person's, and followed
    QSet<QString> since; // all that joined, though they are theirs now, or out
    while (rows->next()) {
        const auto slug = rows->value(0).toString();
        const bool joined = !before.library.contains(slug);
        const bool there = rows->value(1).toBool();
        if (joined && (there || !before.excluded.contains(slug))) {
            since.insert(slug);
        }
        if (!there) {
            continue;
        }
        if (joined && rows->value(2).toBool()) {
            came.insert(slug);
            continue;
        }
        // One that joined was followed as it did, though its notices are off now.
        if (!rows->value(3).toBool() && (joined || rows->value(4).toBool())) {
            bring.insert(slug);
        }
    }
    // Those of `came` that `from` bring, one after another, `through` others too.
    const auto follow = [&](QStringList from, QSet<QString> through) {
        QStringList brought;
        for (qsizetype next = 0; next < from.size(); ++next) {
            const auto others = links.value(from[next]);
            for (const auto& other : others) {
                const bool passes = through.remove(other);
                if (!before.excluded.contains(other) && came.remove(other)) {
                    from.append(other);
                    brought.append(other);
                } else if (passes) {
                    from.append(other);
                }
            }
        }
        return brought;
    };
    follow(bring.values(), {}); // these stay
    return follow({work}, since);
}

Stored<LibraryRepository::Undone> LibraryRepository::undo(const WorkChange& change) {
    const auto& [slug, before, after, around, since, joined_before] = change;
    Undone undone;
    QList<double> restored;
    auto stored = database_.transaction([&]() -> Stored<void> {
        const auto now = rowsOf(slug);
        if (!now) {
            return std::unexpected(now.error());
        }
        if (now->anime.isEmpty() || after.anime.isEmpty()) {
            return {};
        }
        // Taken out of the library since: there is nothing of it to give back.
        if (after.anime[kInLibrary].toBool() && !now->anime[kInLibrary].toBool()) {
            return {};
        }
        const auto played = [&](double number) {
            const auto row = now->episodes.value(number);
            const auto left = after.episodes.value(number);
            if (gaveWay(row, left)) {
                return false;
            }
            return left.isEmpty() ? !row.isEmpty() && row[kState].toInt() != 0
                                  : row.first(std::min(row.size(), kStateColumns)) !=
                                        left.first(kStateColumns);
        };
        // Started with the change and gone on with since: it stays where it is, with what it
        // brought. What is only said of a work, as its score, is no way of going on with it once
        // it was in the library.
        const bool joined = before.anime.isEmpty() || !before.anime[kInLibrary].toBool();
        const bool started =
            joined || around ||
            (before.anime[kWatchLater].toBool() && !after.anime[kWatchLater].toBool());
        const bool goes_on =
            started &&
            ((joined ? now->anime != after.anime
                     : std::ranges::any_of(kGoingOn,
                                           [&](qsizetype column) {
                                               return now->anime[column] != after.anime[column];
                                           })) ||
             now->files > after.files || !after.downloads.contains(now->downloads) ||
             now->upNext.chosen.size() > after.upNext.chosen.size() ||
             std::ranges::any_of(now->episodes.keys(), played));

        QStringList columns;
        QVariantList values;
        const auto person = before.anime.isEmpty() ? untouched() : before.anime;
        for (qsizetype column = goes_on ? kExisting : 0; column < std::ssize(kPersonal); ++column) {
            const auto& was = person[column];
            if (was != after.anime[column] && now->anime[column] == after.anime[column]) {
                columns.append(QLatin1StringView(kPersonal.at(column)) + QStringLiteral(" = ?"));
                values.append(was);
            }
        }
        const auto was = placeOf(slug);
        if (!was) {
            return std::unexpected(was.error());
        }
        if (!columns.isEmpty()) {
            values.append(slug);
            if (auto done = database_.run(QStringLiteral("UPDATE anime SET %1 WHERE slug = ?")
                                              .arg(columns.join(QStringLiteral(", "))),
                                          values);
                !done) {
                return std::unexpected(done.error());
            }
        }
        const auto is = placeOf(slug);
        if (!is) {
            return std::unexpected(is.error());
        }
        if (auto done = undoPlace(change, *now, *was, *is, played); !done) {
            return done;
        }
        if (!since && !is->followed) {
            if (auto done = forgetNew(change, *now); !done) {
                return done;
            }
        }
        if (!goes_on && before.excluded != after.excluded) {
            if (auto done = database_.run(
                    before.excluded
                        ? QStringLiteral(
                              "INSERT OR IGNORE INTO personal_exclusion (slug) VALUES (?)")
                        : QStringLiteral("DELETE FROM personal_exclusion WHERE slug = ?"),
                    {slug});
                !done) {
                return std::unexpected(done.error());
            }
        }
        if (auto done = undoEpisodes(change, *now, played, restored); !done) {
            return done;
        }
        // What it took of the playlist.
        auto taken = before.upNext;
        taken.chosen.subtract(after.upNext.chosen).subtract(now->upNext.chosen);
        erase_if(taken.chosen, [&](const EpisodeKey& key) { return played(key.number); });
        if (auto done = UpNext::putBack(database_, taken); !done) {
            return done;
        }
        if (!goes_on && around) {
            auto left = leave(slug, *around);
            if (!left) {
                return std::unexpected(left.error());
            }
            undone.out = std::move(*left);
        }
        const auto is_now = rowsOf(slug);
        if (!is_now) {
            return std::unexpected(is_now.error());
        }
        undone.any = is_now->anime != now->anime || is_now->episodes != now->episodes ||
                     is_now->marks != now->marks || is_now->excluded != now->excluded ||
                     is_now->upNext.chosen != now->upNext.chosen;
        // Whose it is goes back with the rest, and with nothing else to take back it stays his.
        if (undone.any && !goes_on && !before.byHand && after.byHand) {
            if (auto done = database_.run(
                    QStringLiteral("DELETE FROM maintenance WHERE name = 'by_hand/' || ?"), {slug});
                !done) {
                return std::unexpected(done.error());
            }
        }
        if (undone.any && before.byHand && !after.byHand) {
            if (auto done = markByHand(slug); !done) {
                return done;
            }
        }
        return {};
    });
    if (!stored) {
        return std::unexpected(stored.error());
    }
    for (const auto number : std::as_const(restored)) {
        history_.said(slug, number, number,
                      before.episodes.value(number)[kState].toInt() ==
                          static_cast<int>(WatchState::Watched));
    }
    return undone;
}

// What moving() is to a change, for one taken back: followed again, it is since when it was.
Stored<void> LibraryRepository::undoPlace(const WorkChange& change, const WorkChange::Rows& now,
                                          const Place& was, const Place& is,
                                          const std::function<bool(double)>& played) {
    const auto& slug = change.slug;
    if (was.inLibrary && (!is.inLibrary || (!is.followed && !change.joined))) {
        return change_log_.endJoin(slug); // nothing was due before
    }
    const bool resumes = change.since && is.followed && !was.followed;
    if (!resumes && (was.inLibrary || !is.inLibrary) && (was.followed || !is.followed)) {
        return {};
    }
    const auto since = change.since.value_or(change_log_.now());
    if (!resumes) {
        return change_log_.join(slug, since);
    }
    // One that never left the library, nor had joined, goes on as if nothing had happened: the
    // answers that say what changed include it. Only what was seen meanwhile asks for a refresh.
    const auto joined = change_log_.joined(slug);
    if (!joined) {
        return std::unexpected(joined.error());
    }
    const bool stayed = was.inLibrary && since.at == 0 && !change.joined && !*joined;
    if (!stayed) {
        if (auto marked = change_log_.join(slug, since); !marked) {
            return marked;
        }
    }
    const auto forgot = forgetSeen(change, now, played);
    if (!forgot) {
        return std::unexpected(forgot.error());
    }
    return stayed && *forgot ? change_log_.join(slug, since) : Stored<void>();
}

// What was seen of the work while it was not followed goes if it would have been news: its refresh
// finds it as such. Not what he has done something with. Whether there was any.
Stored<bool> LibraryRepository::forgetSeen(const WorkChange& change, const WorkChange::Rows& now,
                                           const std::function<bool(double)>& played) {
    const auto& slug = change.slug;
    const auto from = change_log_.newsFrom(slug);
    if (!from) {
        return std::unexpected(from.error());
    }
    if (!*from) {
        return false;
    }
    bool any = false;
    for (const auto number : now.episodes.keys()) {
        if (change.after.episodes.contains(number) || played(number)) {
            continue;
        }
        const auto done = database_.run(
            QStringLiteral("DELETE FROM episode AS e WHERE slug = ? AND number = ? AND "
                           "(? = 0 OR published_at >= ?) AND ") +
                QLatin1StringView(kLoose),
            {slug, number, **from, **from});
        if (!done) {
            return std::unexpected(done.error());
        }
        any = any || done->numRowsAffected() > 0;
    }
    return any;
}

// What was told of the work while it was followed does not count as new.
Stored<void> LibraryRepository::forgetNew(const WorkChange& change, const WorkChange::Rows& now) {
    const auto is_new = [](const WorkChange::Rows& rows, double number) {
        return rows.episodes.value(number).value(kIsNew).toBool();
    };
    for (const auto number : now.episodes.keys()) {
        if (!is_new(now, number) || is_new(change.after, number)) {
            continue;
        }
        if (auto done = database_.run(
                QStringLiteral("UPDATE episode SET is_new = 0 WHERE slug = ? AND number = ?"),
                {change.slug, number});
            !done) {
            return std::unexpected(done.error());
        }
    }
    return {};
}

Stored<void> LibraryRepository::undoEpisodes(const WorkChange& change, const WorkChange::Rows& now,
                                             const std::function<bool(double)>& played,
                                             QList<double>& restored) {
    const auto& [slug, before, after, around, since, joined_before] = change;
    const auto watching = static_cast<int>(WatchState::Watching);
    // Only one is in progress at a time: one started since keeps being it.
    const bool another = std::ranges::any_of(now.episodes.keys(), [&](double number) {
        const auto& row = now.episodes[number];
        return gaveWay(row, after.episodes.value(number)) ||
               (row[kState].toInt() == watching && played(number));
    });
    for (const auto& [number, left] : after.episodes.asKeyValueRange()) {
        if (!before.episodes.contains(number)) {
            // Made for the mark. One the list has brought since is known, and no news; and one that
            // has its file by now, or is asked for, stays with it.
            const auto row = now.episodes.value(number);
            if (row != left && !gaveWay(row, left)) {
                continue;
            }
            for (const auto& sql :
                 {QStringLiteral("DELETE FROM episode AS e WHERE slug = ? AND number = ? AND "
                                 "source_episode_id = '' AND ") +
                      QLatin1StringView(kLoose),
                  QStringLiteral("UPDATE episode SET state = 0, position_ms = 0, state_at = NULL, "
                                 "duration_ms = 0 WHERE slug = ? AND number = ?")}) {
                if (auto done = database_.run(sql, {slug, number}); !done) {
                    return std::unexpected(done.error());
                }
            }
            continue;
        }
        auto was = before.episodes[number];
        if (was == left || !now.episodes.contains(number) || played(number)) {
            continue;
        }
        if (another && was[kState].toInt() == watching) {
            was[kState] = static_cast<int>(WatchState::Unwatched);
        }
        if (auto done = database_.run(
                QStringLiteral("UPDATE episode SET %1 = ? WHERE slug = ? AND number = ?")
                    .arg(named(kEpisode, QLatin1StringView(" = ?")).chopped(4)),
                was + QVariantList{slug, number});
            !done) {
            return std::unexpected(done.error());
        }
        restored.append(number);
    }
    // An episode marked again since stays watched, and the mark that says so is the first one: the
    // second wrote none. One seen since has a viewing of its own.
    for (const auto id : after.marks.keys()) {
        if (!before.marks.contains(id)) {
            if (auto done = database_.run(
                    QStringLiteral(
                        "DELETE FROM viewing AS mark WHERE id = ? AND %1 AND (NOT EXISTS (SELECT 1 "
                        "FROM episode e WHERE e.slug = mark.slug AND e.number = mark.number AND "
                        "e.state = 2) OR EXISTS (SELECT 1 FROM viewing v WHERE v.slug = mark.slug "
                        "AND v.number = mark.number AND v.id <> mark.id AND v.finished = 1 AND "
                        "v.ended_at >= mark.ended_at))")
                        .arg(QLatin1StringView(kMark)),
                    {id});
                !done) {
                return std::unexpected(done.error());
            }
        }
    }
    // Started since, or taken as not watched again, it is not seen: the history says so too.
    const auto unseen = [&](double number) {
        return played(number) && now.episodes.value(number).value(kState).toInt() !=
                                     static_cast<int>(WatchState::Watched);
    };
    auto taken = before.marks;
    erase_if(taken, [&](const auto& mark) {
        return after.marks.contains(mark.key()) || unseen(mark.value()[0].toDouble());
    });
    for (const auto& [id, mark] : std::as_const(taken).asKeyValueRange()) {
        if (auto done = database_.run(
                QStringLiteral("INSERT OR IGNORE INTO viewing (id, slug, %1) VALUES (?, ?, ?, ?, "
                               "?, ?, ?, ?)")
                    .arg(named(kMarkColumns)),
                QVariantList{id, slug} + mark);
            !done) {
            return std::unexpected(done.error());
        }
    }
    // Watched then, and marked again since: that mark is there only because it was taken as not
    // watched. It goes, unless nothing else says that it was seen.
    const auto watched = [](const WorkChange::Rows& rows, double number) {
        return rows.episodes.value(number).value(kState).toInt() ==
               static_cast<int>(WatchState::Watched);
    };
    for (const auto& [id, mark] : now.marks.asKeyValueRange()) {
        const auto number = mark[0].toDouble();
        if (before.marks.contains(id) || !watched(before, number) || watched(after, number)) {
            continue;
        }
        if (auto done = database_.run(
                QStringLiteral("DELETE FROM viewing AS mark WHERE id = ? AND EXISTS (SELECT 1 FROM "
                               "viewing v WHERE v.slug = mark.slug AND v.number = mark.number AND "
                               "v.id <> mark.id AND v.finished = 1)"),
                {id});
            !done) {
            return std::unexpected(done.error());
        }
    }
    return {};
}

Stored<void> LibraryRepository::putOut(const QStringList& works, const WorkChange::Around& before) {
    const auto going = listOf(works);
    const auto excluded = before.excluded & QSet(works.begin(), works.end());
    for (const auto& [sql, slugs] :
         {std::pair{QStringLiteral("UPDATE anime SET in_library = 0, archived = 0, notify = 1, "
                                   "added_at = NULL WHERE slug IN (SELECT value FROM "
                                   "json_each(?))"),
                    going},
          {QStringLiteral("UPDATE episode SET is_new = 0 WHERE is_new = 1 AND slug IN (SELECT "
                          "value FROM json_each(?))"),
           going},
          {QStringLiteral("INSERT OR IGNORE INTO personal_exclusion(slug) SELECT value FROM "
                          "json_each(?)"),
           listOf(excluded.values())}}) {
        if (auto done = database_.run(sql, {slugs}); !done) {
            return std::unexpected(done.error());
        }
    }
    return change_log_.endJoins(works);
}

Stored<QStringList> LibraryRepository::takeOut(const QStringList& works,
                                               const WorkChange::Around& before) {
    QStringList out;
    auto stored = database_.transaction([&]() -> Stored<void> {
        for (const auto& work : works) {
            // With those of its franchise, that would bring it back if they stay.
            auto together = database_.run(
                QStringLiteral(
                    "SELECT a.slug, %1 AND NOT EXISTS (SELECT 1 FROM episode_file f WHERE f.slug = "
                    "a.slug) FROM anime a WHERE a.in_library = 1 AND (a.slug = ? OR a.slug IN "
                    "(SELECT o.slug FROM franchise_member m JOIN franchise_member o ON "
                    "o.franchise_id = m.franchise_id AND o.included = 1 WHERE m.slug = ? AND "
                    "m.included = 1))")
                    .arg(kUntouched),
                {work, work});
            if (!together) {
                return std::unexpected(together.error());
            }
            bool goes = false;
            bool stays = false;
            while (together->next()) {
                const auto slug = together->value(0).toString();
                const bool joined = !before.library.contains(slug);
                goes = goes || (joined && slug == work);
                stays = stays || (joined && !together->value(1).toBool());
            }
            together->finish();
            if (!goes || stays) {
                continue;
            }
            if (auto done = putOut({work}, before); !done) {
                return done;
            }
            const auto left = leave(work, before);
            if (!left) {
                return std::unexpected(left.error());
            }
            out += *left + QStringList{work};
        }
        return {};
    });
    return stored ? Stored<QStringList>(out) : std::unexpected(stored.error());
}

Stored<QStringList> LibraryRepository::leave(const QString& work,
                                             const WorkChange::Around& before) {
    auto out = cameWith(work, before);
    if (!out) {
        return out;
    }
    const auto gone = *out + QStringList{work};
    if (auto done = putOut(*out, before); !done) {
        return std::unexpected(done.error());
    }
    // Saved for later since, a work is not of a franchise and has no relations: as if it had
    // joined for that.
    auto waiting = database_.run(
        QStringLiteral("SELECT slug FROM anime WHERE in_library = 1 AND watch_later = 1"));
    if (!waiting) {
        return std::unexpected(waiting.error());
    }
    QSet<QString> later;
    auto ungrouped = gone;
    while (waiting->next()) {
        const auto slug = waiting->value(0).toString();
        later.insert(slug);
        if (!before.library.contains(slug)) {
            ungrouped.append(slug);
        }
    }
    waiting->finish();
    const auto all = listOf(ungrouped);
    QJsonArray ids;
    for (const auto id : before.franchises.keys()) {
        ids.append(id);
    }
    const auto known = QString::fromUtf8(QJsonDocument(ids).toJson(QJsonDocument::Compact));
    auto groups = database_.run(
        QStringLiteral("SELECT DISTINCT franchise_id FROM franchise_member WHERE included = 1 AND "
                       "slug IN (SELECT value FROM json_each(?))"),
        {all});
    if (!groups) {
        return std::unexpected(groups.error());
    }
    QList<qint64> franchises;
    while (groups->next()) {
        franchises.append(groups->value(0).toLongLong());
    }
    groups->finish();
    for (const auto id : std::as_const(franchises)) {
        if (auto done = ungroup(id, ungrouped, before); !done) {
            return std::unexpected(done.error());
        }
    }
    // One made since then is not of a single work, unless it is the person's; or that work came
    // with this one and they have made it theirs.
    auto single = database_.run(
        QStringLiteral("SELECT f.id, MAX(m.slug) FROM franchise f LEFT JOIN franchise_member m ON "
                       "m.franchise_id = f.id AND m.included = 1 WHERE f.id NOT IN (SELECT value "
                       "FROM json_each(?)) GROUP BY f.id HAVING COUNT(m.slug) < 2 AND "
                       "COALESCE(MAX(m.manual), 0) = 0"),
        {known});
    if (!single) {
        return std::unexpected(single.error());
    }
    QList<qint64> over;
    while (single->next()) {
        const auto slug = single->value(1).toString();
        if (slug.isEmpty() || before.library.contains(slug)) {
            over.append(single->value(0).toLongLong());
        }
    }
    single->finish();
    for (const auto id : std::as_const(over)) {
        if (auto done = database_.run(QStringLiteral("DELETE FROM franchise WHERE id = ?"), {id});
            !done) {
            return std::unexpected(done.error());
        }
    }
    // The library keeps the relations only of what it follows.
    auto relations = database_.run(
        QStringLiteral("SELECT source_slug, target_slug FROM anime_relation WHERE source_slug IN "
                       "(SELECT value FROM json_each(?)) OR target_slug IN (SELECT value FROM "
                       "json_each(?))"),
        {all, all});
    if (!relations) {
        return std::unexpected(relations.error());
    }
    QList<std::pair<QString, QString>> fresh;
    while (relations->next()) {
        std::pair link{relations->value(0).toString(), relations->value(1).toString()};
        // One that is followed says again whose sequel is the one that waits.
        const bool followed = !gone.contains(link.first) && !gone.contains(link.second) &&
                              !(later.contains(link.first) && later.contains(link.second));
        if (!followed && !before.relations.contains(link)) {
            fresh.append(std::move(link));
        }
    }
    relations->finish();
    for (const auto& [source, target] : std::as_const(fresh)) {
        if (auto done = database_.run(QStringLiteral("DELETE FROM anime_relation WHERE "
                                                     "source_slug = ? AND target_slug = ?"),
                                      {source, target});
            !done) {
            return std::unexpected(done.error());
        }
    }
    return out;
}

Stored<void> LibraryRepository::ungroup(qint64 franchise, const QStringList& gone,
                                        const WorkChange::Around& before) {
    auto members = database_.run(QStringLiteral("SELECT slug, included, manual FROM "
                                                "franchise_member WHERE franchise_id = ?"),
                                 {franchise});
    if (!members) {
        return std::unexpected(members.error());
    }
    bool manual = false;
    QStringList stay; // there before, or the person's
    QStringList out;
    QSet<QString> joined; // since
    while (members->next()) {
        const auto slug = members->value(0).toString();
        const bool by_hand = members->value(2).toBool();
        manual = manual || by_hand;
        if (!members->value(1).toBool()) {
            continue;
        }
        if (by_hand || before.members.contains({franchise, slug})) {
            stay.append(slug);
        } else if (gone.contains(slug)) {
            out.append(slug);
        } else if (!before.library.contains(slug)) {
            stay.append(slug);
        } else {
            joined.insert(slug);
        }
    }
    members->finish();
    const auto all = listOf(stay + out + joined.values());
    auto relations = database_.run(
        QStringLiteral("SELECT source_slug, target_slug FROM anime_relation WHERE source_slug IN "
                       "(SELECT value FROM json_each(?)) AND target_slug IN (SELECT value FROM "
                       "json_each(?))"),
        {all, all});
    if (!relations) {
        return std::unexpected(relations.error());
    }
    QHash<QString, QStringList> links;
    while (relations->next()) {
        const auto source = relations->value(0).toString();
        const auto target = relations->value(1).toString();
        links[source].append(target);
        links[target].append(source);
    }
    relations->finish();
    const auto follow = [&](QStringList& from) {
        for (qsizetype next = 0; next < from.size(); ++next) {
            const auto others = links.value(from[next]);
            for (const auto& other : others) {
                if (joined.remove(other)) {
                    from.append(other);
                }
            }
        }
    };
    if (stay.isEmpty()) {
        // Made since then, it goes on being that of two that are one after the other.
        const auto pair = std::ranges::find_if(joined, [&](const QString& slug) {
            const auto others = links.value(slug);
            return std::ranges::any_of(
                others, [&](const QString& other) { return joined.contains(other); });
        });
        if (pair != joined.end()) {
            stay.append(*pair);
            joined.erase(pair);
        }
    }
    const auto there = stay.size();
    follow(stay);
    follow(out);
    const auto was = before.franchises.constFind(franchise);
    if (auto done = database_.run(
            QStringLiteral("DELETE FROM franchise_member WHERE franchise_id = ? AND manual = 0 AND "
                           "slug IN (SELECT value FROM json_each(?))"),
            {franchise, listOf(out)});
        !done) {
        return std::unexpected(done.error());
    }
    if (was != before.franchises.cend() && !manual && stay.size() == there && joined.isEmpty()) {
        auto done = database_.run(QStringLiteral("UPDATE franchise SET title = ? WHERE id = ?"),
                                  {*was, franchise});
        return done ? Stored<void>() : std::unexpected(done.error());
    }
    return syncAutoFranchiseTitle(franchise);
}

} // namespace animehub::library
