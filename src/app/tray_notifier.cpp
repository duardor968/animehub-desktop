#include "tray_notifier.h"

#include <chrono>
#include <utility>

namespace animehub::app {

TrayNotifier::TrayNotifier(QSystemTrayIcon& tray, QIcon icon)
    : tray_(tray), icon_(std::move(icon)) {
    timer_.setSingleShot(true);
    timer_.setInterval(std::chrono::milliseconds(2500));
    connect(&timer_, &QTimer::timeout, this, &TrayNotifier::next);
    connect(&tray_, &QSystemTrayIcon::messageClicked, this, [this] { emit activated(target_); });
}

bool TrayNotifier::show(const platform::Notice& notice) {
    waiting_.append(notice);
    if (!timer_.isActive()) {
        next();
    }
    return true;
}

void TrayNotifier::withdraw(const QString& tag) {
    waiting_.removeIf([&tag](const platform::Notice& notice) { return notice.tag == tag; });
}

void TrayNotifier::next() {
    if (waiting_.isEmpty()) {
        return;
    }
    const auto notice = waiting_.takeFirst();
    target_ = notice.target;
    tray_.showMessage(notice.title, notice.text, icon_, 8000);
    timer_.start();
}

} // namespace animehub::app
