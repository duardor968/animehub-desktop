#ifndef ANIMEHUB_CORE_INTEGRATIONS_DISCORD_IPC_H
#define ANIMEHUB_CORE_INTEGRATIONS_DISCORD_IPC_H

#include <QByteArray>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <chrono>

namespace animehub::integrations {

// Discord's local RPC (docs.discord.com, topics/rpc, "RPC over IPC"): a pipe or a Unix socket with
// frames of an opcode, a length and JSON. Nothing goes over the network and no SDK is involved.
class DiscordIpc final : public QObject {
    Q_OBJECT

public:
    enum class Opcode : quint32 { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 };

    // Where the Discord clients of this computer may listen, in the order they are tried: on
    // Linux only those that exist, the ones inside a Flatpak or a Snap included.
    [[nodiscard]] static QStringList platformServers();
    [[nodiscard]] static QByteArray encode(Opcode opcode, const QByteArray& payload);

    explicit DiscordIpc(std::chrono::milliseconds answer_time, QObject* parent = nullptr);
    ~DiscordIpc() override;

    // Knocks on `servers` until one answers the handshake: ready(), or closed() when none does.
    void open(const QStringList& servers, const QString& application_id);
    [[nodiscard]] bool isReady() const {
        return ready_;
    }
    [[nodiscard]] bool isIdle() const {
        return !ready_ && !trying_;
    }
    // An empty `activity` takes back the one shown.
    void setActivity(const QJsonObject& activity);
    // Quietly: closed() is not announced.
    void close();

signals:
    void ready();
    // Not connected, or not any more.
    void closed();
    // Discord does not know the application: trying again changes nothing.
    void refused();

private:
    void next();
    void read();
    void lost();
    void send(Opcode opcode, const QByteArray& payload);

    QLocalSocket socket_;
    QTimer answer_;
    QStringList servers_;
    QString application_id_;
    QByteArray buffer_;
    bool ready_ = false;
    bool trying_ = false;
    int nonce_ = 0;
};

} // namespace animehub::integrations

#endif // ANIMEHUB_CORE_INTEGRATIONS_DISCORD_IPC_H
