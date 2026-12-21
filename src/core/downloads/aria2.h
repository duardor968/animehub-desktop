#ifndef ANIMEHUB_CORE_DOWNLOADS_ARIA2_H
#define ANIMEHUB_CORE_DOWNLOADS_ARIA2_H

#include "network/proxy_config.h"
#include "platform/process_job.h"

#include <QByteArray>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#include <expected>
#include <functional>
#include <memory>

namespace animehub::downloads {

// One aria2 process driven over JSON-RPC on 127.0.0.1 with a random secret. URLs and the secret
// never appear on aria2's command line; the process dies with AnimeHub.
class Aria2 final : public QObject {
    Q_OBJECT

public:
    struct Transfer {
        enum class Status { Active, Waiting, Paused, Error, Complete, Removed, Unknown };
        QString gid;
        Status status = Status::Unknown;
        qint64 totalBytes = 0;
        qint64 completedBytes = 0;
        qint64 bytesPerSecond = 0;
        int errorCode = 0; // aria2 exit status of a failed transfer
        QString errorMessage;
    };

    struct Request {
        QUrl url;
        QString directory;
        QString fileName;
        int connections = 4;
    };

    using Done = std::function<void(const std::expected<QJsonValue, QString>&)>;

    Aria2(QString executable, QByteArray user_agent, QObject* parent = nullptr);
    Aria2(QNetworkAccessManager& network, QString executable, QByteArray user_agent,
          QObject* parent = nullptr);
    ~Aria2() override;

    void start();
    // Shared by all native transfers. Zero removes the cap.
    void setSpeedLimit(qint64 bytes_per_second);
    [[nodiscard]] qint64 speedLimit() const {
        return speed_limit_;
    }
    // Proxy applied on start (aria2.conf / process env) and live via aria2.changeGlobalOption.
    void setProxy(const network::ProxyConfig& config, const QString& password = {});
    [[nodiscard]] const network::ProxyConfig& proxyConfig() const {
        return proxy_config_;
    }
    [[nodiscard]] const network::Aria2ProxyOptions& resolvedProxy() const {
        return pending_proxy_;
    }
    [[nodiscard]] bool isReady() const {
        return ready_;
    }
    [[nodiscard]] bool isStarting() const {
        return starting_;
    }
    [[nodiscard]] bool isActive() const {
        return ready_ || starting_ || process_.state() != QProcess::NotRunning;
    }

    // Answers with the transfer id (gid).
    void add(const Request& request, QObject* context,
             std::function<void(const std::expected<QString, QString>&)> done);
    void pause(const QString& gid);
    void resume(const QString& gid);
    // Stops the transfer and forgets it; the partial file and its control file stay on disk.
    // `stopped` runs, while `context` lives, once aria2 has let go of the files (or after ~5 s).
    void remove(const QString& gid, QObject* context = nullptr, std::function<void()> stopped = {});
    using StatusDone = std::function<void(const std::expected<QList<Transfer>, QString>&)>;
    void status(const QStringList& gids, QObject* context, StatusDone done);
    // Asks aria2 to save its control files and exit; `done` runs once it has (or after 6 s).
    // With `save_session` false (idle engine), stops immediately without waiting for aria2's
    // three-second shutdown delay.
    void shutdown(std::function<void()> done, bool save_session = true);

signals:
    void ready();
    void failed(const QString& message);
    void speedLimitFailed(const QString& message);
    void proxyFailed(const QString& message);

private:
    void call(const QString& method, QJsonArray params, QObject* context, Done done);
    void waitUntilReady(int attempt);
    void applySpeedLimit();
    void applyProxy();
    void waitStopped(const QString& gid, int attempts_left, std::function<void()> stopped);
    [[nodiscard]] QUrl endpoint() const;

    QNetworkAccessManager rpc_network_;
    QString executable_;
    QByteArray user_agent_;
    QProcess process_;
    platform::ProcessJob job_;
    std::unique_ptr<QTemporaryDir> config_dir_;
    QByteArray secret_;
    quint16 port_ = 0;
    quint64 next_id_ = 0;
    bool ready_ = false;
    bool starting_ = false;
    bool stopping_ = false;
    qint64 speed_limit_ = 0;
    qint64 applied_limit_ = 0;
    bool changing_limit_ = false;
    network::ProxyConfig proxy_config_;
    QString proxy_password_;
    network::Aria2ProxyOptions pending_proxy_;
    network::Aria2ProxyOptions applied_proxy_;
    bool proxy_dirty_ = false;
    bool changing_proxy_ = false;
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_ARIA2_H
