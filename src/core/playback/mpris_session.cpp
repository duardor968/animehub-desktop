#include "mpris_session.h"

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>

#include <utility>

namespace animehub::playback {
namespace {

using namespace std::chrono_literals;

const auto kPath = QStringLiteral("/org/mpris/MediaPlayer2");
const auto kRootInterface = QStringLiteral("org.mpris.MediaPlayer2");
const auto kPlayerInterface = QStringLiteral("org.mpris.MediaPlayer2.Player");
constexpr auto kAskInterval = 1s;
constexpr auto kLookInterval = 300ms;
constexpr int kAnswerTimeoutMs = 3000;
constexpr qint64 kPatienceMs = 60'000;
constexpr qint64 kHandOverMs = 10'000;
// A jump asked while the player still opens the file may be lost.
constexpr int kMaxJumps = 5;
constexpr qint64 kJumpMarginMs = 1500;

// The path in `xesam:url`. Some players leave characters of it unencoded ("#"), which an URL
// parser would cut there, and SMPlayer gives the path itself.
QString filePath(const QString& url) {
    constexpr QLatin1StringView scheme("file://");
    if (!url.startsWith(scheme)) {
        return url;
    }
    return QString::fromUtf8(QByteArray::fromPercentEncoding(url.sliced(scheme.size()).toUtf8()));
}

QDBusMessage playerCall(const QString& service, const QString& interface, const QString& method,
                        const QVariantList& arguments = {}) {
    auto message = QDBusMessage::createMethodCall(service, kPath, interface, method);
    message.setArguments(arguments);
    message.setAutoStartService(false);
    return message;
}

} // namespace

MprisSession::MprisSession(library::LibraryRepository& library, const PlayRequest& request,
                           QList<PlaylistItem> items, const QString& name, QObject* parent)
    : PlaybackSession(library, request, std::move(items), parent),
      prefix_(QStringLiteral("org.mpris.MediaPlayer2.") + name),
      bus_(QDBusConnection::sessionBus()), start_ms_(request.startMs) {
    watcher_.setConnection(bus_);
    watcher_.setWatchMode(QDBusServiceWatcher::WatchForUnregistration);
    connect(&watcher_, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
        timer_.stop();
        // One still ending would take the next files with it.
        if (!(closing_ && processAlive())) {
            emit gone();
        }
    });
    connect(&timer_, &QTimer::timeout, this, &MprisSession::ask);
    waiting_.start();
    timer_.start(kLookInterval);
}

void MprisSession::stopFollowing() {
    timer_.stop();
    watcher_.disconnect(this);
}

void MprisSession::closePlayer() {
    closing_ = true;
    if (service_.isEmpty()) {
        return; // it closes once it is found
    }
    auto* quit = new QDBusPendingCallWatcher(
        bus_.asyncCall(playerCall(service_, kRootInterface, QStringLiteral("Quit")),
                       kAnswerTimeoutMs),
        this);
    connect(quit, &QDBusPendingCallWatcher::finished, this, [this, quit] {
        quit->deleteLater();
        if (quit->isError()) {
            // Clapper: it stays open, paused, and plays in that window what it is given next.
            bus_.asyncCall(playerCall(service_, kPlayerInterface, QStringLiteral("Pause")));
            timer_.stop();
            emit gone();
        }
    });
}

void MprisSession::playerExited() {
    exited_at_ms_ = waiting_.elapsed();
    if (closing_ && !service_.isEmpty() && !timer_.isActive()) {
        emit gone(); // it had left the bus
    }
}

void MprisSession::ask() {
    if (pending_ > 0) {
        return;
    }
    if (!service_.isEmpty()) {
        if (following()) {
            askOf(service_);
        }
        return;
    }
    if (exited_at_ms_ && waiting_.elapsed() - *exited_at_ms_ > kHandOverMs) {
        timer_.stop();
        emit gone(); // closed at once
        return;
    }
    if (!bus_.isConnected() || waiting_.hasExpired(kPatienceMs)) {
        timer_.stop();
        emit unreachable();
        return;
    }
    look();
}

void MprisSession::look() {
    ++pending_;
    auto* names = new QDBusPendingCallWatcher(
        bus_.asyncCall(QDBusMessage::createMethodCall(
                           QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/"),
                           QStringLiteral("org.freedesktop.DBus"), QStringLiteral("ListNames")),
                       kAnswerTimeoutMs),
        this);
    connect(names, &QDBusPendingCallWatcher::finished, this, [this, names] {
        names->deleteLater();
        --pending_;
        const QDBusPendingReply<QStringList> reply = *names;
        if (reply.isError()) {
            return;
        }
        for (const auto& service : reply.value()) {
            if (service == prefix_ || service.startsWith(prefix_ + u'.')) {
                askOf(service);
            }
        }
    });
}

void MprisSession::askOf(const QString& service) {
    ++pending_;
    auto* properties = new QDBusPendingCallWatcher(
        bus_.asyncCall(playerCall(service, QStringLiteral("org.freedesktop.DBus.Properties"),
                                  QStringLiteral("GetAll"), {kPlayerInterface}),
                       kAnswerTimeoutMs),
        this);
    connect(properties, &QDBusPendingCallWatcher::finished, this, [this, properties, service] {
        properties->deleteLater();
        --pending_;
        const QDBusPendingReply<QVariantMap> reply = *properties;
        if (!reply.isError() && timer_.isActive()) {
            received(service, reply.value());
        }
    });
}

void MprisSession::received(const QString& service, const QVariantMap& properties) {
    const auto metadata = qdbus_cast<QVariantMap>(properties.value(QStringLiteral("Metadata")));
    const auto file = filePath(metadata.value(QStringLiteral("xesam:url")).toString());
    if (service_.isEmpty() && itemOf(file) >= 0) {
        follow(service);
    }
    const auto status = properties.value(QStringLiteral("PlaybackStatus")).toString();
    // In microseconds, whole or not. Stopped, or still opening, there is nothing to take.
    const auto length =
        static_cast<qint64>(metadata.value(QStringLiteral("mpris:length")).toDouble() / 1000.0);
    if (service != service_ || !following()) {
        return;
    }
    if (status != u"Playing" && status != u"Paused") {
        nothingPlaying();
        return;
    }
    if (file.isEmpty() || length <= 0) {
        return;
    }
    const auto position =
        static_cast<qint64>(properties.value(QStringLiteral("Position")).toDouble() / 1000.0);
    playing(file);
    setPaused(status == u"Paused");
    if (start_ms_ > 0) {
        goToStart(metadata, position);
    }
    setDuration(length);
    setPosition(position);
}

void MprisSession::follow(const QString& service) {
    service_ = service;
    watcher_.addWatchedService(service);
    timer_.start(kAskInterval);
    if (closing_) {
        closePlayer();
    }
}

// The first file, at the minute it was left.
void MprisSession::goToStart(const QVariantMap& metadata, qint64 position_ms) {
    const auto file = filePath(metadata.value(QStringLiteral("xesam:url")).toString());
    if (itemOf(file) != 0 || position_ms + kJumpMarginMs >= start_ms_ || jumps_ >= kMaxJumps) {
        start_ms_ = 0;
        return;
    }
    ++jumps_;
    auto track = metadata.value(QStringLiteral("mpris:trackid"));
    if (track.metaType() != QMetaType::fromType<QDBusObjectPath>()) {
        // Clapper sends it as text; Showtime has none, nor looks at it.
        auto path = track.toString();
        track = QVariant::fromValue(QDBusObjectPath(
            path.startsWith(u'/') ? path
                                  : QStringLiteral("/org/mpris/MediaPlayer2/TrackList/NoTrack")));
    }
    bus_.asyncCall(playerCall(service_, kPlayerInterface, QStringLiteral("SetPosition"),
                              {track, QVariant::fromValue<qlonglong>(start_ms_ * 1000)}));
}

} // namespace animehub::playback
