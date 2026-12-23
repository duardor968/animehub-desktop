#ifndef ANIMEHUB_TESTS_FAKE_TRANSFER_ENGINE_H
#define ANIMEHUB_TESTS_FAKE_TRANSFER_ENGINE_H

#include "downloads/transfer_engine.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>

#include <functional>
#include <optional>

namespace animehub::testing {

// In-memory ITransferEngine for deterministic DownloadManager unit tests with zero external
// processes or wall-clock sleeps.
class FakeTransferEngine final : public downloads::ITransferEngine {
    Q_OBJECT

public:
    struct Entry {
        QString gid;
        Request request;
        QString partialPath;
        Transfer::Status status = Transfer::Status::Active;
        qint64 totalBytes = 0;
        qint64 completedBytes = 0;
        qint64 bytesPerSecond = 0;
        int errorCode = 0;
        QString errorMessage;
    };

    // Optional hook invoked when add() registers an entry. Returning an error string makes add()
    // fail with std::unexpected(error); otherwise add() succeeds with entry.gid.
    using AddHandler = std::function<std::optional<QString>(Entry&)>;

    explicit FakeTransferEngine(QObject* parent = nullptr);

    void start() override;
    [[nodiscard]] bool isReady() const override {
        return ready_;
    }
    [[nodiscard]] bool isActive() const override {
        return active_;
    }

    void add(const Request& request, QObject* context, AddDone done) override;
    void pause(const QString& gid) override;
    void resume(const QString& gid) override;
    void remove(const QString& gid, QObject* context = nullptr,
                std::function<void()> stopped = {}) override;
    void status(const QStringList& gids, QObject* context, StatusDone done) override;
    void shutdown(std::function<void()> done, bool save_session = true) override;

    // Lifecycle controls.
    void setAutoReady(bool enabled) {
        auto_ready_ = enabled;
    }
    void emitReady();
    void crash(const QString& message = QStringLiteral("fake transfer engine stopped"));

    // Add behavior helpers.
    void setAddHandler(AddHandler handler) {
        add_handler_ = std::move(handler);
    }
    void setAutoComplete(const QByteArray& payload);
    void setAutoHold(qint64 partial_bytes, qint64 total_bytes, bool write_partial = true);
    void setAutoFail(int error_code, const QString& message = {});

    // Deterministic transfer drivers.
    void setProgress(const QString& gid, qint64 done_bytes, qint64 total_bytes,
                     qint64 speed = 64 * 1024, bool write_partial = true);
    void complete(const QString& gid, const QByteArray& payload);
    void fail(const QString& gid, int error_code, const QString& message = {});
    void failOverQuota509(const QString& gid);
    void drop(const QString& gid);

    // Inspection helpers.
    [[nodiscard]] QList<Entry> entries() const {
        return entries_.values();
    }
    [[nodiscard]] std::optional<Entry> entry(const QString& gid) const;
    [[nodiscard]] QString findGidByUrlContains(const QString& needle) const;
    [[nodiscard]] QString findGidByFileNameContains(const QString& needle) const;
    [[nodiscard]] int startCount() const {
        return start_count_;
    }
    [[nodiscard]] int addCount() const {
        return add_count_;
    }
    [[nodiscard]] int pauseCount() const {
        return pause_count_;
    }
    [[nodiscard]] int resumeCount() const {
        return resume_count_;
    }
    [[nodiscard]] int removeCount() const {
        return remove_count_;
    }
    [[nodiscard]] int shutdownCount() const {
        return shutdown_count_;
    }
    [[nodiscard]] bool lastSaveSession() const {
        return last_save_session_;
    }
    [[nodiscard]] QStringList pausedGids() const;
    [[nodiscard]] QStringList activeGids() const;

    static void writeBytes(const QString& path, const QByteArray& data);

private:
    bool auto_ready_ = true;
    bool ready_ = false;
    bool active_ = false;
    int next_gid_ = 0;
    int start_count_ = 0;
    int add_count_ = 0;
    int pause_count_ = 0;
    int resume_count_ = 0;
    int remove_count_ = 0;
    int shutdown_count_ = 0;
    bool last_save_session_ = false;
    QHash<QString, Entry> entries_;
    AddHandler add_handler_;
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_FAKE_TRANSFER_ENGINE_H
