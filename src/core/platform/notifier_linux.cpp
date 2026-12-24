#include "notifier.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QHash>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>

#include <optional>
#include <utility>

namespace animehub::platform {
namespace {

const auto kService = QStringLiteral("org.freedesktop.Notifications");
const auto kPath = QStringLiteral("/org/freedesktop/Notifications");
const auto kInterface = QStringLiteral("org.freedesktop.Notifications");

QDBusMessage method(const QString& name) {
    return QDBusMessage::createMethodCall(kService, kPath, kInterface, name);
}

// Linux desktops show notifications with or without a tray icon (GNOME has none), each with
// what its server says it can do.
class DesktopNotifier final : public Notifier {
    Q_OBJECT

public:
    explicit DesktopNotifier(QString icon) : icon_(std::move(icon)) {
        auto bus = QDBusConnection::sessionBus();
        bus.connect(kService, kPath, kInterface, QStringLiteral("ActionInvoked"), this,
                    SLOT(handleAction(uint, QString)));
        bus.connect(kService, kPath, kInterface, QStringLiteral("NotificationClosed"), this,
                    SLOT(handleClosed(uint)));
        bus.connect(kService, kPath, kInterface, QStringLiteral("ActivationToken"), this,
                    SLOT(handleToken(uint, QString)));
        auto* asked = new QDBusPendingCallWatcher(
            bus.asyncCall(method(QStringLiteral("GetCapabilities"))), this);
        connect(asked, &QDBusPendingCallWatcher::finished, this,
                [this](QDBusPendingCallWatcher* watcher) {
                    const QDBusPendingReply<QStringList> reply = *watcher;
                    capabilities_ = reply.isValid() ? reply.value() : QStringList();
                    watcher->deleteLater();
                    for (const auto& notice : std::exchange(early_, {})) {
                        send(notice);
                    }
                });
    }

    bool show(const Notice& notice) override {
        if (capabilities_) {
            send(notice);
        } else {
            early_.append(notice);
        }
        return true;
    }

    void withdraw(const QString& tag) override {
        early_.removeIf([&tag](const Notice& notice) { return notice.tag == tag; });
        if (const auto id = idOf(tag); id != 0) {
            auto close = method(QStringLiteral("CloseNotification"));
            close << id;
            QDBusConnection::sessionBus().asyncCall(close);
        }
    }

private slots:
    void handleAction(uint id, const QString& key) {
        const auto shown = shown_.constFind(id);
        if (shown == shown_.cend()) {
            return; // another program's
        }
        if (key == u"default") {
            emit activated(shown->target);
            return;
        }
        bool number = false;
        if (const auto index = key.toInt(&number);
            number && index >= 0 && index < shown->actions.size()) {
            emit activated(QString(shown->actions.at(index).target));
        }
    }

    void handleClosed(uint id) {
        shown_.remove(id);
    }

    // Comes right before the action: Wayland raises a window only for whoever holds it, and Qt
    // takes it from here.
    void handleToken(uint id, const QString& token) {
        if (shown_.contains(id)) {
            qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
        }
    }

private:
    [[nodiscard]] bool can(QStringView capability) const {
        return capabilities_ && capabilities_->contains(capability);
    }

    [[nodiscard]] uint idOf(const QString& tag) const {
        for (auto it = shown_.cbegin(); it != shown_.cend(); ++it) {
            if (it->tag == tag) {
                return it.key();
            }
        }
        return 0;
    }

    void send(const Notice& notice) {
        QStringList actions;
        if (can(u"actions")) {
            // The "default" action is a click on the notification itself.
            actions = {QStringLiteral("default"), QStringLiteral("Abrir")};
            for (qsizetype i = 0; i < notice.actions.size(); ++i) {
                actions << QString::number(i) << notice.actions.at(i).label;
            }
        }
        QVariantMap hints{{QStringLiteral("desktop-entry"), QStringLiteral(ANIMEHUB_APP_ID)}};
        // The icon goes as a file too: an AppImage installs none the server could look up.
        const auto& image = notice.image.isEmpty() ? icon_ : notice.image;
        if (!image.isEmpty() &&
            (can(u"icon-static") || can(u"icon-multi") || can(u"body-images"))) {
            hints.insert(QStringLiteral("image-path"),
                         QUrl::fromLocalFile(image).toString(QUrl::FullyEncoded));
        }
        auto notify = method(QStringLiteral("Notify"));
        // A server that reads markup in the body would take an anime's "&" or "<" for it.
        notify << QStringLiteral("AnimeHub") << idOf(notice.tag) << QString() << notice.title
               << (can(u"body-markup") ? notice.text.toHtmlEscaped() : notice.text) << actions
               << hints << -1;
        auto* sent =
            new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(notify), this);
        connect(sent, &QDBusPendingCallWatcher::finished, this,
                [this, notice](QDBusPendingCallWatcher* watcher) {
                    const QDBusPendingReply<uint> reply = *watcher;
                    if (reply.isValid()) {
                        shown_.insert(reply.value(), notice);
                    } else {
                        qWarning("notification: %s", qPrintable(reply.error().message()));
                    }
                    watcher->deleteLater();
                });
    }

    QString icon_;
    std::optional<QStringList> capabilities_; // unknown until the server answers
    QList<Notice> early_;                     // asked for before that
    QHash<uint, Notice> shown_;               // what the server still keeps
};

} // namespace

std::unique_ptr<Notifier> systemNotifier(const NotifierSetup& setup) {
    if (!QDBusConnection::sessionBus().isConnected()) {
        return nullptr;
    }
    return std::make_unique<DesktopNotifier>(setup.icon);
}

} // namespace animehub::platform

#include "notifier_linux.moc"
