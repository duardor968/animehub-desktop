#include "mpv_session.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>

#include <utility>

namespace animehub::playback {
namespace {

constexpr int kConnectAttempts = 75; // 15 s for mpv to open its pipe
constexpr int kConnectIntervalMs = 200;
constexpr int kDurationId = 2;
constexpr int kPauseId = 4;
constexpr int kIdleId = 5;

} // namespace

MpvSession::MpvSession(library::LibraryRepository& library, const PlayRequest& request,
                       QList<PlaylistItem> items, QString server, QList<QJsonObject> appends,
                       bool celluloid, QObject* parent)
    : PlaybackSession(library, request, std::move(items), parent), server_(std::move(server)),
      appends_(std::move(appends)), celluloid_(celluloid) {
    connect(&socket_, &QLocalSocket::readyRead, this, &MpvSession::read);
    connect(&socket_, &QLocalSocket::connected, this, [this] {
        connected_ = true;
        if (closing_) {
            closePlayer();
            return;
        }
        // The file first: a position is only ever taken for the file it belongs to.
        send(QJsonArray{QStringLiteral("observe_property"), 3, QStringLiteral("path")});
        send(QJsonArray{QStringLiteral("observe_property"), kPauseId, QStringLiteral("pause")});
        send(QJsonArray{QStringLiteral("observe_property"), 1, QStringLiteral("time-pos")});
        send(QJsonArray{QStringLiteral("observe_property"), kDurationId,
                        QStringLiteral("duration")});
        // One that stays open at the end of its list (Celluloid, or by its user's settings).
        send(
            QJsonArray{QStringLiteral("observe_property"), kIdleId, QStringLiteral("idle-active")});
        for (const auto& append : std::exchange(appends_, {})) {
            send(append);
        }
    });
    connect(&socket_, &QLocalSocket::disconnected, this, [this] {
        read();
        // A Celluloid still ending would take the next files with it.
        if (!(celluloid_ && closing_ && processAlive())) {
            emit gone();
        }
    });
    connect(&socket_, &QLocalSocket::errorOccurred, this, [this] {
        if (connected_) {
            return;
        }
        if (++attempts_ >= kConnectAttempts) {
            emit unreachable(); // it never opened its pipe: it plays, unfollowed
            return;
        }
        QTimer::singleShot(kConnectIntervalMs, this, [this] {
            if (!connected_ && attempts_ < kConnectAttempts) {
                socket_.connectToServer(server_);
            }
        });
    });
}

MpvSession::~MpvSession() {
    MpvSession::stopFollowing();
}

void MpvSession::connectToPlayer() {
    socket_.connectToServer(server_);
}

void MpvSession::playerExited() {
    if (connected_) {
        if (socket_.state() == QLocalSocket::UnconnectedState) {
            emit gone();
        }
        return; // the socket tells it, after what mpv said last
    }
    attempts_ = kConnectAttempts;
    if (celluloid_) {
        emit unreachable();
    } else {
        emit gone();
    }
}

// mpv opens each file at its minute; Celluloid takes one for all of them.
void MpvSession::seek(qint64 ms) {
    send(QJsonArray{QStringLiteral("set_property"), QStringLiteral("time-pos"),
                    static_cast<double>(ms) / 1000.0});
}

void MpvSession::stopFollowing() {
    attempts_ = kConnectAttempts;
    socket_.disconnect(this); // before the socket's destructor reports a disconnection
    socket_.abort();
}

void MpvSession::closePlayer() {
    closing_ = true;
    if (connected_) {
        send(QJsonArray{QStringLiteral("quit")});
        socket_.flush();
    }
}

void MpvSession::send(const QJsonValue& command) {
    socket_.write(QJsonDocument(QJsonObject{{QStringLiteral("command"), command}})
                      .toJson(QJsonDocument::Compact) +
                  '\n');
}

void MpvSession::read() {
    buffer_ += socket_.readAll();
    qsizetype newline = 0;
    while ((newline = buffer_.indexOf('\n')) >= 0) {
        const auto line = buffer_.left(newline);
        buffer_.remove(0, newline + 1);
        handleMessage(line);
    }
}

void MpvSession::handleMessage(const QByteArray& line) {
    if (!following()) {
        return;
    }
    const auto message = QJsonDocument::fromJson(line).object();
    const auto event = message.value(u"event").toString();
    if (event == u"property-change") {
        const auto name = message.value(u"name").toString();
        const auto value = message.value(u"data");
        if (name == u"path" && value.isString()) {
            if (playing(value.toString())) {
                // Asked again: two episodes of the same length can go by without mpv telling it
                // anew.
                send(QJsonArray{QStringLiteral("unobserve_property"), kDurationId});
                send(QJsonArray{QStringLiteral("observe_property"), kDurationId,
                                QStringLiteral("duration")});
            }
        } else if (name == u"pause" && value.isBool()) {
            setPaused(value.toBool());
        } else if (name == u"idle-active" && value.toBool()) {
            nothingPlaying(true);
        } else if (!value.isDouble()) {
            return; // between two files, or not known yet
        } else if (name == u"time-pos") {
            if (celluloid_ && !std::exchange(start_taken_back_, true)) {
                send(QJsonArray{QStringLiteral("set_property"), QStringLiteral("start"),
                                QStringLiteral("none")});
            }
            setPosition(static_cast<qint64>(value.toDouble() * 1000.0));
        } else if (name == u"duration") {
            setDuration(static_cast<qint64>(value.toDouble() * 1000.0));
        }
    } else if (event == u"end-file" && message.value(u"reason").toString() == u"eof") {
        reachedEnd();
    } else if (const auto error = message.value(u"error").toString();
               !error.isEmpty() && error != u"success") {
        qWarning("playback: mpv refused a command: %s", qUtf8Printable(error));
    }
}

} // namespace animehub::playback
