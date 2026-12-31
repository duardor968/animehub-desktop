#ifndef ANIMEHUB_TESTS_SUPPORT_PATIENT_H
#define ANIMEHUB_TESTS_SUPPORT_PATIENT_H

#include "library/disk_requests.h"
#include "library/whereabouts.h"
#include "util/in_pool.h"

#include <QSemaphore>

#include <functional>
#include <utility>

namespace animehub::testing {

// The window waits for a disk that is awake however long a loaded computer takes to ask it: what
// needs it is always done in the same turn.
inline library::DiskRequests::Patience untilAnswered() {
    return [](QSemaphore& answered, std::chrono::nanoseconds) {
        return answered.tryAcquire(1, 30'000);
    };
}

// The one disk of a library, which may sleep: what it is asked for waits until wake().
class SleepingDisk {
public:
    ~SleepingDisk() {
        wake();
        util::pool().waitForDone();
    }
    void sleep() {
        if (!std::exchange(asleep_, true)) {
            gate_.acquire();
        }
    }
    void wake() {
        if (std::exchange(asleep_, false)) {
            gate_.release();
        }
    }
    [[nodiscard]] library::Whereabouts whereabouts() {
        return {.ask = [this](library::DiskRequests::Request request) {
            return requests_.ask(std::move(request));
        }};
    }

private:
    QSemaphore gate_{1};
    bool asleep_ = false; // on the window's thread
    library::DiskRequests requests_{
        [this](const auto&) {
            return [this] {
                gate_.acquire();
                gate_.release();
                return [](const std::function<void()>& act) {
                    if (act) {
                        act();
                    }
                    return true;
                };
            };
        },
        [](const auto&) { return false; },
        [this](QSemaphore& answered, auto) { return !asleep_ && answered.tryAcquire(1, 30'000); }};
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_SUPPORT_PATIENT_H
