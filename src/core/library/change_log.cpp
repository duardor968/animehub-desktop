#include "change_log.h"

#include <QTimeZone>

#include <algorithm>
#include <limits>
#include <utility>

namespace animehub::library {
namespace {

using namespace Qt::StringLiterals;

constexpr auto kUntil = "changes.until/"_L1;
constexpr auto kPass = "changes.pass/"_L1;
constexpr auto kWork = "changes.work/"_L1;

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

ChangeLog::ChangeLog(storage::Database& database) : database_(database) {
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
    if (auto cleared = clear(database_, kChangeRows, kAll); !cleared) {
        return cleared;
    }
    until_.reset();
    pass_.reset();
    asked_at_ = {};
    works_.clear();
    return {};
}

} // namespace animehub::library
