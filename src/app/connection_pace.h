#ifndef ANIMEHUB_APP_CONNECTION_PACE_H
#define ANIMEHUB_APP_CONNECTION_PACE_H

#include <algorithm>
#include <chrono>
#include <optional>

namespace animehub::app {

// When the server is asked whether the computer has a connection: never while bytes arrive, once
// for a silence, and less and less. Whatever stops and comes back, never more than sixty times in
// an hour. The times are those of a clock that only goes forward.
class ConnectionPace {
public:
    using Time = std::chrono::milliseconds;

    struct Times {
        // A silence longer than the cuts a transfer gets over on its own.
        Time quiet = std::chrono::seconds(3);
        // After an answer: a cut before this is the same silence. A little over a minute, for the
        // hour to have room for the first ones of a computer without a connection.
        Time again = std::chrono::seconds(65);
        // Without a connection, for the first minute of it; that minute comes once an hour.
        Time soon = std::chrono::seconds(15);
        Time first = std::chrono::minutes(1);
        Time hour = std::chrono::hours(1);
    };

    explicit ConnectionPace(Times times) : times_(times) {}

    // What is left at `now` of a silence that began at `since` to ask; it lasts `more` when what is
    // missed is only told every so often.
    [[nodiscard]] Time wait(Time now, Time since, Time more) const {
        const bool halting = halting_ && now - *halting_ < times_.hour;
        auto at = since + (halting ? std::max(times_.quiet, times_.soon) : times_.quiet) + more;
        if (next_) {
            at = std::max(at, *next_);
        }
        return std::max(Time::zero(), at - now);
    }
    // An answer may never come, or come after a byte.
    void asked(Time now) {
        next_ = now + times_.again;
    }
    void answered(Time now, bool online) {
        if (online) {
            offline_.reset();
        } else {
            offline_ = offline_.value_or(now);
            if (!cut_ || now - *cut_ >= times_.hour) {
                cut_ = now;
            }
        }
        next_ = now + (!online && now - *cut_ < times_.first ? times_.soon : times_.again);
    }
    // Whether there was none the last time, and nobody is to ask again yet.
    [[nodiscard]] bool offline(Time now) const {
        return offline_ && next_ && now < *next_;
    }
    // Bytes right after there was no connection: it was the server that did not answer, and what
    // downloads comes with silences of its own.
    void arrived(Time now) {
        if (offline_ && now - *offline_ < times_.soon) {
            halting_ = now;
        }
        offline_.reset();
    }

private:
    Times times_;
    std::optional<Time> next_;    // not before
    std::optional<Time> offline_; // the first answer that there is none, since the last byte
    std::optional<Time> cut_;     // the first of them in an hour
    std::optional<Time> halting_; // when it was last seen to be
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_CONNECTION_PACE_H
