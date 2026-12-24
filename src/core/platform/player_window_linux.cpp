#include "player_window.h"

#include <QSocketNotifier>

#include <sys/syscall.h>
#include <unistd.h>

namespace animehub::platform {

// PotPlayer is a Windows program: there is no window to follow.
std::optional<PlayerWindowSample> samplePotPlayer(qint64) {
    return std::nullopt;
}

void seekPotPlayer(qint64, qint64) {}

bool closePotPlayer(qint64, std::chrono::milliseconds) {
    return true;
}

namespace {

// Owns the descriptor of the process, readable once it ends.
class ExitWatch final : public QObject {
public:
    ExitWatch(int process, std::function<void()> exited)
        : process_(process), notifier_(process, QSocketNotifier::Read) {
        connect(&notifier_, &QSocketNotifier::activated, this, [this, exited = std::move(exited)] {
            notifier_.setEnabled(false);
            exited();
        });
    }
    ~ExitWatch() override {
        notifier_.setEnabled(false);
        close(process_);
    }

private:
    int process_;
    QSocketNotifier notifier_;
};

} // namespace

std::unique_ptr<QObject> watchExit(qint64 pid, std::function<void()> exited) {
    // Any process of the user's, a child or not (a started player is not one).
    const auto process = static_cast<int>(syscall(SYS_pidfd_open, static_cast<pid_t>(pid), 0));
    if (process < 0) {
        return nullptr;
    }
    return std::make_unique<ExitWatch>(process, std::move(exited));
}

} // namespace animehub::platform
