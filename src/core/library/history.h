#ifndef ANIMEHUB_CORE_LIBRARY_HISTORY_H
#define ANIMEHUB_CORE_LIBRARY_HISTORY_H

#include "storage/database.h"

#include <QDate>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>

namespace animehub::library {

using storage::Stored;

// When something happens: the wall clock dates it, a steady one says how long it lasts.
struct Moment {
    qint64 wallMs = 0;
    qint64 steadyMs = 0;
    [[nodiscard]] static Moment now();
};

// What a player says of the episode it is on.
struct PlaybackReport {
    QString slug;
    double number = 0;
    qint64 positionMs = -1; // < 0: not known
    qint64 durationMs = 0;  // 0: not known
    bool finished = false;  // it counts as watched there
    bool closed = false;    // the player left the episode
};

// How long an episode was really played, from the positions its player reports: the time that
// went by, never more than the stretch of the episode that did. A pause, a jump or the PC asleep
// add nothing; at ×2, half its length.
class PlayedTime {
public:
    void report(qint64 position_ms, qint64 steady_ms);
    [[nodiscard]] qint64 ms() const;

private:
    struct Point {
        qint64 position = 0;
        qint64 at = 0;
    };
    [[nodiscard]] qint64 stretch() const;

    std::optional<Point> start_; // of the stretch being measured
    Point last_;
    qint64 owed_ = 0;
    qint64 settled_ = 0;
};

// One row of `viewing`: a playback, or an episode marked by hand or before there was a history.
struct Viewing {
    qint64 id = 0;
    double number = 0;
    QString source;
    qint64 startedAt = 0;
    qint64 endedAt = 0;
    qint64 watchedMs = 0;
    bool finished = false;
};

// One line of the history: the playbacks of an episode in one sitting, or the episodes of a work
// marked as watched at once.
struct HistoryLine {
    QList<qint64> ids; // its viewings, the newest first
    QString slug;
    QString title;
    QUrl posterUrl;
    QString category;
    bool single = false; // a film, or a work of one episode
    bool marked = false; // by hand: nothing was played, or nobody knows how long
    QDate day;           // local, of its end
    QList<double> numbers;
    qint64 startedAt = 0;
    qint64 endedAt = 0;
    qint64 watchedMs = 0;
    int finished = 0;       // how many of its playbacks reached the end
    bool timeKnown = false; // false: opened in a player that says nothing of it

    bool operator==(const HistoryLine&) const = default;
};

struct HistoryPage {
    QList<HistoryLine> lines;
    // Where the next page starts; none when there is no more.
    std::optional<qint64> next;
};

// What was watched in a span of days. Episodes and works are those the library counts as watched,
// each one on the day it was first finished within the span. Several episodes of a work marked at
// once say nothing of when they were seen: they have no date. Time is what was played and, apart,
// an estimate of the episodes nobody timed: their length or, not known, the usual one of the work.
struct Statistics {
    struct Day {
        QDate date;
        qint64 watchedMs = 0;
        int episodes = 0;
        bool played = false; // something was, for real

        bool operator==(const Day&) const = default;
    };
    struct Work {
        QString slug;
        QString title;
        QUrl posterUrl;
        QUrl backdropUrl;
        QStringList genres;
        std::optional<int> score;
        qint64 watchedMs = 0;
        qint64 estimatedMs = 0;
        int episodes = 0;
    };
    struct First {
        QString slug;
        double number = 0;
        QDate date;
    };

    qint64 watchedMs = 0;
    qint64 estimatedMs = 0;
    int episodes = 0;
    int finishedWorks = 0;
    // Only without a span: watched, and nobody knows when. In `episodes` and `finishedWorks`.
    int undatedEpisodes = 0;
    int undatedWorks = 0;
    QList<Day> days;   // those with something, in order; their time is only what was played
    QList<Work> works; // those with something, the one with the most time first
    std::optional<First> first; // the first playback
};

// The person's history: what was played or marked as watched, when and for how long. It only
// tells: removing from it never changes what is watched.
class History {
public:
    explicit History(storage::Database& database);

    // A player's report, each time it gives one. Every playback is one viewing, kept up to date
    // every few seconds, so that AnimeHub closing at any moment loses no more than that. It is
    // there from two minutes, or a twentieth of the episode, on: opening one is not watching it.
    // One left less than half an hour ago before its end goes on in the same viewing.
    // The answer: the person marked it as watched since it started, and the player must not say
    // otherwise.
    Stored<bool> record(const PlaybackReport& report, Moment at);
    // The person said that the episodes `first` to `last` are watched, or that they are not.
    void said(const QString& slug, double first, double last, bool watched);

    // The history of a mark by hand on the episodes `first` to `last`, within the transaction
    // that changes their state, and before it: those not watched yet are marked now; taken back,
    // what was really played, or has a known length, stays.
    Stored<void> mark(const QString& slug, double first, double last, qint64 now);
    Stored<void> unmark(const QString& slug, double first, double last);

    // The history of a work, or of all (empty `slug`), from `before` back, by whole days and at
    // least `lines` lines of it while there are; with `until`, all there is since that moment too.
    [[nodiscard]] Stored<HistoryPage> page(const QString& slug, std::optional<qint64> before,
                                           int lines, std::optional<qint64> until = {}) const;
    // The viewings with these ids leave, or all of them. The answer names what undo() brings
    // back until AnimeHub closes: it is kept in memory and nowhere else. All of them, and any
    // undo, can be years of history: they are written off this thread, as ask() reads.
    Stored<int> remove(const QList<qint64>& ids);
    void clear(QObject* context, std::function<void(Stored<int>)> done);
    void undo(int removal, QObject* context, std::function<void(Stored<void>)> done);
    // What `removal` took, or what any took of a work that leaves the library, is gone for good.
    void forget(int removal);
    void forget(const QString& slug);

    // From `from` to `to`, both included, in local days; without them, everything.
    [[nodiscard]] Stored<Statistics> statistics(const QDate& from = {}, const QDate& to = {}) const;
    // Of them, for a span to be compared with: what was played, the estimate and the episodes.
    struct Totals {
        qint64 watchedMs = 0;
        qint64 estimatedMs = 0;
        int episodes = 0;

        bool operator==(const Totals&) const = default;
    };
    [[nodiscard]] Stored<Totals> totals(const QDate& from, const QDate& to) const;
    // The days something was played, in order.
    [[nodiscard]] Stored<QList<QDate>> playedDays() const;
    // The first day with something that has a date; not valid without any.
    [[nodiscard]] Stored<QDate> firstDay() const;
    // How long `slug` was played in all, and when it was the last time (0: never).
    struct Played {
        qint64 watchedMs = 0;
        qint64 lastAt = 0;
    };
    [[nodiscard]] Stored<Played> played(const QString& slug) const;

    // Years of history take longer to add up than a frame: `read` runs off this thread, on a
    // connection of its own, and `done` gets its answer here, unless `context` is gone. All that
    // `read` asks is of one same moment, whatever is written meanwhile. A library in memory has
    // no other connection: it is read at once.
    template <class Answer>
    void ask(QObject* context, std::function<Stored<Answer>(const History&)> read,
             std::function<void(Stored<Answer>)> done) const {
        auto answer = std::make_shared<Stored<Answer>>(std::unexpected(storage::StorageError{}));
        aside(
            [answer, read = std::move(read)](const Stored<storage::Database*>& database) {
                if (!database) {
                    *answer = std::unexpected(database.error());
                    return;
                }
                const auto snapshot =
                    moment(**database, [&](const History& history) { *answer = read(history); });
                if (!snapshot) {
                    *answer = std::unexpected(snapshot.error());
                }
            },
            [answer, done = std::move(done), context = QPointer<QObject>(context)] {
                if (context) {
                    done(std::move(*answer));
                }
            });
    }

private:
    // A playback being followed.
    struct Playing {
        qint64 id = 0; // 0: too short yet to have a viewing
        PlayedTime time;
        qint64 before = 0; // played before this follow-up, in the same viewing
        qint64 savedMs = 0;
        qint64 savedAt = 0;   // steady
        qint64 startedAt = 0; // wall
        qint64 playedAt = 0;  // wall, the last time it advanced
        bool finished = false;
        bool saidWatched = false; // by the person, since it is followed
    };
    struct Removed {
        QString slug;
        Viewing viewing;
        bool watched = false; // what its episode was then
    };
    struct Removals {
        int last = 0;
        QHash<int, QList<Removed>> kept;

        int keep(QList<Removed> removed);
    };

    [[nodiscard]] Stored<Playing> open(const PlaybackReport& report, Moment at) const;
    static Stored<QList<Removed>> take(const storage::Database& database, const QString& condition);
    static Stored<void> putBack(storage::Database& database, const QList<Removed>& removed);
    static Stored<void> moment(storage::Database& database,
                               const std::function<void(const History&)>& read);
    void aside(std::function<void(const Stored<storage::Database*>&)> work,
               std::function<void()> then) const;

    storage::Database& database_;
    QHash<std::pair<QString, double>, Playing> playing_;
    // Shared with what is written off this thread, which may outlive this.
    std::shared_ptr<Removals> removals_ = std::make_shared<Removals>();
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_HISTORY_H
