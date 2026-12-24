#ifndef ANIMEHUB_APP_SPEED_HISTORY_H
#define ANIMEHUB_APP_SPEED_HISTORY_H

#include <QList>
#include <QObject>
#include <QtQmlIntegration>

#include <chrono>
#include <optional>
#include <vector>

namespace animehub::app {

// One look at how fast the downloads went, all together and AnimeHub's own, in bytes per second.
struct SpeedReading {
    qint64 at = 0; // ms since the epoch
    qint64 total = 0;
    qint64 native = 0;

    bool operator==(const SpeedReading&) const = default;
};

// The readings of the last minutes, each at its own time: whatever stops them (a suspended
// computer) leaves a hole, and nothing has to be written down while nothing downloads.
class SpeedHistory {
    Q_GADGET
    QML_ANONYMOUS

public:
    static constexpr std::chrono::milliseconds kSpan = std::chrono::minutes(3);
    static constexpr std::chrono::milliseconds kInterval = std::chrono::seconds(2);
    // With this long and nothing read, how fast it went is not known.
    static constexpr std::chrono::milliseconds kHole = std::chrono::seconds(6);

    void record(const SpeedReading& reading);
    [[nodiscard]] const QList<SpeedReading>& readings() const {
        return readings_;
    }

    bool operator==(const SpeedHistory&) const = default;

private:
    QList<SpeedReading> readings_;
};

// A history as a line that goes through every reading and never past them. Times are seconds from
// the last reading, `kLag` behind the present: what is on view is known from both sides, and the
// line only ever grows at its end. The slope at a reading is known with the next one and comes in
// while that stretch goes by, so that nothing already drawn jumps.
class SpeedLine {
public:
    // A reading and a little more: timers may be late by a twentieth.
    static constexpr double kLag =
        std::chrono::duration<double>(SpeedHistory::kInterval).count() * 1.1;

    struct Knot {
        double at = 0;
        double total = 0;
        double native = 0;
        double totalSlope = 0; // per second, once settled
        double nativeSlope = 0;
        // The first and the last one of a stretch, with a hole at that side.
        bool opens = false;
        bool closes = false;
    };
    struct Point {
        double total = 0;
        double native = 0;
        double presence = 1; // less than 1 beside a hole
    };

    SpeedLine() = default;
    // As far as `until`, for a view that starts at `from`.
    SpeedLine(const QList<SpeedReading>& readings, double from, double until);

    // In order; after one that closes comes the first of another stretch.
    [[nodiscard]] const std::vector<Knot>& knots() const {
        return knots_;
    }
    // At `time`, seen when the line has grown up to `end`. Nothing in a hole.
    [[nodiscard]] std::optional<Point> at(double time, double end) const;
    // How much of its slope a knot has.
    [[nodiscard]] static double settled(double knot, double end);

private:
    std::vector<Knot> knots_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_SPEED_HISTORY_H
