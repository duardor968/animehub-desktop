#ifndef ANIMEHUB_TESTS_SUPPORT_PATIENT_H
#define ANIMEHUB_TESTS_SUPPORT_PATIENT_H

#include "library/disk_requests.h"

namespace animehub::testing {

// The window waits for a disk that is awake however long a loaded computer takes to ask it: what
// needs it is always done in the same turn.
inline library::DiskRequests::Patience untilAnswered() {
    return [](QSemaphore& answered, std::chrono::nanoseconds) {
        return answered.tryAcquire(1, 30'000);
    };
}

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_SUPPORT_PATIENT_H
