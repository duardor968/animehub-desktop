#include "change_log.h"

#include <QTimeZone>

#include <algorithm>
#include <limits>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <ctime>
#endif

namespace animehub::library {
namespace {

using namespace Qt::StringLiterals;

constexpr auto kUntil = "changes.until/"_L1;
constexpr auto kPass = "changes.pass/"_L1;
constexpr auto kWork = "changes.work/"_L1;
constexpr auto kJoined = "changes.joined/"_L1;

// With no clock to go by, how much earlier than it seems a work may have joined: more than one is
// wrong by. What came out in that day is told even if it was before, and nothing is missed.
constexpr qint64 kMargin = 24LL * 3600 * 1000;

std::optional<api::Instant> instantFrom(const QString& text) {
    const auto value = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!value.isValid()) {
        return std::nullopt;
    }
    return api::Instant{.text = text, .ms = value.toMSecsSinceEpoch()};
}

constexpr auto kAll = std::numeric_limits<qint64>::max();

Stored<void> put(storage::Database& database, const QString& name, qint64 at) {
    const auto written = database.run(
        u"INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, ?)"_s, {name, at});
    return written ? Stored<void>{} : std::unexpected(written.error());
}

// The rows whose name starts with `prefix`, those before `below`.
Stored<void> clear(storage::Database& database, QLatin1StringView prefix, qint64 below) {
    const auto cleared =
        database.run(u"DELETE FROM maintenance WHERE substr(name, 1, ?) = ? AND done_at < ?"_s,
                     {prefix.size(), QString(prefix), below});
    return cleared ? Stored<void>{} : std::unexpected(cleared.error());
}

// The one to go on from when there are two: the earlier repeats, never skips.
void keepEarlier(std::optional<api::Instant>& kept, const std::optional<api::Instant>& found) {
    if (found && (!kept || found->ms < kept->ms)) {
        kept = found;
    }
}

} // namespace

qint64 uptimeMs() {
#ifdef Q_OS_WIN
    return static_cast<qint64>(GetTickCount64());
#else
    timespec time{};
    clock_gettime(CLOCK_BOOTTIME, &time);
    return time.tv_sec * 1000LL + time.tv_nsec / 1'000'000;
#endif
}

ChangeLog::ChangeLog(storage::Database& database)
    : database_(database), now_(&QDateTime::currentDateTimeUtc), uptime_(uptimeMs) {
    auto rows =
        database_.run(u"SELECT name, done_at FROM maintenance WHERE substr(name, 1, ?) = ?"_s,
                      {kChangeRows.size(), QString(kChangeRows)});
    if (!rows) {
        qWarning("library: %s", qPrintable(rows.error().message));
        return;
    }
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        const auto at = rows->value(1).toLongLong();
        if (name.startsWith(kUntil)) {
            keepEarlier(until_, instantFrom(name.sliced(kUntil.size())));
            asked_at_ = QDateTime::fromMSecsSinceEpoch(at, QTimeZone::UTC);
        } else if (name.startsWith(kPass)) {
            keepEarlier(pass_, instantFrom(name.sliced(kPass.size())));
        } else if (name.startsWith(kWork)) {
            works_.insert(name.sliced(kWork.size()), at);
        }
    }
}

void ChangeLog::setClocks(std::function<QDateTime()> now, std::function<qint64()> uptime) {
    now_ = std::move(now);
    uptime_ = std::move(uptime);
}

std::optional<api::Instant> ChangeLog::asOf(const QString& slug) const {
    const auto held = works_.value(slug);
    if (held == 0 || (until_ && until_->ms >= held)) {
        return until_;
    }
    return api::Instant{
        .text = QDateTime::fromMSecsSinceEpoch(held, QTimeZone::UTC).toString(Qt::ISODateWithMs),
        .ms = held};
}

Stored<void> ChangeLog::hold(const QString& slug, const api::Instant& moment) {
    if (holds(slug, moment)) {
        return {};
    }
    if (auto written = put(database_, kWork + slug, moment.ms); !written) {
        return written;
    }
    works_.insert(slug, moment.ms);
    return {};
}

Stored<void> ChangeLog::advance(const api::Instant& until, const QDateTime& now) {
    return write(until, pass_, now);
}

Stored<void> ChangeLog::startPass(const api::Instant& until, const QDateTime& now) {
    return write(until, until, now);
}

Stored<void> ChangeLog::endPass() {
    return pass_ && until_ ? write(*until_, std::nullopt, asked_at_) : Stored<void>{};
}

Stored<void> ChangeLog::write(const api::Instant& until, const std::optional<api::Instant>& pass,
                              const QDateTime& now) {
    // A work is asked about again only from `until` on, or while the pass has not reached it.
    const auto floor = pass ? std::min(until.ms, pass->ms) : until.ms;
    const auto written = database_.transaction([&]() -> Stored<void> {
        for (const auto& [prefix, below] :
             {std::pair{kUntil, kAll}, {kPass, kAll}, {kWork, floor}}) {
            if (auto cleared = clear(database_, prefix, below); !cleared) {
                return cleared;
            }
        }
        if (auto kept = put(database_, kUntil + until.text, now.toMSecsSinceEpoch()); !kept) {
            return kept;
        }
        return pass ? put(database_, kPass + pass->text, pass->ms) : Stored<void>{};
    });
    if (!written) {
        return written;
    }
    until_ = until;
    pass_ = pass;
    asked_at_ = now;
    works_.removeIf([floor](const auto& work) { return work.value() < floor; });
    return {};
}

Stored<void> ChangeLog::forget() {
    const auto cleared = database_.transaction([this]() -> Stored<void> {
        for (const auto& prefix : {kUntil, kPass, kWork}) {
            if (auto rows = clear(database_, prefix, kAll); !rows) {
                return rows;
            }
        }
        return {};
    });
    if (!cleared) {
        return cleared;
    }
    until_.reset();
    pass_.reset();
    asked_at_ = {};
    works_.clear();
    return {};
}

qint64 ChangeLog::moment() const {
    return ahead_ ? uptime_() + *ahead_ : -now_().toMSecsSinceEpoch();
}

Stored<void> ChangeLog::heard(const QDateTime& date) {
    const auto ahead = date.toMSecsSinceEpoch() - uptime_();
    if (!ahead_) {
        if (auto placed = place(ahead); !placed) {
            return placed; // the next answer tries again
        }
    }
    ahead_ = std::max(ahead_.value_or(ahead), ahead);
    return {};
}

// Those that joined before the server answered: how long ago tells when. In an earlier run only
// this computer's clock says it; set back since, it says nothing.
Stored<void> ChangeLog::place(qint64 ahead) {
    auto rows = database_.run(u"SELECT name, done_at FROM maintenance WHERE substr(name, 1, ?) = ? "
                              "AND done_at < 0"_s,
                              {kJoined.size(), QString(kJoined)});
    if (!rows) {
        return std::unexpected(rows.error());
    }
    const auto server = uptime_() + ahead;
    QHash<QString, qint64> moments;
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        const auto early = early_.constFind(name.sliced(kJoined.size()));
        const auto ago = early != early_.cend()
                             ? uptime_() - *early
                             : now_().toMSecsSinceEpoch() + rows->value(1).toLongLong();
        moments.insert(name, server - (ago < 0 ? kMargin : ago));
    }
    rows->finish();
    for (const auto& [name, at] : std::as_const(moments).asKeyValueRange()) {
        if (auto placed = put(database_, name, at); !placed) {
            return placed;
        }
    }
    early_.clear();
    return {};
}

Stored<void> ChangeLog::mark(const QString& slug, const QString& insert) {
    const auto marked = database_.run(insert, {kJoined + slug, moment(), slug});
    if (!marked) {
        return std::unexpected(marked.error());
    }
    if (!ahead_ && marked->numRowsAffected() > 0) {
        early_.insert(slug, uptime_());
    }
    return {};
}

Stored<void> ChangeLog::join(const QString& slug) {
    return mark(slug, u"INSERT OR REPLACE INTO maintenance(name, done_at) SELECT ?, ? FROM anime "
                      "WHERE slug = ? AND in_library = 0"_s);
}

Stored<void> ChangeLog::follow(const QString& slug) {
    return mark(slug, u"INSERT OR REPLACE INTO maintenance(name, done_at) SELECT ?, ? FROM anime "
                      "WHERE slug = ? AND in_library = 1 AND watch_later = 1"_s);
}

Stored<void> ChangeLog::rejoin(const QString& slug) {
    // One that left before its first refresh ended goes on with it, and one that never had its
    // episodes has none to compare with: news is what comes out from now on.
    return mark(slug, u"INSERT OR IGNORE INTO maintenance(name, done_at) SELECT ?, CASE WHEN "
                      "episodes_synced_at IS NULL THEN ? ELSE 0 END FROM anime WHERE slug = ? AND "
                      "in_library = 0"_s);
}

Stored<void> ChangeLog::endJoinUndone(const QString& slug) {
    const auto ended = database_.run(u"DELETE FROM maintenance WHERE name = ? AND NOT EXISTS("
                                     "SELECT 1 FROM anime WHERE slug = ? AND in_library = 1 AND "
                                     "(watch_later = 0 OR episodes_synced_at IS NULL))"_s,
                                     {kJoined + slug, slug});
    return ended ? Stored<void>{} : std::unexpected(ended.error());
}

Stored<void> ChangeLog::endJoin(const QString& slug) {
    const auto ended = database_.run(u"DELETE FROM maintenance WHERE name = ?"_s, {kJoined + slug});
    return ended ? Stored<void>{} : std::unexpected(ended.error());
}

Stored<std::optional<qint64>> ChangeLog::joined(const QString& slug) const {
    auto row = database_.run(u"SELECT done_at FROM maintenance WHERE name = ?"_s, {kJoined + slug});
    if (!row) {
        return std::unexpected(row.error());
    }
    if (!row->next()) {
        return std::nullopt;
    }
    const auto at = row->value(0).toLongLong();
    // No answer has said the time: this computer's stands in.
    return at < 0 ? std::max<qint64>(0, -at - kMargin) : at;
}

Stored<QSet<QString>> ChangeLog::joined() const {
    auto rows = database_.run(u"SELECT name FROM maintenance WHERE substr(name, 1, ?) = ?"_s,
                              {kJoined.size(), QString(kJoined)});
    if (!rows) {
        return std::unexpected(rows.error());
    }
    QSet<QString> slugs;
    while (rows->next()) {
        slugs.insert(rows->value(0).toString().sliced(kJoined.size()));
    }
    return slugs;
}

} // namespace animehub::library
