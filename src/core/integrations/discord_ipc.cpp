#include "discord_ipc.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QtEndian>

namespace animehub::integrations {
namespace {

constexpr int kServerNumbers = 10; // discord-ipc-0 to discord-ipc-9
constexpr qsizetype kHeaderBytes = 8;
// Discord's answers are a few KB; a peer that announces more is not Discord.
constexpr quint32 kMaxPayloadBytes = 1024 * 1024;
constexpr int kInvalidClientId = 4000;

QByteArray compact(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

} // namespace

QStringList DiscordIpc::platformServers() {
    QStringList servers;
#ifdef Q_OS_WIN
    for (int number = 0; number < kServerNumbers; ++number) {
        servers.append(QStringLiteral("discord-ipc-%1").arg(number));
    }
#else
    // Discord's own order of folders; sandboxed clients keep theirs below the runtime one.
    QStringList folders;
    for (const auto* variable : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"}) {
        if (const auto folder = qEnvironmentVariable(variable); !folder.isEmpty()) {
            folders.append(folder);
        }
    }
    folders.append(QStringLiteral("/tmp"));
    folders.removeDuplicates();
    QStringList places;
    for (const auto& folder : std::as_const(folders)) {
        places.append(folder);
        const QDir root(folder);
        for (const auto& [below, inside] :
             {std::pair{QStringLiteral("app"), QString()},
              std::pair{QStringLiteral(".flatpak"), QStringLiteral("/xdg-run")}}) {
            const QDir sandboxes(root.filePath(below));
            for (const auto& app : sandboxes.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                places.append(sandboxes.filePath(app) + inside);
            }
        }
        for (const auto& snap :
             root.entryList({QStringLiteral("snap.discord*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
            places.append(root.filePath(snap));
        }
    }
    for (int number = 0; number < kServerNumbers; ++number) {
        for (const auto& place : std::as_const(places)) {
            const auto path = QDir(place).filePath(QStringLiteral("discord-ipc-%1").arg(number));
            if (QFileInfo::exists(path)) {
                servers.append(path);
            }
        }
    }
#endif
    return servers;
}

QByteArray DiscordIpc::encode(Opcode opcode, const QByteArray& payload) {
    QByteArray frame(kHeaderBytes, Qt::Uninitialized);
    qToLittleEndian(static_cast<quint32>(opcode), frame.data());
    qToLittleEndian(static_cast<quint32>(payload.size()), frame.data() + 4);
    return frame + payload;
}

DiscordIpc::DiscordIpc(std::chrono::milliseconds answer_time, QObject* parent) : QObject(parent) {
    answer_.setSingleShot(true);
    answer_.setInterval(answer_time);
    connect(&answer_, &QTimer::timeout, this, &DiscordIpc::next);
    connect(&socket_, &QLocalSocket::connected, this, [this] {
        send(Opcode::Handshake,
             compact({{QStringLiteral("v"), 1}, {QStringLiteral("client_id"), application_id_}}));
    });
    connect(&socket_, &QLocalSocket::readyRead, this, &DiscordIpc::read);
    // Queued: a connection refused at once says so from within connectToServer().
    connect(&socket_, &QLocalSocket::errorOccurred, this, &DiscordIpc::lost, Qt::QueuedConnection);
    connect(&socket_, &QLocalSocket::disconnected, this, &DiscordIpc::lost, Qt::QueuedConnection);
}

DiscordIpc::~DiscordIpc() {
    socket_.disconnect(this);
}

void DiscordIpc::open(const QStringList& servers, const QString& application_id) {
    close();
    servers_ = servers;
    application_id_ = application_id;
    trying_ = true;
    next();
}

void DiscordIpc::next() {
    answer_.stop();
    if (!trying_) {
        return;
    }
    buffer_.clear();
    socket_.abort();
    if (servers_.isEmpty()) {
        trying_ = false;
        QMetaObject::invokeMethod(this, &DiscordIpc::closed, Qt::QueuedConnection);
        return;
    }
    answer_.start();
    socket_.connectToServer(servers_.takeFirst());
}

void DiscordIpc::lost() {
    // Told late, of a socket that is already the next one.
    if (socket_.state() != QLocalSocket::UnconnectedState) {
        return;
    }
    if (trying_) {
        next();
    } else if (ready_) {
        ready_ = false;
        buffer_.clear();
        emit closed();
    }
}

void DiscordIpc::read() {
    buffer_ += socket_.readAll();
    while (buffer_.size() >= kHeaderBytes) {
        const auto opcode = qFromLittleEndian<quint32>(buffer_.constData());
        const auto length = qFromLittleEndian<quint32>(buffer_.constData() + 4);
        if (length > kMaxPayloadBytes) {
            socket_.abort(); // not Discord: lost() goes on
            return;
        }
        if (buffer_.size() < kHeaderBytes + static_cast<qsizetype>(length)) {
            return;
        }
        const auto payload = buffer_.mid(kHeaderBytes, length);
        buffer_.remove(0, kHeaderBytes + static_cast<qsizetype>(length));
        const auto message = QJsonDocument::fromJson(payload).object();
        if (opcode == static_cast<quint32>(Opcode::Ping)) {
            send(Opcode::Pong, payload);
        } else if (opcode == static_cast<quint32>(Opcode::Close)) {
            const auto code = message.value(u"code").toInt();
            qWarning("discord: closed the connection (%d)", code);
            if (code == kInvalidClientId) {
                close();
                emit refused();
            } else {
                socket_.abort();
            }
            return;
        } else if (opcode == static_cast<quint32>(Opcode::Frame)) {
            const auto event = message.value(u"evt").toString();
            if (trying_ && event == u"READY") {
                answer_.stop();
                trying_ = false;
                ready_ = true;
                emit ready();
                if (!ready_) {
                    return;
                }
            } else if (event == u"ERROR") {
                qWarning("discord: refused the activity (%d)",
                         message.value(u"data").toObject().value(u"code").toInt());
            }
        }
    }
}

void DiscordIpc::setActivity(const QJsonObject& activity) {
    if (!ready_) {
        return;
    }
    QJsonObject arguments{{QStringLiteral("pid"), QCoreApplication::applicationPid()}};
    arguments.insert(QStringLiteral("activity"),
                     activity.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(activity));
    send(Opcode::Frame, compact({{QStringLiteral("cmd"), QStringLiteral("SET_ACTIVITY")},
                                 {QStringLiteral("args"), arguments},
                                 {QStringLiteral("nonce"), QString::number(++nonce_)}}));
}

void DiscordIpc::close() {
    answer_.stop();
    servers_.clear();
    trying_ = false;
    buffer_.clear();
    if (std::exchange(ready_, false)) {
        // What was just written goes out first; Discord drops the activity with the connection.
        socket_.flush();
        socket_.disconnectFromServer();
    } else {
        socket_.abort();
    }
}

void DiscordIpc::send(Opcode opcode, const QByteArray& payload) {
    socket_.write(encode(opcode, payload));
}

} // namespace animehub::integrations
