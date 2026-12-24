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

// What was watched in a span of days. Time is what was played. Episodes and works are those the
// library counts as watched, each one on the day it was first finished within the span.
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
        QStringList genres;
        std::optional<int> score;
        qint64 watchedMs = 0;
        int episodes = 0;
    };
    struct First {
        QString slug;
        double number = 0;
        QDate date;
    };

    qint64 watchedMs = 0;
    int episodes = 0;
    int finishedWorks = 0;
    // Only without a span: watched, and nobody knows when. In `episodes` and `finishedWorks`.
    int undatedEpisodes = 0;
    int undatedWorks = 0;
    QList<Day> days;            // those with something, in order
    QList<Work> works;          // those with something, the most watched first
    std::optional<First> first; // the first playback
};

// The person's history: what was played or marked as watched, when and for how long. It only
// tells: removing from it never changes what is watched.
class History {
public:
    explicit History(storage::Database& database);

    // A player's report, each time it gives one. Every playback is one viewing, kept up to date
    // every few seconds, so that AnimeHub closing at any moment loses no more than that. One
    // left less than half an hour ago before its end goes on in the same viewing.
    Stored<void> record(const PlaybackReport& report, Moment at);

    // The history of a mark by hand on the episodes `first` to `last`, within the transaction
    // that changes their state, and before it: those not watched yet are marked now; taken back,
    // only what was really played stays.
    Stored<void> mark(const QString& slug, double first, double last, qint64 now);
    Stored<void> unmark(const QString& slug, double first, double last);
    // What marks by hand left in those episodes, and putting exactly that back.
    [[nodiscard]] Stored<QList<Viewing>> marks(const QString& slug,
                                               const QList<double>& numbers) const;
    Stored<void> restoreMarks(const QString& slug, const QList<double>& numbers,
                              const QList<Viewing>& marks);

    // The history of a work, or of all (empty `slug`), from `before` back, by whole days and at
    // least `lines` lines of it while there are.
    [[nodiscard]] Stored<HistoryPage> page(const QString& slug, std::optional<qint64> before,
                                           int lines) const;
    // The viewings with these ids leave, or all of them. The answer names what undo() brings
    // back until AnimeHub closes.
    Stored<int> remove(const QList<qint64>& ids);
    Stored<int> clear();
    Stored<void> undo(int removal);
    // What `removal` took, or what any took of a work that leaves the library, is gone for good.
    Stored<void> forget(int removal);
    Stored<void> forget(const QString& slug);

    // From `from` to `to`, both included, in local days; without them, everything.
    [[nodiscard]] Stored<Statistics> statistics(const QDate& from = {}, const QDate& to = {}) const;
    // The days something was played, in order.
    [[nodiscard]] Stored<QList<QDate>> playedDays() const;
    // The first day with something; not valid without any.
    [[nodiscard]] Stored<QDate> firstDay() const;
    // How long `slug` was played in all, and when it was the last time (0: never).
    struct Played {
        qint64 watchedMs = 0;
        qint64 lastAt = 0;
    };
    [[nodiscard]] Stored<Played> played(const QString& slug) const;

    // Years of history take longer to add up than a frame: `read` runs off this thread, on a
    // connection of its own, and `done` gets its answer here, unless `context` is gone. A library
    // in memory has no other connection: it is read at once.
    template <class Answer>
    void ask(QObject* context, std::function<Stored<Answer>(const History&)> read,
             std::function<void(Stored<Answer>)> done) const {
        auto answer = std::make_shared<std::optional<Stored<Answer>>>();
        aside(
            [answer, read = std::move(read)](const Stored<const History*>& history) {
                *answer = history ? read(**history) : std::unexpected(history.error());
            },
            [answer, done = std::move(done), context = QPointer<QObject>(context)] {
                if (context) {
                    done(std::move(**answer));
                }
            });
    }

private:
    // A playback being followed.
    struct Playing {
        qint64 id = 0;
        PlayedTime time;
        qint64 before = 0; // played before this follow-up, in the same viewing
        qint64 savedMs = 0;
        qint64 savedAt = 0;  // steady
        qint64 playedAt = 0; // wall, the last time it advanced
        bool finished = false;
    };

    Stored<Playing> open(const PlaybackReport& report, Moment at);
    Stored<int> removeWhere(const QString& condition);
    void aside(std::function<void(const Stored<const History*>&)> read,
               std::function<void()> then) const;

    storage::Database& database_;
    QHash<std::pair<QString, double>, Playing> playing_;
    int removals_ = 0;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_HISTORY_H
