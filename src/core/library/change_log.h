#ifndef ANIMEHUB_CORE_LIBRARY_CHANGE_LOG_H
#define ANIMEHUB_CORE_LIBRARY_CHANGE_LOG_H

#include "api/api_types.h"
#include "storage/database.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QString>

#include <functional>
#include <optional>

namespace animehub::library {

using storage::Stored;

// How the names of its rows start. They change by themselves every half hour.
inline constexpr QLatin1StringView kChangeRows("changes.");

// Up to where the library knows what changed at the API, in rows of `maintenance`:
// `changes.until/<moment>`, `changes.pass/<moment>`, `changes.work/<slug>` and
// `changes.joined/<slug>`. Every work of the library holds what had changed by `until`, except
// those a pass has not reached yet and those that joined: that came into the library, or began to
// be followed, and have not been refreshed since. The moments are the server's. What cannot be
// written is not taken as known.
class ChangeLog {
public:
    explicit ChangeLog(storage::Database& database);

    // This computer's time, which can be wrong or jump, and how long ago it started.
    void setClocks(std::function<QDateTime()> now, std::function<qint64()> uptime);

    // The `since` of the next question; none before the first answer.
    [[nodiscard]] const std::optional<api::Instant>& until() const {
        return until_;
    }
    // When `until` was last confirmed, by this computer's clock.
    [[nodiscard]] const QDateTime& askedAt() const {
        return asked_at_;
    }
    // While every work is being looked at: what each has to hold, `until` or an earlier moment.
    [[nodiscard]] const std::optional<api::Instant>& pass() const {
        return pass_;
    }
    // Whether the row of the work says that it holds what had changed by `moment`.
    [[nodiscard]] bool holds(const QString& slug, const api::Instant& moment) const {
        return works_.value(slug) >= moment.ms;
    }
    // What a request for the work has to bring: not less than it holds, nor less than `until`.
    [[nodiscard]] std::optional<api::Instant> asOf(const QString& slug) const;

    // What is stored of the work holds what had changed by `moment`.
    Stored<void> hold(const QString& slug, const api::Instant& moment);
    // Every work of the answer that gave `until` is written.
    Stored<void> advance(const api::Instant& until, const QDateTime& now);
    // Nobody can tell what changed before `until`: every work is looked at.
    Stored<void> startPass(const api::Instant& until, const QDateTime& now);
    Stored<void> endPass();
    // The server does not take `until`: as before the first answer, but for the works that joined.
    Stored<void> forget();

    // The server has just answered, and says that its clock is at `date`. From then on it is known
    // whatever happens to this computer's. An answer can come late, never early: the furthest one
    // counts.
    Stored<void> heard(const QDateTime& date);

    // Since when a work is followed, as its row keeps it. Zero: since before anything it lacks came
    // out. Below zero, by this computer's clock, for no answer had said the time yet: the first one
    // puts it right, in this run by how long ago it was.
    struct Since {
        qint64 at = 0;
        std::optional<qint64> uptime = {}; // of a moment of this run below zero
    };
    [[nodiscard]] Since now() const;
    // The work has come into the library, or begun to be followed, since `since`: until a refresh
    // begun after this ends, it is one that joined. Only LibraryRepository says it, and nobody
    // else has to: see its moving() and undo().
    Stored<void> join(const QString& slug, Since since);
    Stored<void> endJoin(const QString& slug) {
        return endJoins({slug});
    }
    Stored<void> endJoins(const QStringList& slugs);
    // How many times the work has joined in this run: a refresh begun before the last one is not
    // the one it waits for.
    [[nodiscard]] int joins(const QString& slug) const {
        return joins_.value(slug);
    }
    // Of one that joined, when it did; none of any other.
    [[nodiscard]] Stored<std::optional<qint64>> joined(const QString& slug) const;
    [[nodiscard]] Stored<QSet<QString>> joined() const;
    // Since when what a followed work lacks is news: when it joined; of any other, always, if its
    // list was in. None if it never had it: there is nothing to compare with.
    [[nodiscard]] Stored<std::optional<Since>> since(const QString& slug) const;
    // The same, to compare with when an episode came out: it is news if not earlier. The server
    // says the second and not the instant, so it may be up to one early: an episode of that very
    // second is told, for one that is missed is worse.
    [[nodiscard]] Stored<std::optional<qint64>> newsFrom(const QString& slug) const;

private:
    Stored<void> place(qint64 ahead);
    // The moment of a row, with its uptime if it is of this run.
    [[nodiscard]] Since read(const QString& slug, qint64 at) const;
    // The same moment by the server's clock, `ahead` of the uptime.
    [[nodiscard]] qint64 onServer(const Since& since, qint64 ahead) const;
    Stored<void> write(const api::Instant& until, const std::optional<api::Instant>& pass,
                       const QDateTime& now);

    storage::Database& database_;
    std::optional<api::Instant> until_;
    std::optional<api::Instant> pass_;
    QDateTime asked_at_;
    std::function<QDateTime()> now_;
    std::function<qint64()> uptime_;
    // How far the server's clock is ahead of the uptime, once it answered.
    std::optional<qint64> ahead_;
    QHash<QString, Since> early_; // of the works that joined before that
    QHash<QString, int> joins_;
    QHash<QString, qint64> works_;
};

// How long ago this computer started, in milliseconds, what it slept included. Nobody moves it.
[[nodiscard]] qint64 uptimeMs();

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_CHANGE_LOG_H
