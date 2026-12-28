#ifndef ANIMEHUB_CORE_DOWNLOADS_SCHEDULER_H
#define ANIMEHUB_CORE_DOWNLOADS_SCHEDULER_H

#include <QDateTime>
#include <QtGlobal>

namespace animehub::downloads {

enum class ScheduleMode {
    Always,
    Window,
    StartAt,
};

inline constexpr quint8 kAllDaysMask = 0x7F;
inline constexpr quint8 kWeekdaysMask = 0x1F; // Monday..Friday
inline constexpr quint8 kWeekendMask = 0x60;  // Saturday..Sunday

[[nodiscard]] constexpr quint8 dayBit(Qt::DayOfWeek day) {
    const int index = static_cast<int>(day) - 1;
    return index >= 0 && index < 7 ? static_cast<quint8>(1u << index) : quint8{0};
}

// Pure, timezone-aware download schedule configuration.
// Window minutes are local wall-clock minutes in [0, 1439].
// daysMask uses bit 0 = Monday .. bit 6 = Sunday (Qt::DayOfWeek - 1).
struct DownloadSchedule {
    ScheduleMode mode = ScheduleMode::Always;
    int startMinute = 23 * 60;
    int endMinute = 7 * 60;
    quint8 daysMask = kAllDaysMask;
    QDateTime startAtUtc;

    bool operator==(const DownloadSchedule&) const = default;
};

struct ScheduleEvaluation {
    bool allowed = true;
    bool oneShotExpired = false;
    QDateTime nextChangeLocal;
    QDateTime nextAllowedLocal;

    bool operator==(const ScheduleEvaluation&) const = default;
};

// The next moment after `now` at which the clock of its time zone says that minute of the day. The
// hour that autumn repeats comes twice; the one that spring skips is the one after it.
[[nodiscard]] QDateTime nextAt(int minute, const QDateTime& now);

[[nodiscard]] ScheduleEvaluation evaluate(const DownloadSchedule& schedule,
                                          const QDateTime& now_local);

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_SCHEDULER_H
