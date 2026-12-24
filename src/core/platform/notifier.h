#ifndef ANIMEHUB_CORE_PLATFORM_NOTIFIER_H
#define ANIMEHUB_CORE_PLATFORM_NOTIFIER_H

#include <QList>
#include <QObject>
#include <QString>

#include <memory>

namespace animehub::platform {

struct NoticeAction {
    QString label;
    QString target;
};

// What the system shows for AnimeHub outside its window.
struct Notice {
    QString tag; // a later notice with the same tag takes its place
    QString title;
    QString text;
    QString image; // a file on disk; empty for none
    // What clicking it opens. The system gives it back as it is, perhaps days later and to
    // another run of AnimeHub.
    QString target;
    QList<NoticeAction> actions; // buttons, at most two
};

// Shows notices and reports what the person clicks in them.
class Notifier : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    // False when the system could not take it; one the person silenced in the system, or that
    // waits for the system to be ready, counts as taken.
    virtual bool show(const Notice& notice) = 0;
    // Takes the notice with this tag off the screen and out of the system's list.
    virtual void withdraw(const QString& tag) = 0;

signals:
    void activated(const QString& target);
};

struct NotifierSetup {
    QString icon;          // AnimeHub's icon, a PNG on disk
    bool isolated = false; // a test profile: it never takes AnimeHub's name in the system
    bool portable = false; // a portable copy has a name of its own there, never the installed one's
};

// Windows' toasts or the desktop's org.freedesktop.Notifications; nothing when this copy of
// AnimeHub cannot use them.
[[nodiscard]] std::unique_ptr<Notifier> systemNotifier(const NotifierSetup& setup);
// Undoes what systemNotifier() left in the system for this copy of AnimeHub, once the person turns
// notices off.
void forgetSystemNotifier(const NotifierSetup& setup);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_NOTIFIER_H
