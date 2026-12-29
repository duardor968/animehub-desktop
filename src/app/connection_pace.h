#ifndef ANIMEHUB_APP_CONNECTION_PACE_H
#define ANIMEHUB_APP_CONNECTION_PACE_H

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <deque>
#include <optional>
#include <utility>

namespace animehub::app {

// When the server is asked whether the computer has a connection, and what its answer means.
//
// It asks at three seconds without a byte, and once more when bytes come back after a "no": a "no"
// then is the server's own, and until it says "yes" it takes fifteen seconds without a byte to ask
// it. Without a connection it asks again every fifteen seconds for a minute, and then, as after a
// "yes" or a question a byte came before, not before sixty-five. From the twentieth question of an
// hour on none comes before ninety: never more than sixty in any hour (twenty, and forty times
// ninety seconds).
//
// The times are those of a clock that only goes forward.
class ConnectionPace {
public:
    using Time = std::chrono::milliseconds;

    struct Times {
        // A silence longer than the cuts a transfer gets over on its own.
        Time quiet = std::chrono::seconds(3);
        Time again = std::chrono::seconds(65);
        Time soon = std::chrono::seconds(15);
        Time first = std::chrono::minutes(1);
        Time apart = std::chrono::seconds(90);
        std::size_t freely = 20;
    };

    explicit ConnectionPace(Times times) : times_(times) {}

    // What is left at `now` to ask, with the last byte at `since`; a silence lasts `more` when what
    // is missed is only told every so often.
    [[nodiscard]] Time wait(Time now, Time since, Time more) const {
        auto at =
            since + (server_down_ ? std::max(times_.quiet, times_.soon) : times_.quiet) + more;
        if (next_) {
            at = std::max(at, *next_);
        }
        if (isBack(now, since)) {
            at = now;
        }
        if (asked_.size() >= times_.freely &&
            now - asked_[asked_.size() - times_.freely] < std::chrono::hours(1)) {
            at = std::max(at, asked_.back() + times_.apart);
        }
        return std::max(Time::zero(), at - now);
    }
    void asked(Time now, Time since) {
        checking_ = isBack(now, since);
        if (checking_) {
            back_ = false;
        } else {
            next_ = now + times_.again; // the answer may never come, or come after a byte
        }
        asked_.push_back(now);
        if (asked_.size() > times_.freely) {
            asked_.pop_front();
        }
    }
    // Whether the last question is about the server and not about a silence: bytes do not make it
    // old.
    [[nodiscard]] bool checking() const {
        return checking_;
    }
    // Whether there is no connection.
    bool answered(Time now, bool online) {
        if (std::exchange(checking_, false)) {
            server_down_ = !online;
            if (online) {
                next_.reset(); // the next silence is another one
            }
            return false;
        }
        if (online) {
            server_down_ = false;
            arrived();
        } else {
            offline_ = offline_.value_or(now);
        }
        next_ = now + (offline_ && now - *offline_ < times_.first ? times_.soon : times_.again);
        return !online;
    }
    // Whether there was none the last time, and nobody is to ask again yet.
    [[nodiscard]] bool offline(Time now) const {
        return offline_ && next_ && now < *next_;
    }
    // The connection is back, as a byte or a "yes" says.
    void arrived() {
        back_ = back_ || offline_;
        offline_.reset();
    }

private:
    // Whether bytes come again after a "no" and nobody has asked since.
    [[nodiscard]] bool isBack(Time now, Time since) const {
        return back_ && now - since < times_.quiet;
    }

    Times times_;
    std::deque<Time> asked_;      // the last ones, no more than those that are free
    std::optional<Time> next_;    // not before, for a silence
    std::optional<Time> offline_; // the first "no" since the last byte
    bool back_ = false;
    bool checking_ = false;
    bool server_down_ = false; // it says "no" while bytes come
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_CONNECTION_PACE_H
