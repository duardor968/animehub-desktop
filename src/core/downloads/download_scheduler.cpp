#include "download_scheduler.h"

#include <QDate>
#include <QTime>
#include <QTimeZone>

#include <algorithm>

namespace animehub::downloads {
namespace {

constexpr int kMinutesPerDay = 24 * 60;

[[nodiscard]] int clampMinute(int minute) {
    return std::clamp(minute, 0, kMinutesPerDay - 1);
}

[[nodiscard]] QTime timeFromMinute(int minute) {
    return QTime(minute / 60, minute % 60, 0, 0);
}

[[nodiscard]] bool dayEnabled(const QDate& date, quint8 mask) {
    const int dow = date.dayOfWeek();
    if (dow < 1 || dow > 7) {
        return false;
    }
    return (mask & static_cast<quint8>(1u << (dow - 1))) != 0;
}

[[nodiscard]] QDateTime atReferenceZone(
    const QDate& date, const QTime& time, const QDateTime& reference,
    QDateTime::TransitionResolution resolution = QDateTime::TransitionResolution::LegacyBehavior) {
    switch (reference.timeSpec()) {
    case Qt::LocalTime:
        return QDateTime(date, time, QTimeZone::LocalTime, resolution);
    case Qt::UTC:
        return QDateTime(date, time, QTimeZone::UTC);
    case Qt::OffsetFromUTC:
        return QDateTime(date, time, QTimeZone::fromSecondsAheadOfUtc(reference.offsetFromUtc()));
    case Qt::TimeZone:
        return QDateTime(date, time, reference.timeZone(), resolution);
    }
    return QDateTime(date, time, QTimeZone::LocalTime, resolution);
}

[[nodiscard]] QDateTime toReferenceZone(const QDateTime& instant, const QDateTime& reference) {
    switch (reference.timeSpec()) {
    case Qt::LocalTime:
        return instant.toLocalTime();
    case Qt::UTC:
        return instant.toUTC();
    case Qt::OffsetFromUTC:
        return instant.toOffsetFromUtc(reference.offsetFromUtc());
    case Qt::TimeZone:
        return instant.toTimeZone(reference.timeZone());
    }
    return instant.toLocalTime();
}

} // namespace

QDateTime nextAt(int minute, const QDateTime& now) {
    using Resolution = QDateTime::TransitionResolution;
    const auto time = timeFromMinute(clampMinute(minute));
    for (const auto resolution : {Resolution::RelativeToBefore, Resolution::PreferAfter}) {
        if (const auto today = atReferenceZone(now.date(), time, now, resolution); today > now)
            return today;
    }
    return atReferenceZone(now.date().addDays(1), time, now, Resolution::RelativeToBefore);
}

ScheduleEvaluation evaluate(const DownloadSchedule& schedule, const QDateTime& now_local) {
    const QDateTime now = now_local.isValid() ? now_local : QDateTime::currentDateTime();

    switch (schedule.mode) {
    case ScheduleMode::Always:
        return ScheduleEvaluation{.allowed = true};

    case ScheduleMode::StartAt: {
        if (!schedule.startAtUtc.isValid() || now.toUTC() >= schedule.startAtUtc.toUTC()) {
            return ScheduleEvaluation{.allowed = true, .oneShotExpired = true};
        }
        const QDateTime target = toReferenceZone(schedule.startAtUtc, now);
        return ScheduleEvaluation{
            .allowed = false,
            .oneShotExpired = false,
            .nextChangeLocal = target,
            .nextAllowedLocal = target,
        };
    }

    case ScheduleMode::Window: {
        const quint8 mask = static_cast<quint8>(schedule.daysMask & kAllDaysMask);
        if (mask == 0) {
            return ScheduleEvaluation{.allowed = false};
        }
        const int start = clampMinute(schedule.startMinute);
        const int end = clampMinute(schedule.endMinute);
        const QDate today = now.date();
        const int now_minute = now.time().hour() * 60 + now.time().minute();

        // Equal start and end means all 24 hours on enabled days.
        if (start == end) {
            if (mask == kAllDaysMask) {
                return ScheduleEvaluation{.allowed = true};
            }
            if (dayEnabled(today, mask)) {
                for (int offset = 1; offset <= 7; ++offset) {
                    const QDate day = today.addDays(offset);
                    if (!dayEnabled(day, mask)) {
                        return ScheduleEvaluation{
                            .allowed = true,
                            .nextChangeLocal = atReferenceZone(day, QTime(0, 0), now),
                        };
                    }
                }
                return ScheduleEvaluation{.allowed = true};
            }
            for (int offset = 1; offset <= 7; ++offset) {
                const QDate day = today.addDays(offset);
                if (dayEnabled(day, mask)) {
                    const QDateTime next = atReferenceZone(day, QTime(0, 0), now);
                    return ScheduleEvaluation{
                        .allowed = false,
                        .nextChangeLocal = next,
                        .nextAllowedLocal = next,
                    };
                }
            }
            return ScheduleEvaluation{.allowed = false};
        }

        // Daytime window: [start, end) on each enabled day.
        if (start < end) {
            const bool allowed = dayEnabled(today, mask) && now_minute >= start && now_minute < end;
            if (allowed) {
                return ScheduleEvaluation{
                    .allowed = true,
                    .nextChangeLocal = atReferenceZone(today, timeFromMinute(end), now),
                };
            }
            if (dayEnabled(today, mask) && now_minute < start) {
                const QDateTime next = atReferenceZone(today, timeFromMinute(start), now);
                return ScheduleEvaluation{
                    .allowed = false,
                    .nextChangeLocal = next,
                    .nextAllowedLocal = next,
                };
            }
            for (int offset = 1; offset <= 7; ++offset) {
                const QDate day = today.addDays(offset);
                if (dayEnabled(day, mask)) {
                    const QDateTime next = atReferenceZone(day, timeFromMinute(start), now);
                    return ScheduleEvaluation{
                        .allowed = false,
                        .nextChangeLocal = next,
                        .nextAllowedLocal = next,
                    };
                }
            }
            return ScheduleEvaluation{.allowed = false};
        }

        // Overnight window (start > end): each enabled day D owns [D start, (D + 1) end).
        if (dayEnabled(today, mask) && now_minute >= start) {
            return ScheduleEvaluation{
                .allowed = true,
                .nextChangeLocal = atReferenceZone(today.addDays(1), timeFromMinute(end), now),
            };
        }
        if (dayEnabled(today.addDays(-1), mask) && now_minute < end) {
            return ScheduleEvaluation{
                .allowed = true,
                .nextChangeLocal = atReferenceZone(today, timeFromMinute(end), now),
            };
        }
        // Currently blocked: if today is enabled, we must be before today's start.
        if (dayEnabled(today, mask)) {
            const QDateTime next = atReferenceZone(today, timeFromMinute(start), now);
            return ScheduleEvaluation{
                .allowed = false,
                .nextChangeLocal = next,
                .nextAllowedLocal = next,
            };
        }
        for (int offset = 1; offset <= 7; ++offset) {
            const QDate day = today.addDays(offset);
            if (dayEnabled(day, mask)) {
                const QDateTime next = atReferenceZone(day, timeFromMinute(start), now);
                return ScheduleEvaluation{
                    .allowed = false,
                    .nextChangeLocal = next,
                    .nextAllowedLocal = next,
                };
            }
        }
        return ScheduleEvaluation{.allowed = false};
    }
    }

    return ScheduleEvaluation{.allowed = true};
}

} // namespace animehub::downloads
