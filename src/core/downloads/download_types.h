#ifndef ANIMEHUB_CORE_DOWNLOADS_TYPES_H
#define ANIMEHUB_CORE_DOWNLOADS_TYPES_H

#include "api/api_types.h"

#include <QDateTime>
#include <QString>

#include <algorithm>
#include <optional>

namespace animehub::downloads {

enum class TaskState {
    Queued,      // waiting for a free slot
    Resolving,   // asking the API and the provider for a source
    Downloading, // aria2 is transferring
    Verifying,   // decrypting and checking a MEGA file
    Paused,      // stopped by the user
    Waiting,     // will retry by itself at `retryAt` (quota, rate limit, network)
    Completed,
    Failed, // needs the user (no source left, no space, repeated errors)
    Cancelled,
};

enum class TaskOrigin { Manual, Automatic };
// What becomes of what the person adds; the rest of the queue goes on as it was. EnqueueOnly holds
// it (Task::held), and so does FollowSettings while the settings ask for it.
enum class EnqueuePolicy { FollowSettings, EnqueueOnly, Force };
enum class DownloadEngine { Native, JDownloaderLocal, JDownloaderCloud };
// How an episode was asked for again while JDownloader was letting go of it: it starts over so
// then. Asked for twice, what puts it nearer counts.
enum class Again {
    No,
    Later,  // held (Task::held)
    InLine, // as any other
    First,  // forced
};

// Why a task failed or waits; the UI turns it into words.
enum class TaskIssue {
    None,
    NoSource,      // no native provider has the episode
    SourceRemoved, // the provider removed the file
    Quota,         // MEGA's or transfer.it's transfer quota exhausted (see kTransferItQuota)
    RateLimited,   // AnimeHub API asked to slow down
    Network,       // AnimeHub API cannot be reached
    Connection,    // the file's server cannot be reached or cut the transfer
    NoSpace,       // not enough free disk space
    Storage,       // the download folder cannot be written
    DiskAway,      // the disk of the download folder is not there (see KnownDisks, kAnotherDisk)
    Integrity,     // the decrypted file does not match its MAC
    Engine,        // aria2 is missing or stopped
};

// The detail of a quota wait whose end MEGA stated, so a restart and the UI still know it.
inline const auto kMegaStatedTime = QStringLiteral("mega-time-left");
// The detail of a quota wait for transfer.it's quota, which is kept apart from MEGA's.
inline const auto kTransferItQuota = QStringLiteral("transfer-it-quota");
// The detail of a wait for a disk whose place another one has.
inline const auto kAnotherDisk = QStringLiteral("another-disk");

struct Task {
    qint64 id = 0;
    QString slug;
    double number = 0;
    QString animeTitle;
    api::Audio audio = api::Audio::Sub;
    TaskOrigin origin = TaskOrigin::Manual;
    TaskState state = TaskState::Queued;
    std::optional<api::Provider> provider;
    QString sourceId;   // provider file id (MEGA handle, Pixeldrain id); never a key or URL
    QString targetPath; // final path; without extension until the source is known
    qint64 bytesDone = 0;
    qint64 bytesTotal = 0;
    qint64 bytesPerSecond = 0; // live only, not stored
    TaskIssue issue = TaskIssue::None;
    QString issueDetail;
    int attempts = 0;
    QDateTime retryAt;
    qint64 queueOrder = 0;
    QDateTime createdAt;
    QDateTime finishedAt;
    bool pausedWithAll = false; // paused by pauseAll(), so resumeAll() brings it back
    // Added for later: paused until the person resumes or forces it, and not with the queue.
    bool held = false;
    bool forced = false; // bypasses queue pause, schedule window and normal slot cap
    DownloadEngine engine = DownloadEngine::Native;
    QString engineEndpoint;
    QString engineDevice;
    qint64 engineJobId = 0;
    QList<qint64> engineLinkIds;
    QString engineSubmission; // local intent UUID; never a URL or credential
    QString enginePhase;
    Again again = Again::No; // while it is beingCancelled()
    QString engineDestination;
    QString remoteRequestId;
    // Live only, not stored. The server a Connection issue refers to.
    std::optional<api::Provider> issueProvider;
    // Live only: why the episode left the user's first server (TaskIssue::Quota: MEGA's quota),
    // and whether JDownloader, which should have taken it then, did not answer.
    TaskIssue detour = TaskIssue::None;
    bool jdUnreachable = false;
    // Live only: the servers that have the episode but the settings leave out (turned off, or
    // only JDownloader downloads them), as last time its servers were looked for.
    QList<api::Provider> excludedServers;

    [[nodiscard]] bool active() const {
        return state != TaskState::Completed && state != TaskState::Cancelled &&
               state != TaskState::Failed;
    }
    // Its turn comes, came or failed. What was left for later is in no queue: whoever counts,
    // orders or makes room for the queue asks this.
    [[nodiscard]] bool inQueue() const {
        return !held && state != TaskState::Completed && state != TaskState::Cancelled;
    }
    // Handed over to JDownloader: from then on JDownloader moves the bytes and AnimeHub only
    // watches, so it can neither pause nor resume it.
    [[nodiscard]] bool handedOver() const {
        return engine != DownloadEngine::Native && !engineSubmission.isEmpty();
    }
    // Handed over without JDownloader's answer: sending it again could add the episode twice.
    [[nodiscard]] bool unconfirmed() const {
        return handedOver() && engineJobId <= 0;
    }
    // JDownloader has still to let it go.
    [[nodiscard]] bool beingCancelled() const {
        return handedOver() && (enginePhase == u"cancel_requested" || enginePhase == u"cancelling");
    }
    [[nodiscard]] bool waitsForAnotherDisk() const {
        return state == TaskState::Waiting && issue == TaskIssue::DiskAway &&
               issueDetail == kAnotherDisk;
    }

    bool operator==(const Task&) const = default;
};

// A handed-over JDownloader job whose user-facing task has already left the visible queue,
// persisted until JDownloader reconnects and confirms abort + removal.
struct PendingJdCancel {
    DownloadEngine engine = DownloadEngine::Native;
    QString engineEndpoint;
    QString engineDevice;
    qint64 engineJobId = 0;
    QList<qint64> engineLinkIds;
    QString engineDestination;
    QDateTime createdAt;

    bool operator==(const PendingJdCancel&) const = default;
};

// What of the file is downloaded, and its share of the whole: one being checked is all there,
// whatever of it is decrypted (`bytesDone`).
[[nodiscard]] inline qint64 downloadedBytes(const Task& task) {
    return task.state == TaskState::Completed || task.state == TaskState::Verifying
               ? task.bytesTotal
               : task.bytesDone;
}
[[nodiscard]] inline double downloadedShare(const Task& task) {
    if (task.state == TaskState::Completed || task.state == TaskState::Verifying) {
        return 1;
    }
    return task.bytesTotal > 0 ? std::clamp(static_cast<double>(task.bytesDone) /
                                                static_cast<double>(task.bytesTotal),
                                            0.0, 1.0)
                               : 0;
}

[[nodiscard]] QString stateKey(TaskState state);
[[nodiscard]] TaskState stateFromKey(QStringView key);
[[nodiscard]] QString issueKey(TaskIssue issue);
[[nodiscard]] TaskIssue issueFromKey(QStringView key);

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_TYPES_H
