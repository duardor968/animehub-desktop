#include "history.h"

#include "library_types.h"
#include "util/title_order.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QSet>
#include <QSqlQuery>
#include <QThreadPool>
#include <QTimeZone>

#include <algorithm>
#include <limits>

namespace animehub::library {
namespace {

// Reports further apart than this say nothing of what happened between them: paused, asleep or
// changing files. Players are asked every second; mpv tells each frame.
constexpr qint64 kReportGapMs = 3000;
// A position that moved more than this, beyond four times the time that went by, was a jump.
constexpr qint64 kJumpMs = 1500;
constexpr qint64 kStretchMs = 1000;

constexpr qint64 kSaveIntervalMs = 5000;
constexpr qint64 kSittingMs = 30LL * 60 * 1000;
// Marks by hand this close, one after another, are one line.
constexpr qint64 kMarksMs = 60LL * 1000;
// What was played less than this, and less than a twentieth of the episode, was only opened.
constexpr qint64 kViewingMs = 2LL * 60 * 1000;
constexpr qint64 kViewingPart = 20;
// Less than this played is not a day of watching.
constexpr qint64 kPlayedDayMs = 60LL * 1000;

// A row that says something was really played: one marked by hand does not, nor one from before
// there was a history whose length nobody knows.
const QString& playedForReal() {
    static const auto kCondition =
        QStringLiteral("(watched_ms >= %1 OR (source = 'player' AND finished = 1))")
            .arg(kPlayedDayMs);
    return kCondition;
}

// Of a viewing `v`: it says when. Several episodes of a work marked at one same instant, and
// that nobody timed, were seen some other day.
const QString& dated() {
    static const auto kCondition = QStringLiteral(
        "(v.source = 'player' OR v.watched_ms > 0 OR NOT EXISTS (SELECT 1 FROM viewing o WHERE "
        "o.ended_at = v.ended_at AND +o.slug = v.slug AND o.number <> v.number AND o.source <> "
        "'player' AND o.watched_ms = 0))");
    return kCondition;
}

// The usual length of an episode, for those nobody timed: that of the others of its work or, of
// a film, that of the other films.
class Lengths {
public:
    void add(const QString& slug, bool film, qint64 ms) {
        works_[slug].append(ms);
        if (film) {
            films_.append(ms);
        }
    }
    [[nodiscard]] qint64 of(const QString& slug, bool film) {
        if (const auto known = works_.find(slug); known != works_.end()) {
            return median(*known);
        }
        constexpr qint64 kEpisodeMs = 24LL * 60 * 1000;
        constexpr qint64 kFilmMs = 90LL * 60 * 1000;
        return !film ? kEpisodeMs : films_.isEmpty() ? kFilmMs : median(films_);
    }

private:
    static qint64 median(QList<qint64>& lengths) {
        const auto middle = lengths.begin() + lengths.size() / 2;
        std::ranges::nth_element(lengths, middle);
        return *middle;
    }

    QHash<QString, QList<qint64>> works_;
    QList<qint64> films_;
};

bool isFilm(const QString& category) {
    return category == u"Película";
}

// Every length known.
Stored<Lengths> lengthsOf(storage::Database& database) {
    auto known = database.run(QStringLiteral("SELECT e.slug, e.duration_ms, a.category FROM "
                                             "episode e JOIN anime a ON a.slug = e.slug WHERE "
                                             "e.duration_ms > 0"));
    if (!known) {
        return std::unexpected(known.error());
    }
    Lengths lengths;
    while (known->next()) {
        lengths.add(known->value(0).toString(), isFilm(known->value(2).toString()),
                    known->value(1).toLongLong());
    }
    return lengths;
}

QDate localDay(qint64 ms) {
    return QDateTime::fromMSecsSinceEpoch(ms).date();
}

qint64 startOf(const QDate& day) {
    return day.startOfDay().toMSecsSinceEpoch();
}

// The local day of each of many instants. The offset is asked for once for every stretch between
// two changes of the clocks: asking for each instant takes longer than reading it.
class LocalDays {
public:
    QDate of(qint64 ms) {
        if (ms < from_ || ms >= until_) {
            enter(ms);
        }
        constexpr qint64 kDayMs = 24LL * 60 * 60 * 1000;
        const qint64 local = ms + offset_;
        const qint64 day = local >= 0 ? local / kDayMs : -((kDayMs - 1 - local) / kDayMs);
        return QDate(1970, 1, 1).addDays(day);
    }

private:
    void enter(qint64 ms) {
        const auto at = QDateTime::fromMSecsSinceEpoch(ms, zone_);
        offset_ = at.offsetFromUtc() * 1000LL;
        from_ = std::numeric_limits<qint64>::min();
        until_ = std::numeric_limits<qint64>::max();
        if (!zone_.hasTransitions()) {
            return;
        }
        // The one before an instant may be the instant itself.
        if (const auto before = zone_.previousTransition(at.addMSecs(1)); before.atUtc.isValid()) {
            from_ = before.atUtc.toMSecsSinceEpoch();
        }
        if (const auto next = zone_.nextTransition(at); next.atUtc.isValid()) {
            until_ = next.atUtc.toMSecsSinceEpoch();
        }
    }

    QTimeZone zone_ = QTimeZone::systemTimeZone();
    qint64 from_ = 0;
    qint64 until_ = 0; // nothing asked yet
    qint64 offset_ = 0;
};

QStringList genresOf(const QString& joined) {
    QStringList genres;
    for (const auto& part : joined.split(u',', Qt::SkipEmptyParts)) {
        if (const auto genre = part.trimmed(); !genre.isEmpty()) {
            genres.append(genre);
        }
    }
    return genres;
}

} // namespace

Moment Moment::now() {
    static const QElapsedTimer kSteady = [] {
        QElapsedTimer timer;
        timer.start();
        return timer;
    }();
    return {.wallMs = storage::nowMs(), .steadyMs = kSteady.elapsed()};
}

void PlayedTime::report(qint64 position_ms, qint64 steady_ms) {
    const Point point{.position = position_ms, .at = steady_ms};
    const qint64 time = point.at - last_.at;
    const qint64 moved = point.position - last_.position;
    if (!start_ || time > kReportGapMs || moved < 0 || moved > 4 * time + kJumpMs) {
        settled_ += stretch();
        owed_ = 0;
        start_ = point;
    } else if (point.at - start_->at >= kStretchMs) {
        const qint64 gone = point.at - start_->at + owed_;
        const qint64 played = std::min(gone, point.position - start_->position);
        settled_ += played;
        // A player that tells whole seconds stands still in one report and moves two in the next.
        const bool whole = start_->position % 1000 == 0 && point.position % 1000 == 0;
        owed_ = whole ? std::min<qint64>(gone - played, 1000) : 0;
        start_ = point;
    }
    last_ = point;
}

qint64 PlayedTime::stretch() const {
    return start_ ? std::min(last_.at - start_->at + owed_, last_.position - start_->position) : 0;
}

qint64 PlayedTime::ms() const {
    return settled_ + stretch();
}

History::History(storage::Database& database) : database_(database) {}

Stored<History::Playing> History::open(const PlaybackReport& report, Moment at) const {
    auto last = database_.run(
        QStringLiteral("SELECT id, started_at, ended_at, watched_ms, finished FROM viewing WHERE "
                       "slug = ? AND number = ? AND source = 'player' ORDER BY id DESC LIMIT 1"),
        {report.slug, report.number});
    if (!last) {
        return std::unexpected(last.error());
    }
    Playing playing{.savedAt = at.steadyMs, .startedAt = at.wallMs, .playedAt = at.wallMs};
    // The same sitting: AnimeHub or the player closed and opened again halfway. Finished and back
    // at an earlier point, it is being watched again.
    if (last->next() && qAbs(at.wallMs - last->value(2).toLongLong()) <= kSittingMs &&
        (!last->value(4).toBool() || report.finished)) {
        playing.id = last->value(0).toLongLong();
        playing.startedAt = last->value(1).toLongLong();
        playing.playedAt = last->value(2).toLongLong();
        playing.before = playing.savedMs = last->value(3).toLongLong();
        playing.finished = last->value(4).toBool();
    }
    return playing;
}

Stored<bool> History::record(const PlaybackReport& report, Moment at) {
    const std::pair key(report.slug, report.number);
    auto playing = playing_.find(key);
    if (playing == playing_.end()) {
        auto opened = open(report, at);
        if (!opened) {
            return std::unexpected(opened.error());
        }
        playing = playing_.insert(key, *opened);
    }
    const auto played_before = playing->time.ms();
    if (report.positionMs >= 0) {
        playing->time.report(report.positionMs, at.steadyMs);
    }
    if (playing->time.ms() > played_before) {
        playing->playedAt = at.wallMs;
    }
    const bool ends = report.finished && !playing->finished;
    const auto watched = playing->before + playing->time.ms();
    const bool due = report.closed || at.steadyMs - playing->savedAt >= kSaveIntervalMs;
    const bool counts =
        playing->id > 0 || watched >= kViewingMs ||
        (report.durationMs > 0 && watched > 0 && watched * kViewingPart >= report.durationMs);
    qint64 id = playing->id;
    Stored<void> stored;
    if (ends || (due && counts && watched != playing->savedMs)) {
        stored = database_.transaction([&]() -> Stored<void> {
            const auto ended = std::max(playing->startedAt, playing->playedAt);
            // One the person removed meanwhile stays removed.
            auto saved =
                id > 0 ? database_.run(QStringLiteral("UPDATE viewing SET ended_at = ?, watched_ms "
                                                      "= ?, finished = MAX(finished, ?) WHERE id "
                                                      "= ?"),
                                       {ended, watched, report.finished ? 1 : 0, id})
                       : database_.run(QStringLiteral("INSERT INTO viewing (slug, number, source, "
                                                      "started_at, ended_at, watched_ms, finished) "
                                                      "VALUES (?, ?, 'player', ?, ?, ?, ?)"),
                                       {report.slug, report.number, playing->startedAt, ended,
                                        watched, report.finished ? 1 : 0});
            if (!saved) {
                return std::unexpected(saved.error());
            }
            if (id == 0) {
                id = saved->lastInsertId().toLongLong();
            }
            if (!ends) {
                return {};
            }
            // Marked as watched while it played: this playback says it better.
            auto marked = database_.run(
                QStringLiteral("DELETE FROM viewing WHERE slug = ? AND number = ? AND source = "
                               "'marked' AND ended_at >= ?"),
                {report.slug, report.number, playing->startedAt});
            if (!marked) {
                return std::unexpected(marked.error());
            }
            return {};
        });
        if (stored) {
            playing->id = id;
            playing->finished = playing->finished || report.finished;
            playing->savedMs = watched;
        }
    }
    if (due) {
        playing->savedAt = at.steadyMs; // one that failed waits its turn too
    }
    const bool said_watched = playing->saidWatched;
    if (report.closed) {
        playing_.erase(playing);
    }
    if (!stored) {
        return std::unexpected(stored.error());
    }
    return said_watched;
}

void History::said(const QString& slug, double first, double last, bool watched) {
    for (auto playing = playing_.begin(); playing != playing_.end(); ++playing) {
        const auto& [work, number] = playing.key();
        if (work == slug && first <= number && number <= last) {
            playing->saidWatched = watched;
        }
    }
}

Stored<void> History::mark(const QString& slug, double first, double last, qint64 now) {
    auto result = database_.run(
        QStringLiteral("INSERT INTO viewing (slug, number, source, started_at, ended_at, finished) "
                       "SELECT slug, number, 'marked', ?, ?, 1 FROM episode WHERE slug = ? AND "
                       "number BETWEEN ? AND ? AND state <> 2 ORDER BY number"),
        {now, now, slug, first, last});
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

Stored<void> History::unmark(const QString& slug, double first, double last) {
    auto result = database_.run(QStringLiteral("DELETE FROM viewing WHERE slug = ? AND number "
                                               "BETWEEN ? AND ? AND source <> 'player' AND "
                                               "watched_ms = 0"),
                                {slug, first, last});
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

Stored<HistoryPage> History::page(const QString& slug, std::optional<qint64> before, int lines,
                                  std::optional<qint64> until) const {
    // CROSS JOIN: the viewings first, by their index on the date, so a page reads only its own.
    auto query = database_.run(
        QStringLiteral(R"sql(
SELECT v.id, v.slug, v.number, v.source, v.started_at, v.ended_at, v.watched_ms, v.finished,
       a.title, a.poster_url, a.category,
       a.episode_count = 1 OR (a.episode_count IS NULL AND a.status = 'FINISHED' AND
           (SELECT COUNT(*) FROM episode e WHERE e.slug = a.slug) = 1)
FROM viewing v CROSS JOIN anime a ON a.slug = v.slug
WHERE %1 v.ended_at < ?
ORDER BY v.ended_at DESC, v.id DESC
)sql")
            .arg(slug.isEmpty() ? QString() : QStringLiteral("v.slug = ? AND")),
        slug.isEmpty() ? QVariantList{before.value_or(std::numeric_limits<qint64>::max())}
                       : QVariantList{slug, before.value_or(std::numeric_limits<qint64>::max())});
    if (!query) {
        return std::unexpected(query.error());
    }
    HistoryPage page;
    LocalDays days;
    QDate day;
    // The line of each episode, and of each work's marks, that an older viewing can still join.
    QHash<std::pair<QString, double>, qsizetype> open;
    constexpr double kMarks = -1; // in place of an episode
    while (query->next()) {
        const auto ended = query->value(5).toLongLong();
        if (const auto its_day = days.of(ended); its_day != day) {
            if (page.lines.size() >= lines && (!until || ended < *until)) {
                page.next = startOf(day);
                break;
            }
            day = its_day;
            open.clear();
        }
        const auto work = query->value(1).toString();
        const auto number = query->value(2).toDouble();
        const auto started = query->value(4).toLongLong();
        const auto watched = query->value(6).toLongLong();
        const bool finished = query->value(7).toBool();
        const bool marked = watched <= 0 && query->value(3).toString() != u"player";
        const std::pair key(work, marked ? kMarks : number);
        const auto known = open.constFind(key);
        if (known == open.cend() ||
            page.lines.at(*known).startedAt - ended > (marked ? kMarksMs : kSittingMs)) {
            open.insert(key, page.lines.size());
            page.lines.append({.slug = work,
                               .title = query->value(8).toString(),
                               .posterUrl = QUrl(query->value(9).toString()),
                               .category = query->value(10).toString(),
                               .single = query->value(11).toBool(),
                               .marked = marked,
                               .day = day,
                               .startedAt = started,
                               .endedAt = ended});
        }
        auto& line = page.lines[open.value(key)];
        line.ids.append(query->value(0).toLongLong());
        if (!line.numbers.contains(number)) {
            line.numbers.append(number);
        }
        line.startedAt = std::min(line.startedAt, started);
        line.watchedMs += watched;
        line.finished += finished ? 1 : 0;
        line.timeKnown = line.timeKnown || watched > 0 || !finished;
    }
    for (auto& line : page.lines) {
        std::ranges::sort(line.numbers);
    }
    return page;
}

Stored<QList<History::Removed>> History::take(const storage::Database& database,
                                              const QString& condition) {
    auto rows = database.run(QStringLiteral("DELETE FROM viewing%1 RETURNING slug, id, number, "
                                            "source, started_at, ended_at, watched_ms, finished, "
                                            "EXISTS (SELECT 1 FROM episode e WHERE e.slug = "
                                            "viewing.slug AND e.number = viewing.number AND "
                                            "e.state <> 0)")
                                 .arg(condition));
    if (!rows) {
        return std::unexpected(rows.error());
    }
    QList<Removed> removed;
    while (rows->next()) {
        removed.append({.slug = rows->value(0).toString(),
                        .viewing = {.id = rows->value(1).toLongLong(),
                                    .number = rows->value(2).toDouble(),
                                    .source = rows->value(3).toString(),
                                    .startedAt = rows->value(4).toLongLong(),
                                    .endedAt = rows->value(5).toLongLong(),
                                    .watchedMs = rows->value(6).toLongLong(),
                                    .finished = rows->value(7).toBool()},
                        .watched = rows->value(8).toBool()});
    }
    return removed;
}

Stored<void> History::putBack(storage::Database& database, const QList<Removed>& removed) {
    return database.transaction([&]() -> Stored<void> {
        // A mark of an episode that has stopped being watched since does not come back.
        auto insert = database.prepare(
            QStringLiteral("INSERT OR IGNORE INTO viewing (id, slug, number, source, started_at, "
                           "ended_at, watched_ms, finished) SELECT ?, ?, ?, ?, ?, ?, ?, ? WHERE ? "
                           "OR EXISTS (SELECT 1 FROM episode WHERE slug = ? AND number = ? AND "
                           "state <> 0)"));
        if (!insert) {
            return std::unexpected(insert.error());
        }
        for (const auto& [slug, viewing, watched] : removed) {
            const bool always = !watched || viewing.source == u"player" || viewing.watchedMs > 0;
            if (auto added = database.execute(
                    *insert, {viewing.id, slug, viewing.number, viewing.source, viewing.startedAt,
                              viewing.endedAt, viewing.watchedMs, viewing.finished ? 1 : 0,
                              always ? 1 : 0, slug, viewing.number});
                !added) {
                return added;
            }
        }
        return {};
    });
}

int History::Removals::keep(QList<Removed> removed) {
    kept.insert(++last, std::move(removed));
    return last;
}

Stored<int> History::remove(const QList<qint64>& ids) {
    QStringList list;
    list.reserve(ids.size());
    for (const auto id : ids) {
        list.append(QString::number(id));
    }
    auto removed = take(database_, QStringLiteral(" WHERE id IN (%1)").arg(list.join(u',')));
    if (!removed) {
        return std::unexpected(removed.error());
    }
    return removals_->keep(std::move(*removed));
}

void History::clear(QObject* context, std::function<void(Stored<int>)> done) {
    auto removed =
        std::make_shared<Stored<QList<Removed>>>(std::unexpected(storage::StorageError{}));
    aside(
        [removed](const Stored<storage::Database*>& database) {
            *removed = database ? take(**database, {}) : std::unexpected(database.error());
        },
        [removed, removals = removals_, done = std::move(done),
         context = QPointer<QObject>(context)] {
            const auto removal = removed->transform(
                [&](QList<Removed>& rows) { return removals->keep(std::move(rows)); });
            if (context) {
                done(removal);
            }
        });
}

void History::undo(int removal, QObject* context, std::function<void(Stored<void>)> done) {
    auto undone = std::make_shared<Stored<void>>();
    aside(
        [undone,
         removed = removals_->kept.value(removal)](const Stored<storage::Database*>& database) {
            *undone = database ? putBack(**database, removed) : std::unexpected(database.error());
        },
        [undone, removal, removals = removals_, done = std::move(done),
         context = QPointer<QObject>(context)] {
            if (*undone) {
                removals->kept.remove(removal);
            }
            if (context) {
                done(*undone);
            }
        });
}

void History::forget(int removal) {
    removals_->kept.remove(removal);
}

void History::forget(const QString& slug) {
    for (auto& removed : removals_->kept) {
        removed.removeIf([&](const Removed& row) { return row.slug == slug; });
    }
}

Stored<Statistics> History::statistics(const QDate& from, const QDate& to) const {
    const bool everything = !from.isValid() || !to.isValid();
    const auto start = everything ? std::numeric_limits<qint64>::min() : startOf(from);
    const auto end = everything ? std::numeric_limits<qint64>::max() : startOf(to.addDays(1));
    Statistics statistics;

    // Day by day.
    auto rows = database_.run(QStringLiteral("SELECT ended_at, watched_ms, %1 FROM viewing v "
                                             "WHERE ended_at >= ? AND ended_at < ? AND %2 ORDER "
                                             "BY ended_at")
                                  .arg(playedForReal(), dated()),
                              {start, end});
    if (!rows) {
        return std::unexpected(rows.error());
    }
    LocalDays days;
    while (rows->next()) {
        if (const auto date = days.of(rows->value(0).toLongLong());
            statistics.days.isEmpty() || statistics.days.last().date != date) {
            statistics.days.append({.date = date});
        }
        auto& day = statistics.days.last();
        const auto watched = rows->value(1).toLongLong();
        day.watchedMs += watched;
        day.played = day.played || rows->value(2).toBool();
        statistics.watchedMs += watched;
    }
    rows->finish();

    // Work by work.
    struct Tally {
        LibraryEntry entry;
        bool film = false;
        std::optional<int> score;
        std::optional<double> last; // the last episode watched
        qint64 watchedMs = 0;
        qint64 estimatedMs = 0;
        int dated = 0;
        int inSpan = 0;
        bool lastDated = false;
        qint64 done = 0; // when the last of its episodes was first finished
    };
    auto works = database_.run(QStringLiteral(R"sql(
SELECT a.slug, a.title, a.poster_url, a.genres, a.status, a.episode_count, a.score, a.in_library,
       e.known, e.watched, e.last, a.category, a.backdrop_url
FROM anime a LEFT JOIN (
    SELECT slug, COUNT(*) AS known, SUM(state = 2) AS watched,
           MAX(CASE WHEN state = 2 THEN number END) AS last
    FROM episode GROUP BY slug
) e ON e.slug = a.slug
WHERE a.in_library = 1 OR a.slug IN (SELECT slug FROM viewing)
)sql"));
    if (!works) {
        return std::unexpected(works.error());
    }
    QList<Tally> tallies;
    QHash<QString, qsizetype> by_slug;
    while (works->next()) {
        Tally tally;
        auto& entry = tally.entry;
        entry.slug = works->value(0).toString();
        entry.title = works->value(1).toString();
        entry.posterUrl = QUrl(works->value(2).toString());
        entry.genres = works->value(3).toString();
        entry.status = api::statusFromKey(works->value(4).toString());
        if (!works->value(5).isNull()) {
            entry.episodeCount = works->value(5).toInt();
        }
        if (!works->value(6).isNull()) {
            tally.score = works->value(6).toInt();
        }
        entry.inLibrary = works->value(7).toBool();
        entry.knownEpisodes = works->value(8).toInt();
        // Only what the library counts: a work outside it has none.
        entry.watchedEpisodes = entry.inLibrary ? works->value(9).toInt() : 0;
        if (!works->value(10).isNull()) {
            tally.last = works->value(10).toDouble();
        }
        tally.film = isFilm(works->value(11).toString());
        entry.backdropUrl = QUrl(works->value(12).toString());
        by_slug.insert(entry.slug, tallies.size());
        tallies.append(std::move(tally));
    }
    works->finish();

    auto times = database_.run(QStringLiteral("SELECT slug, SUM(watched_ms) FROM viewing WHERE "
                                              "ended_at >= ? AND ended_at < ? GROUP BY slug"),
                               {start, end});
    if (!times) {
        return std::unexpected(times.error());
    }
    while (times->next()) {
        if (const auto work = by_slug.constFind(times->value(0).toString());
            work != by_slug.cend()) {
            tallies[*work].watchedMs = times->value(1).toLongLong();
        }
    }
    times->finish();

    // Every episode the library counts as watched: when it was first finished, ever and within
    // the span, and how long of it was played, ever.
    auto episodes = database_.run(QStringLiteral(R"sql(
SELECT e.slug, e.number, e.duration_ms,
       MIN(CASE WHEN v.finished = 1 AND %1 THEN v.ended_at END),
       MIN(CASE WHEN v.finished = 1 AND v.ended_at >= ? AND v.ended_at < ? AND %1
                THEN v.ended_at END),
       SUM(v.watched_ms)
FROM episode e
JOIN anime a ON a.slug = e.slug AND a.in_library = 1
LEFT JOIN viewing v ON v.slug = e.slug AND v.number = e.number
WHERE e.state = 2
GROUP BY e.slug, e.number
)sql")
                                      .arg(dated()),
                                  {start, end});
    if (!episodes) {
        return std::unexpected(episodes.error());
    }
    QList<qsizetype> untimed; // the work of each whose length nobody knows
    while (episodes->next()) {
        const auto work = by_slug.constFind(episodes->value(0).toString());
        if (work == by_slug.cend()) {
            continue;
        }
        auto& tally = tallies[*work];
        if (!episodes->value(3).isNull()) {
            ++tally.dated;
            tally.lastDated = tally.lastDated || tally.last == episodes->value(1).toDouble();
            tally.done = std::max(tally.done, episodes->value(3).toLongLong());
        }
        const bool in_span = !episodes->value(4).isNull();
        if (in_span) {
            ++tally.inSpan;
            // One of its viewings is among the days read above.
            const auto date = days.of(episodes->value(4).toLongLong());
            const auto day =
                std::ranges::lower_bound(statistics.days, date, {}, &Statistics::Day::date);
            if (day != statistics.days.end() && day->date == date) {
                ++day->episodes;
            }
        }
        if ((everything || in_span) && episodes->value(5).toLongLong() == 0) {
            if (const auto length = episodes->value(2).toLongLong(); length > 0) {
                tally.estimatedMs += length;
            } else {
                untimed.append(*work);
            }
        }
    }
    episodes->finish();
    if (!untimed.isEmpty()) {
        auto lengths = lengthsOf(database_);
        if (!lengths) {
            return std::unexpected(lengths.error());
        }
        for (const auto work : std::as_const(untimed)) {
            auto& tally = tallies[work];
            tally.estimatedMs += lengths->of(tally.entry.slug, tally.film);
        }
    }

    for (const auto& work : std::as_const(tallies)) {
        const int watched = everything ? work.entry.watchedEpisodes : work.inSpan;
        statistics.episodes += watched;
        if (work.entry.inLibrary && work.entry.finished()) {
            // Without the date of its last episode, nobody knows when it was finished.
            const bool dated = work.lastDated;
            statistics.finishedWorks +=
                everything || (dated && work.done >= start && work.done < end) ? 1 : 0;
            statistics.undatedWorks += everything && !dated ? 1 : 0;
        }
        if (everything) {
            statistics.undatedEpisodes += watched - work.dated;
        }
        statistics.estimatedMs += work.estimatedMs;
        if (watched > 0 || work.watchedMs > 0) {
            statistics.works.append({.slug = work.entry.slug,
                                     .title = work.entry.title,
                                     .posterUrl = work.entry.posterUrl,
                                     .backdropUrl = work.entry.backdropUrl,
                                     .genres = genresOf(work.entry.genres),
                                     .score = work.score,
                                     .watchedMs = work.watchedMs,
                                     .estimatedMs = work.estimatedMs,
                                     .episodes = watched});
        }
    }
    std::ranges::sort(statistics.works, [](const Statistics::Work& a, const Statistics::Work& b) {
        if (const auto time = a.watchedMs + a.estimatedMs, other = b.watchedMs + b.estimatedMs;
            time != other) {
            return time > other;
        }
        return a.episodes != b.episodes ? a.episodes > b.episodes
                                        : util::compareTitles(a.title, b.title) < 0;
    });

    auto first = database_.run(QStringLiteral("SELECT slug, number, ended_at FROM viewing WHERE "
                                              "ended_at >= ? AND ended_at < ? AND %1 ORDER BY "
                                              "ended_at LIMIT 1")
                                   .arg(playedForReal()),
                               {start, end});
    if (!first) {
        return std::unexpected(first.error());
    }
    if (first->next()) {
        statistics.first = Statistics::First{.slug = first->value(0).toString(),
                                             .number = first->value(1).toDouble(),
                                             .date = localDay(first->value(2).toLongLong())};
    }
    return statistics;
}

Stored<History::Totals> History::totals(const QDate& from, const QDate& to) const {
    const auto start = startOf(from);
    const auto end = startOf(to.addDays(1));
    Totals totals;
    auto time = database_.run(QStringLiteral("SELECT COALESCE(SUM(watched_ms), 0) FROM viewing "
                                             "WHERE ended_at >= ? AND ended_at < ?"),
                              {start, end});
    if (!time) {
        return std::unexpected(time.error());
    }
    time->next();
    totals.watchedMs = time->value(0).toLongLong();
    time->finish();

    // The episodes finished in the span, from its few viewings and not from the whole library.
    auto episodes = database_.run(QStringLiteral(R"sql(
SELECT e.slug, e.duration_ms, a.category,
       EXISTS(SELECT 1 FROM viewing o WHERE o.slug = e.slug AND o.number = e.number AND
              o.watched_ms > 0)
FROM (SELECT DISTINCT v.slug, v.number FROM viewing v
      WHERE v.ended_at >= ? AND v.ended_at < ? AND v.finished = 1 AND %1) s
JOIN episode e ON e.slug = s.slug AND e.number = s.number AND e.state = 2
JOIN anime a ON a.slug = e.slug AND a.in_library = 1
)sql")
                                      .arg(dated()),
                                  {start, end});
    if (!episodes) {
        return std::unexpected(episodes.error());
    }
    QList<std::pair<QString, bool>> untimed; // whose length nobody knows: its work, and if a film
    while (episodes->next()) {
        ++totals.episodes;
        if (episodes->value(3).toBool()) {
            continue;
        }
        if (const auto length = episodes->value(1).toLongLong(); length > 0) {
            totals.estimatedMs += length;
        } else {
            untimed.append({episodes->value(0).toString(), isFilm(episodes->value(2).toString())});
        }
    }
    episodes->finish();
    if (untimed.isEmpty()) {
        return totals;
    }
    auto lengths = lengthsOf(database_);
    if (!lengths) {
        return std::unexpected(lengths.error());
    }
    for (const auto& [slug, film] : std::as_const(untimed)) {
        totals.estimatedMs += lengths->of(slug, film);
    }
    return totals;
}

Stored<QList<QDate>> History::playedDays() const {
    auto query =
        database_.run(QStringLiteral("SELECT ended_at FROM viewing WHERE %1 ORDER BY ended_at")
                          .arg(playedForReal()));
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<QDate> played;
    LocalDays days;
    while (query->next()) {
        if (const auto day = days.of(query->value(0).toLongLong());
            played.isEmpty() || played.last() != day) {
            played.append(day);
        }
    }
    return played;
}

Stored<QDate> History::firstDay() const {
    auto query = database_.run(
        QStringLiteral("SELECT ended_at FROM viewing v WHERE %1 ORDER BY ended_at LIMIT 1")
            .arg(dated()));
    if (!query) {
        return std::unexpected(query.error());
    }
    if (!query->next()) {
        return QDate();
    }
    return localDay(query->value(0).toLongLong());
}

Stored<History::Played> History::played(const QString& slug) const {
    auto query = database_.run(
        QStringLiteral("SELECT SUM(watched_ms), MAX(ended_at) FROM viewing WHERE slug = ? AND "
                       "(source = 'player' OR watched_ms > 0)"),
        {slug});
    if (!query) {
        return std::unexpected(query.error());
    }
    query->next();
    return Played{.watchedMs = query->value(0).toLongLong(),
                  .lastAt = query->value(1).toLongLong()};
}

Stored<void> History::moment(storage::Database& database,
                             const std::function<void(const History&)>& read) {
    return database.moment([&]() -> Stored<void> {
        const History history(database);
        read(history);
        return {};
    });
}

void History::aside(std::function<void(const Stored<storage::Database*>&)> work,
                    std::function<void()> then) const {
    const auto path = database_.connection().databaseName();
    if (path == QStringLiteral(":memory:")) {
        work(&database_);
        then();
        return;
    }
    QThreadPool::globalInstance()->start([path, work = std::move(work), then = std::move(then)] {
        {
            const auto database = storage::Database::open(path);
            work(database.transform([](const auto& opened) { return opened.get(); }));
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), then);
    });
}

} // namespace animehub::library
