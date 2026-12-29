#include "fake_transfer_engine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>

namespace animehub::testing {

FakeTransferEngine::FakeTransferEngine(QObject* parent) : ITransferEngine(parent) {}

void FakeTransferEngine::writeBytes(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(data);
        file.close();
    }
}

void FakeTransferEngine::start() {
    if (active_) {
        return;
    }
    ++start_count_;
    active_ = true;
    if (auto_ready_) {
        QMetaObject::invokeMethod(
            this,
            [this] {
                if (active_ && !ready_) {
                    ready_ = true;
                    emit ready();
                }
            },
            Qt::QueuedConnection);
    }
}

void FakeTransferEngine::emitReady() {
    active_ = true;
    ready_ = true;
    emit ready();
}

void FakeTransferEngine::crash(const QString& message) {
    ready_ = false;
    active_ = false;
    entries_.clear();
    emit failed(message);
}

void FakeTransferEngine::add(const Request& request, QObject* context, AddDone done) {
    ++add_count_;
    Entry entry;
    entry.gid = QStringLiteral("fake-%1").arg(++next_gid_);
    entry.request = request;
    entry.partialPath = QDir(request.directory).filePath(request.fileName);
    entry.status = Transfer::Status::Active;

    std::expected<QString, QString> result = entry.gid;
    if (add_handler_) {
        if (const auto err = add_handler_(entry)) {
            result = std::unexpected(*err);
        }
    }
    if (result) {
        entries_.insert(entry.gid, entry);
    }
    if (!context) {
        done(result);
        return;
    }
    QPointer<QObject> guard(context);
    QMetaObject::invokeMethod(
        context,
        [guard, done = std::move(done), result = std::move(result)] {
            if (guard) {
                done(result);
            }
        },
        Qt::QueuedConnection);
}

void FakeTransferEngine::pause(const QString& gid) {
    ++pause_count_;
    if (const auto it = entries_.find(gid);
        it != entries_.end() && it->status == Transfer::Status::Active) { // as aria2: not one over
        it->status = Transfer::Status::Paused;
        it->bytesPerSecond = 0;
    }
}

void FakeTransferEngine::resume(const QString& gid) {
    ++resume_count_;
    if (const auto it = entries_.find(gid);
        it != entries_.end() && it->status == Transfer::Status::Paused) {
        it->status = Transfer::Status::Active;
    }
}

void FakeTransferEngine::remove(const QString& gid, QObject* context,
                                std::function<void()> stopped) {
    ++remove_count_;
    entries_.remove(gid);
    if (!stopped) {
        return;
    }
    if (!context) {
        stopped();
        return;
    }
    QPointer<QObject> guard(context);
    QMetaObject::invokeMethod(
        context,
        [guard, stopped = std::move(stopped)] {
            if (guard) {
                stopped();
            }
        },
        Qt::QueuedConnection);
}

void FakeTransferEngine::status(const QStringList& gids, QObject* context, StatusDone done) {
    QList<Transfer> list;
    list.reserve(gids.size());
    for (const auto& gid : gids) {
        Transfer t;
        t.gid = gid;
        if (const auto it = entries_.constFind(gid); it != entries_.cend()) {
            t.status = it->status;
            t.totalBytes = it->totalBytes;
            t.completedBytes = it->completedBytes;
            t.bytesPerSecond = it->bytesPerSecond;
            t.errorCode = it->errorCode;
            t.errorMessage = it->errorMessage;
        } else {
            t.status = Transfer::Status::Removed;
        }
        list.append(t);
    }
    if (!context) {
        done(list);
        return;
    }
    QPointer<QObject> guard(context);
    QMetaObject::invokeMethod(
        context,
        [guard, done = std::move(done), list = std::move(list)] {
            if (guard) {
                done(list);
            }
        },
        Qt::QueuedConnection);
}

void FakeTransferEngine::shutdown(std::function<void()> done, bool save_session) {
    ++shutdown_count_;
    last_save_session_ = save_session;
    ready_ = false;
    active_ = false;
    entries_.clear();
    if (done) {
        done();
    }
}

void FakeTransferEngine::setAutoComplete(const QByteArray& payload) {
    add_handler_ = [payload](Entry& entry) -> std::optional<QString> {
        writeBytes(entry.partialPath, payload);
        QFile::remove(entry.partialPath + QStringLiteral(".aria2"));
        entry.status = Transfer::Status::Complete;
        entry.completedBytes = payload.size();
        entry.totalBytes = payload.size();
        entry.bytesPerSecond = 0;
        return std::nullopt;
    };
}

void FakeTransferEngine::setAutoHold(qint64 partial_bytes, qint64 total_bytes, bool write_partial) {
    add_handler_ = [partial_bytes, total_bytes,
                    write_partial](Entry& entry) -> std::optional<QString> {
        if (write_partial && partial_bytes > 0) {
            writeBytes(entry.partialPath, QByteArray(static_cast<qsizetype>(partial_bytes), 'P'));
            writeBytes(entry.partialPath + QStringLiteral(".aria2"), QByteArrayLiteral("ctrl"));
        }
        entry.status = Transfer::Status::Active;
        entry.completedBytes = partial_bytes;
        entry.totalBytes = total_bytes;
        entry.bytesPerSecond = 64 * 1024;
        return std::nullopt;
    };
}

void FakeTransferEngine::setAutoFail(int error_code, const QString& message) {
    add_handler_ = [error_code, message](Entry& entry) -> std::optional<QString> {
        entry.status = Transfer::Status::Error;
        entry.errorCode = error_code;
        entry.errorMessage = message;
        entry.bytesPerSecond = 0;
        return std::nullopt;
    };
}

void FakeTransferEngine::setProgress(const QString& gid, qint64 done_bytes, qint64 total_bytes,
                                     qint64 speed, bool write_partial) {
    const auto it = entries_.find(gid);
    if (it == entries_.end()) {
        return;
    }
    if (write_partial && done_bytes > 0) {
        writeBytes(it->partialPath, QByteArray(static_cast<qsizetype>(done_bytes), 'P'));
        writeBytes(it->partialPath + QStringLiteral(".aria2"), QByteArrayLiteral("ctrl"));
    }
    it->status = Transfer::Status::Active;
    it->completedBytes = done_bytes;
    it->totalBytes = total_bytes;
    it->bytesPerSecond = speed;
}

void FakeTransferEngine::complete(const QString& gid, const QByteArray& payload) {
    const auto it = entries_.find(gid);
    if (it == entries_.end()) {
        return;
    }
    writeBytes(it->partialPath, payload);
    QFile::remove(it->partialPath + QStringLiteral(".aria2"));
    it->status = Transfer::Status::Complete;
    it->completedBytes = payload.size();
    it->totalBytes = payload.size();
    it->bytesPerSecond = 0;
}

void FakeTransferEngine::fail(const QString& gid, int error_code, const QString& message) {
    const auto it = entries_.find(gid);
    if (it == entries_.end()) {
        return;
    }
    it->status = Transfer::Status::Error;
    it->errorCode = error_code;
    it->errorMessage = message;
    it->bytesPerSecond = 0;
}

void FakeTransferEngine::failOverQuota509(const QString& gid) {
    fail(gid, 22, QStringLiteral("HTTP status 509"));
}

void FakeTransferEngine::drop(const QString& gid) {
    entries_.remove(gid);
}

std::optional<FakeTransferEngine::Entry> FakeTransferEngine::entry(const QString& gid) const {
    const auto it = entries_.constFind(gid);
    return it == entries_.cend() ? std::nullopt : std::optional<Entry>(*it);
}

QString FakeTransferEngine::findGidByUrlContains(const QString& needle) const {
    for (const auto& entry : entries_) {
        if (entry.request.url.toString().contains(needle)) {
            return entry.gid;
        }
    }
    return {};
}

QString FakeTransferEngine::findGidByFileNameContains(const QString& needle) const {
    for (const auto& entry : entries_) {
        if (entry.request.fileName.contains(needle)) {
            return entry.gid;
        }
    }
    return {};
}

QStringList FakeTransferEngine::pausedGids() const {
    QStringList out;
    for (const auto& entry : entries_) {
        if (entry.status == Transfer::Status::Paused) {
            out.append(entry.gid);
        }
    }
    return out;
}

QStringList FakeTransferEngine::activeGids() const {
    QStringList out;
    for (const auto& entry : entries_) {
        if (entry.status == Transfer::Status::Active) {
            out.append(entry.gid);
        }
    }
    return out;
}

} // namespace animehub::testing
