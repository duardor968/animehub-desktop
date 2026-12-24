#ifndef ANIMEHUB_CORE_LIBRARY_CHANGE_LOG_H
#define ANIMEHUB_CORE_LIBRARY_CHANGE_LOG_H

#include "api/api_types.h"
#include "storage/database.h"

#include <QDateTime>
#include <QHash>
#include <QString>

#include <optional>

namespace animehub::library {

using storage::Stored;

// How the names of its rows start. They change by themselves every half hour.
inline constexpr QLatin1StringView kChangeRows("changes.");

// Up to where the library knows what changed at the API, in rows of `maintenance`:
// `changes.until/<moment>`, `changes.pass/<moment>` and `changes.work/<slug>`. Every work of the
// library holds what had changed by `until`, except those a pass has not reached yet. The moments
// are the server's; only `askedAt` is this computer's. What cannot be written is not taken as
// known.
class ChangeLog {
public:
    explicit ChangeLog(storage::Database& database);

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
    // The server does not take `until`: as before the first answer.
    Stored<void> forget();

private:
    Stored<void> write(const api::Instant& until, const std::optional<api::Instant>& pass,
                       const QDateTime& now);

    storage::Database& database_;
    std::optional<api::Instant> until_;
    std::optional<api::Instant> pass_;
    QDateTime asked_at_;
    QHash<QString, qint64> works_;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_CHANGE_LOG_H
