// What the person changes of a work by hand, and taking it back: LibraryRepository::change and
// undo.
#include "library_repository.h"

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
constexpr qsizetype kInLibrary = 0;
constexpr qsizetype kAddedAt = 2;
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

// A work `a` as the app leaves it in the library: nobody has done anything to it.
constexpr auto kUntouched = R"sql(
a.favorite = 0 AND a.score IS NULL AND a.note = '' AND a.audio IS NULL AND a.watch_later = 0 AND
a.keep_ahead = 0 AND a.auto_download = 0 AND a.last_activity_at IS NULL AND
NOT EXISTS (SELECT 1 FROM episode e WHERE e.slug = a.slug AND (e.state <> 0 OR e.position_ms > 0)) AND
NOT EXISTS (SELECT 1 FROM viewing v WHERE v.slug = a.slug) AND
NOT EXISTS (SELECT 1 FROM episode_file f WHERE f.slug = a.slug) AND
NOT EXISTS (SELECT 1 FROM up_next u WHERE u.slug = a.slug) AND
NOT EXISTS (SELECT 1 FROM download d WHERE d.slug = a.slug AND
            d.state NOT IN ('completed', 'cancelled'))
)sql";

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

// Left in progress, and another one of the work started since: it only stopped being the one.
bool gaveWay(const QVariantList& now, const QVariantList& left) {
    return !now.isEmpty() && !left.isEmpty() &&
           left[kState].toInt() == static_cast<int>(WatchState::Watching) &&
           now[kState].toInt() == static_cast<int>(WatchState::Unwatched) &&
           now.sliced(kState + 1, kStateColumns - 1) == left.sliced(kState + 1, kStateColumns - 1);
}

} // namespace

bool WorkChange::moved() const {
    return before.anime.first(std::min(before.anime.size(), kExisting)) !=
           after.anime.first(std::min(after.anime.size(), kExisting));
}

AddedWork WorkChange::joined() const {
    return {.slug = slug, .excluded = before.excluded, .at = after.anime[kAddedAt].toLongLong()};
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
                       "(SELECT COUNT(*) FROM episode_file WHERE slug = ?)"),
        {slug, slug});
    if (!rest) {
        return std::unexpected(rest.error());
    }
    rest->next();
    rows.excluded = rest->value(0).toBool();
    rows.files = rest->value(1).toInt();
    rest->finish();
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

Stored<bool> LibraryRepository::comesWithOthers(const QString& slug,
                                                const WorkChange::Around& around) const {
    const auto followed = followedSlugs();
    if (!followed) {
        return std::unexpected(followed.error());
    }
    auto links = database_.run(QStringLiteral("SELECT source_slug, target_slug FROM anime_relation "
                                              "WHERE source_slug = ? OR target_slug = ?"),
                               {slug, slug});
    if (!links) {
        return std::unexpected(links.error());
    }
    while (links->next()) {
        const std::pair link{links->value(0).toString(), links->value(1).toString()};
        const auto& other = link.first == slug ? link.second : link.first;
        if (!around.relations.contains(link) && around.library.contains(other) &&
            followed->contains(other)) {
            return true;
        }
    }
    return false;
}

Stored<std::optional<WorkChange>>
LibraryRepository::joinOf(const AddedWork& work, const WorkChange::Around& around) const {
    auto untouched = database_.run(
        QStringLiteral("SELECT 1 FROM anime a WHERE a.slug = ? AND a.in_library = 1 AND "
                       "a.added_at = ? AND a.archived = 0 AND a.notify = 1 AND %1 AND NOT EXISTS "
                       "(SELECT 1 FROM "
                       "franchise_member m WHERE m.slug = a.slug AND m.manual = 1)")
            .arg(QLatin1StringView(kUntouched)),
        {work.slug, work.at});
    if (!untouched) {
        return std::unexpected(untouched.error());
    }
    if (!untouched->next()) {
        return std::nullopt;
    }
    untouched->finish();
    auto now = rowsOf(work.slug);
    if (!now) {
        return std::unexpected(now.error());
    }
    WorkChange change{
        .slug = work.slug, .before = *now, .after = std::move(*now), .around = around};
    change.before.anime[kInLibrary] = 0;
    change.before.anime[kAddedAt] = QVariant();
    change.before.excluded = work.excluded;
    return change;
}

Stored<QStringList> LibraryRepository::undo(const WorkChange& change) {
    const auto& [slug, before, after, around, since, joined_before] = change;
    QStringList out;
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
            ((joined ? now->anime.sliced(kExisting) != after.anime.sliced(kExisting)
                     : std::ranges::any_of(kGoingOn,
                                           [&](qsizetype column) {
                                               return now->anime[column] != after.anime[column];
                                           })) ||
             now->files > after.files || now->upNext.chosen.size() > after.upNext.chosen.size() ||
             std::ranges::any_of(now->episodes.keys(), played));

        QStringList columns;
        QVariantList values;
        for (qsizetype column = goes_on ? kExisting : 0; column < std::ssize(kPersonal); ++column) {
            // Not stored before, it was as a work nobody has touched: out of the library.
            const bool placed = column == kInLibrary || column == kWatchLater;
            const auto was = !before.anime.isEmpty() ? before.anime[column]
                             : placed                ? QVariant(0)
                                                     : after.anime[column];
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
        if (!since && !is->followed && !goes_on) {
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
        return goes_on || !around ? Stored<void>() : takeOutBrought(change, out);
    });
    if (!stored) {
        return std::unexpected(stored.error());
    }
    for (const auto number : std::as_const(restored)) {
        history_.said(slug, number, number,
                      before.episodes.value(number)[kState].toInt() ==
                          static_cast<int>(WatchState::Watched));
    }
    return out;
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
                           "(? = 0 OR published_at >= ?) AND "
                           "NOT EXISTS (SELECT 1 FROM episode_file f WHERE f.slug = e.slug AND "
                           "f.number = e.number) AND "
                           "NOT EXISTS (SELECT 1 FROM up_next u WHERE u.slug = e.slug AND "
                           "u.number = e.number) AND "
                           "NOT EXISTS (SELECT 1 FROM download d WHERE d.slug = e.slug AND "
                           "d.number = e.number)"),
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
            // Made for the mark.
            const auto row = now.episodes.value(number);
            if (row == left || gaveWay(row, left)) {
                if (auto done = database_.run(
                        QStringLiteral("DELETE FROM episode WHERE slug = ? AND number = ?"),
                        {slug, number});
                    !done) {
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

Stored<void> LibraryRepository::takeOutBrought(const WorkChange& change, QStringList& out) {
    const auto& slug = change.slug;
    const auto& around = *change.around;
    auto group = database_.run(
        QStringLiteral("SELECT f.id, f.title, EXISTS(SELECT 1 FROM franchise_member WHERE "
                       "franchise_id = f.id AND manual = 1) FROM franchise_member m JOIN "
                       "franchise f ON f.id = m.franchise_id WHERE m.slug = ? AND m.included = 1"),
        {slug});
    if (!group) {
        return std::unexpected(group.error());
    }
    if (group->next()) {
        const auto id = group->value(0).toLongLong();
        const auto title = group->value(1).toString();
        const bool manual = group->value(2).toBool();
        group->finish();
        // The app put them there with it, nobody has touched them since, and no other work the
        // library follows is what brings them, one after another.
        auto brought = database_.run(
            QStringLiteral("SELECT a.slug, %1 FROM franchise_member m JOIN anime a ON a.slug = "
                           "m.slug WHERE m.franchise_id = ? AND m.included = 1 AND m.manual = 0 "
                           "AND a.in_library = 1 AND a.slug <> ?")
                .arg(QLatin1StringView(kUntouched)),
            {id, slug});
        if (!brought) {
            return std::unexpected(brought.error());
        }
        const auto followed = followedSlugs();
        if (!followed) {
            return std::unexpected(followed.error());
        }
        QStringList others;
        QHash<QString, QSet<QString>> linked;
        QStringList reached;
        while (brought->next()) {
            const auto other = brought->value(0).toString();
            if (around.library.contains(other)) {
                continue;
            }
            auto links = database_.run(
                QStringLiteral("SELECT target_slug FROM anime_relation WHERE source_slug = ? "
                               "UNION SELECT source_slug FROM anime_relation WHERE target_slug = "
                               "?"),
                {other, other});
            if (!links) {
                return std::unexpected(links.error());
            }
            bool stays = !brought->value(1).toBool();
            while (links->next()) {
                const auto link = links->value(0).toString();
                linked[other].insert(link);
                // The work itself, taken back, is not one of these, unless something done since
                // keeps it followed: then it goes on bringing them.
                stays = stays || (around.library.contains(link) && followed->contains(link));
            }
            (stays ? reached : others).append(other);
        }
        brought->finish();
        for (qsizetype next = 0; next < reached.size(); ++next) {
            const auto from = reached[next];
            const auto along = std::ranges::stable_partition(
                others, [&](const QString& other) { return !linked[other].contains(from); });
            reached.append(QStringList(along.begin(), along.end()));
            others.erase(along.begin(), along.end());
        }
        out = others;
        for (const auto& other : std::as_const(out)) {
            if (auto done = database_.run(
                    QStringLiteral("UPDATE anime SET in_library = 0, archived = 0, notify = 1, "
                                   "added_at = NULL WHERE slug = ?"),
                    {other});
                !done) {
                return std::unexpected(done.error());
            }
            if (auto ended = change_log_.endJoin(other); !ended) {
                return ended;
            }
            if (auto seen = clearNew(other); !seen) {
                return seen;
            }
        }
        for (const auto& member : out + QStringList{slug}) {
            if (!around.members.contains({id, member})) {
                if (auto done = database_.run(QStringLiteral("DELETE FROM franchise_member WHERE "
                                                             "franchise_id = ? AND slug = ? AND "
                                                             "manual = 0"),
                                              {id, member});
                    !done) {
                    return std::unexpected(done.error());
                }
            }
        }
        // Two of those left may be one after the other, whichever came first.
        auto left = database_.run(QStringLiteral(R"sql(
SELECT EXISTS(
  SELECT 1 FROM anime_relation r
  JOIN franchise_member a ON a.slug = r.source_slug AND a.included = 1
  JOIN franchise_member b ON b.slug = r.target_slug AND b.included = 1
  WHERE a.franchise_id = ? AND b.franchise_id = ?)
)sql"),
                                  {id, id});
        if (!left) {
            return std::unexpected(left.error());
        }
        left->next();
        const bool stays = !reached.isEmpty() || left->value(0).toBool();
        left->finish();
        if (const auto was = around.franchises.constFind(id); was != around.franchises.cend()) {
            if (!manual && *was != title) {
                if (auto done = database_.run(
                        QStringLiteral("UPDATE franchise SET title = ? WHERE id = ?"), {*was, id});
                    !done) {
                    return std::unexpected(done.error());
                }
            }
        } else if (!manual && !stays) {
            if (auto done =
                    database_.run(QStringLiteral("DELETE FROM franchise WHERE id = ?"), {id});
                !done) {
                return std::unexpected(done.error());
            }
        } else if (auto synced = syncAutoFranchiseTitle(id); !synced) {
            return synced;
        }
    }
    // The library keeps the relations only of what it follows.
    for (const auto& work : out + QStringList{slug}) {
        auto links = database_.run(QStringLiteral("SELECT source_slug, target_slug FROM "
                                                  "anime_relation WHERE source_slug = ? OR "
                                                  "target_slug = ?"),
                                   {work, work});
        if (!links) {
            return std::unexpected(links.error());
        }
        QList<std::pair<QString, QString>> fresh;
        while (links->next()) {
            std::pair link{links->value(0).toString(), links->value(1).toString()};
            if (!around.relations.contains(link)) {
                fresh.append(std::move(link));
            }
        }
        links->finish();
        for (const auto& [source, target] : std::as_const(fresh)) {
            if (auto done = database_.run(QStringLiteral("DELETE FROM anime_relation WHERE "
                                                         "source_slug = ? AND target_slug = ?"),
                                          {source, target});
                !done) {
                return std::unexpected(done.error());
            }
        }
    }
    return {};
}

} // namespace animehub::library
