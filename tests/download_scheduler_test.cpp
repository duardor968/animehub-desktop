#include "downloads/download_scheduler.h"

#include <QDate>
#include <QDateTime>
#include <QTest>
#include <QTime>
#include <QTimeZone>

using namespace animehub::downloads;

namespace {

QDateTime atOffset(int year, int month, int day, int hour, int minute, int second = 0,
                   int offset_hours = 2) {
    return QDateTime(QDate(year, month, day), QTime(hour, minute, second),
                     QTimeZone::fromSecondsAheadOfUtc(offset_hours * 3600));
}

} // namespace

class DownloadSchedulerTest final : public QObject {
    Q_OBJECT

private slots:
    void alwaysModeIsAlwaysAllowed() {
        DownloadSchedule schedule;
        schedule.mode = ScheduleMode::Always;

        // 2026-05-01 is Friday.
        const auto now = atOffset(2026, 5, 1, 14, 30);
        const auto result = evaluate(schedule, now);
        QVERIFY(result.allowed);
        QVERIFY(!result.oneShotExpired);
        QVERIFY(!result.nextChangeLocal.isValid());
        QVERIFY(!result.nextAllowedLocal.isValid());
    }

    void daytimeWindowBoundariesAndWeekdayMask() {
        DownloadSchedule schedule;
        schedule.mode = ScheduleMode::Window;
        schedule.startMinute = 9 * 60;
        schedule.endMinute = 17 * 60;
        schedule.daysMask = kWeekdaysMask; // Mon..Fri

        // 2026-05-04 is Monday.
        const auto before = evaluate(schedule, atOffset(2026, 5, 4, 8, 59, 59));
        QVERIFY(!before.allowed);
        QCOMPARE(before.nextAllowedLocal, atOffset(2026, 5, 4, 9, 0));
        QCOMPARE(before.nextChangeLocal, atOffset(2026, 5, 4, 9, 0));

        const auto at_start = evaluate(schedule, atOffset(2026, 5, 4, 9, 0, 0));
        QVERIFY(at_start.allowed);
        QCOMPARE(at_start.nextChangeLocal, atOffset(2026, 5, 4, 17, 0));
        QVERIFY(!at_start.nextAllowedLocal.isValid());

        const auto inside = evaluate(schedule, atOffset(2026, 5, 4, 16, 59, 59));
        QVERIFY(inside.allowed);
        QCOMPARE(inside.nextChangeLocal, atOffset(2026, 5, 4, 17, 0));

        const auto at_end = evaluate(schedule, atOffset(2026, 5, 4, 17, 0, 0));
        QVERIFY(!at_end.allowed);
        QCOMPARE(at_end.nextAllowedLocal, atOffset(2026, 5, 5, 9, 0));
        QCOMPARE(at_end.nextChangeLocal, atOffset(2026, 5, 5, 9, 0));

        // Friday 17:00 skips Saturday and Sunday -> Monday 09:00.
        const auto fri_end = evaluate(schedule, atOffset(2026, 5, 1, 17, 0, 0));
        QVERIFY(!fri_end.allowed);
        QCOMPARE(fri_end.nextAllowedLocal, atOffset(2026, 5, 4, 9, 0));

        const auto sat_noon = evaluate(schedule, atOffset(2026, 5, 2, 12, 0, 0));
        QVERIFY(!sat_noon.allowed);
        QCOMPARE(sat_noon.nextAllowedLocal, atOffset(2026, 5, 4, 9, 0));

        // Single day enabled (Wednesday): after end jumps 7 days to next Wednesday.
        schedule.daysMask = dayBit(Qt::Wednesday);
        // 2026-05-06 is Wednesday.
        const auto wed_after = evaluate(schedule, atOffset(2026, 5, 6, 17, 0, 0));
        QVERIFY(!wed_after.allowed);
        QCOMPARE(wed_after.nextAllowedLocal, atOffset(2026, 5, 13, 9, 0));
    }

    void overnightWindowAndWeekdayWraparound() {
        DownloadSchedule schedule;
        schedule.mode = ScheduleMode::Window;
        schedule.startMinute = 23 * 60;
        schedule.endMinute = 7 * 60;
        schedule.daysMask = kWeekdaysMask; // Mon..Fri

        // 2026-05-01 is Friday; 2026-05-02 is Saturday; 2026-05-03 is Sunday; 2026-05-04 is Monday.
        const auto fri_before = evaluate(schedule, atOffset(2026, 5, 1, 22, 59, 59));
        QVERIFY(!fri_before.allowed);
        QCOMPARE(fri_before.nextAllowedLocal, atOffset(2026, 5, 1, 23, 0));

        const auto fri_night = evaluate(schedule, atOffset(2026, 5, 1, 23, 0, 0));
        QVERIFY(fri_night.allowed);
        QCOMPARE(fri_night.nextChangeLocal, atOffset(2026, 5, 2, 7, 0));

        // Saturday 00:00 and 06:59:59 are allowed because Friday's overnight window owns them.
        const auto sat_midnight = evaluate(schedule, atOffset(2026, 5, 2, 0, 0, 0));
        QVERIFY(sat_midnight.allowed);
        QCOMPARE(sat_midnight.nextChangeLocal, atOffset(2026, 5, 2, 7, 0));

        const auto sat_early = evaluate(schedule, atOffset(2026, 5, 2, 6, 59, 59));
        QVERIFY(sat_early.allowed);
        QCOMPARE(sat_early.nextChangeLocal, atOffset(2026, 5, 2, 7, 0));

        // Saturday 07:00 closes the window; next start is Monday 23:00.
        const auto sat_close = evaluate(schedule, atOffset(2026, 5, 2, 7, 0, 0));
        QVERIFY(!sat_close.allowed);
        QCOMPARE(sat_close.nextAllowedLocal, atOffset(2026, 5, 4, 23, 0));

        // Saturday 23:30 and Sunday 02:00 are blocked (Saturday is not enabled).
        QVERIFY(!evaluate(schedule, atOffset(2026, 5, 2, 23, 30, 0)).allowed);
        const auto sun_early = evaluate(schedule, atOffset(2026, 5, 3, 2, 0, 0));
        QVERIFY(!sun_early.allowed);
        QCOMPARE(sun_early.nextAllowedLocal, atOffset(2026, 5, 4, 23, 0));

        // Monday 02:00 is blocked because Sunday was not enabled; next allowed is Monday 23:00.
        const auto mon_early = evaluate(schedule, atOffset(2026, 5, 4, 2, 0, 0));
        QVERIFY(!mon_early.allowed);
        QCOMPARE(mon_early.nextAllowedLocal, atOffset(2026, 5, 4, 23, 0));

        // Sunday -> Monday wraparound when only Sunday is enabled.
        schedule.daysMask = dayBit(Qt::Sunday);
        const auto sun_night = evaluate(schedule, atOffset(2026, 5, 3, 23, 0, 0));
        QVERIFY(sun_night.allowed);
        QCOMPARE(sun_night.nextChangeLocal, atOffset(2026, 5, 4, 7, 0));

        const auto mon_from_sun = evaluate(schedule, atOffset(2026, 5, 4, 6, 59, 0));
        QVERIFY(mon_from_sun.allowed);
        QCOMPARE(mon_from_sun.nextChangeLocal, atOffset(2026, 5, 4, 7, 0));

        const auto mon_after_sun = evaluate(schedule, atOffset(2026, 5, 4, 7, 0, 0));
        QVERIFY(!mon_after_sun.allowed);
        QCOMPARE(mon_after_sun.nextAllowedLocal, atOffset(2026, 5, 10, 23, 0));

        // Every day 23:00-07:00.
        schedule.daysMask = kAllDaysMask;
        const auto everyday_day = evaluate(schedule, atOffset(2026, 5, 5, 7, 0, 0));
        QVERIFY(!everyday_day.allowed);
        QCOMPARE(everyday_day.nextAllowedLocal, atOffset(2026, 5, 5, 23, 0));
    }

    void equalStartAndEndAndEmptyMask() {
        DownloadSchedule schedule;
        schedule.mode = ScheduleMode::Window;
        schedule.startMinute = 10 * 60;
        schedule.endMinute = 10 * 60;
        schedule.daysMask = kAllDaysMask;

        const auto all_days = evaluate(schedule, atOffset(2026, 5, 1, 15, 0));
        QVERIFY(all_days.allowed);
        QVERIFY(!all_days.nextChangeLocal.isValid());

        schedule.daysMask = kWeekdaysMask;
        const auto fri = evaluate(schedule, atOffset(2026, 5, 1, 15, 0));
        QVERIFY(fri.allowed);
        QCOMPARE(fri.nextChangeLocal, atOffset(2026, 5, 2, 0, 0));

        const auto sat = evaluate(schedule, atOffset(2026, 5, 2, 15, 0));
        QVERIFY(!sat.allowed);
        QCOMPARE(sat.nextAllowedLocal, atOffset(2026, 5, 4, 0, 0));
        QCOMPARE(sat.nextChangeLocal, atOffset(2026, 5, 4, 0, 0));

        schedule.daysMask = 0;
        const auto none = evaluate(schedule, atOffset(2026, 5, 1, 15, 0));
        QVERIFY(!none.allowed);
        QVERIFY(!none.nextChangeLocal.isValid());
        QVERIFY(!none.nextAllowedLocal.isValid());

        // Out-of-range minutes are safely clamped into [0, 1439].
        schedule.daysMask = kAllDaysMask;
        schedule.startMinute = -50;
        schedule.endMinute = 9999;
        const auto clamped = evaluate(schedule, atOffset(2026, 5, 1, 12, 0));
        QVERIFY(clamped.allowed);
        QCOMPARE(clamped.nextChangeLocal, atOffset(2026, 5, 1, 23, 59));
    }

    void oneShotStartAtLifecycleAndTimezone() {
        DownloadSchedule schedule;
        schedule.mode = ScheduleMode::StartAt;
        // 21:00 UTC == 23:00 in UTC+02:00.
        schedule.startAtUtc = QDateTime(QDate(2026, 5, 1), QTime(21, 0, 0), QTimeZone::UTC);

        const auto before_now = atOffset(2026, 5, 1, 22, 59, 59, 2);
        const auto before = evaluate(schedule, before_now);
        QVERIFY(!before.allowed);
        QVERIFY(!before.oneShotExpired);
        QCOMPARE(before.nextAllowedLocal, atOffset(2026, 5, 1, 23, 0, 0, 2));
        QCOMPARE(before.nextChangeLocal, atOffset(2026, 5, 1, 23, 0, 0, 2));
        QCOMPARE(before.nextAllowedLocal.offsetFromUtc(), 2 * 3600);

        const auto exact_now = atOffset(2026, 5, 1, 23, 0, 0, 2);
        const auto exact = evaluate(schedule, exact_now);
        QVERIFY(exact.allowed);
        QVERIFY(exact.oneShotExpired);
        QVERIFY(!exact.nextAllowedLocal.isValid());
        QVERIFY(!exact.nextChangeLocal.isValid());

        // Sleep/wake hours past target: still allowed and marked expired.
        const auto woke_now = atOffset(2026, 5, 2, 8, 30, 0, 2);
        const auto woke = evaluate(schedule, woke_now);
        QVERIFY(woke.allowed);
        QVERIFY(woke.oneShotExpired);

        // Invalid StartAt timestamp fails open so the queue never deadlocks.
        schedule.startAtUtc = {};
        const auto invalid = evaluate(schedule, before_now);
        QVERIFY(invalid.allowed);
        QVERIFY(invalid.oneShotExpired);
    }

    // An hour that is chosen: today while it is to come, tomorrow from its own minute on.
    void theNextTimeAnHourComes() {
        const auto now = atOffset(2026, 5, 1, 18, 35, 20, 2);
        QCOMPARE(nextAt(18 * 60 + 36, now), atOffset(2026, 5, 1, 18, 36, 0, 2));
        QCOMPARE(nextAt(18 * 60 + 35, now), atOffset(2026, 5, 2, 18, 35, 0, 2));
        QCOMPARE(nextAt(2 * 60, now), atOffset(2026, 5, 2, 2, 0, 0, 2));
        QCOMPARE(nextAt(18 * 60 + 35, atOffset(2026, 5, 1, 18, 35, 0, 2)),
                 atOffset(2026, 5, 2, 18, 35, 0, 2));
    }

    void theNextTimeAnHourComesAsTheClocksChange() {
        const QTimeZone madrid(QByteArrayLiteral("Europe/Madrid"));
        QVERIFY(madrid.isValid());
        const auto utc = [&madrid](int month, int day, int hour, int minute) {
            return QDateTime(QDate(2026, month, day), QTime(hour, minute), QTimeZone::UTC)
                .toTimeZone(madrid);
        };
        // 25 October: from 02:59 the clock goes back to 02:00.
        QCOMPARE(nextAt(150, utc(10, 25, 0, 10)), utc(10, 25, 0, 30));
        QCOMPARE(nextAt(150, utc(10, 25, 0, 30)), utc(10, 25, 1, 30)); // it comes again
        QCOMPARE(nextAt(150, utc(10, 25, 1, 30)), utc(10, 26, 1, 30));
        // 29 March: from 01:59 it goes on to 03:00.
        QCOMPARE(nextAt(150, utc(3, 29, 0, 10)), utc(3, 29, 1, 30));
        QCOMPARE(nextAt(150, utc(3, 28, 12, 0)), utc(3, 29, 1, 30));
    }

    void sleepWakeJumpsAcrossBoundaries() {
        DownloadSchedule schedule;
        schedule.mode = ScheduleMode::Window;
        schedule.startMinute = 23 * 60;
        schedule.endMinute = 7 * 60;
        schedule.daysMask = kWeekdaysMask;

        // Before sleep: Friday 23:15 (inside window).
        const auto before_sleep = evaluate(schedule, atOffset(2026, 5, 1, 23, 15));
        QVERIFY(before_sleep.allowed);
        QCOMPARE(before_sleep.nextChangeLocal, atOffset(2026, 5, 2, 7, 0));

        // Wake up Saturday 10:00 (missed 07:00 close while sleeping).
        const auto after_wake_blocked = evaluate(schedule, atOffset(2026, 5, 2, 10, 0));
        QVERIFY(!after_wake_blocked.allowed);
        QCOMPARE(after_wake_blocked.nextAllowedLocal, atOffset(2026, 5, 4, 23, 0));

        // Wake up Tuesday 01:30 (Monday's overnight window is active).
        const auto after_wake_allowed = evaluate(schedule, atOffset(2026, 5, 5, 1, 30));
        QVERIFY(after_wake_allowed.allowed);
        QCOMPARE(after_wake_allowed.nextChangeLocal, atOffset(2026, 5, 5, 7, 0));
    }
};

QTEST_GUILESS_MAIN(DownloadSchedulerTest)
#include "download_scheduler_test.moc"
