#include "speed_history.h"

#include <algorithm>
#include <cmath>

namespace animehub::app {
namespace {

// What a stretch takes to appear after a hole and to go out before one, in seconds.
constexpr double kHoleEdge = 1.5;

[[nodiscard]] double smooth(double share) {
    const double t = std::clamp(share, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

// The slope between two stretches that keeps a cubic within its readings (Fritsch and Butland).
[[nodiscard]] double slopeBetween(double before, double rise, double after, double next_rise) {
    const double left = rise / before;
    const double right = next_rise / after;
    if (left * right <= 0) {
        return 0;
    }
    const double a = 2 * after + before;
    const double b = after + 2 * before;
    return (a + b) / (a / left + b / right);
}

[[nodiscard]] double cubic(double from, double from_slope, double to, double to_slope,
                           double share) {
    const double c = 3 * (to - from) - 2 * from_slope - to_slope;
    const double d = 2 * (from - to) + from_slope + to_slope;
    return from + share * (from_slope + share * (c + share * d));
}

} // namespace

void SpeedHistory::record(const SpeedReading& reading) {
    // A clock set back starts over from there.
    while (!readings_.isEmpty() && readings_.last().at >= reading.at) {
        readings_.removeLast();
    }
    readings_.append(reading);
    // One older than the span stays, for the line to come from.
    const qint64 oldest = reading.at - kSpan.count() - 2 * kInterval.count();
    qsizetype gone = 0;
    while (gone + 1 < readings_.size() && readings_.at(gone + 1).at <= oldest) {
        ++gone;
    }
    readings_.remove(0, gone);
}

SpeedLine::SpeedLine(const QList<SpeedReading>& readings, double from, double until) {
    if (readings.isEmpty()) {
        return;
    }
    constexpr double kHole = std::chrono::duration<double>(SpeedHistory::kHole).count();
    knots_.reserve(static_cast<std::size_t>(readings.size()) + 1);
    const qint64 origin = readings.last().at;
    for (const auto& reading : readings) {
        const auto total = static_cast<double>(std::max<qint64>(0, reading.total));
        Knot knot{.at = static_cast<double>(reading.at - origin) / 1000.0,
                  .total = total,
                  .native = std::clamp(static_cast<double>(reading.native), 0.0, total)};
        if (knots_.empty()) {
            knot.opens = true;
        } else if (auto& last = knots_.back(); last.total > 0 && knot.at - last.at > kHole) {
            last.closes = true;
            knot.opens = true;
        } else if (last.total == 0) {
            // Nothing downloaded since, however long ago: no longer than the view needs.
            last.at = std::max(last.at, std::min(from, knot.at) - 1);
        }
        knots_.push_back(knot);
    }
    // Until the next reading it goes on as it was, unless that one takes too long.
    auto held = knots_.back();
    held.opens = false;
    held.closes = held.total > 0;
    held.at = held.total > 0 ? kHole : std::max(until, kHole);
    knots_.push_back(held);

    for (std::size_t i = 1; i + 1 < knots_.size(); ++i) {
        const auto& before = knots_[i - 1];
        const auto& after = knots_[i + 1];
        auto& knot = knots_[i];
        if (knot.opens || knot.closes) {
            continue;
        }
        const double left = knot.at - before.at;
        const double right = after.at - knot.at;
        knot.totalSlope =
            slopeBetween(left, knot.total - before.total, right, after.total - knot.total);
        knot.nativeSlope =
            slopeBetween(left, knot.native - before.native, right, after.native - knot.native);
    }
}

double SpeedLine::settled(double knot, double end) {
    return smooth((end - knot) / std::chrono::duration<double>(SpeedHistory::kInterval).count());
}

std::optional<SpeedLine::Point> SpeedLine::at(double time, double end) const {
    const auto next = std::ranges::upper_bound(knots_, time, {}, &Knot::at);
    if (next == knots_.begin() || next == knots_.end()) {
        return std::nullopt;
    }
    const auto& a = *std::prev(next);
    const auto& b = *next;
    if (a.closes) {
        return std::nullopt;
    }
    const double length = b.at - a.at;
    const double share = (time - a.at) / length;
    const double from = settled(a.at, end) * length;
    const double to = settled(b.at, end) * length;
    Point point;
    point.total =
        std::max(0.0, cubic(a.total, a.totalSlope * from, b.total, b.totalSlope * to, share));
    point.native =
        std::clamp(cubic(a.native, a.nativeSlope * from, b.native, b.nativeSlope * to, share), 0.0,
                   point.total);
    if (a.opens) {
        point.presence *= smooth((time - a.at) / kHoleEdge);
    }
    if (b.closes) {
        point.presence *= smooth((b.at - time) / kHoleEdge);
    }
    return point;
}

} // namespace animehub::app
