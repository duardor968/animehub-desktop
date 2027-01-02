#include "download_manager.h"

#include "library/library_types.h"
#include "platform/volume.h"
#include "util/file_names.h"
#include "util/in_pool.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkProxy>
#include <QPointer>
#include <QStorageInfo>
#include <QUuid>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <tuple>
#include <utility>

namespace animehub::downloads {
namespace {

using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

constexpr int kMaxNetworkAttempts = 6;
constexpr int kMaxSourceAttempts = 3;
constexpr qint64 kSpaceMargin = 256LL * 1024 * 1024;
// What a disk gets to say its room before who asked goes on without it.
constexpr auto kRoomAnswer = 1s;
// Between looks at whether the files deleted to make room are gone.
constexpr auto kRoomWait = 500ms;
// Without MEGA's own time, when a quota-bound episode tries MEGA again.
constexpr auto kQuotaWait = 30min;
constexpr auto kProgressSaveInterval = 5s;
const auto kQueueNotSaved = QStringLiteral("No se pudo guardar la cola de descargas.");
// Every server AnimeHub knows: the API is asked for all of them, so an episode none of the
// enabled ones has says where it is.
constexpr std::array kKnownProviders{api::Provider::Mega, api::Provider::Pixeldrain,
                                     api::Provider::TransferIt, api::Provider::Mp4Upload,
                                     api::Provider::OneFichier};

// aria2 exit statuses (https://aria2.github.io/manual/en/html/aria2c.html#exit-status).
enum Aria2Code {
    kUnknown = 1,
    kTimeout = 2,
    kNotFound = 3,
    kTooSlow = 5,
    kNetwork = 6,
    kResumeUnsupported = 8,
    kNoSpace = 9,
    kFileExists = 13,
    kRenameFailed = 14,
    kOpenFailed = 15,
    kCreateFailed = 16,
    kIoError = 17,
    kDirectoryFailed = 18,
    kNameResolution = 19,
    kHttpUnexpected = 22,
    kHttpAuthorization = 24,
    kServerBusy = 29,
};

bool finished(TaskState state) {
    return state == TaskState::Completed || state == TaskState::Failed ||
           state == TaskState::Cancelled;
}

// Waiting its turn, running, paused, due to retry or failed: what still belongs to the queue.
bool inLine(const Task& task) {
    return task.state != TaskState::Completed && task.state != TaskState::Cancelled;
}

// A quota wait names its server: transfer.it's quota is its own, MEGA's covers the rest.
bool waitsForTransferIt(const Task& task) {
    return task.state == TaskState::Waiting && task.issue == TaskIssue::Quota &&
           task.issueDetail == kTransferItQuota;
}

bool waitsForMega(const Task& task) {
    return task.state == TaskState::Waiting && task.issue == TaskIssue::Quota &&
           task.issueDetail != kTransferItQuota;
}

bool waitsForDisk(const Task& task) {
    return task.state == TaskState::Waiting && task.issue == TaskIssue::DiskAway;
}

// Back in line as if it had never failed nor waited.
void clearForRetry(Task& task) {
    task.attempts = 0;
    task.issue = TaskIssue::None;
    task.issueDetail.clear();
    task.jdUnreachable = false;
    task.retryAt = {};
    task.finishedAt = {};
    task.state = TaskState::Queued;
}

// A target path that already names its video, once a native source was found.
bool hasVideoExtension(const QString& path) {
    static const QStringList kExtensions{
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("webm"),
        QStringLiteral("mov"), QStringLiteral("m4v"), QStringLiteral("ts")};
    return kExtensions.contains(QFileInfo(path).suffix().toLower());
}

// What a transfer leaves beside its episode until it ends.
QStringList partialsOf(const QString& final_path) {
    QStringList partials;
    for (const auto bytes : {".part"_L1, ".mega"_L1}) {
        const QString transfer = final_path + bytes;
        partials += {transfer, transfer + ".aria2"_L1, transfer + ".aria2__temp"_L1};
    }
    return partials;
}

// As much as there may be, so that nothing stops for it, when the disk does not say it.
constexpr qint64 kUnknownRoom = std::numeric_limits<qint64>::max();

qint64 freeSpaceAt(const QString& folder) {
    return QStorageInfo(folder).bytesAvailable();
}

// Whether the task is to take room on its disk: not what waits for the person to try it again, nor
// what they left for later.
bool takesRoom(const Task& task) {
    return task.inQueue() && task.state != TaskState::Failed;
}

QString folderOf(const Task& task) {
    return QFileInfo(task.targetPath).absolutePath();
}

// A folder still to be made is where its nearest one is.
QString existingFolder(QString folder) {
    while (!QFileInfo::exists(folder)) {
        const auto parent = QFileInfo(folder).absolutePath();
        if (parent == folder) {
            break;
        }
        folder = parent;
    }
    return folder;
}

// The series whose episodes take places among those of another one.
QSet<QString> scatteredSeries(const QList<Task>& line) {
    QMap<qint64, QString> places;
    QHash<QString, std::pair<qint64, qint64>> spans;
    for (const auto& task : line) {
        places.insert(task.queueOrder, task.slug);
        const auto span = spans.find(task.slug);
        if (span == spans.end()) {
            spans.insert(task.slug, {task.queueOrder, task.queueOrder});
        } else {
            span->first = std::min(span->first, task.queueOrder);
            span->second = std::max(span->second, task.queueOrder);
        }
    }
    QSet<QString> scattered;
    for (auto span = spans.cbegin(); span != spans.cend(); ++span) {
        for (auto place = places.upperBound(span->first);
             place != places.cend() && place.key() < span->second; ++place) {
            if (*place != span.key()) {
                scattered.insert(span.key());
                break;
            }
        }
    }
    return scattered;
}

// The JDownloader the settings name for what AnimeHub does not download: the engine's, or while
// AnimeHub downloads, the one chosen for the other servers.
DownloadEngine jdRoute(const DownloadSettings& settings) {
    return settings.engine != DownloadEngine::Native ? settings.engine : settings.otherServers;
}

// Whether what is added is held: only what the person adds, never what AnimeHub does by itself.
bool holdsAdded(TaskOrigin origin, EnqueuePolicy policy, const DownloadSettings& settings) {
    return origin == TaskOrigin::Manual &&
           (policy == EnqueuePolicy::EnqueueOnly ||
            (policy == EnqueuePolicy::FollowSettings && !settings.enqueueStartsQueue));
}

} // namespace

DownloadManager::DownloadManager(Services services, std::function<DownloadSettings()> settings,
                                 QObject* parent)
    : QObject(parent), services_(std::move(services)), settings_(std::move(settings)),
      disks_(services_.repository.database(),
             services_.volumeOf ? services_.volumeOf : platform::volumeOf, services_.diskInterval,
             nullptr, services_.diskPatience) {
    services_.freeSpace = [read = services_.freeSpace ? services_.freeSpace
                                                      : freeSpaceAt](const QString& folder) {
        const auto bytes = read(folder);
        return bytes < 0 ? kUnknownRoom : bytes;
    };
    jd_network_.setProxy(QNetworkProxy::NoProxy);
    poll_timer_.setInterval(services_.pollInterval);
    connect(&poll_timer_, &QTimer::timeout, this, &DownloadManager::poll);
    jd_poll_timer_.setInterval(services_.jdPollInterval);
    connect(&jd_poll_timer_, &QTimer::timeout, this, &DownloadManager::pollJdTasks);
    jd_cancel_timer_.setSingleShot(true);
    connect(&jd_cancel_timer_, &QTimer::timeout, this, &DownloadManager::drainPendingJdCancels);
    wake_timer_.setSingleShot(true);
    connect(&wake_timer_, &QTimer::timeout, this, &DownloadManager::pump);
    save_retry_timer_.setSingleShot(true);
    save_retry_timer_.setInterval(services_.saveRetryInterval);
    connect(&save_retry_timer_, &QTimer::timeout, this, [this] {
        if (!stopping_) {
            flush(false);
        }
    });
    connect(&services_.transfer, &ITransferEngine::ready, this, &DownloadManager::pump);
    connect(&disks_, &KnownDisks::changed, this, &DownloadManager::wakeForDisk);
    connect(&services_.transfer, &ITransferEngine::failed, this, [this](const QString& message) {
        if (stopping_) {
            return;
        }
        // Transfers in flight died with the engine; they resume once it is back.
        for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
            if (it->engine != DownloadEngine::Native) {
                continue;
            }
            if (const auto live = live_.find(it.key()); live != live_.end()) {
                live->gid.clear();
            }
            if (it->state == TaskState::Downloading) {
                retryLater(it.key(), TaskIssue::Engine, message);
            }
        }
        QTimer::singleShot(services_.engineRestartDelay, this, [this] {
            if (!stopping_ && hasPendingNativeWork()) {
                ensureTransferEngineStarted();
            }
        });
    });
}

DownloadManager::~DownloadManager() {
    for (auto& live : live_) {
        if (live.cancel) {
            live.cancel->store(true);
        }
    }
}

bool DownloadManager::isNative(api::Provider provider) {
    return provider == api::Provider::Mega || provider == api::Provider::Pixeldrain ||
           provider == api::Provider::TransferIt;
}

void DownloadManager::start(bool transfers) {
    if (started_) {
        return;
    }
    started_ = true;
    transfers_enabled_ = transfers;
    Plan plan;
    QList<PendingJdCancel> migrated_jd_cancels;
    QStringList legacy_staging_to_drop;
    const auto startup_now = currentUtcTime();
    if (auto all = services_.repository.all()) {
        const auto& now = startup_now;
        for (auto task : *all) {
            bool changed = false;
            // Migrate legacy tasks left stuck in Failed + Cancelación pendiente before silent
            // offline JD cancellation existed: remove them visibly and drain silently on reconnect.
            if (transfers_enabled_ && task.state == TaskState::Failed && task.beingCancelled() &&
                task.again == Again::No) {
                if (task.engineJobId > 0) {
                    const auto pending = pendingCancelFrom(task, now);
                    if (isValidPendingJdTarget(pending)) {
                        migrated_jd_cancels.append(pending);
                    }
                } else if (!task.engineDestination.isEmpty()) {
                    legacy_staging_to_drop.append(task.engineDestination);
                }
                task.engineSubmission.clear();
                task.engineJobId = 0;
                task.engineLinkIds.clear();
                task.enginePhase.clear();
                task.state = TaskState::Cancelled;
                task.held = false;
                task.forced = false;
                task.bytesPerSecond = 0;
                task.issue = TaskIssue::None;
                task.issueDetail.clear();
                task.finishedAt = now;
                changed = true;
            }
            // Nothing transfers after a restart: what was in progress goes back in line.
            if (transfers_enabled_ &&
                (task.state == TaskState::Resolving || task.state == TaskState::Downloading ||
                 task.state == TaskState::Verifying)) {
                task.state = TaskState::Queued;
                changed = true;
            }
            // Earlier versions called a transfer cut by its server "network", as if AnimeHub had
            // no connection: one with a server was cut by that server.
            if (task.issue == TaskIssue::Network && task.provider) {
                task.issue = TaskIssue::Connection;
            }
            // A wait that ended while AnimeHub was closed is over: the task is back in line, and
            // no page says it tries again at a time already gone.
            if (task.state == TaskState::Waiting && task.retryAt.isValid() && task.retryAt <= now) {
                // What it waited for is over: no text may still say it.
                task.state = TaskState::Queued;
                task.issue = TaskIssue::None;
                task.issueDetail.clear();
                task.issueProvider.reset();
                changed = true;
            }
            tasks_.insert(task.id, task);
            syncEpisodeIndex(task);
            if (changed) {
                edit(plan, task.id);
            }
            if (task.beingCancelled() && task.origin == TaskOrigin::Automatic &&
                task.again == Again::No) {
                withdrawn_.insert(task.id, {}); // it leaves no row, as when it was withdrawn
            }
            // A quota outlives a restart: what waits for it says until when its server is out.
            if (waitsForMega(task) && task.retryAt > now && task.retryAt > mega_until_) {
                mega_until_ = task.retryAt;
                mega_until_known_ = task.issueDetail == kMegaStatedTime;
            } else if (waitsForTransferIt(task) && task.retryAt > now &&
                       task.retryAt > transfer_it_until_) {
                transfer_it_until_ = task.retryAt;
            }
        }
    }
    if (transfers_enabled_) {
        // Earlier versions numbered every task on its own, across the series: those go by number.
        const auto scattered = scatteredSeries(line());
        planOrder(plan, seriesOrder(), [&scattered](const QString& slug, QList<Task>& episodes) {
            if (scattered.contains(slug)) {
                std::ranges::sort(episodes, {}, &Task::number);
            }
        });
        QList<PendingJdCancel> expired_or_invalid_jd_cancels;
        if (auto pending = services_.repository.pendingJdCancels()) {
            for (const auto& item : *pending) {
                if (!isValidPendingJdTarget(item) || isExpiredPendingJdCancel(item, startup_now)) {
                    qWarning("download queue: dropping invalid or expired pending JDownloader "
                             "cancel for job %lld on startup",
                             static_cast<long long>(item.engineJobId));
                    expired_or_invalid_jd_cancels.append(item);
                    continue;
                }
                pending_jd_cancels_.insert(keyOf(item), PendingJdLive{.item = item});
            }
        } else {
            qWarning("download queue: %s", qPrintable(pending.error().message));
        }
        if (!migrated_jd_cancels.isEmpty() || !expired_or_invalid_jd_cancels.isEmpty()) {
            keep({.changed = plan.tasks.values(),
                  .addPendingJdCancels = migrated_jd_cancels,
                  .removePendingJdCancels = expired_or_invalid_jd_cancels});
            for (const auto& task : std::as_const(plan.tasks)) {
                tasks_[task.id] = task;
                syncEpisodeIndex(task);
            }
            syncForcedActiveCount(false);
        } else {
            storeAll(plan.tasks.values(), false);
        }
        for (const auto& item : std::as_const(migrated_jd_cancels)) {
            const auto key = keyOf(item);
            if (!pending_jd_cancels_.contains(key)) {
                pending_jd_cancels_.insert(key, PendingJdLive{.item = item});
            }
        }
        disks_.start(settings_().directory);
        for (const auto& destination : std::as_const(legacy_staging_to_drop)) {
            dropStagingIfUnused(destination);
        }
    }
    syncForcedActiveCount(false);
    emit loaded();
    if (transfers_enabled_) {
        // Taken out of the queue right before closing: their partial files go now.
        if (auto abandoned = services_.repository.abandoned()) {
            QSet<QString> in_line; // asked for again since: they are its files
            for (const auto& task : std::as_const(tasks_)) {
                if (inLine(task)) {
                    in_line.insert(task.targetPath);
                }
            }
            const auto again = std::ranges::stable_partition(
                *abandoned, [&in_line](const AbandonedPartials& left) {
                    return !in_line.contains(left.target);
                });
            settlePartials({again.begin(), again.end()});
            abandoned->erase(again.begin(), again.end());
            discardPartials(*abandoned);
        } else {
            qWarning("download queue: %s", qPrintable(abandoned.error().message));
        }
    }
    evaluateScheduleInternal(currentLocalTime());
    if (!transfers_enabled_)
        return;
    if (hasPendingNativeWork()) {
        ensureTransferEngineStarted();
    }
    unsettled_.clear();
    QHash<QString, QStringList> folders;
    for (const auto& task : std::as_const(tasks_)) {
        if (inLine(task) && task.state != TaskState::Failed) {
            const auto folder = folderOf(task);
            folders[disks_.placeOf(folder)].append(folder);
            unsettled_.insert(folder);
        }
    }
    const auto late = std::make_shared<bool>(false);
    for (auto [place, inside] : folders.asKeyValueRange()) {
        inside.removeDuplicates();
        disks_.requests().ask(
            {.who = this, .paths = {.folders = inside}, .act = [this, inside, late] {
                 for (const auto& folder : inside) {
                     unsettled_.remove(folder);
                 }
                 settle(inside);
                 if (*late) {
                     pump();
                 }
             }});
    }
    *late = true;
    pump();
    if (!pending_jd_cancels_.isEmpty()) {
        drainPendingJdCancels();
    }
}

// A file of its name on another disk is not its own.
void DownloadManager::settle(const QStringList& folders) {
    disks_.lookAgain();
    QList<std::pair<qint64, QString>> complete_files;
    for (const auto& task : std::as_const(tasks_)) {
        if (!inLine(task) || task.state == TaskState::Failed || !folders.contains(folderOf(task)) ||
            diskAway(task)) {
            continue;
        }
        if (const auto path = finishedFile(task, task.bytesTotal)) {
            complete_files.append({task.id, *path});
        }
    }
    for (const auto& [id, path] : std::as_const(complete_files)) {
        finish(id, path);
    }
}

void DownloadManager::shutdown(std::function<void()> done, bool save_session) {
    if (!transfers_enabled_) {
        stopping_ = true;
        done();
        return;
    }
    stopping_ = true;
    disks_.requests().drop();
    poll_timer_.stop();
    jd_poll_timer_.stop();
    jd_cancel_timer_.stop();
    wake_timer_.stop();
    save_retry_timer_.stop();
    bool had_native_transfer = false;
    for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
        const auto live = live_.find(it.key());
        if (live != live_.end() && live->cancel) {
            live->cancel->store(true);
        }
        if (it->engine == DownloadEngine::Native &&
            (it->state == TaskState::Downloading ||
             ((it->state == TaskState::Paused || it->state == TaskState::Queued) &&
              live != live_.end() && !live->gid.isEmpty()))) {
            had_native_transfer = true;
        }
        if (it->state == TaskState::Downloading || it->state == TaskState::Resolving ||
            it->state == TaskState::Verifying) {
            it->state = TaskState::Queued; // picked up again on the next start
            unsaved_.insert(it.key());
        }
    }
    // Also the last chance for what could not be saved while running.
    flush(true);
    services_.transfer.shutdown(std::move(done), had_native_transfer && save_session);
}

void DownloadManager::reconcileConcurrency() {
    pump();
}

void DownloadManager::evaluateSchedule() {
    if (stopping_) {
        return;
    }
    if (!started_ || !transfers_enabled_) {
        evaluateScheduleInternal(currentLocalTime());
        return;
    }
    pump();
}

bool DownloadManager::queueRunning() const {
    return queue_running_;
}

bool DownloadManager::scheduleBlocked() const {
    return schedule_blocked_;
}

bool DownloadManager::scheduleAllowsNormal() const {
    return !schedule_blocked_;
}

QDateTime DownloadManager::nextScheduleStart() const {
    return next_schedule_start_;
}

bool DownloadManager::scheduleStopsWithin(qint64 seconds) const {
    const auto end = currentLocalTime().addSecs(seconds);
    // What goes before its hours goes on into them: it is their end that stops it.
    for (auto change = next_schedule_change_; change.isValid() && change < end;) {
        const auto then = evaluate(last_schedule_, change);
        if (!then.allowed) {
            return true;
        }
        change = then.nextChangeLocal;
    }
    return false;
}

bool DownloadManager::scheduleOverridden() const {
    return schedule_overridden_;
}

int DownloadManager::heldCount() const {
    return static_cast<int>(std::ranges::count_if(tasks_, &Task::held));
}

int DownloadManager::forcedActiveCount() const {
    return static_cast<int>(std::ranges::count_if(tasks_, [](const Task& task) {
        return task.forced &&
               (task.state == TaskState::Resolving || task.state == TaskState::Downloading ||
                task.state == TaskState::Verifying);
    }));
}

QDateTime DownloadManager::currentLocalTime() const {
    return services_.nowLocal ? services_.nowLocal() : QDateTime::currentDateTime();
}

QDateTime DownloadManager::currentUtcTime() const {
    return services_.nowUtc ? services_.nowUtc() : QDateTime::currentDateTimeUtc();
}

void DownloadManager::syncForcedActiveCount(bool announce) {
    const int active = forcedActiveCount();
    if (active != last_forced_active_) {
        last_forced_active_ = active;
        if (announce) {
            emit queueStateChanged();
        }
    }
}

void DownloadManager::holdNormalTasksForSchedule() {
    struct PlannedHold {
        Task task;
        bool wasDownloading = false;
    };
    QList<PlannedHold> planned;
    QList<Task> to_save;
    for (const auto id : tasks_.keys()) {
        const auto it = tasks_.constFind(id);
        if (it == tasks_.cend() || it->forced || it->handedOver()) {
            continue;
        }
        if (it->state != TaskState::Downloading && it->state != TaskState::Resolving) {
            continue;
        }
        Task next = *it;
        next.bytesPerSecond = 0;
        next.state = TaskState::Queued;
        planned.append({next, it->state == TaskState::Downloading});
        to_save.append(next);
    }
    if (to_save.isEmpty()) {
        return;
    }
    // The window closing lowers activity: it holds the tasks even if the queue cannot be saved.
    keep({.changed = to_save});
    for (const auto& item : planned) {
        const auto id = item.task.id;
        if (item.wasDownloading) {
            if (const auto live = live_.find(id); live != live_.end() && !live->gid.isEmpty()) {
                services_.transfer.pause(live->gid);
            }
        } else {
            ++live_[id].generation;
        }
        tasks_[id] = item.task;
        syncEpisodeIndex(tasks_[id]);
    }
    for (const auto& item : planned) {
        emit taskChanged(item.task.id);
    }
    syncForcedActiveCount();
}

void DownloadManager::evaluateScheduleInternal(const QDateTime& now_local) {
    const auto schedule = settings_().schedule;
    const bool schedule_edited = has_last_schedule_ && (schedule != last_schedule_);
    last_schedule_ = schedule;
    has_last_schedule_ = true;

    const bool prev_blocked = schedule_blocked_;
    const QDateTime prev_next_start = next_schedule_start_;
    const bool prev_overridden = schedule_overridden_;

    const auto eval = evaluate(schedule, now_local);

    if (schedule_edited) {
        schedule_overridden_ = false;
        schedule_override_until_ = {};
        if (schedule.mode != ScheduleMode::StartAt ||
            schedule.startAtUtc != last_expired_one_shot_) {
            one_shot_expired_notified_ = false;
            last_expired_one_shot_ = {};
        }
    }

    if (eval.allowed) {
        schedule_overridden_ = false;
        schedule_override_until_ = {};
    } else if (schedule_overridden_ && schedule_override_until_.isValid() &&
               now_local >= schedule_override_until_) {
        // Crossed the boundary the override targeted (e.g. woke up after sleep).
        schedule_overridden_ = false;
        schedule_override_until_ = {};
    }

    schedule_blocked_ = !eval.allowed && !schedule_overridden_;
    next_schedule_start_ = eval.allowed ? QDateTime() : eval.nextAllowedLocal;
    next_schedule_change_ = eval.nextChangeLocal;

    bool emit_expired = false;
    if (eval.oneShotExpired && schedule.mode == ScheduleMode::StartAt) {
        if (!one_shot_expired_notified_ || last_expired_one_shot_ != schedule.startAtUtc) {
            one_shot_expired_notified_ = true;
            last_expired_one_shot_ = schedule.startAtUtc;
            emit_expired = true;
        }
    } else {
        one_shot_expired_notified_ = false;
    }

    if (schedule_blocked_ && started_ && transfers_enabled_) {
        holdNormalTasksForSchedule();
    }

    if (schedule_blocked_ != prev_blocked || next_schedule_start_ != prev_next_start ||
        schedule_overridden_ != prev_overridden) {
        emit scheduleStateChanged();
    }
    if (emit_expired) {
        emit oneShotScheduleExpired();
    }
}

void DownloadManager::setQueueRunning(bool running, bool override_schedule) {
    if (stopping_ || (started_ && !transfers_enabled_)) {
        return;
    }
    if (started_ && transfers_enabled_) {
        QList<qint64> ids;
        if (!running) {
            for (const auto id : tasks_.keys()) {
                const auto it = tasks_.constFind(id);
                if (it != tasks_.cend() && !it->forced &&
                    (it->state == TaskState::Downloading || it->state == TaskState::Resolving)) {
                    ids.append(id);
                }
            }
            pauseBatch(ids, Stop::WithAll); // applies even when it cannot be saved
        } else {
            for (const auto id : tasks_.keys()) {
                const auto it = tasks_.constFind(id);
                if (it != tasks_.cend() && it->state == TaskState::Paused && it->pausedWithAll) {
                    ids.append(id);
                }
            }
            if (!resumeBatch(ids)) {
                return;
            }
        }
    }

    const bool was_running = queueRunning();
    queue_running_ = running;
    const bool queue_changed = (was_running != queueRunning());

    bool schedule_changed = false;
    if (!running) {
        if (schedule_overridden_) {
            schedule_overridden_ = false;
            schedule_override_until_ = {};
            const auto eval = evaluate(settings_().schedule, currentLocalTime());
            schedule_blocked_ = !eval.allowed;
            next_schedule_start_ = eval.allowed ? QDateTime() : eval.nextAllowedLocal;
            next_schedule_change_ = eval.nextChangeLocal;
            schedule_changed = true;
        }
    } else if (override_schedule) {
        const auto now_local = currentLocalTime();
        const auto schedule = settings_().schedule;
        last_schedule_ = schedule;
        has_last_schedule_ = true;
        const auto eval = evaluate(schedule, now_local);
        if (!eval.allowed) {
            if (!schedule_overridden_ || schedule_blocked_ ||
                schedule_override_until_ != eval.nextAllowedLocal) {
                schedule_overridden_ = true;
                schedule_override_until_ = eval.nextAllowedLocal;
                schedule_blocked_ = false;
                next_schedule_start_ = eval.nextAllowedLocal;
                next_schedule_change_ = eval.nextChangeLocal;
                schedule_changed = true;
            }
        }
    }

    if (queue_changed) {
        emit queueStateChanged();
    }
    if (schedule_changed) {
        emit scheduleStateChanged();
    }
    if (started_ && transfers_enabled_) {
        pump();
    }
}

void DownloadManager::clearScheduleOverride() {
    if (stopping_ || (started_ && !transfers_enabled_)) {
        return;
    }
    if (!schedule_overridden_) {
        return;
    }
    schedule_overridden_ = false;
    schedule_override_until_ = {};
    if (started_ && transfers_enabled_) {
        pump();
    } else {
        evaluateScheduleInternal(currentLocalTime());
    }
}

void DownloadManager::forceTask(qint64 id) {
    forceBatch({id});
    pump();
}

void DownloadManager::forceSeries(const QString& slug) {
    forceSeries(QStringList{slug});
}

void DownloadManager::forceSeries(const QStringList& slugs) {
    forceBatch(idsOf(slugs));
    pump();
}

void DownloadManager::forceBatch(const QList<qint64>& ids) {
    if (!transfers_enabled_ || stopping_) {
        return;
    }
    for (const auto id : ids) {
        askAgain(id, TaskOrigin::Manual, false, true);
    }
    act([this, &ids](bool resume) {
        Plan plan;
        for (const auto id : ids) {
            planForce(plan, id, resume);
        }
        return plan;
    });
    for (const auto id : ids) {
        emit askedFor(id);
    }
}

void DownloadManager::planForce(Plan& plan, qint64 id, bool resume) const {
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || !inLine(*it)) {
        return;
    }
    switch (it->state) {
    case TaskState::Failed:
    case TaskState::Waiting:
        if (it->unconfirmed()) {
            return;
        }
        planRetry(plan, id);
        break;
    case TaskState::Paused:
        if (!resume) {
            return;
        }
        planResume(plan, id);
        break;
    default:
        if (it->forced || it->beingCancelled()) {
            return;
        }
        break;
    }
    edit(plan, id).forced = true;
}

Task& DownloadManager::edit(Plan& plan, qint64 id) const {
    auto it = plan.tasks.find(id);
    if (it == plan.tasks.end()) {
        it = plan.tasks.insert(id, tasks_.value(id));
    }
    return *it;
}

QList<Task> DownloadManager::tasks() const {
    QList<Task> done;
    for (const auto& task : tasks_) {
        if (!inLine(task)) {
            done.append(task);
        }
    }
    std::ranges::sort(done,
                      [](const Task& a, const Task& b) { return a.finishedAt > b.finishedAt; });
    return line() + line(true) + done;
}

QList<Task> DownloadManager::line(bool held) const {
    QList<Task> line;
    for (const auto& task : tasks_) {
        if (inLine(task) && task.held == held) {
            line.append(task);
        }
    }
    sortByQueue(line);
    return line;
}

// A series takes the place of its earliest task in line, those held apart. Inside it, episodes go
// by number, or by their own place once someone put them in another order.
void DownloadManager::sortByQueue(QList<Task>& tasks) const {
    const bool held = !tasks.isEmpty() && tasks.first().held;
    QHash<QString, qint64> places;
    for (const auto& task : tasks_) {
        if (!inLine(task) || task.held != held) {
            continue;
        }
        const auto place = places.find(task.slug);
        if (place == places.end()) {
            places.insert(task.slug, task.queueOrder);
        } else if (task.queueOrder < *place) {
            *place = task.queueOrder;
        }
    }
    struct Placed {
        qint64 series = 0;
        qsizetype index = 0;
    };
    QList<Placed> order;
    order.reserve(tasks.size());
    for (qsizetype index = 0; index < tasks.size(); ++index) {
        const auto& task = tasks.at(index);
        order.append({.series = places.value(task.slug, task.queueOrder), .index = index});
    }
    std::ranges::sort(order, [&tasks](const Placed& a, const Placed& b) {
        const auto& left = tasks.at(a.index);
        const auto& right = tasks.at(b.index);
        return std::tie(a.series, left.slug, left.queueOrder, left.number, left.id) <
               std::tie(b.series, right.slug, right.queueOrder, right.number, right.id);
    });
    QList<Task> sorted;
    sorted.reserve(tasks.size());
    for (const auto& placed : std::as_const(order)) {
        sorted.append(std::move(tasks[placed.index]));
    }
    tasks = std::move(sorted);
}

QStringList DownloadManager::seriesOrder() const {
    QStringList order;
    for (const auto& task : line()) {
        if (order.isEmpty() || order.constLast() != task.slug) {
            order.append(task.slug);
        }
    }
    return order;
}

// Numbers the series 1, 2, 3... as in `order`. The episodes of a series share its number while
// they go by number: a new one takes it and finds its place. In another order each has its own,
// and placeNew() puts a new one last. A new series takes a higher one: it goes last.
void DownloadManager::planOrder(
    Plan& plan, const QStringList& order,
    const std::function<void(const QString&, QList<Task>&)>& arrange) const {
    QHash<QString, QList<Task>> series;
    for (const auto& task : line()) {
        series[task.slug].append(task);
    }
    qint64 place = 0;
    for (const auto& slug : order) {
        auto episodes = series.take(slug);
        if (episodes.isEmpty()) {
            continue;
        }
        if (arrange) {
            arrange(slug, episodes);
        }
        const bool by_number = std::ranges::is_sorted(episodes, {}, &Task::number);
        ++place;
        for (qsizetype index = 0; index < episodes.size(); ++index) {
            if (index > 0 && !by_number) {
                ++place;
            }
            if (episodes.at(index).queueOrder != place) {
                edit(plan, episodes.at(index).id).queueOrder = place;
            }
        }
    }
}

void DownloadManager::placeNew(const QString& slug, const QList<Task>& added) {
    QSet<qint64> fresh;
    for (const auto& task : added) {
        fresh.insert(task.id);
    }
    auto before = line();
    before.removeIf([&](const Task& task) { return task.slug != slug || fresh.contains(task.id); });
    // By number, they are where they go already.
    if (fresh.isEmpty() || std::ranges::is_sorted(before, {}, &Task::number)) {
        return;
    }
    act([&](bool) {
        Plan plan;
        planOrder(plan, seriesOrder(), [&](const QString& series, QList<Task>& episodes) {
            if (series == slug) {
                std::ranges::stable_partition(
                    episodes, [&fresh](const Task& task) { return !fresh.contains(task.id); });
            }
        });
        return plan;
    });
}

QList<qint64> DownloadManager::idsOf(const QStringList& slugs) const {
    const QSet<QString> asked(slugs.cbegin(), slugs.cend());
    QList<qint64> ids;
    for (const auto& task : tasks_) {
        if (!task.held && asked.contains(task.slug)) {
            ids.append(task.id);
        }
    }
    return ids;
}

std::optional<Task> DownloadManager::task(qint64 id) const {
    const auto it = tasks_.find(id);
    return it == tasks_.end() ? std::nullopt : std::optional<Task>(*it);
}

bool DownloadManager::hasPendingNativeWork() const {
    const bool normal_allowed = queueRunning() && scheduleAllowsNormal();
    return std::ranges::any_of(tasks_, [normal_allowed](const Task& task) {
        if (task.engine != DownloadEngine::Native) {
            return false;
        }
        if (task.state == TaskState::Resolving || task.state == TaskState::Downloading ||
            task.state == TaskState::Verifying) {
            return true;
        }
        if (task.state == TaskState::Queued || task.state == TaskState::Waiting) {
            return task.forced || normal_allowed;
        }
        return false;
    });
}

void DownloadManager::ensureTransferEngineStarted() {
    if (!transfers_enabled_ || stopping_) {
        return;
    }
    if (!services_.transfer.isActive()) {
        services_.transfer.start();
    }
}

void DownloadManager::syncEpisodeIndex(const Task& task) {
    const double key = task.number == 0.0 ? 0.0 : task.number;
    if (inLine(task)) {
        auto& ids = active_by_episode_[task.slug][key];
        if (!ids.contains(task.id)) {
            ids.append(task.id);
        }
    } else {
        removeFromEpisodeIndex(task);
    }
}

void DownloadManager::removeFromEpisodeIndex(const Task& task) {
    const auto by_slug = active_by_episode_.find(task.slug);
    if (by_slug == active_by_episode_.end()) {
        return;
    }
    const double key = task.number == 0.0 ? 0.0 : task.number;
    const auto by_number = by_slug->find(key);
    if (by_number == by_slug->end()) {
        return;
    }
    by_number->removeAll(task.id);
    if (by_number->isEmpty()) {
        by_slug->erase(by_number);
        if (by_slug->isEmpty()) {
            active_by_episode_.erase(by_slug);
        }
    }
}

std::optional<Task> DownloadManager::activeTaskFor(const QString& slug, double number) const {
    const auto by_slug = active_by_episode_.constFind(slug);
    if (by_slug == active_by_episode_.cend()) {
        return std::nullopt;
    }
    const double key = number == 0.0 ? 0.0 : number;
    const auto by_number = by_slug->constFind(key);
    if (by_number == by_slug->cend()) {
        return std::nullopt;
    }
    for (const auto id : *by_number) {
        const auto it = tasks_.constFind(id);
        if (it != tasks_.cend() && inLine(*it)) {
            return *it;
        }
    }
    return std::nullopt;
}

std::optional<DownloadManager::MegaQuota> DownloadManager::megaQuota() const {
    return megaBlocked()
               ? std::optional(MegaQuota{.until = mega_until_, .known = mega_until_known_})
               : std::nullopt;
}

bool DownloadManager::megaBlocked() const {
    return mega_until_.isValid() && currentUtcTime() < mega_until_;
}

bool DownloadManager::transferItBlocked() const {
    return transfer_it_until_.isValid() && currentUtcTime() < transfer_it_until_;
}

void DownloadManager::transferItOverQuota(std::optional<std::chrono::seconds> time_left) {
    if (!time_left && transferItBlocked())
        return;
    transfer_it_until_ = currentUtcTime().addSecs(
        time_left ? time_left->count()
                  : std::chrono::duration_cast<std::chrono::seconds>(kQuotaWait).count());
    // What waits for transfer.it tries again when it frees; MEGA's waits keep their own time.
    QList<Task> batch;
    for (const auto& task : std::as_const(tasks_)) {
        if (waitsForTransferIt(task)) {
            batch.append(task);
            batch.last().retryAt = transfer_it_until_;
        }
    }
    storeAll(batch);
    pump();
}

void DownloadManager::megaOverQuota(std::optional<std::chrono::seconds> time_left) {
    // A later failure without a time keeps the one MEGA stated, or the retry already set.
    if (!time_left && megaBlocked()) {
        return;
    }
    mega_until_ = currentUtcTime().addSecs(
        time_left ? time_left->count()
                  : std::chrono::duration_cast<std::chrono::seconds>(kQuotaWait).count());
    mega_until_known_ = time_left.has_value();
    // What waits for MEGA tries again when it frees; transfer.it's waits keep their own time.
    QList<Task> batch;
    for (const auto& task : std::as_const(tasks_)) {
        if (waitsForMega(task)) {
            Task next = task;
            next.retryAt = mega_until_;
            next.issueDetail = mega_until_known_ ? kMegaStatedTime : QString();
            batch.append(next);
        }
    }
    storeAll(batch);
    emit megaQuotaChanged();
    pump();
}

std::expected<qint64, QString> DownloadManager::enqueue(const QString& slug, double number,
                                                        const QString& anime_title,
                                                        TaskOrigin origin, EnqueuePolicy policy) {
    if (!transfers_enabled_)
        return std::unexpected(QStringLiteral("Las descargas están desactivadas en este perfil."));
    const auto settings = settings_();
    const bool held = holdsAdded(origin, policy, settings);
    if (!settleEpisodes(slug, {number})) {
        return std::unexpected(kQueueNotSaved);
    }
    if (const auto existing = activeTaskFor(slug, number)) {
        if (policy == EnqueuePolicy::Force) {
            forceTask(existing->id);
            return existing->id;
        }
        askAgain(existing->id, origin, held, false);
        if (origin == TaskOrigin::Manual) {
            emit askedFor(existing->id);
        }
        if (existing->state == TaskState::Failed || existing->state == TaskState::Paused) {
            act([this, id = existing->id, origin, held](bool resume) {
                Plan plan;
                planAgain(plan, id, resume, origin, held);
                return plan;
            });
            pump();
        }
        return existing->id;
    }
    if (!reachable(settings.directory)) {
        return std::unexpected(QStringLiteral("La carpeta de descargas no está disponible."));
    }
    const auto folder = folderFor(slug, anime_title, settings.directory);
    if (!folder)
        return std::unexpected(folder.error());
    const bool forced = (policy == EnqueuePolicy::Force);
    const auto replaced = completedOf(slug, {number});
    auto created = services_.repository.create(
        slug, number, anime_title, audioFor(slug, settings), origin,
        util::downloadBasePath(*folder, anime_title, number), settings.engine,
        settings.jdEndpoint.toString(), settings.jdDeviceId, forced, {.removed = replaced}, held);
    if (!created) {
        return std::unexpected(created.error().message);
    }
    dropRows(replaced);
    tasks_.insert(created->id, *created);
    syncEpisodeIndex(*created);
    emit taskAdded(created->id);
    placeNew(slug, {*created});
    pump();
    return created->id;
}

api::Audio DownloadManager::audioFor(const QString& slug, const DownloadSettings& settings) const {
    const auto anime = services_.library.anime(slug);
    return anime && *anime ? (*anime)->audio.value_or(settings.audio) : settings.audio;
}

std::expected<Enqueued, QString>
DownloadManager::enqueueMany(const QString& slug, const QList<double>& numbers,
                             const QString& anime_title, TaskOrigin origin,
                             const QString& sourceRequestId,
                             std::optional<DownloadSettings> fixedSettings, EnqueuePolicy policy) {
    if (!transfers_enabled_)
        return std::unexpected(QStringLiteral("Las descargas están desactivadas en este perfil."));
    auto wanted = numbers;
    std::ranges::sort(wanted);
    wanted.erase(std::ranges::unique(wanted).begin(), wanted.end());
    const auto settings = fixedSettings.value_or(settings_());
    const bool forced = (policy == EnqueuePolicy::Force);
    if (!settleEpisodes(slug, wanted)) {
        return std::unexpected(kQueueNotSaved);
    }
    if (!sourceRequestId.isEmpty()) {
        if (settings.directory.isEmpty())
            return std::unexpected(
                QStringLiteral("La solicitud no tiene un destino local fijado."));
        const auto folder = folderFor(slug, anime_title, settings.directory);
        if (!folder)
            return std::unexpected(folder.error());
        QList<std::pair<double, QString>> episodes;
        for (const auto number : wanted)
            episodes.append({number, util::downloadBasePath(*folder, anime_title, number)});
        const auto delivered = services_.repository.remoteTaskIds(sourceRequestId);
        if (!delivered)
            return std::unexpected(delivered.error().message);
        // Never held: it is wanted now, whatever this device does with what is added here.
        auto created = services_.repository.createMany(
            slug, episodes, anime_title, audioFor(slug, settings), origin, settings.engine,
            settings.jdEndpoint.toString(), settings.jdDeviceId, sourceRequestId, forced);
        if (!created)
            return std::unexpected(created.error().message);
        auto ids = services_.repository.remoteTaskIds(sourceRequestId);
        if (!ids)
            return std::unexpected(ids.error().message);
        if (!created->isEmpty()) {
            QList<double> created_numbers;
            created_numbers.reserve(created->size());
            for (const auto& task : *created) {
                created_numbers.append(task.number);
            }
            const auto replaced = completedOf(slug, created_numbers);
            keep({.removed = replaced});
            dropRows(replaced);
        }
        QList<qint64> known;
        for (const auto id : *ids) {
            if (tasks_.contains(id)) {
                known.append(id);
                continue;
            }
            const auto saved = services_.repository.task(id);
            if (!saved)
                return std::unexpected(saved.error().message);
            if (*saved) {
                tasks_.insert(id, **saved);
                syncEpisodeIndex(**saved);
                emit taskAdded(id);
            }
        }
        placeNew(slug, *created);
        // Left for later here, it starts too; not when the same request comes again.
        auto released = known;
        released.removeIf(
            [&](qint64 id) { return delivered->contains(id) || !tasks_.value(id).held; });
        release(released);
        if (forced) {
            forceBatch(known);
        } else {
            for (const auto id : std::as_const(known)) {
                askAgain(id, origin, false, false);
            }
        }
        if (origin == TaskOrigin::Manual) {
            for (const auto id : std::as_const(known)) {
                emit askedFor(id);
            }
        }
        pump();
        return Enqueued{.added = static_cast<int>(created->size()),
                        .taskIds = *ids,
                        .started = std::ranges::all_of(
                            *ids, [this](qint64 id) { return goes(tasks_.value(id)); })};
    }
    const bool held = holdsAdded(origin, policy, settings);
    Enqueued result;
    QList<qint64> known;
    QList<qint64> stopped;
    QSet<qint64> waited;
    QList<double> fresh;
    for (const auto number : wanted) {
        if (const auto existing = activeTaskFor(slug, number)) {
            known.append(existing->id);
            if (askAgain(existing->id, origin, held, forced)) {
                ++result.restarted;
                result.taskIds.append(existing->id);
            }
            if (existing->state == TaskState::Failed || existing->state == TaskState::Paused) {
                stopped.append(existing->id);
            }
            if (existing->held) {
                waited.insert(existing->id);
            }
        } else {
            fresh.append(number);
        }
    }
    const auto restart = [this, &known, &stopped, forced, origin, held](bool resume) {
        Plan plan;
        for (const auto id : forced ? known : stopped) {
            if (forced) {
                planForce(plan, id, resume);
            } else {
                planAgain(plan, id, resume, origin, held);
            }
        }
        return plan;
    };
    if (fresh.isEmpty()) {
        act(restart);
    } else {
        if (!reachable(settings.directory)) {
            return std::unexpected(QStringLiteral("La carpeta de descargas no está disponible."));
        }
        const auto folder = folderFor(slug, anime_title, settings.directory);
        if (!folder)
            return std::unexpected(folder.error());
        QList<std::pair<double, QString>> episodes;
        for (const auto number : fresh) {
            episodes.append({number, util::downloadBasePath(*folder, anime_title, number)});
        }
        // The new episodes, the ones that go on and the rows they replace: all or none.
        const auto plan = restart(true);
        const auto replaced = completedOf(slug, fresh);
        auto created = services_.repository.createMany(
            slug, episodes, anime_title, audioFor(slug, settings), origin, settings.engine,
            settings.jdEndpoint.toString(), settings.jdDeviceId, {}, forced,
            {.changed = plan.tasks.values(), .removed = replaced}, held);
        if (!created) {
            return std::unexpected(created.error().message);
        }
        markWritten({.changed = plan.tasks.values()});
        dropRows(replaced);
        for (auto& task : *created) {
            tasks_.insert(task.id, task);
            syncEpisodeIndex(task);
            emit taskAdded(task.id);
            result.taskIds.append(task.id);
        }
        result.added = static_cast<int>(created->size());
        apply(plan);
        auto entered = *created; // with the ones that were held, new in line too
        for (const auto id : std::as_const(plan.released)) {
            entered.append(plan.tasks.value(id));
        }
        placeNew(slug, entered);
    }
    if (origin == TaskOrigin::Manual) {
        for (const auto id : std::as_const(known)) {
            emit askedFor(id);
        }
    }
    for (const auto id : std::as_const(stopped)) {
        if (const auto state = tasks_.value(id).state;
            state != TaskState::Failed && state != TaskState::Paused) {
            ++result.restarted;
        }
    }
    for (const auto id : forced ? known : stopped) {
        if (const auto& task = tasks_.value(id);
            forced ? task.forced && task.again == Again::No
                   : (task.held && !waited.contains(id)) ||
                         (task.state != TaskState::Failed && task.state != TaskState::Paused)) {
            result.taskIds.append(id);
        }
    }
    pump();
    result.started = std::ranges::all_of(wanted, [&](double number) {
        const auto task = activeTaskFor(slug, number);
        return !task || goes(*task);
    });
    return result;
}

bool DownloadManager::goes(const Task& task) const {
    if (task.active() && task.again != Again::No) {
        return task.again == Again::First ||
               (task.again == Again::InLine && queueRunning() && scheduleAllowsNormal());
    }
    switch (task.state) {
    case TaskState::Paused:
    case TaskState::Failed:
        return false;
    case TaskState::Queued:
    case TaskState::Waiting:
        return task.forced || task.handedOver() || (queueRunning() && scheduleAllowsNormal());
    default:
        return true;
    }
}

int DownloadManager::running(bool native) const {
    return static_cast<int>(std::ranges::count_if(tasks_, [native](const Task& task) {
        if ((task.engine == DownloadEngine::Native) != native) {
            return false;
        }
        return native
                   ? task.state == TaskState::Resolving || task.state == TaskState::Downloading ||
                         task.state == TaskState::Verifying
                   : task.state == TaskState::Resolving;
    }));
}

void DownloadManager::pump() {
    if (stopping_ || !started_ || !transfers_enabled_) {
        return;
    }
    const auto now_local = currentLocalTime();
    evaluateScheduleInternal(now_local);

    const auto now_utc = currentUtcTime();
    QDateTime next_wake_utc;
    if (mega_until_.isValid() && mega_until_ <= now_utc) {
        mega_until_ = {};
        mega_until_known_ = false;
        // JDownloader gets another chance with the next episode that needs it.
        for (auto& task : tasks_) {
            task.jdUnreachable = false;
        }
        emit megaQuotaChanged();
    } else if (mega_until_.isValid()) {
        next_wake_utc = mega_until_;
    }
    if (transfer_it_until_.isValid() && transfer_it_until_ <= now_utc) {
        transfer_it_until_ = {};
    } else if (transfer_it_until_.isValid() &&
               (!next_wake_utc.isValid() || transfer_it_until_ < next_wake_utc)) {
        next_wake_utc = transfer_it_until_;
    }
    QList<Task> woken;
    for (const auto& task : std::as_const(tasks_)) {
        if (task.state != TaskState::Waiting || waitsForDisk(task)) {
            continue;
        }
        if (!task.retryAt.isValid() || task.retryAt <= now_utc) {
            woken.append(task);
            woken.last().state = TaskState::Queued;
        } else if (!next_wake_utc.isValid() || task.retryAt < next_wake_utc) {
            next_wake_utc = task.retryAt;
        }
    }
    storeAll(woken);
    // At least once a minute: a timer may stop with the computer asleep, the wall clock does
    // not, and neither a retry wait nor a schedule boundary must outlast its time.
    std::optional<qint64> wake_delay_ms;
    const auto consider_delay = [&wake_delay_ms](qint64 ms) {
        const qint64 clamped = std::clamp<qint64>(ms, 50, 60'000);
        if (!wake_delay_ms || clamped < *wake_delay_ms) {
            wake_delay_ms = clamped;
        }
    };
    if (next_wake_utc.isValid()) {
        consider_delay(now_utc.msecsTo(next_wake_utc) + 50);
    }
    if (next_schedule_change_.isValid()) {
        const qint64 delta = now_local.msecsTo(next_schedule_change_);
        consider_delay(delta > 0 ? delta + 50 : 1000);
    }
    if (wake_delay_ms) {
        wake_timer_.start(static_cast<int>(*wake_delay_ms));
    } else {
        wake_timer_.stop();
    }

    QList<Task> diskless;
    {
        const auto current_settings = settings_();
        auto& disks = this->disks();
        const int limit = std::max(1, current_settings.maxConcurrent);
        const int forced_limit = limit + std::max(0, current_settings.maxExtraForced);
        QList<Task> queued;
        for (const auto& task : std::as_const(tasks_)) {
            if (task.state == TaskState::Queued) {
                queued.append(task);
            }
        }
        sortByQueue(queued);

        const auto start_queued = [this](const Task& task, const QString& disk) {
            const bool native = task.engine == DownloadEngine::Native;
            if (native) {
                if (const auto live = live_.find(task.id);
                    live != live_.end() && !live->gid.isEmpty()) {
                    if (live->disk == disk) {
                        services_.transfer.resume(live->gid);
                        setState(task.id, TaskState::Downloading);
                        return;
                    }
                    dropTransfer(task.id); // what it has is on the other disk
                }
            }
            resolve(task.id);
        };

        // Already handed-over JDownloader tasks are observed immediately after restart even when
        // the local queue is paused or outside a schedule window (no new hand-overs are sent).
        for (const auto& task : queued) {
            if (task.handedOver() && !unsettled_.contains(folderOf(task))) {
                resolve(task.id);
            }
        }

        // Counted again only after a start: a queue may hold a thousand tasks.
        int taken_native = running(true);
        int taken_jd = running(false);
        const auto taken = [&taken_native, &taken_jd](bool native) {
            return native ? taken_native : taken_jd;
        };
        // By folder: none while its disk sleeps, and the next one in line goes meanwhile.
        struct Checked {
            FileState state = FileState::Unknown;
            QString disk;
        };
        QHash<QString, std::optional<Checked>> states;
        const auto state_of = [&](const QString& folder) {
            if (const auto known = states.constFind(folder); known != states.cend()) {
                return *known;
            }
            const auto place = disks.placeOf(folder);
            const auto what = QStringLiteral("start in ") + place;
            const auto checked = std::make_shared<std::optional<Checked>>();
            if (!unsettled_.contains(folder) && !disks.requests().waits(this, what)) {
                const auto late = std::make_shared<bool>(false);
                disks.requests().ask({.who = this,
                                      .what = what,
                                      .paths = {.folders = {folder}},
                                      .act = [this, folder, checked, late] {
                                          if (*late) {
                                              pump();
                                          } else {
                                              *checked = Checked{.state = disks_.folder(folder),
                                                                 .disk = disks_.diskOf(folder)};
                                          }
                                      }});
                *late = true;
            }
            return *states.insert(folder, *checked);
        };
        const auto start_counted = [&](const Task& task) {
            const auto checked = state_of(folderOf(task));
            if (!checked) {
                return;
            }
            if (isAway(checked->state)) {
                diskless.append(waitingForDisk(task, checked->state));
                return;
            }
            start_queued(task, checked->disk);
            taken_native = running(true);
            taken_jd = running(false);
        };

        // Phase 1: Forced downloads run even when the queue is paused or outside the schedule
        // window (JDownloader 2 forcedOnly mode), capped at maxConcurrent + maxExtraForced.
        for (const auto& task : queued) {
            if (!task.forced || task.handedOver()) {
                continue;
            }
            const bool native = task.engine == DownloadEngine::Native;
            if (native && !services_.transfer.isReady()) {
                ensureTransferEngineStarted();
                continue;
            }
            if (taken(native) >= forced_limit) {
                continue;
            }
            start_counted(task);
        }

        // Phase 2: Normal queued downloads run only while the queue is running and the schedule
        // allows them. running(native) counts BOTH forced and normal active transfers together.
        if (queueRunning() && scheduleAllowsNormal()) {
            for (const auto& task : queued) {
                if (task.forced || task.handedOver()) {
                    continue;
                }
                const bool native = task.engine == DownloadEngine::Native;
                if (native && !services_.transfer.isReady()) {
                    ensureTransferEngineStarted();
                    continue;
                }
                if (taken(native) >= limit) {
                    continue;
                }
                start_counted(task);
            }
        }
    }
    storeAll(diskless);
    // aria2 and JDownloader are watched each at its own pace, only while they transfer.
    const auto watch = [this](QTimer& timer, bool native) {
        const bool transferring = std::ranges::any_of(tasks_, [native](const Task& task) {
            return task.state == TaskState::Downloading &&
                   (task.engine == DownloadEngine::Native) == native;
        });
        if (!transferring) {
            timer.stop();
        } else if (!timer.isActive()) {
            timer.start();
        }
    };
    watch(poll_timer_, true);
    watch(jd_poll_timer_, false);
    syncForcedActiveCount();
}

bool DownloadManager::isCurrent(qint64 id, quint64 generation, TaskState state) const {
    const auto task = tasks_.find(id);
    const auto live = live_.find(id);
    return !stopping_ && task != tasks_.end() && live != live_.end() &&
           live->generation == generation && task->state == state;
}

void DownloadManager::resolve(qint64 id) {
    auto& task = tasks_[id];
    auto& live = live_[id];
    ++live.generation;
    task.state = TaskState::Resolving;
    task.issue = TaskIssue::None;
    task.issueDetail.clear();
    task.issueProvider.reset();
    task.excludedServers.clear();
    store(task);
    const bool refresh = std::exchange(live.refresh, false);
    live.fresh = false;

    if (task.handedOver()) {
        task.state = TaskState::Downloading;
        store(task);
        pollJd(id);
        return;
    }
    task.detour = TaskIssue::None;
    const auto settings = settings_();
    // What JDownloader does not have yet goes to the one the settings name now.
    if (task.engine != DownloadEngine::Native)
        connectJd(id, settings);
    const bool with_jd = task.engine != DownloadEngine::Native ||
                         (jdRoute(settings) != DownloadEngine::Native && !task.jdUnreachable);
    // Only the servers the user enabled: MEGA and Pixeldrain first, as AnimeHub downloads them;
    // the rest only JDownloader can.
    QList<api::Provider> providers;
    for (const bool native : {true, false}) {
        for (const auto provider : settings.providers) {
            if (isNative(provider) == native && (native || with_jd) &&
                !providers.contains(provider)) {
                providers.append(provider);
            }
        }
    }
    if (providers.isEmpty()) {
        fail(id, TaskIssue::NoSource);
        return;
    }
    const auto generation = live.generation;
    auto asked = providers;
    for (const auto provider : kKnownProviders) {
        if (!asked.contains(provider)) {
            asked.append(provider);
        }
    }
    services_.api.resolve(
        task.slug,
        {.episodeNumbers = {task.number},
         .audio = task.audio,
         .providers = asked,
         .refresh = refresh},
        this, [this, id, generation, providers](const api::Result<api::Resolution>& result) {
            if (!isCurrent(id, generation, TaskState::Resolving)) {
                return;
            }
            if (!result) {
                const auto& error = result.error();
                switch (error.kind) {
                case api::ApiError::Kind::RateLimited:
                    wait(id, TaskIssue::RateLimited,
                         currentUtcTime().addSecs(std::max(error.retryAfter, 30s).count()));
                    return;
                case api::ApiError::Kind::NotFound:
                case api::ApiError::Kind::Contract:
                    fail(id, TaskIssue::NoSource, error.message);
                    return;
                default:
                    retryLater(id, TaskIssue::Network, error.message);
                    return;
                }
            }
            QList<api::ResolvedLink> candidates;
            for (const auto& episode : result->value.episodes) {
                for (const auto provider : providers) {
                    for (const auto& link : episode.links) {
                        if (link.provider == provider) {
                            candidates.append(link);
                        }
                    }
                }
            }
            // What the settings leave out may be the only way, now or once the rest fail.
            auto& excluded = tasks_[id].excludedServers;
            for (const auto& episode : result->value.episodes) {
                for (const auto& link : episode.links) {
                    if (!providers.contains(link.provider) && !excluded.contains(link.provider)) {
                        excluded.append(link.provider);
                    }
                }
            }
            if (candidates.isEmpty()) {
                fail(id, TaskIssue::NoSource);
                return;
            }
            // Bytes already on disk from one server: that server goes first, so they are kept.
            if (const auto& task = tasks_[id];
                task.engine == DownloadEngine::Native && task.bytesDone > 0 && task.provider) {
                std::ranges::stable_partition(candidates, [&task](const api::ResolvedLink& link) {
                    return link.provider == *task.provider;
                });
            }
            tryCandidate(id, generation, candidates, 0, TaskIssue::NoSource);
        });
}

void DownloadManager::tryCandidate(qint64 id, quint64 generation,
                                   QList<api::ResolvedLink> candidates, int index,
                                   TaskIssue last_issue) {
    if (tasks_[id].engine != DownloadEngine::Native) {
        submitJd(id, candidates.mid(index));
        return;
    }
    // Nothing else to try: an episode a quota holds waits until the first of the quotas of its
    // own servers frees, and the wait names that server.
    const auto give_up = [this, id, &candidates](TaskIssue issue) {
        const auto offers = [&candidates](api::Provider provider) {
            return std::ranges::any_of(candidates, [provider](const api::ResolvedLink& link) {
                return link.provider == provider;
            });
        };
        const bool mega = issue == TaskIssue::Quota && megaBlocked() && offers(api::Provider::Mega);
        const bool transfer_it =
            issue == TaskIssue::Quota && transferItBlocked() && offers(api::Provider::TransferIt);
        if (mega && (!transfer_it || mega_until_ <= transfer_it_until_)) {
            wait(id, TaskIssue::Quota, mega_until_,
                 mega_until_known_ ? kMegaStatedTime : QString());
        } else if (transfer_it) {
            wait(id, TaskIssue::Quota, transfer_it_until_, kTransferItQuota);
        } else {
            fail(id, issue);
        }
    };
    if (index >= candidates.size()) {
        give_up(last_issue);
        return;
    }
    const auto link = candidates[index];
    // The same task goes on with JDownloader, every server left in one package.
    const auto hand_over = [this, id, &candidates, index] {
        if (tasks_[id].jdUnreachable || !connectJd(id, settings_())) {
            return false;
        }
        submitJd(id, candidates.mid(index));
        pump(); // its native slot is free
        return true;
    };
    // None of the native servers had it.
    if (!isNative(link.provider)) {
        if (!hand_over()) {
            give_up(last_issue);
        }
        return;
    }
    const auto next = [this, id, generation, candidates, index](TaskIssue issue) {
        tryCandidate(id, generation, candidates, index + 1, issue);
    };
    if (link.provider == api::Provider::TransferIt && transferItBlocked()) {
        next(TaskIssue::Quota);
        return;
    }
    if (link.provider == api::Provider::Mega && megaBlocked()) {
        tasks_[id].detour = TaskIssue::Quota;
        // JDownloader may leave through another IP: MEGA goes to it too, with the rest.
        if (!hand_over()) {
            next(TaskIssue::Quota);
        }
        return;
    }
    if (link.provider == api::Provider::Mega || link.provider == api::Provider::TransferIt) {
        const auto provider = link.provider;
        const auto file_link =
            provider == api::Provider::Mega ? mega::parseFileLink(link.url) : std::nullopt;
        const auto transfer_id = provider == api::Provider::TransferIt
                                     ? mega::parseTransferLink(link.url)
                                     : std::nullopt;
        if (!file_link && !transfer_id) {
            next(TaskIssue::NoSource);
            return;
        }
        // Acts on a failed answer.
        const auto failed = [this, id, generation, provider, next, candidates, index,
                             last_issue](const mega::ApiFailure& failure) {
            switch (failure.kind) {
            case mega::ApiFailure::Kind::NotFound:
            case mega::ApiFailure::Kind::Blocked:
                next(TaskIssue::SourceRemoved);
                return;
            case mega::ApiFailure::Kind::OverQuota:
                // The server is skipped from now on, this episode included.
                if (provider == api::Provider::TransferIt)
                    transferItOverQuota(failure.timeLeft);
                else
                    megaOverQuota(failure.timeLeft);
                tryCandidate(id, generation, candidates, index, last_issue);
                return;
            case mega::ApiFailure::Kind::Protocol:
                next(TaskIssue::NoSource);
                return;
            default:
                tasks_[id].issueProvider = provider;
                retryLater(id, TaskIssue::Connection, failure.message);
                return;
            }
        };
        if (file_link) {
            services_.mega.file(
                *file_link, this,
                [this, id, generation, file_link,
                 failed](const std::expected<mega::RemoteFile, mega::ApiFailure>& answer) {
                    if (!isCurrent(id, generation, TaskState::Resolving)) {
                        return;
                    }
                    if (!answer) {
                        failed(answer.error());
                        return;
                    }
                    startTransfer(id, api::Provider::Mega, file_link->handle, answer->url,
                                  answer->size, answer->name, file_link);
                });
            return;
        }
        services_.mega.transfer(
            *transfer_id, this,
            [this, id, generation, transfer_id,
             failed](const std::expected<mega::TransferFile, mega::ApiFailure>& answer) {
                if (!isCurrent(id, generation, TaskState::Resolving)) {
                    return;
                }
                if (!answer) {
                    failed(answer.error());
                    return;
                }
                startTransfer(id, api::Provider::TransferIt,
                              *transfer_id + u'/' + answer->link.handle, answer->file.url,
                              answer->file.size, answer->file.name, answer->link);
            });
        return;
    }
    if (link.provider == api::Provider::Pixeldrain) {
        const auto file_id = pixeldrain::fileId(link.url);
        if (!file_id) {
            next(TaskIssue::NoSource);
            return;
        }
        services_.pixeldrain.info(
            *file_id, this,
            [this, id, generation, file_id,
             next](const std::expected<pixeldrain::Info, pixeldrain::Failure>& info) {
                if (!isCurrent(id, generation, TaskState::Resolving)) {
                    return;
                }
                if (!info) {
                    if (info.error().kind == pixeldrain::Failure::Kind::NotFound) {
                        next(TaskIssue::SourceRemoved);
                    } else if (info.error().kind == pixeldrain::Failure::Kind::Protocol) {
                        next(TaskIssue::NoSource);
                    } else {
                        tasks_[id].issueProvider = api::Provider::Pixeldrain;
                        retryLater(id, TaskIssue::Connection, info.error().message);
                    }
                    return;
                }
                startTransfer(id, api::Provider::Pixeldrain, *file_id, info->download, info->size,
                              info->name, std::nullopt);
            });
        return;
    }
    next(last_issue);
}

void DownloadManager::startTransfer(qint64 id, api::Provider provider, const QString& source_id,
                                    const QUrl& url, qint64 size, const QString& provider_name,
                                    std::optional<mega::FileLink> mega_link) {
    onceItsDiskAnswers(
        id, QStringLiteral("write"),
        [=, this] { writeTransfer(id, provider, source_id, url, size, provider_name, mega_link); },
        discardedOn(folderOf(tasks_[id])));
}

void DownloadManager::writeTransfer(qint64 id, api::Provider provider, const QString& source_id,
                                    const QUrl& url, qint64 size, const QString& provider_name,
                                    std::optional<mega::FileLink> mega_link) {
    auto& task = tasks_[id];
    auto& live = live_[id];
    const auto directory = task.engineDestination.isEmpty()
                               ? QFileInfo(task.targetPath).absolutePath()
                               : task.engineDestination;

    if (leftWithItsDisk(id)) {
        return;
    }
    // A different source means the bytes on disk belong to another file.
    if (!live.fresh && !task.sourceId.isEmpty() &&
        (task.sourceId != source_id || task.provider != provider)) {
        deletePartials(task.targetPath);
        task.bytesDone = 0;
        live.fresh = true;
    }
    if (!hasVideoExtension(task.targetPath)) {
        task.targetPath += util::videoExtension(provider_name);
    }
    if (!util::isInside(task.targetPath, directory)) {
        fail(id, TaskIssue::Storage, QStringLiteral("destination outside the download folder"));
        return;
    }
    if (discarded_.contains(task.targetPath)) {
        releaseDiscarded({{.slug = task.slug, .target = task.targetPath}});
    }
    // Finished already, when the queue could not be saved: nothing is downloaded twice.
    if (const auto path = finishedFile(task, size)) {
        task.provider = provider;
        task.sourceId = source_id;
        complete(id, *path);
        return;
    }
    const QFileInfo target(task.targetPath);
    if (!disks().make(target.absolutePath())) {
        fail(id, TaskIssue::Storage, target.absolutePath());
        return;
    }
    disks().expect(target.absolutePath());
    live.disk = disks().diskOf(target.absolutePath());
    // Both are MEGA-encrypted: the bytes land as `.mega` and are decrypted and checked after.
    const bool is_mega = provider == api::Provider::Mega || provider == api::Provider::TransferIt;
    live.partialPath =
        task.targetPath + (is_mega ? QStringLiteral(".mega") : QStringLiteral(".part"));
    live.megaLink = std::move(mega_link);
    live.megaUrl = is_mega ? url : QUrl();
    const auto control = live.partialPath + ".aria2"_L1;
    // aria2 ended while it first wrote which bytes it had: nobody knows which ones are good.
    if (!live.fresh && QFileInfo::exists(control + "__temp"_L1) && !QFileInfo::exists(control)) {
        deletePartials(task.targetPath);
        task.bytesDone = 0;
        live.fresh = true;
    }
    const auto once_more = [&](std::chrono::milliseconds delay) {
        QTimer::singleShot(delay, this,
                           [this, id, generation = live.generation, provider, source_id, url, size,
                            provider_name, link = live.megaLink] {
                               if (isCurrent(id, generation, TaskState::Resolving)) {
                                   startTransfer(id, provider, source_id, url, size, provider_name,
                                                 link);
                               }
                           });
    };
    // A partial file still to be deleted would take the new bytes with it.
    const auto partials = partialsOf(task.targetPath);
    if (std::ranges::any_of(
            partials, [this](const QString& partial) { return removing_.contains(partial); })) {
        live.fresh = true;
        once_more(kRoomWait);
        return;
    }
    if (live.fresh) {
        const auto left = std::ranges::find_if(
            partials, [](const QString& partial) { return QFileInfo::exists(partial); });
        if (left != partials.end()) {
            fail(id, TaskIssue::Storage, *left); // nobody knows whose bytes those are
            return;
        }
    }
    const qint64 on_disk = QFileInfo(live.partialPath).size();
    const qint64 needed = neededSpace(live.partialPath, size);
    if (const auto free = services_.freeSpace(target.absolutePath()); free < needed) {
        if (!makeRoom(target.absolutePath(), needed - free)) {
            fail(id, TaskIssue::NoSpace, QString::number(needed));
            return;
        }
        once_more(removing_.isEmpty() ? 0ms : kRoomWait);
        return;
    }

    task.provider = provider;
    task.sourceId = source_id;
    task.bytesTotal = size;
    // A whole file without aria2's control file finished while AnimeHub was not watching
    // (closed or crashed right then): finish it instead of downloading it again.
    if (size > 0 && on_disk == size && !QFileInfo::exists(control)) {
        task.bytesDone = size;
        store(task);
        finishTransfer(id);
        return;
    }
    const auto generation = live.generation;
    services_.transfer.add(
        {.url = url,
         .directory = QDir::toNativeSeparators(target.absolutePath()),
         .fileName = QFileInfo(live.partialPath).fileName(),
         .connections = is_mega ? 4 : 2},
        this, [this, id, generation](const std::expected<QString, QString>& gid) {
            if (!isCurrent(id, generation, TaskState::Resolving)) {
                if (gid) {
                    services_.transfer.remove(*gid); // paused or cancelled meanwhile
                }
                return;
            }
            if (!gid) {
                retryLater(id, TaskIssue::Engine, gid.error());
                return;
            }
            live_[id].gid = *gid;
            setState(id, TaskState::Downloading);
            pump();
        });
}

bool DownloadManager::connectJd(qint64 id, const DownloadSettings& settings) {
    const auto route = jdRoute(settings);
    if (route == DownloadEngine::Native) {
        return false;
    }
    auto& task = tasks_[id];
    if (task.engine == DownloadEngine::Native) {
        // A JDownloader task from now on: its bytes go to a folder of its own beside the
        // episode, and what an earlier MEGA or Pixeldrain attempt left belongs to another file.
        if (hasVideoExtension(task.targetPath)) {
            deletePartials(task.targetPath);
            task.targetPath.chop(QFileInfo(task.targetPath).suffix().size() + 1);
        }
        task.sourceId.clear();
        task.bytesDone = 0;
        task.bytesTotal = 0;
        task.engineDestination = QFileInfo(task.targetPath).absolutePath() +
                                 QStringLiteral("/.jd-") +
                                 QUuid::createUuid().toString(QUuid::Id128);
    }
    task.engine = route;
    task.engineEndpoint =
        route == DownloadEngine::JDownloaderLocal ? settings.jdEndpoint.toString() : QString();
    task.engineDevice = settings.jdDeviceId;
    return true;
}

void DownloadManager::pollJdTasks() {
    for (const auto& task : tasks_.values()) {
        if (task.engine != DownloadEngine::Native && task.state == TaskState::Downloading) {
            pollJd(task.id);
        }
    }
}

void DownloadManager::poll() {
    QStringList gids;
    QHash<QString, qint64> owners;
    for (auto it = live_.begin(); it != live_.end(); ++it) {
        const auto task = tasks_.find(it.key());
        if (task != tasks_.end() && task->state == TaskState::Downloading && !it->gid.isEmpty()) {
            gids.append(it->gid);
            owners.insert(it->gid, it.key());
        }
    }
    if (gids.isEmpty()) {
        return;
    }
    services_.transfer.status(
        gids, this,
        [this, owners](const std::expected<QList<ITransferEngine::Transfer>, QString>& transfers) {
            if (!transfers || stopping_) {
                return; // the engine's own failure signal handles a dead engine
            }
            const auto now = currentUtcTime();
            for (const auto& transfer : *transfers) {
                const auto id = owners.value(transfer.gid);
                auto task = tasks_.find(id);
                if (task == tasks_.end() || task->state != TaskState::Downloading ||
                    live_[id].gid != transfer.gid) {
                    continue;
                }
                switch (transfer.status) {
                case ITransferEngine::Transfer::Status::Active:
                case ITransferEngine::Transfer::Status::Waiting: {
                    task->bytesDone = transfer.completedBytes;
                    task->bytesPerSecond = transfer.bytesPerSecond;
                    if (transfer.totalBytes > 0) {
                        task->bytesTotal = transfer.totalBytes;
                    }
                    auto& live = live_[id];
                    const bool save = !live.savedAt.isValid() ||
                                      live.savedAt.secsTo(now) >= kProgressSaveInterval.count();
                    if (save) {
                        live.savedAt = now;
                        store(*task, false);
                    }
                    emit taskChanged(id);
                    break;
                }
                case ITransferEngine::Transfer::Status::Complete:
                    task->bytesDone = task->bytesTotal;
                    task->bytesPerSecond = 0;
                    finishTransfer(id);
                    break;
                case ITransferEngine::Transfer::Status::Error:
                    transferFailed(id, transfer.errorCode, transfer.errorMessage);
                    break;
                case ITransferEngine::Transfer::Status::Removed:
                case ITransferEngine::Transfer::Status::Unknown:
                    live_[id].gid.clear();
                    task->bytesPerSecond = 0;
                    task->state = TaskState::Queued; // engine lost it; resume from the partial
                    store(*task);
                    pump();
                    break;
                case ITransferEngine::Transfer::Status::Paused:
                    // Heal any rapid pause->unpause RPC ordering race while Downloading.
                    services_.transfer.resume(transfer.gid);
                    break;
                }
            }
        });
}

void DownloadManager::finishTransfer(qint64 id) {
    onceItsDiskAnswers(id, QStringLiteral("finish"), [this, id] { takeTransfer(id); });
}

void DownloadManager::takeTransfer(qint64 id) {
    auto& live = live_[id];
    if (!live.gid.isEmpty()) {
        services_.transfer.remove(live.gid);
        live.gid.clear();
    }
    if (leftWithItsDisk(id)) {
        return; // what has its place may have a half of the same name
    }
    QFile::remove(live.partialPath + QStringLiteral(".aria2"));
    QFile::remove(live.partialPath + QStringLiteral(".aria2__temp"));
    if (live.megaLink) {
        verifyMega(id);
        return;
    }
    const auto final_path = util::uniquePath(tasks_[id].targetPath);
    if (final_path.isEmpty() || !QFile::rename(live.partialPath, final_path)) {
        fail(id, TaskIssue::Storage, final_path);
        return;
    }
    complete(id, final_path);
}

void DownloadManager::verifyMega(qint64 id) {
    auto& task = tasks_[id];
    auto& live = live_[id];
    ++live.generation;
    task.state = TaskState::Verifying;
    task.bytesDone = 0;
    store(task);
    pump();

    const auto generation = live.generation;
    const auto source = live.partialPath;
    const auto destination = util::uniquePath(task.targetPath);
    const auto link = *live.megaLink;
    live.cancel = std::make_shared<std::atomic<bool>>(false);
    const auto cancel = live.cancel;
    QPointer<DownloadManager> self(this);
    util::pool().start([self, id, generation, source, destination, link, cancel] {
        auto last_report = std::chrono::steady_clock::now();
        const auto result = mega::decryptFile(source, destination, link, *cancel, [&](qint64 done) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_report < 300ms) {
                return;
            }
            last_report = now;
            QMetaObject::invokeMethod(self, [self, id, generation, done] {
                if (self && self->isCurrent(id, generation, TaskState::Verifying)) {
                    self->tasks_[id].bytesDone = done;
                    emit self->taskChanged(id);
                }
            });
        });
        QMetaObject::invokeMethod(self, [self, id, generation, source, destination, result] {
            if (!self || !self->isCurrent(id, generation, TaskState::Verifying)) {
                return;
            }
            self->onceItsDiskAnswers(id, QStringLiteral("finish"), [=] {
                if (!self->leftWithItsDisk(id)) {
                    self->takeVerified(id, source, destination, result);
                }
            });
        });
    });
}

void DownloadManager::takeVerified(qint64 id, const QString& source, const QString& destination,
                                   const std::expected<void, mega::CryptoError>& result) {
    if (result) {
        QFile::remove(source);
        complete(id, destination);
        return;
    }
    switch (result.error()) {
    case mega::CryptoError::Integrity: {
        QFile::remove(source);
        auto& task = tasks_[id];
        task.sourceId.clear();
        task.bytesDone = 0;
        if (++task.attempts >= kMaxSourceAttempts) {
            fail(id, TaskIssue::Integrity);
        } else {
            task.state = TaskState::Queued;
            store(task);
            pump();
        }
        return;
    }
    case mega::CryptoError::Io:
        fail(id, TaskIssue::Storage, destination);
        return;
    case mega::CryptoError::Platform:
        fail(id, TaskIssue::Engine, QStringLiteral("AES"));
        return;
    case mega::CryptoError::Cancelled:
        return;
    }
}

// A video takes its final name only once whole and checked, so one written since the episode was
// asked for, with the size its server states, is this download's.
std::optional<QString> DownloadManager::finishedFile(const Task& task, qint64 size) const {
    if (task.engine != DownloadEngine::Native) {
        // JDownloader's folder goes after its videos are in the library.
        if (!task.handedOver() || QFileInfo::exists(task.engineDestination)) {
            return std::nullopt;
        }
        if (const auto files = services_.library.episodeLocations(task.slug, task.number)) {
            for (const auto& file : *files) {
                if (file.path.startsWith(QDir::cleanPath(task.targetPath), Qt::CaseInsensitive) &&
                    QFileInfo(file.path).isFile()) {
                    return file.path;
                }
            }
        }
        return std::nullopt;
    }
    if (size <= 0 || !hasVideoExtension(task.targetPath)) {
        return std::nullopt;
    }
    // The names util::uniquePath() gives.
    const QFileInfo target(task.targetPath);
    QFileInfo file = target;
    for (int index = 2; file.isFile(); ++index) {
        if (file.size() == size && file.lastModified() >= task.createdAt) {
            return file.filePath();
        }
        file.setFile(target.dir().filePath(QStringLiteral("%1 (%2).%3")
                                               .arg(target.completeBaseName())
                                               .arg(index)
                                               .arg(target.suffix())));
    }
    return std::nullopt;
}

DownloadManager::Recorded DownloadManager::record(const FinishedFile& file, bool wait) {
    std::optional<DownloadRepository::WithoutWaiting> quick;
    if (!wait) {
        quick.emplace(services_.repository);
    }
    const auto store = [this, &file] {
        return services_.library.setEpisodeFile(file.slug, file.number, file.path, file.size);
    };
    const auto recorded = store();
    if (recorded) {
        return Recorded::Yes;
    }
    qWarning("library: %s", qPrintable(recorded.error().message));
    if (!services_.repository.canWrite()) {
        return Recorded::Later;
    }
    // The database works: the library refuses this video, unless a lock has just ended.
    return store() ? Recorded::Yes : Recorded::Refused;
}

void DownloadManager::complete(qint64 id, const QString& path, bool already_recorded) {
    finish(id, path, already_recorded);
    pump();
}

void DownloadManager::finish(qint64 id, const QString& path, bool already_recorded) {
    auto& task = tasks_[id];
    const FinishedFile file{
        .slug = task.slug, .number = task.number, .path = path, .size = QFileInfo(path).size()};
    const auto recorded = already_recorded ? Recorded::Yes : record(file, !savesPending());
    if (recorded == Recorded::Refused) {
        failUnrecorded(id, path);
        return;
    }
    if (task.engine == DownloadEngine::Native) {
        deletePartials(task.targetPath);
    }
    disks().learn({path});
    task.targetPath = path;
    task.bytesDone = file.size;
    task.bytesTotal = file.size;
    task.bytesPerSecond = 0;
    task.state = TaskState::Completed;
    task.held = false;
    task.forced = false;
    task.issue = TaskIssue::None;
    task.issueDetail.clear();
    task.detour = TaskIssue::None;
    task.finishedAt = currentUtcTime();
    live_.remove(id);
    if (recorded == Recorded::Later) {
        // Its row says it is finished only once the library has the video; taskCompleted() too.
        unrecorded_.insert(id, file);
    }
    store(task);
    if (recorded == Recorded::Yes) {
        emit taskCompleted(id);
    }
}

void DownloadManager::failUnrecorded(qint64 id, const QString& path) {
    fail(id, TaskIssue::Storage,
         QStringLiteral("No se pudo guardar el vídeo en la biblioteca; está en ") +
             QDir::toNativeSeparators(path));
}

void DownloadManager::transferFailed(qint64 id, int code, const QString& message) {
    auto& live = live_[id];
    if (!live.gid.isEmpty()) {
        services_.transfer.remove(live.gid);
        live.gid.clear();
    }
    auto& task = tasks_[id];
    task.bytesPerSecond = 0;
    switch (code) {
    case kNoSpace: {
        const auto partial = live.partialPath;
        const auto folder = QFileInfo(partial).absolutePath();
        onceItsDiskAnswers(
            id, QStringLiteral("space"),
            [this, id, partial, folder, message] {
                if (leftWithItsDisk(id)) {
                    return;
                }
                auto& task = tasks_[id];
                const auto missing =
                    neededSpace(partial, task.bytesTotal) - services_.freeSpace(folder);
                if (missing > 0 && makeRoom(folder, missing)) {
                    task.state = TaskState::Queued;
                    store(task);
                    pump();
                } else {
                    ++live_[id].generation;
                    withdrawn_.remove(id);
                    failNow(id, TaskIssue::NoSpace, message);
                }
            },
            discardedOn(folder));
        return;
    }
    case kFileExists:
    case kRenameFailed:
    case kOpenFailed:
    case kCreateFailed:
    case kIoError:
    case kDirectoryFailed:
        fail(id, TaskIssue::Storage, message);
        return;
    case kResumeUnsupported:
        deletePartials(task.targetPath);
        task.bytesDone = 0;
        task.issueProvider = task.provider;
        retryLater(id, TaskIssue::Connection, message);
        return;
    case kHttpUnexpected:
        if (message.contains(u"509") &&
            (task.provider == api::Provider::Mega || task.provider == api::Provider::TransferIt)) {
            // The transfer quota ran out: the episode looks for its file again, skipping that
            // server, while the server's own answer says when it frees.
            const bool transfer_it = task.provider == api::Provider::TransferIt;
            if (const auto url = live.megaUrl; url.isValid()) {
                services_.mega.quotaTimeLeft(
                    url, this, [this, transfer_it](std::optional<std::chrono::seconds> left) {
                        if (left && transfer_it)
                            transferItOverQuota(left);
                        else if (left)
                            megaOverQuota(left);
                    });
            }
            task.state = TaskState::Queued;
            store(task);
            if (transfer_it)
                transferItOverQuota(std::nullopt);
            else
                megaOverQuota(std::nullopt);
            pump();
            return;
        }
        [[fallthrough]];
    case kNotFound:
    case kHttpAuthorization:
        // Temporary URLs expire: resolve again, a few times, before giving up on the source.
        if (++task.attempts >= kMaxSourceAttempts) {
            fail(id, TaskIssue::SourceRemoved, message);
        } else {
            task.state = TaskState::Queued;
            store(task);
            pump();
        }
        return;
    default:
        // The transfer was cut (reset, timeout, name lookup): the file's server, not AnimeHub.
        task.issueProvider = task.provider;
        retryLater(id, TaskIssue::Connection, message);
        return;
    }
}

void DownloadManager::wait(qint64 id, TaskIssue issue, const QDateTime& until,
                           const QString& detail) {
    auto& task = tasks_[id];
    ++live_[id].generation;
    task.state = TaskState::Waiting;
    task.issue = issue;
    task.issueDetail = detail;
    task.retryAt = until;
    store(task);
    pump();
}

void DownloadManager::retryLater(qint64 id, TaskIssue issue, const QString& detail) {
    auto& task = tasks_[id];
    if (++task.attempts >= kMaxNetworkAttempts) {
        fail(id, issue, detail);
        return;
    }
    const auto delay = std::chrono::seconds(std::min(30 << (task.attempts - 1), 1800));
    wait(id, issue, currentUtcTime().addSecs(delay.count()), detail);
}

KnownDisks& DownloadManager::disks() {
    if (started_ && transfers_enabled_) {
        disks_.start(settings_().directory);
    }
    return disks_;
}

bool DownloadManager::diskAway(const Task& task) {
    return isAway(disks_.folder(QFileInfo(task.targetPath).absolutePath()));
}

bool DownloadManager::useDisk(const QString& folder, bool chosen) {
    if (chosen ? !disks().choose(folder) : !disks().accept(folder)) {
        return false;
    }
    if (const auto directory = settings_().directory; util::isInside(folder, directory)) {
        QDir().mkpath(directory); // a new disk is still without it
    }
    return true;
}

void DownloadManager::useDisks(const QStringList& files, const QStringList& targets, QObject* who,
                               std::function<void()> gone) {
    disks().requests().ask({.who = who,
                            .what = QStringLiteral("disk of ") + (files + targets).join(u'|'),
                            .paths = {.files = files + targets},
                            .act =
                                [this, files, targets, gone = std::move(gone)] {
                                    QStringList folders;
                                    for (const auto& file : files) {
                                        folders.append(KnownDisks::homeOf(file));
                                    }
                                    for (const auto& target : targets) {
                                        folders.append(QFileInfo(target).absolutePath());
                                    }
                                    folders.removeDuplicates();
                                    if (!std::ranges::all_of(folders, [this](const auto& folder) {
                                            return useDisk(folder);
                                        })) {
                                        gone();
                                    }
                                },
                            .asked = true});
}

void DownloadManager::onceItsDiskAnswers(qint64 id, const QString& what, std::function<void()> act,
                                         const QStringList& more) {
    const auto& task = tasks_[id];
    disks().requests().ask(
        {.who = this,
         .what = QStringLiteral("%1 %2").arg(what).arg(id),
         .paths = {.folders = QStringList{QFileInfo(task.targetPath).absolutePath()} + more},
         .stands =
             [this, id, generation = live_[id].generation, state = task.state,
              given_up = task.beingCancelled()] {
                 return isCurrent(id, generation, state) && tasks_[id].beingCancelled() == given_up;
             },
         .act = std::move(act)});
}

bool DownloadManager::leftWithItsDisk(qint64 id) {
    disks().lookAgain();
    const auto& task = tasks_[id];
    const auto state = disks_.folder(QFileInfo(task.targetPath).absolutePath());
    if (!isAway(state)) {
        return false;
    }
    ++live_[id].generation;
    store(waitingForDisk(task, state));
    pump();
    return true;
}

Task DownloadManager::waitingForDisk(Task task, FileState why) {
    task.state = TaskState::Waiting;
    task.issue = TaskIssue::DiskAway;
    task.issueDetail = why == FileState::Replaced ? kAnotherDisk : QString();
    task.issueProvider.reset();
    task.retryAt = {};
    task.bytesPerSecond = 0;
    return task;
}

void DownloadManager::wakeForDisk() {
    if (stopping_ || !started_ || !transfers_enabled_) {
        return;
    }
    QHash<QString, QStringList> folders;
    for (const auto& task : std::as_const(tasks_)) {
        if (waitsForDisk(task)) {
            const auto folder = folderOf(task);
            folders[disks().placeOf(folder)].append(folder);
        }
    }
    for (auto [place, inside] : folders.asKeyValueRange()) {
        inside.removeDuplicates();
        disks().requests().ask({.who = this,
                                .what = QStringLiteral("back ") + place,
                                .paths = {.folders = inside},
                                .act = [this, inside] { wakeThoseIn(inside); }});
    }
}

void DownloadManager::wakeThoseIn(const QStringList& folders) {
    disks_.lookAgain();
    QList<Task> changed;
    bool woken = false;
    for (const auto& task : std::as_const(tasks_)) {
        if (!waitsForDisk(task) || !folders.contains(folderOf(task))) {
            continue;
        }
        const auto state = disks_.folder(folderOf(task));
        if (!isAway(state)) {
            changed.append(task);
            changed.last().state = TaskState::Queued;
            changed.last().issue = TaskIssue::None;
            changed.last().issueDetail.clear();
            woken = true;
        } else if (auto waiting = waitingForDisk(task, state); waiting != task) {
            changed.append(waiting); // another disk took its place, or left it
        }
    }
    storeAll(changed);
    if (woken) {
        pump();
    }
}

bool DownloadManager::reachable(const QString& directory) {
    if (directory.isEmpty()) {
        return false;
    }
    // Its episodes wait for its disk: made now, the folder would be on another one.
    disks().lookAgain();
    return isAway(disks_.folder(directory)) || disks_.make(directory);
}

void DownloadManager::fail(qint64 id, TaskIssue issue, const QString& detail) {
    ++live_[id].generation;
    withdrawn_.remove(id); // JDownloader may still have it: the person is told
    forgotten_.remove(id);
    if (issue == TaskIssue::Storage || issue == TaskIssue::NoSpace) {
        onceItsDiskAnswers(id, QStringLiteral("fail"), [=, this] {
            if (!leftWithItsDisk(id)) {
                failNow(id, issue, detail);
            }
        });
    } else {
        failNow(id, issue, detail);
    }
}

void DownloadManager::failNow(qint64 id, TaskIssue issue, const QString& detail) {
    auto& task = tasks_[id];
    task.state = TaskState::Failed;
    task.held = false;
    task.forced = false;
    task.issue = issue;
    task.issueDetail = detail;
    task.bytesPerSecond = 0;
    task.finishedAt = currentUtcTime();
    if (task.engine != DownloadEngine::Native) {
        dropStaging(id);
    }
    store(task);
    emit taskFailed(id);
    pump();
}

void DownloadManager::setState(qint64 id, TaskState state) {
    auto& task = tasks_[id];
    task.state = state;
    store(task);
}

void DownloadManager::store(const Task& task, bool announce) {
    storeAll({task}, announce);
}

void DownloadManager::storeAll(const QList<Task>& batch, bool announce) {
    if (batch.isEmpty()) {
        return;
    }
    keep({.changed = batch});
    for (const auto& task : batch) {
        tasks_[task.id] = task;
        syncEpisodeIndex(task);
    }
    if (announce) {
        for (const auto& task : batch) {
            emit taskChanged(task.id);
        }
    }
    syncForcedActiveCount(announce);
}

bool DownloadManager::act(const std::function<Plan(bool resume)>& build) {
    auto plan = build(true);
    bool refused = false;
    if (!plan.tasks.isEmpty()) {
        QueueWrite changes;
        for (const auto& task : std::as_const(plan.tasks)) {
            auto placed = tasks_.value(task.id);
            placed.queueOrder = task.queueOrder;
            const bool moved = placed == task && !unsaved_.contains(task.id);
            (moved ? changes.moved : changes.changed).append(task);
        }
        if (const auto saved = write(changes); !saved) {
            refused = !plan.resumed.isEmpty();
            if (refused) {
                plan = build(false);
                save_failure_reported_ = true;
            }
            hold({.changed = plan.tasks.values()}, saved.error().message);
            if (refused) {
                emit actionNotSaved();
            }
        }
    }
    apply(plan);
    QHash<QString, QList<Task>> released;
    for (const auto id : std::as_const(plan.released)) {
        released[plan.tasks.value(id).slug].append(plan.tasks.value(id));
    }
    for (auto it = released.cbegin(); it != released.cend(); ++it) {
        placeNew(it.key(), it.value());
    }
    return !refused;
}

void DownloadManager::apply(const Plan& plan) {
    bool lifted = false;
    if (plan.liftsQuotas) {
        lifted = mega_until_.isValid();
        mega_until_ = {};
        mega_until_known_ = false;
        transfer_it_until_ = {};
        // As when the quota frees by itself: JDownloader gets another chance.
        for (auto& task : tasks_) {
            task.jdUnreachable = false;
        }
    }
    const bool engine_ready = services_.transfer.isReady();
    for (const auto& task : plan.tasks) {
        if (plan.refreshed.contains(task.id)) {
            live_[task.id].refresh = true;
        }
        if (plan.resumed.contains(task.id) && !engine_ready) {
            live_[task.id].gid.clear();
        }
        auto& current = tasks_[task.id];
        current = task;
        current.jdUnreachable = current.jdUnreachable && !plan.liftsQuotas;
        syncEpisodeIndex(current);
    }
    for (const auto& task : plan.tasks) {
        emit taskChanged(task.id);
    }
    syncForcedActiveCount();
    if (lifted) {
        emit megaQuotaChanged();
    }
}

bool DownloadManager::recordPending(qint64 id) const {
    return unrecorded_.contains(id);
}

bool DownloadManager::recordPending(const QString& slug, double number) const {
    return std::ranges::any_of(unrecorded_, [&](const FinishedFile& file) {
        return file.slug == slug && file.number == number;
    });
}

bool DownloadManager::savesPending() const {
    return !unsaved_.isEmpty() || !undeleted_.isEmpty() || !unrecorded_.isEmpty() ||
           !unsaved_jd_cancels_.isEmpty() || !undeleted_jd_cancels_.isEmpty();
}

Stored<void> DownloadManager::write(const QueueWrite& changes) {
    // While something is still to be saved, the database is known to refuse writes.
    return write(changes, !savesPending());
}

Stored<void> DownloadManager::write(const QueueWrite& changes, bool wait) {
    std::optional<DownloadRepository::WithoutWaiting> quick;
    if (!wait) {
        quick.emplace(services_.repository);
    }
    auto saved = services_.repository.write(changes);
    if (saved) {
        markWritten(changes);
    }
    return saved;
}

void DownloadManager::markWritten(const QueueWrite& changes) {
    for (const auto& task : changes.changed) {
        unsaved_.remove(task.id);
    }
    for (const auto id : changes.removed) {
        undeleted_.remove(id);
    }
    for (const auto& item : changes.addPendingJdCancels) {
        unsaved_jd_cancels_.remove(keyOf(item));
    }
    for (const auto& item : changes.removePendingJdCancels) {
        undeleted_jd_cancels_.remove(keyOf(item));
    }
    if (!savesPending()) {
        save_retry_timer_.stop();
        save_failure_reported_ = false;
    }
}

void DownloadManager::keep(const QueueWrite& changes) {
    if (changes.changed.isEmpty() && changes.removed.isEmpty() &&
        changes.addPendingJdCancels.isEmpty() && changes.removePendingJdCancels.isEmpty()) {
        return;
    }
    // A video the library does not have yet is not finished for the database either.
    const bool unrecorded = std::ranges::any_of(
        changes.changed, [this](const Task& task) { return unrecorded_.contains(task.id); });
    if (unrecorded) {
        hold(changes, QStringLiteral("the library could not record a video"));
    } else if (const auto saved = write(changes); !saved) {
        hold(changes, saved.error().message);
    }
}

void DownloadManager::hold(const QueueWrite& changes, const QString& reason) {
    qWarning("download queue: %s", qPrintable(reason));
    for (const auto& task : changes.changed) {
        unsaved_.insert(task.id);
    }
    for (const auto id : changes.removed) {
        unsaved_.remove(id);
        undeleted_.insert(id, tasks_.value(id));
    }
    for (const auto& item : changes.addPendingJdCancels) {
        const auto key = keyOf(item);
        undeleted_jd_cancels_.remove(key);
        unsaved_jd_cancels_.insert(key, item);
    }
    for (const auto& item : changes.removePendingJdCancels) {
        const auto key = keyOf(item);
        if (!unsaved_jd_cancels_.remove(key)) {
            undeleted_jd_cancels_.insert(key, item);
        }
    }
    scheduleFlush();
    if (!std::exchange(save_failure_reported_, true)) {
        emit saveFailed(reason);
    }
}

void DownloadManager::scheduleFlush() {
    // Not started again by each new failure: the retry would never come.
    if (savesPending() && !save_retry_timer_.isActive() && !stopping_) {
        save_retry_timer_.start();
    }
}

void DownloadManager::flush(bool wait) {
    QList<qint64> recorded;
    QList<std::pair<qint64, QString>> refused;
    for (const auto id : unrecorded_.keys()) {
        const auto file = unrecorded_.value(id);
        const auto result = record(file, wait);
        if (result == Recorded::Later) {
            wait = false;
            continue;
        }
        unrecorded_.remove(id);
        if (result == Recorded::Yes) {
            recorded.append(id);
        } else if (tasks_.contains(id)) {
            refused.append({id, file.path});
        }
    }
    // Their state now, which may have moved on since the save that failed.
    QueueWrite pending{.removed = undeleted_.keys(),
                       .addPendingJdCancels = unsaved_jd_cancels_.values(),
                       .removePendingJdCancels = undeleted_jd_cancels_.values()};
    if (!undeleted_.isEmpty()) {
        for (const auto& [target, left] : discarded_.asKeyValueRange()) {
            pending.abandoned.append({.slug = left.slug, .target = target});
        }
    }
    for (const auto id : std::as_const(unsaved_)) {
        if (const auto it = tasks_.constFind(id);
            it != tasks_.cend() && !unrecorded_.contains(id)) {
            pending.changed.append(*it);
        }
    }
    const auto total_ops = pending.changed.size() + pending.removed.size() +
                           pending.addPendingJdCancels.size() +
                           pending.removePendingJdCancels.size();
    if (const auto saved = write(pending, wait); !saved && total_ops > 1) {
        qWarning("download queue: %s", qPrintable(saved.error().message));
        // One row that cannot be saved does not hold back the rest.
        for (const auto& task : std::as_const(pending.changed)) {
            (void)write({.changed = {task}}, false);
        }
        for (const auto id : std::as_const(pending.removed)) {
            (void)write({.removed = {id}}, false);
        }
        for (const auto& item : std::as_const(pending.addPendingJdCancels)) {
            (void)write({.addPendingJdCancels = {item}}, false);
        }
        for (const auto& item : std::as_const(pending.removePendingJdCancels)) {
            (void)write({.removePendingJdCancels = {item}}, false);
        }
    }
    if (stopping_) {
        return;
    }
    scheduleFlush();
    for (const auto id : std::as_const(recorded)) {
        if (tasks_.contains(id)) {
            emit taskCompleted(id);
        }
    }
    for (const auto& [id, path] : std::as_const(refused)) {
        if (tasks_.contains(id)) {
            failUnrecorded(id, path);
        }
    }
}

// A cancelled or removed row the database still has would refuse its episode's new one.
bool DownloadManager::settleEpisodes(const QString& slug, const QList<double>& numbers) {
    if (!savesPending()) {
        return true;
    }
    flush(false);
    const auto asked = [&slug, &numbers](const Task& task) {
        return task.slug == slug && numbers.contains(task.number);
    };
    return std::ranges::none_of(undeleted_, asked) &&
           std::ranges::none_of(unsaved_, [this, &asked](qint64 id) {
               const auto task = tasks_.value(id);
               return !inLine(task) && asked(task);
           });
}

void DownloadManager::dropTransfer(qint64 id, std::function<void()> stopped) {
    auto& live = live_[id];
    ++live.generation;
    if (live.cancel) {
        live.cancel->store(true);
    }
    if (!live.gid.isEmpty()) {
        services_.transfer.remove(live.gid, this, std::move(stopped));
        live.gid.clear();
        return;
    }
    if (stopped) {
        stopped();
    }
}

void DownloadManager::deletePartials(const QString& final_path) {
    removeFiles(partialsOf(final_path), 10);
}

void DownloadManager::discardPartials(const QList<AbandonedPartials>& left,
                                      std::chrono::milliseconds wait) {
    if (left.isEmpty()) {
        return;
    }
    const auto search = ++discard_search_;
    for (const auto& [slug, target] : left) {
        discarded_.insert(target, {.slug = slug, .search = search});
    }
    if (wait > 0ms) {
        QTimer::singleShot(wait, this, [this, search, left] { searchPartials(search, left); });
    } else {
        searchPartials(search, left);
    }
}

void DownloadManager::searchPartials(quint64 search, const QList<AbandonedPartials>& left) {
    if (stopping_) {
        return; // the next start removes them
    }
    QPointer<DownloadManager> self(this);
    util::pool().start([self, search, left] {
        QSet<QString> found;
        for (const auto& [slug, target] : left) {
            if (std::ranges::any_of(partialsOf(target), [](const QString& partial) {
                    return QFileInfo::exists(partial);
                })) {
                found.insert(target);
            }
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, search, left, found] {
            if (!self || self->stopping_) {
                return; // the next start removes them
            }
            // Of an episode asked for again, its own start decides.
            QSet<QString> in_line;
            for (const auto& task : std::as_const(self->tasks_)) {
                if (inLine(task)) {
                    in_line.insert(task.targetPath);
                }
            }
            QList<AbandonedPartials> gone;
            QList<AbandonedPartials> settled;
            for (const auto& partials : left) {
                // Brought back, or out of the queue once more, since.
                if (in_line.contains(partials.target) ||
                    self->discarded_.value(partials.target).search != search) {
                    continue;
                }
                if (found.contains(partials.target)) {
                    gone.append(partials);
                } else {
                    self->discarded_.remove(partials.target);
                    settled.append(partials);
                }
            }
            self->releaseDiscarded(gone);
            self->settlePartials(settled);
        });
    });
}

void DownloadManager::releaseDiscarded(const QList<AbandonedPartials>& gone) {
    if (gone.isEmpty()) {
        return;
    }
    QSet<QString> folders;
    for (const auto& [slug, target] : gone) {
        discarded_.remove(target);
        deletePartials(target);
        folders.insert(QFileInfo(target).absolutePath());
    }
    for (const auto& task : std::as_const(tasks_)) {
        if (inLine(task)) {
            folders.remove(QFileInfo(task.targetPath).absolutePath());
        }
    }
    // Left empty and no work's, it would send the series' next downloads to another one.
    const QDir directory(settings_().directory);
    for (const auto& folder : std::as_const(folders)) {
        if (QDir(folder) != directory) {
            removeEmptyFolder(folder);
        }
    }
    settlePartials(gone);
}

qint64 DownloadManager::neededSpace(const QString& partial, qint64 size) {
    const bool encrypted = partial.endsWith(".mega"_L1);
    return (encrypted ? 2 * size : size) - platform::bytesTaken(partial) + kSpaceMargin;
}

qint64 DownloadManager::heldBy(const QString& target) {
    qint64 bytes = 0;
    for (const auto& partial : partialsOf(target)) {
        bytes += platform::bytesTaken(partial);
    }
    return bytes;
}

qint64 DownloadManager::missingSpace(const QString& slug) const {
    const auto disk_of = [this](const QString& path) {
        return room_.disks.value(QFileInfo(path).absolutePath());
    };
    // What each disk of the series still has to hold. The folder downloads go to may have changed
    // since it began.
    struct Need {
        qint64 bytes = 0;
        qint64 copy = 0;  // MEGA's bytes stay until the episode is written from them
        qint64 given = 0; // what makeRoom() would give back
    };
    QHash<QString, Need> needs;
    for (const auto& task : tasks_) {
        if (task.slug != slug || !takesRoom(task)) {
            continue;
        }
        if (const auto disk = disk_of(task.targetPath); room_.free.contains(disk)) {
            needs.insert(disk, {});
        }
    }
    if (needs.isEmpty()) {
        return 0;
    }
    // An episode whose size is not known yet is taken to be as the others of its series or, with
    // none, as all the others.
    struct Sizes {
        qint64 bytes = 0;
        qint64 count = 0;
    };
    QHash<QString, Sizes> series;
    Sizes all;
    for (const auto& task : tasks_) {
        if (task.bytesTotal > 0) {
            for (auto* sizes : {&series[task.slug], &all}) {
                sizes->bytes += task.bytesTotal;
                ++sizes->count;
            }
        }
    }
    for (const auto& task : tasks_) {
        if (!takesRoom(task)) {
            continue;
        }
        const auto need = needs.find(disk_of(task.targetPath));
        if (need == needs.end()) {
            continue;
        }
        auto size = task.bytesTotal;
        if (size <= 0) {
            const auto own = series.value(task.slug);
            const auto& like = own.count > 0 ? own : all;
            size = like.count > 0 ? like.bytes / like.count : 0;
        }
        need->bytes += std::max<qint64>(0, size - downloadedBytes(task));
        if (task.engine == DownloadEngine::Native && task.provider != api::Provider::Pixeldrain) {
            need->copy = std::max(need->copy, size);
        }
    }
    for (const auto& [partial, bytes] : room_.taken.asKeyValueRange()) {
        if (const auto need = needs.find(disk_of(partial)); need != needs.end()) {
            need->given += bytes;
        }
    }
    qint64 missing = 0;
    for (const auto& [disk, need] : needs.asKeyValueRange()) {
        missing = std::max(missing, need.bytes + need.copy + kSpaceMargin - need.given -
                                        room_.free.value(disk));
    }
    return missing;
}

void DownloadManager::readRoom(QObject* receiver, std::function<void()> then) {
    const auto left = std::make_shared<std::function<void()>>(std::move(then));
    const auto answer = [left, receiver = QPointer(receiver)] {
        if (const auto run = std::exchange(*left, {}); run && receiver) {
            run();
        }
    };
    room_askers_.append(answer);
    QTimer::singleShot(kRoomAnswer, this, [this, left, answer] {
        if (*left) {
            room_ = {};
            answer();
        }
    });
    if (!reading_room_) {
        lookAtRoom();
    }
}

void DownloadManager::lookAtRoom() {
    auto partials = removing_;
    for (const auto& target : discarded_.keys()) {
        for (const auto& partial : partialsOf(target)) {
            partials.insert(partial);
        }
    }
    QSet<QString> folders;
    for (const auto& task : std::as_const(tasks_)) {
        if (takesRoom(task)) {
            folders.insert(QFileInfo(task.targetPath).absolutePath());
        }
    }
    reading_room_ = true;
    util::inPool(
        this,
        [folders, partials, free = services_.freeSpace, disk_of = disks().diskAsker()] {
            Room room;
            const auto look = [&room, &free, &disk_of](const QString& folder) {
                const auto disk = disk_of(folder);
                if (disk.isEmpty()) {
                    return;
                }
                room.disks.insert(folder, disk);
                if (!room.free.contains(disk)) {
                    if (const auto bytes = free(existingFolder(folder)); bytes != kUnknownRoom) {
                        room.free.insert(disk, bytes);
                    }
                }
            };
            for (const auto& folder : folders) {
                look(folder);
            }
            for (const auto& partial : partials) {
                if (const auto bytes = platform::bytesTaken(partial); bytes > 0) {
                    room.taken.insert(partial, bytes);
                    if (const auto folder = QFileInfo(partial).absolutePath();
                        !room.disks.contains(folder)) {
                        look(folder);
                    }
                }
            }
            return room;
        },
        [this, askers = std::exchange(room_askers_, {})](const Room& room) {
            room_ = room;
            reading_room_ = false;
            if (!room_askers_.isEmpty()) {
                lookAtRoom(); // the line may be another one since
            }
            for (const auto& answer : askers) {
                answer();
            }
        });
}

QStringList DownloadManager::discardedOn(const QString& folder) const {
    QStringList folders;
    for (const auto& target : discarded_.keys()) {
        if (const auto discarded = QFileInfo(target).absolutePath();
            disks_.shareDisk(folder, discarded)) {
            folders.append(discarded);
        }
    }
    folders.removeDuplicates();
    return folders;
}

bool DownloadManager::makeRoom(const QString& folder, qint64 missing) {
    if (!removing_.isEmpty()) {
        return true; // what was deleted may be enough once it is gone
    }
    const auto wanted = disks_.diskOf(folder);
    if (wanted.isEmpty()) {
        return false;
    }
    QList<std::tuple<quint64, QString, QString>> waiting;
    for (const auto& [target, left] : discarded_.asKeyValueRange()) {
        if (disks_.shareDisk(folder, QFileInfo(target).absolutePath())) { // the other may sleep
            waiting.append({left.search, target, left.slug});
        }
    }
    std::ranges::sort(waiting);
    QHash<QString, bool> same_disk;
    QList<AbandonedPartials> gone;
    for (const auto& [search, target, slug] : std::as_const(waiting)) {
        const auto bytes = heldBy(target);
        if (bytes == 0) {
            continue;
        }
        const auto place = QFileInfo(target).absolutePath();
        const auto known = same_disk.constFind(place);
        if (!(known != same_disk.cend()
                  ? *known
                  : *same_disk.insert(place, disks_.diskOf(place) == wanted))) {
            continue;
        }
        gone.append({.slug = slug, .target = target});
        missing -= bytes;
        if (missing <= 0) {
            break;
        }
    }
    if (missing > 0) {
        return false;
    }
    releaseDiscarded(gone);
    return true;
}

std::expected<QString, QString>
DownloadManager::folderFor(const QString& slug, const QString& title, const QString& directory) {
    // Out of the queue, its partial files still say which folder is the series'.
    for (const auto& [target, left] : discarded_.asKeyValueRange()) {
        const QDir folder(QFileInfo(target).absolutePath());
        if (left.slug == slug &&
            QDir(QFileInfo(folder.absolutePath()).absolutePath()) == QDir(directory)) {
            return folder.absolutePath();
        }
    }
    return services_.library.workFolder(directory, slug, title, !isAway(disks_.folder(directory)))
        .transform_error([](const storage::StorageError& error) { return error.message; });
}

void DownloadManager::settlePartials(const QList<AbandonedPartials>& left) {
    if (const auto saved = write({.settled = left}); !saved) {
        qWarning("download queue: %s", qPrintable(saved.error().message));
    }
}

void DownloadManager::removeFiles(const QStringList& paths, int attempts_left) {
    // aria2 releases the files a moment after a removal; try again for a few seconds.
    QStringList pending;
    for (const auto& path : paths) {
        if (QFileInfo::exists(path) && !QFile::remove(path)) {
            pending.append(path);
        }
    }
    if (attempts_left == 0) {
        pending.clear();
    }
    for (const auto& path : paths) {
        if (pending.contains(path)) {
            removing_.insert(path);
        } else {
            removing_.remove(path);
        }
    }
    if (!pending.isEmpty()) {
        QTimer::singleShot(500ms, this, [this, pending, attempts_left] {
            removeFiles(pending, attempts_left - 1);
        });
    }
}

void DownloadManager::sweepLeftovers() {
    if (!transfers_enabled_ || stopping_) {
        return;
    }
    const auto works = services_.repository.works();
    if (!works) {
        qWarning("download queue: %s", qPrintable(works.error().message));
        return;
    }
    QList<KnownDownload> downloads;
    for (const auto& task : std::as_const(tasks_)) {
        downloads.append({.title = task.animeTitle, .path = task.targetPath});
    }
    QPointer<DownloadManager> self(this);
    util::pool().start([self, directory = settings_().directory, works = *works, downloads] {
        const auto found = findLeftovers(directory, works, downloads);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, directory, found] {
            if (!self) {
                return;
            }
            self->disks().requests().ask(
                {.who = self, .paths = {.folders = {directory}}, .act = [self, directory, found] {
                     self->removeLeftovers(directory, found);
                 }});
        });
    });
}

void DownloadManager::removeLeftovers(const QString& directory, const QList<Leftover>& found) {
    disks().lookAgain();
    if (stopping_ || isAway(disks_.folder(directory))) {
        return; // those of another disk are not of this queue
    }
    // By the queue as it is now: an episode may have joined it while the disk was read.
    QHash<QString, bool> verifying;
    for (const auto& task : std::as_const(tasks_)) {
        if (inLine(task)) {
            verifying[episodeOf(task.targetPath).toLower()] |= task.state == TaskState::Verifying;
        }
    }
    for (const auto& path : discarded_.keys()) {
        verifying[episodeOf(path).toLower()] |= false; // it may come back: discardPartials()
    }
    int removed = 0;
    for (const auto& leftover : found) {
        const auto episode = verifying.constFind(leftover.episode.toLower());
        if (episode != verifying.cend() && (*episode || !leftover.decryption)) {
            continue;
        }
        if (!QFile::remove(leftover.path)) {
            qWarning("download queue: could not remove %s", qPrintable(leftover.path));
            continue;
        }
        qInfo("download queue: removed %s", qPrintable(leftover.path));
        ++removed;
        // A folder with nothing else in it goes too; any other stays.
        removeEmptyFolder(QFileInfo(leftover.path).absolutePath());
    }
    emit leftoversSwept(removed);
}

void DownloadManager::pause(qint64 id) {
    if (pauseTask(id)) {
        pump();
    }
}

bool DownloadManager::pauseTask(qint64 id) {
    if (!transfers_enabled_) {
        return false;
    }
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || it->handedOver()) {
        return false;
    }
    const auto prev = it->state;
    if (prev != TaskState::Downloading && prev != TaskState::Resolving &&
        prev != TaskState::Queued && prev != TaskState::Waiting) {
        return false;
    }
    return pauseBatch({id}, Stop::Alone);
}

bool DownloadManager::canMoveToLater(const Task& task) {
    return task.inQueue() && !task.handedOver() && task.state != TaskState::Verifying;
}

bool DownloadManager::pauseBatch(const QList<qint64>& ids, Stop how) {
    if (!transfers_enabled_) {
        return false;
    }
    struct PlannedPause {
        Task task;
        TaskState was;
    };
    // The held ones of a series share a place, after what was held before.
    qint64 last = 0;
    QHash<QString, qint64> places;
    if (how == Stop::Held) {
        for (const auto& task : std::as_const(tasks_)) {
            last = std::max(last, task.queueOrder);
            if (inLine(task) && task.held) {
                auto& place = places[task.slug];
                place = std::max(place, task.queueOrder);
            }
        }
    }
    QList<PlannedPause> planned;
    QList<Task> to_save;
    for (const auto id : ids) {
        const auto it = tasks_.constFind(id);
        if (it == tasks_.cend() || it->handedOver()) {
            continue;
        }
        if (how == Stop::Held
                ? !canMoveToLater(*it)
                : it->state != TaskState::Downloading && it->state != TaskState::Resolving &&
                      it->state != TaskState::Queued && it->state != TaskState::Waiting) {
            continue;
        }
        Task next = *it;
        next.bytesPerSecond = 0;
        if (how == Stop::Held) {
            // What went wrong is over: it is new in line when it is started.
            clearForRetry(next);
            auto& place = places[next.slug];
            if (place == 0) {
                place = ++last;
            }
            next.queueOrder = place;
            next.held = true;
        }
        next.pausedWithAll = how == Stop::WithAll;
        next.forced = false;
        next.state = TaskState::Paused;
        planned.append({next, it->state});
        to_save.append(next);
    }
    if (to_save.isEmpty()) {
        return true;
    }
    // Pausing lowers activity: it applies even if the queue cannot be saved.
    keep({.changed = to_save});
    for (const auto& item : planned) {
        const auto id = item.task.id;
        if (item.was == TaskState::Downloading) {
            if (const auto live = live_.find(id); live != live_.end() && !live->gid.isEmpty()) {
                services_.transfer.pause(live->gid);
            }
        } else if (item.was == TaskState::Failed) {
            live_[id].refresh = true; // the API may have stale links for it
        } else if (item.was != TaskState::Paused) {
            ++live_[id].generation;
        }
        tasks_[id] = item.task;
        syncEpisodeIndex(tasks_[id]);
    }
    for (const auto& item : planned) {
        emit taskChanged(item.task.id);
    }
    syncForcedActiveCount();
    return true;
}

void DownloadManager::resume(qint64 id) {
    if (resumeBatch({id})) {
        pump();
    }
}

void DownloadManager::moveToLater(const QList<qint64>& ids) {
    if (pauseBatch(ids, Stop::Held)) {
        pump();
    }
}

void DownloadManager::moveBack(const QList<Task>& before) {
    if (!transfers_enabled_ || stopping_) {
        return;
    }
    act([this, &before](bool resume) {
        Plan plan;
        for (const auto& was : before) {
            const auto it = tasks_.constFind(was.id);
            if (it == tasks_.cend() || !it->held) {
                continue; // started or taken out since
            }
            auto next = was;
            next.bytesDone = it->bytesDone;
            next.bytesTotal = it->bytesTotal;
            next.bytesPerSecond = 0;
            if (was.state == TaskState::Resolving || was.state == TaskState::Downloading) {
                next.state = TaskState::Queued;
            }
            if (waitsForDisk(was)) { // it may be back: its turn says it
                next.state = TaskState::Queued;
                next.issue = TaskIssue::None;
                next.issueDetail.clear();
            }
            if (next.state == TaskState::Queued || next.state == TaskState::Waiting) {
                if (!resume) {
                    continue;
                }
                plan.resumed.insert(was.id);
            }
            edit(plan, was.id) = next;
        }
        return plan;
    });
    pump();
}

void DownloadManager::release(const QList<qint64>& ids, bool force) {
    const QSet<qint64> asked(ids.cbegin(), ids.cend());
    QList<qint64> held; // in the order they have
    for (const auto& task : line(true)) {
        if (asked.contains(task.id)) {
            held.append(task.id);
        }
    }
    if (held.isEmpty()) {
        return;
    }
    if (force) {
        forceBatch(held);
    } else {
        resumeBatch(held);
    }
    pump();
}

void DownloadManager::noteSize(qint64 id, qint64 size) {
    const auto known = tasks_.constFind(id);
    if (known == tasks_.cend() || !known->held || size <= 0 || known->bytesTotal == size ||
        (known->bytesTotal > 0 && known->bytesDone > 0)) {
        return;
    }
    auto task = *known;
    task.bytesTotal = size;
    store(task);
}

qint64 DownloadManager::lastPlace(const Plan& plan, const QString& slug) const {
    qint64 last = 0;
    std::optional<qint64> own;
    const auto count = [&](const Task& task) {
        last = std::max(last, task.queueOrder);
        if (task.slug == slug && task.inQueue()) {
            own = std::max(own.value_or(task.queueOrder), task.queueOrder);
        }
    };
    for (const auto& task : tasks_) {
        if (!plan.tasks.contains(task.id)) {
            count(task);
        }
    }
    std::ranges::for_each(plan.tasks, count);
    return own.value_or(last + 1);
}

bool DownloadManager::resumeBatch(const QList<qint64>& ids) {
    if (!transfers_enabled_) {
        return false;
    }
    return act([this, &ids](bool resume) {
        Plan plan;
        for (const auto id : ids) {
            if (resume) {
                planResume(plan, id);
            }
        }
        return plan;
    });
}

void DownloadManager::planResume(Plan& plan, qint64 id) const {
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || it->state != TaskState::Paused) {
        return;
    }
    if (it->held) {
        const auto place = lastPlace(plan, it->slug);
        edit(plan, id).queueOrder = place;
        plan.released.insert(id);
    }
    auto& task = edit(plan, id);
    task.pausedWithAll = false;
    task.held = false;
    // Always transition through Queued so pump() enforces maxConcurrent and queue order,
    // unpausing an existing transfer gid without spawning a duplicate transfer.
    task.state = TaskState::Queued;
    plan.resumed.insert(id);
}

void DownloadManager::cancel(qint64 id) {
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || !inLine(*it)) {
        return;
    }
    if (cancelBatch({id}, false)) {
        pump();
    }
}

bool DownloadManager::cancelBatch(const QList<qint64>& ids, bool forget, const QList<qint64>& also,
                                  bool silent) {
    if (!transfers_enabled_) {
        return false;
    }
    enum class CancelKind { Native, JdDefer, JdAbort, JdPending };
    struct PlannedCancel {
        Task task;
        CancelKind kind = CancelKind::Native;
        bool hasStaging = false;
    };
    QList<PlannedCancel> planned;
    QueueWrite changes{.removed = also};
    for (const auto id : also) {
        if (const auto task = tasks_.value(id);
            task.state == TaskState::Failed && hasVideoExtension(task.targetPath)) {
            changes.abandoned.append({.slug = task.slug, .target = task.targetPath});
        }
    }
    QList<Task> given_up;
    const auto now = currentUtcTime();
    for (const auto id : ids) {
        const auto it = tasks_.constFind(id);
        if (it == tasks_.cend() || !inLine(*it)) {
            continue;
        }
        Task next = *it;
        given_up.append(next);
        if (next.handedOver()) {
            next.again = Again::No;
            const bool busy = live_.contains(id) && live_.value(id).jdBusy;
            if (next.engineJobId <= 0 && !busy) {
                // Dead unconfirmed submission with no addLinks in flight: nothing to send to JD.
                next.engineSubmission.clear();
                next.engineJobId = 0;
                next.engineLinkIds.clear();
                next.enginePhase.clear();
                next.state = TaskState::Cancelled;
                next.held = false;
                next.forced = false;
                next.bytesPerSecond = 0;
                next.issue = TaskIssue::None;
                next.issueDetail.clear();
                next.finishedAt = now;
                planned.append({next, CancelKind::Native, true});
                if (forget) {
                    changes.removed.append(id);
                    continue;
                }
            } else if (next.engineJobId > 0 &&
                       (next.state == TaskState::Failed ||
                        (next.state == TaskState::Waiting && next.issue == TaskIssue::Engine))) {
                // Already failed or waiting on JD offline: vanish from visible Descargas at once
                // and drain abort + removeLinks silently (notifying only if JD is still offline).
                changes.addPendingJdCancels.append(pendingCancelFrom(next, now));
                next.engineSubmission.clear();
                next.engineJobId = 0;
                next.engineLinkIds.clear();
                next.enginePhase.clear();
                next.state = TaskState::Cancelled;
                next.held = false;
                next.forced = false;
                next.bytesPerSecond = 0;
                next.issue = TaskIssue::None;
                next.issueDetail.clear();
                next.finishedAt = now;
                planned.append({next, CancelKind::JdPending, false});
                if (forget) {
                    changes.removed.append(id);
                    continue;
                }
            } else {
                const bool defer = next.engineJobId <= 0 || busy;
                if (forget) {
                    forgotten_.insert(id);
                }
                next.enginePhase =
                    defer ? QStringLiteral("cancel_requested") : QStringLiteral("cancelling");
                if (!defer && next.state != TaskState::Downloading) {
                    next.state = TaskState::Downloading;
                    next.issue = TaskIssue::None;
                    next.issueDetail.clear();
                    next.retryAt = {};
                }
                planned.append({next, defer ? CancelKind::JdDefer : CancelKind::JdAbort, false});
            }
        } else {
            const bool has_staging = next.engine != DownloadEngine::Native;
            next.state = TaskState::Cancelled;
            next.held = false;
            next.forced = false;
            next.bytesPerSecond = 0;
            next.finishedAt = now;
            planned.append({next, CancelKind::Native, has_staging});
            if (forget) {
                changes.removed.append(id);
                if (hasVideoExtension(next.targetPath)) {
                    changes.abandoned.append({.slug = next.slug, .target = next.targetPath});
                }
                continue;
            }
        }
        changes.changed.append(next);
    }
    // Cancelling lowers activity: it applies even if the queue cannot be saved.
    keep(changes);
    // Commit in-memory task state before side effects so reused-path checks see the full batch.
    for (const auto& item : planned) {
        tasks_[item.task.id] = item.task;
        syncEpisodeIndex(tasks_[item.task.id]);
    }
    const bool queued_pending_jd = !changes.addPendingJdCancels.isEmpty();
    for (const auto& pending : std::as_const(changes.addPendingJdCancels)) {
        const auto key = keyOf(pending);
        auto& live = pending_jd_cancels_[key];
        live.item = pending;
        live.notifyIfOffline = live.notifyIfOffline || !silent;
        live.failures = 0;
        live.nextAttemptAt = {};
    }
    QList<AbandonedPartials> discarded;
    for (const auto& item : planned) {
        const auto id = item.task.id;
        switch (item.kind) {
        case CancelKind::JdDefer:
            break;
        case CancelKind::JdPending:
            live_.remove(id);
            forgotten_.remove(id);
            break;
        case CancelKind::JdAbort:
            if (!tasks_.contains(id) || !tasks_.value(id).beingCancelled()) {
                break;
            }
            live_[id].jdBusy = true;
            jdRequest(id, QStringLiteral("/linkgrabberv2/abort"), {item.task.engineJobId},
                      [this, id](const auto&) { cancelJd(id); });
            break;
        case CancelKind::Native:
            if (item.hasStaging) {
                dropStaging(id);
            }
            if (forget || live_.value(id).gid.isEmpty()) {
                dropTransfer(id);
                if (!forget) {
                    discarded.append({.slug = item.task.slug, .target = item.task.targetPath});
                }
                live_.remove(id);
                break;
            }
            // The partial files go once the engine has let go of them, unless the episode was
            // asked for again meanwhile: they are then that task's.
            dropTransfer(id, [this, path = item.task.targetPath] {
                const bool reused = std::ranges::any_of(tasks_, [&path](const Task& other) {
                    return !finished(other.state) && other.targetPath == path;
                });
                if (!reused) {
                    deletePartials(path);
                }
            });
            live_.remove(id);
            break;
        }
    }
    discardPartials(discarded);
    // Out of the list, they may come back (putBack()): their files wait for it.
    discardPartials(changes.abandoned, services_.undoTime);
    for (const auto& task : std::as_const(changes.changed)) {
        if (tasks_.contains(task.id)) {
            emit taskChanged(task.id);
        }
    }
    dropRows(changes.removed);
    syncForcedActiveCount();
    announceDismissed(given_up);
    if (queued_pending_jd) {
        drainPendingJdCancels();
    }
    return true;
}

void DownloadManager::announceDismissed(const QList<Task>& tasks) {
    QMap<QString, QList<double>> episodes;
    for (const auto& task : tasks) {
        episodes[task.slug].append(task.number);
    }
    for (auto it = episodes.cbegin(); it != episodes.cend(); ++it) {
        emit dismissed(it.key(), it.value());
    }
}

QList<Task> DownloadManager::removeAll(const QList<qint64>& ids) {
    return removeBatch(ids, false);
}

QList<Task> DownloadManager::removeBatch(const QList<qint64>& ids, bool silent) {
    if (!transfers_enabled_) {
        return {};
    }
    QList<Task> before;
    QList<Task> given_up;
    QList<qint64> unfinished;
    QList<qint64> done;
    for (const auto id : QSet<qint64>(ids.cbegin(), ids.cend())) {
        const auto it = tasks_.constFind(id);
        if (it == tasks_.cend()) {
            continue;
        }
        before.append(*it);
        if (!finished(it->state) || (it->state == TaskState::Failed && it->handedOver())) {
            unfinished.append(id);
            continue;
        }
        done.append(id);
        if (it->state == TaskState::Failed) {
            given_up.append(*it);
        }
    }
    if (before.isEmpty()) {
        return {};
    }
    cancelBatch(unfinished, true, done, silent);
    announceDismissed(given_up);
    pump();
    return before;
}

int DownloadManager::putBack(const QList<Task>& tasks) {
    if (!transfers_enabled_ || stopping_) {
        return 0;
    }
    if (savesPending()) {
        flush(false);
    }
    QSet<std::pair<QString, double>> completed;
    for (const auto& task : std::as_const(tasks_)) {
        if (task.state == TaskState::Completed) {
            completed.insert({task.slug, task.number});
        }
    }
    QueueWrite changes;
    for (auto task : tasks) {
        const auto current = tasks_.constFind(task.id);
        const bool listed = current != tasks_.cend();
        // A row still to be deleted would take the one that comes back with it.
        if (undeleted_.contains(task.id) || task.state == TaskState::Cancelled ||
            (listed && current->state != TaskState::Cancelled) ||
            activeTaskFor(task.slug, task.number) || completed.contains({task.slug, task.number})) {
            continue;
        }
        if (task.state != TaskState::Completed) {
            task.bytesPerSecond = 0;
            if (discarded_.contains(task.targetPath)) {
                changes.settled.append({.slug = task.slug, .target = task.targetPath});
                // A check counts its own bytes: the file it reads is whole.
                if (task.state == TaskState::Verifying) {
                    task.bytesDone = task.bytesTotal;
                }
            } else {
                // Its partial files are gone, or JDownloader had it and no longer does.
                task.bytesDone = 0;
                task.sourceId.clear();
            }
            if (task.engine != DownloadEngine::Native) {
                // Never reuse a staging folder that an older JDownloader job or pending cancel
                // may still write to or delete on reconnect.
                task.engineDestination = QFileInfo(task.targetPath).absolutePath() +
                                         QStringLiteral("/.jd-") +
                                         QUuid::createUuid().toString(QUuid::Id128);
            }
            task.engineSubmission.clear();
            task.engineJobId = 0;
            task.engineLinkIds.clear();
            task.enginePhase.clear();
            task.again = Again::No;
            if (task.state != TaskState::Paused && task.state != TaskState::Failed) {
                clearForRetry(task);
            }
        }
        (listed ? changes.changed : changes.restored).append(task);
    }
    if (changes.changed.isEmpty() && changes.restored.isEmpty()) {
        return 0;
    }
    if (const auto saved = write(changes); !saved) {
        qWarning("download queue: %s", qPrintable(saved.error().message));
        emit actionNotSaved();
        return 0;
    }
    for (const auto& back : std::as_const(changes.settled)) {
        discarded_.remove(back.target);
    }
    for (const auto& task : changes.changed + changes.restored) {
        tasks_.insert(task.id, task);
        syncEpisodeIndex(task);
    }
    for (const auto& task : std::as_const(changes.changed)) {
        if (tasks_.contains(task.id)) {
            emit taskChanged(task.id);
        }
    }
    for (const auto& task : std::as_const(changes.restored)) {
        emit taskAdded(task.id);
    }
    pump();
    return static_cast<int>(changes.changed.size() + changes.restored.size());
}

void DownloadManager::withdraw(const QList<qint64>& ids, const QList<Task>& replaced) {
    auto back = replaced;
    const auto before = removeBatch(ids, true);
    for (const auto& task : before) {
        if (!tasks_.contains(task.id)) {
            continue;
        }
        QList<Task> later;
        back.removeIf([&](const Task& row) {
            const bool its = row.slug == task.slug && row.number == task.number;
            if (its) {
                later.append(row);
            }
            return its;
        });
        withdrawn_.insert(task.id, later);
    }
    putBack(back);
}

bool DownloadManager::askAgain(qint64 id, TaskOrigin origin, bool held, bool forced) {
    auto task = tasks_.value(id);
    if (!task.beingCancelled()) {
        return false;
    }
    withdrawn_.remove(id);
    forgotten_.remove(id);
    if (task.again == Again::No || origin == TaskOrigin::Manual) {
        task.origin = origin;
    }
    task.again = std::max(task.again, forced ? Again::First : held ? Again::Later : Again::InLine);
    store(task);
    return true;
}

void DownloadManager::cancelled(qint64 id) {
    auto& task = tasks_[id];
    forgotten_.remove(id);
    if (const auto again = std::exchange(task.again, Again::No); again != Again::No) {
        releaseJd(id);
        live_.remove(id);
        clearForRetry(task);
        task.bytesDone = 0;
        task.bytesPerSecond = 0;
        task.held = again == Again::Later;
        task.forced = again == Again::First;
        if (task.held) {
            task.state = TaskState::Paused;
        }
        store(task);
        pump();
        return;
    }
    task.state = TaskState::Cancelled;
    task.forced = false;
    task.bytesPerSecond = 0;
    task.finishedAt = currentUtcTime();
    if (const auto withdrawn = withdrawn_.constFind(id); withdrawn != withdrawn_.cend()) {
        const auto back = *withdrawn;
        withdrawn_.erase(withdrawn);
        keep({.removed = {id}});
        dropRows({id});
        putBack(back);
    } else {
        store(task);
        live_.remove(id);
    }
    pump();
}

void DownloadManager::retry(qint64 id) {
    retryAll({id});
}

void DownloadManager::retryAll(const QList<qint64>& ids) {
    if (!transfers_enabled_)
        return;
    act([this, &ids](bool) {
        Plan plan;
        for (const auto id : ids) {
            planRetry(plan, id);
        }
        return plan;
    });
    pump();
}

void DownloadManager::planRetry(Plan& plan, qint64 id) const {
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() ||
        (it->state != TaskState::Failed && it->state != TaskState::Waiting) || it->unconfirmed()) {
        return;
    }
    if (it->state == TaskState::Waiting && it->issue == TaskIssue::Quota) {
        planQuotaLift(plan); // it goes with every other episode waiting for a quota
        return;
    }
    // A failed episode is looked for anew: the API may have stale links for it.
    if (it->state == TaskState::Failed) {
        plan.refreshed.insert(id);
    }
    clearForRetry(edit(plan, id));
}

void DownloadManager::planQuotaLift(Plan& plan) const {
    if (std::exchange(plan.liftsQuotas, true)) {
        return;
    }
    for (const auto& task : tasks_) {
        if (task.state == TaskState::Waiting && task.issue == TaskIssue::Quota) {
            clearForRetry(edit(plan, task.id));
        }
    }
}

void DownloadManager::planRestart(Plan& plan, qint64 id, bool resume) const {
    planRetry(plan, id);
    if (resume) {
        planResume(plan, id);
    }
}

void DownloadManager::planAgain(Plan& plan, qint64 id, bool resume, TaskOrigin origin,
                                bool held) const {
    const auto task = tasks_.value(id);
    if (task.held && origin == TaskOrigin::Automatic) {
        return; // only the person starts it
    }
    // What JDownloader has cannot be held.
    if (!held || task.handedOver()) {
        planRestart(plan, id, resume);
        return;
    }
    // Paused with the queue, it goes on with it.
    if (task.state == TaskState::Paused && task.pausedWithAll) {
        return;
    }
    planRetry(plan, id);
    auto& next = edit(plan, id);
    next.pausedWithAll = false;
    next.state = TaskState::Paused;
    next.held = true;
}

void DownloadManager::retryWaiting(const QString& slug) {
    retryWaiting(QStringList{slug});
}

void DownloadManager::retryWaiting(const QStringList& slugs) {
    auto ids = idsOf(slugs);
    ids.removeIf([this](qint64 id) { return tasks_.value(id).state != TaskState::Waiting; });
    retryAll(ids);
}

QList<qint64> DownloadManager::completedOf(const QString& slug,
                                           const QList<double>& numbers) const {
    QList<qint64> ids;
    for (const auto& task : tasks_) {
        if (task.state == TaskState::Completed && task.slug == slug &&
            numbers.contains(task.number)) {
            ids.append(task.id);
        }
    }
    return ids;
}

void DownloadManager::dropRows(const QList<qint64>& ids) {
    for (const auto id : ids) {
        if (const auto it = tasks_.find(id); it != tasks_.end()) {
            removeFromEpisodeIndex(*it);
            tasks_.erase(it);
        }
        unsaved_.remove(id);
        live_.remove(id);
        forgotten_.remove(id);
    }
    for (const auto id : ids) {
        emit taskRemoved(id);
    }
}

void DownloadManager::pauseAll() {
    if (pauseBatch(tasks_.keys(), Stop::WithAll)) {
        pump();
    }
}

void DownloadManager::resumeAll() {
    if (!transfers_enabled_ || stopping_) {
        return;
    }
    // What pausing all stopped goes on; what was paused on its own waits, unless nothing still
    // paused was paused all together (one cancelled since keeps its mark). What is held is not in
    // the queue.
    const bool together = std::ranges::any_of(tasks_, [](const Task& task) {
        return task.state == TaskState::Paused && task.pausedWithAll;
    });
    QList<qint64> ids;
    for (const auto id : tasks_.keys()) {
        if (const auto task = tasks_.value(id); !task.held && (!together || task.pausedWithAll)) {
            ids.append(id);
        }
    }
    if (!resumeBatch(ids)) {
        return;
    }
    const bool was_running = queueRunning();
    queue_running_ = true;
    if (!was_running) {
        emit queueStateChanged();
    }
    pump();
}

void DownloadManager::pauseSeries(const QString& slug) {
    pauseSeries(QStringList{slug});
}

void DownloadManager::pauseSeries(const QStringList& slugs) {
    if (pauseBatch(idsOf(slugs), Stop::Alone)) {
        pump();
    }
}

void DownloadManager::resumeSeries(const QString& slug) {
    resumeSeries(QStringList{slug});
}

void DownloadManager::resumeSeries(const QStringList& slugs) {
    if (resumeBatch(idsOf(slugs))) {
        pump();
    }
}

void DownloadManager::retryFailed(const QString& slug) {
    retryFailed(QStringList{slug});
}

void DownloadManager::retryFailed(const QStringList& slugs) {
    retryAll(idsOf(slugs));
}

void DownloadManager::cancelSeries(const QString& slug) {
    cancelAll(idsOf({slug}));
}

void DownloadManager::cancelAll(const QList<qint64>& ids) {
    if (cancelBatch(ids, false)) {
        pump();
    }
}

void DownloadManager::reorder(const QStringList& slugs) {
    if (!transfers_enabled_)
        return;
    const auto current = seriesOrder();
    QSet<QString> left(current.cbegin(), current.cend());
    QStringList order;
    for (const auto& slug : slugs + current) {
        if (left.remove(slug)) {
            order.append(slug);
        }
    }
    act([this, &order](bool) {
        Plan plan;
        planOrder(plan, order);
        return plan;
    });
}

void DownloadManager::reorderEpisodes(const QString& slug, const QList<qint64>& ids) {
    if (!transfers_enabled_) {
        return;
    }
    QHash<qint64, qsizetype> places;
    for (qsizetype index = 0; index < ids.size(); ++index) {
        places.insert(ids.at(index), index);
    }
    act([this, &slug, &ids, &places](bool) {
        Plan plan;
        planOrder(plan, seriesOrder(), [&](const QString& series, QList<Task>& episodes) {
            if (series != slug) {
                return;
            }
            const auto place = [&](const Task& task) { return places.value(task.id, ids.size()); };
            std::ranges::stable_sort(episodes, {}, place);
        });
        return plan;
    });
}

} // namespace animehub::downloads
