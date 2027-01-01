#ifndef ANIMEHUB_CORE_DOWNLOADS_REPOSITORY_H
#define ANIMEHUB_CORE_DOWNLOADS_REPOSITORY_H

#include "download_types.h"
#include "leftovers.h"
#include "storage/database.h"

#include <QList>

namespace animehub::downloads {

using storage::Stored;

// An episode that left the queue with its partial files still on disk, by its target.
struct AbandonedPartials {
    QString slug;
    QString target;
};

// Rows that change, rows that go and rows that come back with the id they had, together.
struct QueueWrite {
    QList<Task> changed;
    QList<Task> moved; // only their place in the queue
    QList<qint64> removed;
    QList<Task> restored;
    // Of removed rows, what is still to be deleted, and what no longer is: a row of `maintenance`
    // each, `download.partial/<slug>/<target>`.
    QList<AbandonedPartials> abandoned;
    QList<AbandonedPartials> settled;
    // Handed-over JDownloader jobs to cancel silently on reconnect, and those already confirmed.
    QList<PendingJdCancel> addPendingJdCancels;
    QList<PendingJdCancel> removePendingJdCancels;
};

// The persistent download queue. It never stores URLs or link keys: a resumed task resolves its
// source again.
class DownloadRepository {
public:
    explicit DownloadRepository(storage::Database& database);
    [[nodiscard]] storage::Database& database() {
        return database_;
    }

    // While it lives, a write that finds the database locked fails at once instead of holding
    // the interface for SQLite's busy timeout. For what is tried again anyway.
    class WithoutWaiting {
    public:
        explicit WithoutWaiting(DownloadRepository& repository);
        explicit WithoutWaiting(storage::Database& database);
        ~WithoutWaiting();
        WithoutWaiting(const WithoutWaiting&) = delete;
        WithoutWaiting& operator=(const WithoutWaiting&) = delete;

    private:
        storage::Database& database_;
        int timeout_ms_ = 0;
    };

    // Fails when the episode already has an active task. A new task takes the last place of its
    // series when the series is still in line; otherwise it goes last.
    Stored<Task> create(const QString& slug, double number, const QString& anime_title,
                        api::Audio audio, TaskOrigin origin, const QString& target_path,
                        DownloadEngine engine = DownloadEngine::Native,
                        const QString& endpoint = {}, const QString& device = {},
                        bool forced = false, const QueueWrite& also = {}, bool held = false);
    // Several episodes (number, target path) of one anime, all or none. `also` is written first,
    // in the same transaction. `held`: added for later (see Task::held).
    Stored<QList<Task>> createMany(const QString& slug,
                                   const QList<std::pair<double, QString>>& episodes,
                                   const QString& anime_title, api::Audio audio, TaskOrigin origin,
                                   DownloadEngine engine = DownloadEngine::Native,
                                   const QString& endpoint = {}, const QString& device = {},
                                   const QString& sourceRequestId = {}, bool forced = false,
                                   const QueueWrite& also = {}, bool held = false);
    [[nodiscard]] Stored<QList<qint64>> remoteTaskIds(const QString& sourceRequestId) const;
    Stored<void> save(const Task& task);
    Stored<void> write(const QueueWrite& changes); // in one transaction
    // Whether the database takes writes at this moment, without waiting for a lock.
    [[nodiscard]] bool canWrite();
    [[nodiscard]] Stored<QList<AbandonedPartials>> abandoned() const; // see QueueWrite
    [[nodiscard]] Stored<QList<PendingJdCancel>> pendingJdCancels() const;
    // Active first in queue order, then finished ones, newest first.
    [[nodiscard]] Stored<QList<Task>> all() const;
    [[nodiscard]] Stored<std::optional<Task>> task(qint64 id) const;
    [[nodiscard]] Stored<std::optional<Task>> activeFor(const QString& slug, double number,
                                                        api::Audio audio) const;
    // Every anime AnimeHub remembers, in the library or not.
    [[nodiscard]] Stored<QList<KnownWork>> works() const;
    // Target and engine paths inside folder `from` move to `to`, finished tasks too; returns how
    // many tasks. Runs inside the caller's transaction.
    Stored<int> relocate(const QString& from, const QString& to);

private:
    Stored<void> writeRows(const QueueWrite& changes); // inside the caller's transaction

    storage::Database& database_;
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_REPOSITORY_H
