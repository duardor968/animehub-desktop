#ifndef ANIMEHUB_CORE_DOWNLOADS_TRANSFER_ENGINE_H
#define ANIMEHUB_CORE_DOWNLOADS_TRANSFER_ENGINE_H

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <expected>
#include <functional>

namespace animehub::downloads {

// Seam between DownloadManager and the native file-transfer backend (Aria2 in production,
// FakeTransferEngine in memory tests).
class ITransferEngine : public QObject {
    Q_OBJECT

public:
    struct Transfer {
        enum class Status { Active, Waiting, Paused, Error, Complete, Removed, Unknown };
        QString gid;
        Status status = Status::Unknown;
        qint64 totalBytes = 0;
        qint64 completedBytes = 0;
        qint64 bytesPerSecond = 0;
        int errorCode = 0; // engine exit status of a failed transfer (aria2 codes)
        QString errorMessage;
    };

    struct Request {
        QUrl url;
        QString directory;
        QString fileName;
        int connections = 4;
    };

    using AddDone = std::function<void(const std::expected<QString, QString>&)>;
    using StatusDone = std::function<void(const std::expected<QList<Transfer>, QString>&)>;

    using QObject::QObject;
    ~ITransferEngine() override = default;

    virtual void start() = 0;
    [[nodiscard]] virtual bool isReady() const = 0;
    [[nodiscard]] virtual bool isActive() const = 0;

    // Answers with the transfer id (gid).
    virtual void add(const Request& request, QObject* context, AddDone done) = 0;
    virtual void pause(const QString& gid) = 0;
    virtual void resume(const QString& gid) = 0;
    // Stops the transfer and forgets it; partial and control files stay on disk.
    // `stopped` runs, while `context` lives, once the engine has let go of the files.
    virtual void remove(const QString& gid, QObject* context = nullptr,
                        std::function<void()> stopped = {}) = 0;
    virtual void status(const QStringList& gids, QObject* context, StatusDone done) = 0;
    // Asks the engine to save its control files and exit; `done` runs once it has.
    // With `save_session` false (idle engine or test teardown), stops immediately without
    // waiting for aria2's three-second shutdown delay.
    virtual void shutdown(std::function<void()> done, bool save_session = true) = 0;

signals:
    void ready();
    void failed(const QString& message);
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_TRANSFER_ENGINE_H
