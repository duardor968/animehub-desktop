#ifndef ANIMEHUB_APP_TRAY_NOTIFIER_H
#define ANIMEHUB_APP_TRAY_NOTIFIER_H

#include "platform/notifier.h"

#include <QIcon>
#include <QList>
#include <QSystemTrayIcon>
#include <QTimer>

namespace animehub::app {

// Notices as balloons of the tray icon, where the system's own cannot be used. They have no
// buttons and no poster, and only the last one shown can be clicked.
class TrayNotifier final : public platform::Notifier {
public:
    TrayNotifier(QSystemTrayIcon& tray, QIcon icon);

    bool show(const platform::Notice& notice) override;
    void withdraw(const QString& tag) override;
    // Forgets the ones that wait for their turn.
    void clear() {
        waiting_.clear();
    }

private:
    void next();

    QSystemTrayIcon& tray_;
    QIcon icon_;
    QTimer timer_; // a balloon takes the place of the one before: each gets its time
    QList<platform::Notice> waiting_;
    QString target_; // of the balloon on screen
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_TRAY_NOTIFIER_H
