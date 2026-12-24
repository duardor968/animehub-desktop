#include "platform/notifier.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QFile>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>
#include <QVariantMap>

using namespace animehub;
using platform::Notice;

namespace {

const auto kService = QStringLiteral("org.freedesktop.Notifications");
const auto kPath = QStringLiteral("/org/freedesktop/Notifications");

} // namespace

// The desktop's side: what AnimeHub asks it to show, and the clicks it reports.
class Server final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")

public:
    struct Shown {
        uint replaces = 0;
        QString title;
        QString text;
        QStringList actions;
        QVariantMap hints;
    };
    QStringList capabilities;
    QList<Shown> shown;
    QList<uint> closed;

public slots:
    QStringList GetCapabilities() {
        return capabilities;
    }
    uint Notify(const QString& /*app*/, uint replaces, const QString& /*icon*/,
                const QString& title, const QString& text, const QStringList& actions,
                const QVariantMap& hints, int /*timeout*/) {
        shown.append({replaces, title, text, actions, hints});
        return replaces != 0 ? replaces : static_cast<uint>(100 + shown.size());
    }
    void CloseNotification(uint id) {
        closed.append(id);
        emit NotificationClosed(id, 3);
    }

signals:
    void ActionInvoked(uint id, const QString& key);
    void ActivationToken(uint id, const QString& token);
    void NotificationClosed(uint id, uint reason);
};

class NotifierLinuxTest final : public QObject {
    Q_OBJECT

private:
    const Notice notice_{
        .tag = QStringLiteral("anime/re-zero"),
        .title = QStringLiteral("Re:Zero"),
        .text = QStringLiteral("Rem & Ram <3"),
        .image = QStringLiteral("/tmp/portada ñ.png"),
        .target = QStringLiteral("open=anime&anime=re-zero"),
        .actions = {{QStringLiteral("Ver ep. 12"), QStringLiteral("play")},
                    {QStringLiteral("Abrir la carpeta"), QStringLiteral("reveal")}}};
    std::unique_ptr<QDBusConnection> bus_;
    std::unique_ptr<Server> server_;

    [[nodiscard]] std::unique_ptr<platform::Notifier> notifier(const QStringList& capabilities) {
        server_->capabilities = capabilities;
        return platform::systemNotifier({.icon = QStringLiteral("/tmp/icon.png")});
    }

    // Everything sent up to now has gone through the bus and back.
    void roundTrip() {
        for (int i = 0; i < 2; ++i) {
            auto ping = QDBusMessage::createMethodCall(
                QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                QStringLiteral("org.freedesktop.DBus"), QStringLiteral("GetId"));
            QDBusPendingCallWatcher back(QDBusConnection::sessionBus().asyncCall(ping));
            QSignalSpy finished(&back, &QDBusPendingCallWatcher::finished);
            QTRY_COMPARE(finished.size(), 1);
            QDBusPendingCallWatcher there(bus_->asyncCall(ping));
            QSignalSpy finished_there(&there, &QDBusPendingCallWatcher::finished);
            QTRY_COMPARE(finished_there.size(), 1);
        }
    }

private slots:
    void initTestCase() {
        bus_ = std::make_unique<QDBusConnection>(
            QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("desktop")));
        if (!bus_->isConnected()) {
            QSKIP("no session bus");
        }
        QVERIFY(bus_->registerService(kService));
    }

    void init() {
        server_ = std::make_unique<Server>();
        QVERIFY(bus_->registerObject(kPath, server_.get(),
                                     QDBusConnection::ExportAllSlots |
                                         QDBusConnection::ExportAllSignals));
    }

    void cleanup() {
        bus_->unregisterObject(kPath);
    }

    void aServerThatCanShowsItWhole() {
        const auto notifier =
            this->notifier({QStringLiteral("actions"), QStringLiteral("body"),
                            QStringLiteral("body-markup"), QStringLiteral("icon-static")});
        QVERIFY(notifier->show(notice_)); // before the server said what it can do
        QTRY_COMPARE(server_->shown.size(), 1);
        const auto& shown = server_->shown.first();
        QCOMPARE(shown.title, QStringLiteral("Re:Zero"));
        QCOMPARE(shown.text, QStringLiteral("Rem &amp; Ram &lt;3"));
        QCOMPARE(shown.actions,
                 (QStringList{QStringLiteral("default"), QStringLiteral("Abrir"),
                              QStringLiteral("0"), QStringLiteral("Ver ep. 12"),
                              QStringLiteral("1"), QStringLiteral("Abrir la carpeta")}));
        QCOMPARE(QUrl(shown.hints.value(QStringLiteral("image-path")).toString()).toLocalFile(),
                 notice_.image);
        QCOMPARE(shown.hints.value(QStringLiteral("desktop-entry")).toString(),
                 QStringLiteral(ANIMEHUB_APP_ID));
    }

    void aServerThatCannotGetsPlainTextAlone() {
        const auto notifier = this->notifier({QStringLiteral("body")});
        QVERIFY(notifier->show(notice_));
        QTRY_COMPARE(server_->shown.size(), 1);
        const auto& shown = server_->shown.first();
        QCOMPARE(shown.text, notice_.text);
        QVERIFY(shown.actions.isEmpty());
        QVERIFY(!shown.hints.contains(QStringLiteral("image-path")));
    }

    void aNoticeWithoutPosterShowsAnimeHubsIcon() {
        const auto notifier = this->notifier({QStringLiteral("icon-static")});
        QVERIFY(notifier->show({.title = QStringLiteral("AnimeHub sigue en la bandeja")}));
        QTRY_COMPARE(server_->shown.size(), 1);
        QCOMPARE(server_->shown.first().hints.value(QStringLiteral("image-path")).toString(),
                 QStringLiteral("file:///tmp/icon.png"));
    }

    void eachNoticeOpensItsOwnWithSeveralOnScreen() {
        const auto notifier = this->notifier({QStringLiteral("actions")});
        QSignalSpy opened(notifier.get(), &platform::Notifier::activated);
        auto other = notice_;
        other.tag = QStringLiteral("anime/dandadan");
        other.target = QStringLiteral("open=anime&anime=dandadan");
        QVERIFY(notifier->show(notice_)); // 101
        QVERIFY(notifier->show(other));   // 102
        QTRY_COMPARE(server_->shown.size(), 2);
        // The answers with their numbers are on their way before any click can be.
        emit server_->ActionInvoked(7, QStringLiteral("default")); // another program's
        emit server_->ActivationToken(101, QStringLiteral("token-101"));
        emit server_->ActionInvoked(101, QStringLiteral("default"));
        emit server_->ActionInvoked(102, QStringLiteral("default"));
        emit server_->ActionInvoked(101, QStringLiteral("1"));
        emit server_->ActionInvoked(101, QStringLiteral("9"));
        emit server_->ActionInvoked(101, QStringLiteral("0"));
        QTRY_COMPARE(opened.size(), 4);
        QCOMPARE(opened.at(0).first().toString(), notice_.target);
        QCOMPARE(opened.at(1).first().toString(), other.target);
        QCOMPARE(opened.at(2).first().toString(), QStringLiteral("reveal"));
        QCOMPARE(opened.at(3).first().toString(), QStringLiteral("play"));
        QCOMPARE(qgetenv("XDG_ACTIVATION_TOKEN"), QByteArray("token-101"));
        qunsetenv("XDG_ACTIVATION_TOKEN");
    }

    // The desktop starts after AnimeHub, as when both start with the session.
    void aServerThatStartsLaterShowsWhatWaitedForIt() {
        QVERIFY(bus_->unregisterService(kService));
        const auto notifier = this->notifier({QStringLiteral("actions")});
        QSignalSpy opened(notifier.get(), &platform::Notifier::activated);
        QVERIFY(notifier->show(notice_));
        // The refusals of a bus without a server arrive before what is asked after them.
        QTRY_VERIFY(!bus_->interface()->isServiceRegistered(kService));
        roundTrip();
        auto later = notice_;
        later.title = QStringLiteral("Re:Zero, later");
        QVERIFY(notifier->show(later));
        roundTrip();
        QCOMPARE(server_->shown.size(), 0);

        QVERIFY(bus_->registerService(kService));
        QTRY_COMPARE(server_->shown.size(), 1);
        QCOMPARE(server_->shown.first().title, later.title);
        QCOMPARE(server_->shown.first().actions.size(), 6);
        roundTrip();
        emit server_->ActionInvoked(101, QStringLiteral("1"));
        QTRY_COMPARE(opened.size(), 1);
        QCOMPARE(opened.first().first().toString(), QStringLiteral("reveal"));
    }

    // The numbers of the server before are other programs' in the new one, and it may do less.
    void aServerThatStartsAgainKnowsNothingOfTheOneBefore() {
        const auto notifier = this->notifier({QStringLiteral("actions")});
        QSignalSpy opened(notifier.get(), &platform::Notifier::activated);
        QVERIFY(notifier->show(notice_)); // 101
        QTRY_COMPARE(server_->shown.size(), 1);
        emit server_->ActionInvoked(101, QStringLiteral("default"));
        QTRY_COMPARE(opened.size(), 1); // so its number is known

        QVERIFY(bus_->unregisterService(kService));
        server_->capabilities = {QStringLiteral("body")};
        QVERIFY(bus_->registerService(kService));
        roundTrip();
        emit server_->ActionInvoked(101, QStringLiteral("default")); // another program's now
        notifier->withdraw(notice_.tag);
        roundTrip();
        QCOMPARE(opened.size(), 1);
        QVERIFY(server_->closed.isEmpty());
        QVERIFY(notifier->show(notice_));
        QTRY_COMPARE(server_->shown.size(), 2);
        QCOMPARE(server_->shown.at(1).replaces, 0U);
        QVERIFY(server_->shown.at(1).actions.isEmpty());
    }

    void noNoticeStaysOnceNobodyAnswersIt() {
        auto notifier = this->notifier({QStringLiteral("actions")});
        QSignalSpy opened(notifier.get(), &platform::Notifier::activated);
        QVERIFY(notifier->show(notice_));
        QTRY_COMPARE(server_->shown.size(), 1);
        emit server_->ActionInvoked(101, QStringLiteral("default"));
        QTRY_COMPARE(opened.size(), 1);
        notifier.reset(); // AnimeHub closes, or its notices are turned off
        QTRY_COMPARE(server_->closed, QList<uint>{101});
    }

    void theSameTagTakesItsPlaceAndCanBeWithdrawn() {
        const auto notifier = this->notifier({QStringLiteral("actions")});
        QSignalSpy opened(notifier.get(), &platform::Notifier::activated);
        QVERIFY(notifier->show(notice_));
        QTRY_COMPARE(server_->shown.size(), 1);
        emit server_->ActionInvoked(101, QStringLiteral("default"));
        QTRY_COMPARE(opened.size(), 1); // so its number is known
        auto later = notice_;
        later.target = QStringLiteral("later");
        QVERIFY(notifier->show(later));
        QTRY_COMPARE(server_->shown.size(), 2);
        QCOMPARE(server_->shown.at(1).replaces, 101U);
        emit server_->ActionInvoked(101, QStringLiteral("default"));
        QTRY_COMPARE(opened.size(), 2);
        QCOMPARE(opened.at(1).first().toString(), QStringLiteral("later"));

        notifier->withdraw(QStringLiteral("anime/unknown"));
        notifier->withdraw(notice_.tag);
        QTRY_COMPARE(server_->closed, QList<uint>{101});
    }
};

QTEST_GUILESS_MAIN(NotifierLinuxTest)
#include "notifier_linux_test.moc"
