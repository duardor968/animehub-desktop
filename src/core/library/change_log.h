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
// those a pass has not reached yet and those that joined and have not been refreshed since. The
// moments are the server's. What cannot be written is not taken as known.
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

    // The work is about to come into the library, where no answer looked at it: until a refresh
    // begun with it there ends, it is one that joined. Nothing for one already there, nor harm for
    // one that then does not come. The episodes out by now are not news.
    Stored<void> join(const QString& slug);
    // As above, for one kept for later that is about to be followed.
    Stored<void> follow(const QString& slug);
    // As above, for one that comes back as if it had never left: all it does not have is news.
    Stored<void> rejoin(const QString& slug);
    // One that did not come after all, or that waits for later again with its list.
    Stored<void> endJoinUndone(const QString& slug);
    Stored<void> endJoin(const QString& slug);
    // Of one that joined, when it did: an episode it does not have is news if it came out later.
    // Zero, before any. The server says the second and not the instant, so it may be up to one
    // early: an episode of that very second is told, for one that is missed is worse.
    [[nodiscard]] Stored<std::optional<qint64>> joined(const QString& slug) const;
    // Also some that left before their refresh ended.
    [[nodiscard]] Stored<QSet<QString>> joined() const;

private:
    // The server's time now; before its first answer, this computer's, below zero: it is put right
    // with that answer, or at the next start.
    [[nodiscard]] qint64 moment() const;
    Stored<void> place(qint64 ahead);
    Stored<void> mark(const QString& slug, const QString& insert);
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
    QHash<QString, qint64> early_; // the uptime at which works joined before that
    QHash<QString, qint64> works_;
};

// How long ago this computer started, in milliseconds, what it slept included. Nobody moves it.
[[nodiscard]] qint64 uptimeMs();

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_CHANGE_LOG_H
