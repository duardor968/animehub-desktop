#include "notifier.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QHash>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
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

QDBusMessage closing(uint id) {
    auto close = method(QStringLiteral("CloseNotification"));
    close << id;
    return close;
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
        // The desktop's server may start after AnimeHub, or again: the new one knows nothing of
        // what the one before showed, and gives its numbers to others.
        auto* watcher =
            new QDBusServiceWatcher(kService, bus, QDBusServiceWatcher::WatchForOwnerChange, this);
        connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
                [this](const QString& /*name*/, const QString& /*before*/, const QString& now) {
                    ++server_;
                    shown_.clear();
                    capabilities_.reset();
                    asking_ = false;
                    if (!now.isEmpty()) {
                        ask();
                    }
                });
        ask();
    }

    // Nobody answers the clicks on what stays once AnimeHub closes, or notices are turned off.
    ~DesktopNotifier() override {
        auto bus = QDBusConnection::sessionBus();
        for (auto it = shown_.cbegin(); it != shown_.cend(); ++it) {
            bus.asyncCall(closing(it.key()));
        }
        if (!shown_.isEmpty()) {
            // The bus answers after it took those, which AnimeHub may not live to see otherwise.
            const auto bus_name = QStringLiteral("org.freedesktop.DBus");
            bus.call(QDBusMessage::createMethodCall(bus_name,
                                                    QStringLiteral("/org/freedesktop/DBus"),
                                                    bus_name, QStringLiteral("GetId")),
                     QDBus::Block, 500);
        }
    }

    bool show(const Notice& notice) override {
        if (capabilities_) {
            send(notice);
        } else {
            hold(notice);
            ask();
        }
        return true;
    }

    void withdraw(const QString& tag) override {
        held_.removeIf([&tag](const Notice& notice) { return notice.tag == tag; });
        if (const auto id = idOf(tag); id != 0) {
            QDBusConnection::sessionBus().asyncCall(closing(id));
        }
    }

private slots:
    void handleAction(uint id, const QString& key) {
        const auto shown = shown_.constFind(id);
        if (shown == shown_.cend()) {
            return; // another program's
        }
        if (key == u"default") {
            emit activated(QString(shown->target));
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

    // Until there is a server that can show it.
    void hold(const Notice& notice) {
        held_.removeIf([&notice](const Notice& other) { return other.tag == notice.tag; });
        held_.append(notice);
    }

    // Asks what the server can do, which also starts one the desktop starts on demand. Without
    // an answer nothing is known: it is asked again with the next notice, or when one starts.
    void ask() {
        if (std::exchange(asking_, true)) {
            return;
        }
        auto* asked = new QDBusPendingCallWatcher(
            QDBusConnection::sessionBus().asyncCall(method(QStringLiteral("GetCapabilities"))),
            this);
        connect(asked, &QDBusPendingCallWatcher::finished, this,
                [this, server = server_](QDBusPendingCallWatcher* watcher) {
                    watcher->deleteLater();
                    if (server != server_) {
                        return; // the new one was asked too
                    }
                    asking_ = false;
                    const QDBusPendingReply<QStringList> reply = *watcher;
                    if (!reply.isValid()) {
                        return;
                    }
                    capabilities_ = reply.value();
                    for (const auto& notice : std::exchange(held_, {})) {
                        send(notice);
                    }
                });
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
                [this, notice, server = server_](QDBusPendingCallWatcher* watcher) {
                    watcher->deleteLater();
                    const QDBusPendingReply<uint> reply = *watcher;
                    if (server != server_) {
                        // The server went without showing it: the next one does, unless there
                        // is something newer to say.
                        if (!reply.isValid() && idOf(notice.tag) == 0 &&
                            !std::ranges::contains(held_, notice.tag, &Notice::tag)) {
                            show(notice);
                        }
                        return;
                    }
                    if (reply.isValid()) {
                        shown_.insert(reply.value(), notice);
                    } else {
                        qWarning("notification: %s", qPrintable(reply.error().message()));
                    }
                });
    }

    QString icon_;
    std::optional<QStringList> capabilities_; // unknown until the server answers
    bool asking_ = false;
    quint64 server_ = 0;        // how many servers came or went
    QList<Notice> held_;        // asked for before one answered
    QHash<uint, Notice> shown_; // what the server still keeps
};

} // namespace

std::unique_ptr<Notifier> systemNotifier(const NotifierSetup& setup) {
    if (!QDBusConnection::sessionBus().isConnected()) {
        return nullptr;
    }
    return std::make_unique<DesktopNotifier>(setup.icon);
}

void forgetSystemNotifier(const NotifierSetup& /*setup*/) {
    // Nothing is written: the notifier took its notices with it.
}

} // namespace animehub::platform

#include "notifier_linux.moc"
