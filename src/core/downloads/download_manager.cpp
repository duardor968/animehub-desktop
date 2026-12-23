#include "download_manager.h"

#include "library/library_types.h"
#include "util/file_names.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkProxy>
#include <QPointer>
#include <QStorageInfo>
#include <QThreadPool>
#include <QUuid>

#include <algorithm>
#include <array>
#include <tuple>
#include <utility>

namespace animehub::downloads {
namespace {

using namespace std::chrono_literals;

constexpr int kMaxNetworkAttempts = 6;
constexpr int kMaxSourceAttempts = 3;
constexpr qint64 kSpaceMargin = 256LL * 1024 * 1024;
// Without MEGA's own time, when a quota-bound episode tries MEGA again.
constexpr auto kQuotaWait = 30min;
constexpr auto kProgressSaveInterval = 5s;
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

// A target path that already names its video, once a native source was found.
bool hasVideoExtension(const QString& path) {
    static const QStringList kExtensions{
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("webm"),
        QStringLiteral("mov"), QStringLiteral("m4v"), QStringLiteral("ts")};
    return kExtensions.contains(QFileInfo(path).suffix().toLower());
}

// The JDownloader the settings name for what AnimeHub does not download: the engine's, or while
// AnimeHub downloads, the one chosen for the other servers.
DownloadEngine jdRoute(const DownloadSettings& settings) {
    return settings.engine != DownloadEngine::Native ? settings.engine : settings.otherServers;
}

} // namespace

DownloadManager::DownloadManager(Services services, std::function<DownloadSettings()> settings,
                                 QObject* parent)
    : QObject(parent), services_(services), settings_(std::move(settings)) {
    jd_network_.setProxy(QNetworkProxy::NoProxy);
    poll_timer_.setInterval(services_.pollInterval);
    connect(&poll_timer_, &QTimer::timeout, this, &DownloadManager::poll);
    jd_poll_timer_.setInterval(services_.jdPollInterval);
    connect(&jd_poll_timer_, &QTimer::timeout, this, &DownloadManager::pollJdTasks);
    wake_timer_.setSingleShot(true);
    connect(&wake_timer_, &QTimer::timeout, this, &DownloadManager::pump);
    save_retry_timer_.setSingleShot(true);
    save_retry_timer_.setInterval(services_.saveRetryInterval);
    connect(&save_retry_timer_, &QTimer::timeout, this, &DownloadManager::retryUnsaved);
    connect(&services_.transfer, &ITransferEngine::ready, this, &DownloadManager::pump);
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
    if (transfers_enabled_) {
        if (auto requeued = services_.repository.requeueInterrupted(); !requeued) {
            qWarning("download queue: %s", qPrintable(requeued.error().message));
        }
    }
    if (auto all = services_.repository.all()) {
        const auto now = currentUtcTime();
        QList<Task> woken;
        for (auto task : *all) {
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
                if (transfers_enabled_) {
                    woken.append(task);
                }
            }
            tasks_.insert(task.id, task);
            syncEpisodeIndex(task);
            // A quota outlives a restart: what waits for it says until when its server is out.
            if (waitsForMega(task) && task.retryAt > now && task.retryAt > mega_until_) {
                mega_until_ = task.retryAt;
                mega_until_known_ = task.issueDetail == kMegaStatedTime;
            } else if (waitsForTransferIt(task) && task.retryAt > now &&
                       task.retryAt > transfer_it_until_) {
                transfer_it_until_ = task.retryAt;
            }
        }
        if (!woken.isEmpty()) {
            if (auto saved = services_.repository.save(woken); !saved) {
                qWarning("download queue: %s", qPrintable(saved.error().message));
            }
        }
    }
    // Earlier versions numbered every task on its own; a series now shares one place.
    if (transfers_enabled_)
        applySeriesOrder(seriesOrder(), false);
    syncForcedActiveCount(false);
    emit loaded();
    evaluateScheduleInternal(currentLocalTime());
    if (!transfers_enabled_)
        return;
    if (hasPendingNativeWork()) {
        ensureTransferEngineStarted();
    }
    pump();
}

void DownloadManager::shutdown(std::function<void()> done, bool save_session) {
    if (!transfers_enabled_) {
        stopping_ = true;
        done();
        return;
    }
    stopping_ = true;
    poll_timer_.stop();
    jd_poll_timer_.stop();
    wake_timer_.stop();
    save_retry_timer_.stop();
    QList<Task> requeued;
    QSet<qint64> requeued_ids;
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
            requeued.append(*it);
            requeued_ids.insert(it.key());
        }
    }
    // A last chance for what could not be saved while running.
    for (const auto id : std::as_const(unsaved_)) {
        if (const auto it = tasks_.constFind(id);
            it != tasks_.cend() && !requeued_ids.contains(id)) {
            requeued.append(*it);
        }
    }
    if (!requeued.isEmpty()) {
        if (auto saved = services_.repository.save(requeued); !saved) {
            qWarning("download queue: %s", qPrintable(saved.error().message));
        } else {
            unsaved_.clear();
        }
    }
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

bool DownloadManager::scheduleOverridden() const {
    return schedule_overridden_;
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
    persistOrRetry(to_save);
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
            pauseBatch(ids, true); // applies even when it cannot be saved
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

void DownloadManager::overrideScheduleUntilNextBoundary() {
    if (stopping_ || (started_ && !transfers_enabled_)) {
        return;
    }
    const auto now_local = currentLocalTime();
    const auto schedule = settings_().schedule;
    last_schedule_ = schedule;
    has_last_schedule_ = true;
    const auto eval = evaluate(schedule, now_local);
    if (eval.allowed) {
        return;
    }
    const bool changed = !schedule_overridden_ || schedule_blocked_ ||
                         schedule_override_until_ != eval.nextAllowedLocal;
    schedule_overridden_ = true;
    schedule_override_until_ = eval.nextAllowedLocal;
    schedule_blocked_ = false;
    next_schedule_start_ = eval.nextAllowedLocal;
    next_schedule_change_ = eval.nextChangeLocal;
    if (changed) {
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
    if (forceOneTask(id)) {
        pump();
    }
}

void DownloadManager::forceSeries(const QString& slug) {
    bool changed = false;
    for (const auto id : idsOf(slug)) {
        changed = forceOneTask(id) || changed;
    }
    if (changed) {
        pump();
    }
}

bool DownloadManager::forceOneTask(qint64 id) {
    if (!transfers_enabled_ || stopping_) {
        return false;
    }
    const auto it = tasks_.find(id);
    if (it == tasks_.end()) {
        return false;
    }
    switch (it->state) {
    case TaskState::Completed:
    case TaskState::Cancelled:
        return false;
    case TaskState::Failed:
        if (it->unconfirmed()) {
            return false;
        }
        it->forced = true;
        live_[id].refresh = true;
        requeueRetry(*it);
        return true;
    case TaskState::Waiting:
        if (it->unconfirmed()) {
            return false;
        }
        it->forced = true;
        if (it->issue == TaskIssue::Quota) {
            liftMegaQuota();
        } else {
            requeueRetry(*it);
        }
        return true;
    case TaskState::Paused:
        it->forced = true;
        return resumeTask(id);
    case TaskState::Queued:
        if (!it->forced) {
            it->forced = true;
            store(*it);
        }
        return true;
    case TaskState::Resolving:
    case TaskState::Downloading:
    case TaskState::Verifying:
        if (!it->forced) {
            it->forced = true;
            store(*it);
        }
        return true;
    }
    return false;
}

QList<Task> DownloadManager::tasks() const {
    QList<Task> line;
    QList<Task> done;
    for (const auto& task : tasks_) {
        (inLine(task) ? line : done).append(task);
    }
    sortByQueue(line);
    std::ranges::sort(done,
                      [](const Task& a, const Task& b) { return a.finishedAt > b.finishedAt; });
    return line + done;
}

// A series takes the place of its earliest task in line; inside it, episodes go by number.
void DownloadManager::sortByQueue(QList<Task>& tasks) const {
    QHash<QString, qint64> places;
    for (const auto& task : tasks_) {
        if (!inLine(task)) {
            continue;
        }
        const auto place = places.constFind(task.slug);
        if (place == places.cend() || task.queueOrder < *place) {
            places.insert(task.slug, task.queueOrder);
        }
    }
    const auto key = [&places](const Task& task) {
        return std::tuple(places.value(task.slug, task.queueOrder), task.slug, task.number,
                          task.id);
    };
    std::ranges::sort(tasks, [&key](const Task& a, const Task& b) { return key(a) < key(b); });
}

QStringList DownloadManager::seriesOrder() const {
    auto line = tasks_.values();
    line.removeIf([](const Task& task) { return !inLine(task); });
    sortByQueue(line);
    QStringList order;
    for (const auto& task : line) {
        if (order.isEmpty() || order.constLast() != task.slug) {
            order.append(task.slug);
        }
    }
    return order;
}

// Numbers the series 1, 2, 3... as in `order`; the tasks of a series share its number. A new
// episode takes the number of its series, a new series a higher one: it goes last.
void DownloadManager::applySeriesOrder(const QStringList& order, bool announce) {
    QList<Task> moved;
    for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
        const qint64 place = order.indexOf(it->slug) + 1;
        if (inLine(*it) && place > 0 && it->queueOrder != place) {
            it->queueOrder = place;
            moved.append(*it);
        }
    }
    if (auto saved = services_.repository.save(moved); !saved) {
        qWarning("download queue: %s", qPrintable(saved.error().message));
    }
    if (announce) {
        for (const auto& task : moved) {
            emit taskChanged(task.id);
        }
    }
}

QList<qint64> DownloadManager::idsOf(const QString& slug) const {
    QList<qint64> ids;
    for (const auto& task : tasks_) {
        if (task.slug == slug) {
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
    storeBatch(batch);
    emit megaQuotaChanged();
    pump();
}

std::expected<qint64, QString> DownloadManager::enqueue(const QString& slug, double number,
                                                        const QString& anime_title,
                                                        TaskOrigin origin, EnqueuePolicy policy) {
    if (!transfers_enabled_)
        return std::unexpected(QStringLiteral("Las descargas están desactivadas en este perfil."));
    const auto settings = settings_();
    const bool hold_without_start =
        policy == EnqueuePolicy::EnqueueOnly ||
        (policy == EnqueuePolicy::FollowSettings && !settings.enqueueStartsQueue);
    if (const auto existing = activeTaskFor(slug, number)) {
        if (policy == EnqueuePolicy::Force) {
            forceTask(existing->id);
            return existing->id;
        }
        if (hold_without_start && normalRunning() == 0 && queue_running_) {
            queue_running_ = false;
            emit queueStateChanged();
        }
        bool changed = false;
        if (existing->state == TaskState::Failed) {
            changed = retryTask(existing->id);
        } else if (existing->state == TaskState::Paused) {
            changed = resumeTask(existing->id);
        }
        if (changed && (!hold_without_start || queue_running_)) {
            pump();
        }
        return existing->id;
    }
    if (settings.directory.isEmpty() || !QDir().mkpath(settings.directory)) {
        return std::unexpected(QStringLiteral("La carpeta de descargas no está disponible."));
    }
    const auto folder = services_.library.workFolder(settings.directory, slug, anime_title);
    if (!folder)
        return std::unexpected(folder.error().message);
    const bool forced = (policy == EnqueuePolicy::Force);
    auto created = services_.repository.create(slug, number, anime_title, settings.audio, origin,
                                               util::downloadBasePath(*folder, anime_title, number),
                                               settings.engine, settings.jdEndpoint.toString(),
                                               settings.jdDeviceId, forced);
    if (!created) {
        return std::unexpected(created.error().message);
    }
    forgetCompleted(slug, {number});
    tasks_.insert(created->id, *created);
    syncEpisodeIndex(*created);
    emit taskAdded(created->id);
    if (forced) {
        pump();
    } else if (hold_without_start && normalRunning() == 0) {
        if (queue_running_) {
            queue_running_ = false;
            emit queueStateChanged();
        }
    } else {
        pump();
    }
    return created->id;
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
    const bool hold_without_start =
        policy == EnqueuePolicy::EnqueueOnly ||
        (policy == EnqueuePolicy::FollowSettings && !settings.enqueueStartsQueue);
    if (!sourceRequestId.isEmpty()) {
        if (settings.directory.isEmpty())
            return std::unexpected(
                QStringLiteral("La solicitud no tiene un destino local fijado."));
        const auto folder = services_.library.workFolder(settings.directory, slug, anime_title);
        if (!folder)
            return std::unexpected(folder.error().message);
        QList<std::pair<double, QString>> episodes;
        for (const auto number : wanted)
            episodes.append({number, util::downloadBasePath(*folder, anime_title, number)});
        auto created = services_.repository.createMany(
            slug, episodes, anime_title, settings.audio, origin, settings.engine,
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
            forgetCompleted(slug, created_numbers);
        }
        for (const auto id : *ids) {
            if (tasks_.contains(id)) {
                if (forced) {
                    forceOneTask(id);
                }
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
        Enqueued remote_result{.added = static_cast<int>(created->size()), .taskIds = *ids};
        if (forced) {
            pump();
            remote_result.started = true;
        } else if (hold_without_start && normalRunning() == 0) {
            if (queue_running_) {
                queue_running_ = false;
                emit queueStateChanged();
            }
            remote_result.started = false;
        } else {
            pump();
            remote_result.started = queueRunning() && scheduleAllowsNormal();
        }
        return remote_result;
    }
    QList<qint64> stopped;
    QList<qint64> existing_force;
    QList<double> fresh;
    for (const auto number : wanted) {
        if (const auto existing = activeTaskFor(slug, number)) {
            if (forced) {
                existing_force.append(existing->id);
            } else if (existing->state == TaskState::Failed ||
                       existing->state == TaskState::Paused) {
                stopped.append(existing->id);
            }
        } else {
            fresh.append(number);
        }
    }
    Enqueued result;
    if (!fresh.isEmpty()) {
        if (settings.directory.isEmpty() || !QDir().mkpath(settings.directory)) {
            return std::unexpected(QStringLiteral("La carpeta de descargas no está disponible."));
        }
        const auto folder = services_.library.workFolder(settings.directory, slug, anime_title);
        if (!folder)
            return std::unexpected(folder.error().message);
        QList<std::pair<double, QString>> episodes;
        for (const auto number : fresh) {
            episodes.append({number, util::downloadBasePath(*folder, anime_title, number)});
        }
        auto created = services_.repository.createMany(
            slug, episodes, anime_title, settings.audio, origin, settings.engine,
            settings.jdEndpoint.toString(), settings.jdDeviceId, {}, forced);
        if (!created) {
            return std::unexpected(created.error().message);
        }
        forgetCompleted(slug, fresh);
        for (auto& task : *created) {
            tasks_.insert(task.id, task);
            syncEpisodeIndex(task);
            emit taskAdded(task.id);
            result.taskIds.append(task.id);
        }
        result.added = static_cast<int>(created->size());
    }
    if (forced) {
        for (const auto id : existing_force) {
            const auto prev_state = tasks_.value(id).state;
            if (forceOneTask(id)) {
                if (prev_state == TaskState::Failed || prev_state == TaskState::Paused) {
                    ++result.restarted;
                }
                result.taskIds.append(id);
            }
        }
        pump();
        result.started = true;
    } else {
        const bool held_idle = hold_without_start && normalRunning() == 0;
        if (held_idle && queue_running_) {
            queue_running_ = false;
            emit queueStateChanged();
        }
        for (const auto id : stopped) {
            if (tasks_.value(id).state == TaskState::Failed ? retryTask(id) : resumeTask(id)) {
                ++result.restarted;
                result.taskIds.append(id);
            }
        }
        if (held_idle) {
            result.started = false;
        } else {
            pump();
            result.started = queueRunning() && scheduleAllowsNormal();
        }
    }
    return result;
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

int DownloadManager::normalRunning() const {
    return static_cast<int>(std::ranges::count_if(tasks_, [](const Task& task) {
        if (task.forced) {
            return false;
        }
        return task.engine == DownloadEngine::Native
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
    for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
        if (it->state != TaskState::Waiting) {
            continue;
        }
        if (!it->retryAt.isValid() || it->retryAt <= now_utc) {
            it->state = TaskState::Queued;
            store(*it);
        } else if (!next_wake_utc.isValid() || it->retryAt < next_wake_utc) {
            next_wake_utc = it->retryAt;
        }
    }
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

    {
        const auto current_settings = settings_();
        const int limit = std::max(1, current_settings.maxConcurrent);
        const int forced_limit = limit + std::max(0, current_settings.maxExtraForced);
        auto queued = tasks_.values();
        queued.removeIf([](const Task& task) { return task.state != TaskState::Queued; });
        sortByQueue(queued);

        const auto start_queued = [this](const Task& task) {
            const bool native = task.engine == DownloadEngine::Native;
            if (native) {
                if (const auto live = live_.find(task.id);
                    live != live_.end() && !live->gid.isEmpty()) {
                    services_.transfer.resume(live->gid);
                    setState(task.id, TaskState::Downloading);
                    return;
                }
            }
            resolve(task.id);
        };

        // Already handed-over JDownloader tasks are observed immediately after restart even when
        // the local queue is paused or outside a schedule window (no new hand-overs are sent).
        for (const auto& task : queued) {
            if (task.handedOver()) {
                resolve(task.id);
            }
        }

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
            if (running(native) >= forced_limit) {
                continue;
            }
            start_queued(task);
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
                if (running(native) >= limit) {
                    continue;
                }
                start_queued(task);
            }
        }
    }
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
            if (candidates.isEmpty()) {
                auto& excluded = tasks_[id].excludedServers;
                for (const auto& episode : result->value.episodes) {
                    for (const auto& link : episode.links) {
                        if (!providers.contains(link.provider) &&
                            !excluded.contains(link.provider)) {
                            excluded.append(link.provider);
                        }
                    }
                }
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
    auto& task = tasks_[id];
    auto& live = live_[id];
    const auto directory = task.engineDestination.isEmpty()
                               ? QFileInfo(task.targetPath).absolutePath()
                               : task.engineDestination;

    // A different source means the bytes on disk belong to another file.
    if (!task.sourceId.isEmpty() && (task.sourceId != source_id || task.provider != provider)) {
        deletePartials(task.targetPath);
        task.bytesDone = 0;
    }
    if (!hasVideoExtension(task.targetPath)) {
        task.targetPath += util::videoExtension(provider_name);
    }
    if (!util::isInside(task.targetPath, directory)) {
        fail(id, TaskIssue::Storage, QStringLiteral("destination outside the download folder"));
        return;
    }
    const QFileInfo target(task.targetPath);
    if (!QDir().mkpath(target.absolutePath())) {
        fail(id, TaskIssue::Storage, target.absolutePath());
        return;
    }
    // Both are MEGA-encrypted: the bytes land as `.mega` and are decrypted and checked after.
    const bool is_mega = provider == api::Provider::Mega || provider == api::Provider::TransferIt;
    live.partialPath =
        task.targetPath + (is_mega ? QStringLiteral(".mega") : QStringLiteral(".part"));
    live.megaLink = std::move(mega_link);
    live.megaUrl = is_mega ? url : QUrl();
    const qint64 on_disk = QFileInfo(live.partialPath).size();
    const qint64 needed = (is_mega ? 2 * size : size) - on_disk + kSpaceMargin;
    const QStorageInfo storage(target.absolutePath());
    if (storage.isValid() && storage.bytesAvailable() < needed) {
        fail(id, TaskIssue::NoSpace, QString::number(needed));
        return;
    }

    task.provider = provider;
    task.sourceId = source_id;
    task.bytesTotal = size;
    // A whole file without aria2's control file finished while AnimeHub was not watching
    // (closed or crashed right then): finish it instead of downloading it again.
    if (size > 0 && on_disk == size &&
        !QFileInfo::exists(live.partialPath + QStringLiteral(".aria2"))) {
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
    auto& live = live_[id];
    if (!live.gid.isEmpty()) {
        services_.transfer.remove(live.gid);
        live.gid.clear();
    }
    QFile::remove(live.partialPath + QStringLiteral(".aria2"));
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
    QThreadPool::globalInstance()->start([self, id, generation, source, destination, link, cancel] {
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
            if (result) {
                QFile::remove(source);
                self->complete(id, destination);
                return;
            }
            switch (result.error()) {
            case mega::CryptoError::Integrity: {
                QFile::remove(source);
                auto& task = self->tasks_[id];
                task.sourceId.clear();
                task.bytesDone = 0;
                if (++task.attempts >= kMaxSourceAttempts) {
                    self->fail(id, TaskIssue::Integrity);
                } else {
                    task.state = TaskState::Queued;
                    self->store(task);
                    self->pump();
                }
                return;
            }
            case mega::CryptoError::Io:
                self->fail(id, TaskIssue::Storage, destination);
                return;
            case mega::CryptoError::Platform:
                self->fail(id, TaskIssue::Engine, QStringLiteral("AES"));
                return;
            case mega::CryptoError::Cancelled:
                return;
            }
        });
    });
}

void DownloadManager::complete(qint64 id, const QString& path, bool already_recorded) {
    auto& task = tasks_[id];
    const auto size = QFileInfo(path).size();
    if (!already_recorded) {
        if (auto recorded = services_.library.setEpisodeFile(task.slug, task.number, path, size);
            !recorded) {
            qWarning("library: %s", qPrintable(recorded.error().message));
            fail(id, TaskIssue::Storage,
                 QStringLiteral("No se pudo guardar el vídeo en la biblioteca; está en ") +
                     QDir::toNativeSeparators(path));
            return;
        }
    }
    task.targetPath = path;
    task.bytesDone = size;
    task.bytesTotal = size;
    task.bytesPerSecond = 0;
    task.state = TaskState::Completed;
    task.forced = false;
    task.issue = TaskIssue::None;
    task.issueDetail.clear();
    task.detour = TaskIssue::None;
    task.finishedAt = currentUtcTime();
    live_.remove(id);
    store(task);
    emit taskCompleted(id);
    pump();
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
    case kNoSpace:
        fail(id, TaskIssue::NoSpace, message);
        return;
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

void DownloadManager::fail(qint64 id, TaskIssue issue, const QString& detail) {
    auto& task = tasks_[id];
    ++live_[id].generation;
    task.state = TaskState::Failed;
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
    syncEpisodeIndex(task);
    if (auto saved = services_.repository.save(task); !saved) {
        qWarning("download queue: %s", qPrintable(saved.error().message));
    }
    if (announce) {
        emit taskChanged(task.id);
    }
    syncForcedActiveCount(announce);
}

bool DownloadManager::storeBatch(const QList<Task>& batch, bool announce) {
    if (batch.isEmpty()) {
        return true;
    }
    if (!persist(batch)) {
        return false;
    }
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
    return true;
}

bool DownloadManager::persist(const QList<Task>& batch) {
    if (batch.isEmpty()) {
        return true;
    }
    if (auto saved = services_.repository.save(batch); !saved) {
        qWarning("download queue: %s", qPrintable(saved.error().message));
        if (!std::exchange(save_failure_reported_, true)) {
            emit saveFailed(saved.error().message);
        }
        return false;
    }
    if (unsaved_.isEmpty()) {
        save_failure_reported_ = false;
    }
    return true;
}

void DownloadManager::persistOrRetry(const QList<Task>& batch) {
    if (persist(batch)) {
        return;
    }
    for (const auto& task : batch) {
        unsaved_.insert(task.id);
    }
    save_retry_timer_.start();
}

void DownloadManager::retryUnsaved() {
    if (stopping_ || unsaved_.isEmpty()) {
        return;
    }
    // Their state now, which may have moved on since the save that failed.
    QList<Task> batch;
    for (const auto id : std::as_const(unsaved_)) {
        if (const auto it = tasks_.constFind(id); it != tasks_.cend()) {
            batch.append(*it);
        }
    }
    auto pending = std::exchange(unsaved_, {});
    if (!persist(batch)) {
        unsaved_ = std::move(pending);
        save_retry_timer_.start();
    }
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
    removeFiles({final_path + QStringLiteral(".part"), final_path + QStringLiteral(".part.aria2"),
                 final_path + QStringLiteral(".mega"), final_path + QStringLiteral(".mega.aria2")},
                10);
}

void DownloadManager::removeFiles(const QStringList& paths, int attempts_left) {
    // aria2 releases the files a moment after a removal; try again for a few seconds.
    QStringList pending;
    for (const auto& path : paths) {
        if (QFileInfo::exists(path) && !QFile::remove(path)) {
            pending.append(path);
        }
    }
    if (!pending.isEmpty() && attempts_left > 0) {
        QTimer::singleShot(500ms, this, [this, pending, attempts_left] {
            removeFiles(pending, attempts_left - 1);
        });
    }
}

void DownloadManager::pause(qint64 id) {
    if (pauseTask(id)) {
        pump();
    }
}

bool DownloadManager::pauseTask(qint64 id, bool with_all) {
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
    return pauseBatch({id}, with_all);
}

bool DownloadManager::pauseBatch(const QList<qint64>& ids, bool with_all) {
    if (!transfers_enabled_) {
        return false;
    }
    struct PlannedPause {
        Task task;
        bool wasDownloading = false;
    };
    QList<PlannedPause> planned;
    QList<Task> to_save;
    for (const auto id : ids) {
        const auto it = tasks_.constFind(id);
        if (it == tasks_.cend() || it->handedOver()) {
            continue;
        }
        if (it->state != TaskState::Downloading && it->state != TaskState::Resolving &&
            it->state != TaskState::Queued && it->state != TaskState::Waiting) {
            continue;
        }
        Task next = *it;
        const bool downloading = (it->state == TaskState::Downloading);
        if (downloading) {
            next.bytesPerSecond = 0;
        }
        next.pausedWithAll = with_all;
        next.forced = false;
        next.state = TaskState::Paused;
        planned.append({next, downloading});
        to_save.append(next);
    }
    if (to_save.isEmpty()) {
        return true;
    }
    // Pausing lowers activity: it applies even if the queue cannot be saved.
    persistOrRetry(to_save);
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
    return true;
}

void DownloadManager::resume(qint64 id) {
    if (resumeTask(id)) {
        pump();
    }
}

bool DownloadManager::resumeTask(qint64 id) {
    if (!transfers_enabled_) {
        return false;
    }
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || it->state != TaskState::Paused) {
        return false;
    }
    return resumeBatch({id});
}

bool DownloadManager::resumeBatch(const QList<qint64>& ids) {
    if (!transfers_enabled_) {
        return false;
    }
    QList<Task> to_save;
    for (const auto id : ids) {
        const auto it = tasks_.constFind(id);
        if (it == tasks_.cend() || it->state != TaskState::Paused) {
            continue;
        }
        Task next = *it;
        next.pausedWithAll = false;
        // Always transition through Queued so pump() enforces maxConcurrent and queue order,
        // unpausing an existing transfer gid without spawning a duplicate transfer.
        next.state = TaskState::Queued;
        to_save.append(next);
    }
    if (to_save.isEmpty()) {
        return true;
    }
    // Resuming raises activity: nothing goes on until it is saved.
    if (!persist(to_save)) {
        return false;
    }
    const bool engine_ready = services_.transfer.isReady();
    for (const auto& next : to_save) {
        if (!engine_ready) {
            live_[next.id].gid.clear();
        }
        tasks_[next.id] = next;
        syncEpisodeIndex(tasks_[next.id]);
    }
    for (const auto& next : to_save) {
        emit taskChanged(next.id);
    }
    syncForcedActiveCount();
    return true;
}

void DownloadManager::cancel(qint64 id) {
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || finished(it->state)) {
        return;
    }
    if (cancelBatch({id})) {
        pump();
    }
}

void DownloadManager::cancelTask(qint64 id) {
    (void)cancelBatch({id});
}

bool DownloadManager::cancelBatch(const QList<qint64>& ids) {
    if (!transfers_enabled_) {
        return false;
    }
    enum class CancelKind { Native, JdDefer, JdAbort };
    struct PlannedCancel {
        Task task;
        CancelKind kind = CancelKind::Native;
        bool hasStaging = false;
    };
    QList<PlannedCancel> planned;
    QList<Task> to_save;
    const auto now = currentUtcTime();
    for (const auto id : ids) {
        const auto it = tasks_.constFind(id);
        if (it == tasks_.cend() || !inLine(*it)) {
            continue;
        }
        Task next = *it;
        if (next.handedOver()) {
            const bool busy_or_unconfirmed =
                next.engineJobId <= 0 || (live_.contains(id) && live_.value(id).jdBusy);
            next.enginePhase = busy_or_unconfirmed ? QStringLiteral("cancel_requested")
                                                   : QStringLiteral("cancelling");
            planned.append(
                {next, busy_or_unconfirmed ? CancelKind::JdDefer : CancelKind::JdAbort, false});
        } else {
            const bool has_staging = next.engine != DownloadEngine::Native;
            next.state = TaskState::Cancelled;
            next.forced = false;
            next.bytesPerSecond = 0;
            next.finishedAt = now;
            planned.append({next, CancelKind::Native, has_staging});
        }
        to_save.append(next);
    }
    if (to_save.isEmpty()) {
        return true;
    }
    // Cancelling lowers activity: it applies even if the queue cannot be saved.
    persistOrRetry(to_save);
    // Commit in-memory task state before side effects so reused-path checks see the full batch.
    for (const auto& item : planned) {
        tasks_[item.task.id] = item.task;
        syncEpisodeIndex(tasks_[item.task.id]);
    }
    for (const auto& item : planned) {
        const auto id = item.task.id;
        switch (item.kind) {
        case CancelKind::JdDefer:
            break;
        case CancelKind::JdAbort:
            live_[id].jdBusy = true;
            jdRequest(id, QStringLiteral("/linkgrabberv2/abort"), {item.task.engineJobId},
                      [this, id](const auto&) { cancelJd(id); });
            break;
        case CancelKind::Native:
            if (item.hasStaging) {
                dropStaging(id);
            }
            // The partial files go once the engine has let go of them, unless the episode was
            // asked for again meanwhile: they are then that task's.
            dropTransfer(id, [this, id, path = item.task.targetPath] {
                const bool reused = std::ranges::any_of(tasks_, [id, &path](const Task& other) {
                    return other.id != id && !finished(other.state) && other.targetPath == path;
                });
                if (!reused) {
                    deletePartials(path);
                }
            });
            live_.remove(id);
            break;
        }
    }
    for (const auto& item : planned) {
        emit taskChanged(item.task.id);
    }
    syncForcedActiveCount();
    return true;
}

void DownloadManager::retry(qint64 id) {
    if (retryTask(id)) {
        pump();
    }
}

bool DownloadManager::retryTask(qint64 id) {
    if (!transfers_enabled_)
        return false;
    const auto it = tasks_.find(id);
    if (it == tasks_.end() || (it->state != TaskState::Failed && it->state != TaskState::Waiting) ||
        it->unconfirmed()) {
        return false;
    }
    if (it->state == TaskState::Waiting && it->issue == TaskIssue::Quota) {
        liftMegaQuota(); // it goes with every other episode waiting for MEGA
        return true;
    }
    // A failed episode is looked for anew: the API may have stale links for it.
    live_[id].refresh = it->state == TaskState::Failed;
    requeueRetry(*it);
    return true;
}

void DownloadManager::requeueRetry(Task& task) {
    task.attempts = 0;
    task.issue = TaskIssue::None;
    task.issueDetail.clear();
    task.jdUnreachable = false;
    task.retryAt = {};
    task.finishedAt = {};
    setState(task.id, TaskState::Queued);
}

void DownloadManager::liftMegaQuota() {
    if (!transfers_enabled_)
        return;
    const bool blocked = mega_until_.isValid();
    mega_until_ = {};
    mega_until_known_ = false;
    transfer_it_until_ = {};
    for (auto& task : tasks_) {
        // As when the quota frees by itself: JDownloader gets another chance.
        task.jdUnreachable = false;
        if (task.state == TaskState::Waiting && task.issue == TaskIssue::Quota) {
            requeueRetry(task);
        }
    }
    if (blocked) {
        emit megaQuotaChanged();
    }
}

void DownloadManager::retryWaiting(const QString& slug) {
    for (const auto id : idsOf(slug)) {
        if (tasks_.value(id).state == TaskState::Waiting) {
            retryTask(id);
        }
    }
    pump();
}

void DownloadManager::retryMegaQuota() {
    liftMegaQuota();
    pump();
}

// The task gives up its slot. aria2 keeps the partial file and its control file, so the
// transfer later continues where it stopped.
void DownloadManager::requeue(qint64 id) {
    if (!transfers_enabled_)
        return;
    dropTransfer(id);
    auto& task = tasks_[id];
    task.state = TaskState::Queued;
    task.bytesPerSecond = 0;
    store(task);
}

void DownloadManager::forgetCompleted(const QString& slug, const QList<double>& numbers) {
    if (numbers.isEmpty()) {
        return;
    }
    QList<qint64> stale;
    for (const auto& task : tasks_) {
        if (task.state == TaskState::Completed && task.slug == slug &&
            numbers.contains(task.number)) {
            stale.append(task.id);
        }
    }
    for (const auto id : stale) {
        forget(id);
    }
}

void DownloadManager::forget(qint64 id) {
    if (!transfers_enabled_)
        return;
    const auto it = tasks_.find(id);
    if (it == tasks_.end() || !finished(it->state)) {
        return;
    }
    if (it->state == TaskState::Failed) {
        deletePartials(it->targetPath);
    }
    if (auto removed = services_.repository.remove(id); !removed) {
        qWarning("download queue: %s", qPrintable(removed.error().message));
        return;
    }
    removeFromEpisodeIndex(*it);
    tasks_.erase(it);
    live_.remove(id);
    emit taskRemoved(id);
}

void DownloadManager::clearFinished() {
    if (!transfers_enabled_) {
        return;
    }
    QList<qint64> ids;
    for (const auto& task : tasks_) {
        if (task.state == TaskState::Completed || task.state == TaskState::Cancelled) {
            ids.append(task.id);
        }
    }
    if (ids.isEmpty()) {
        return;
    }
    if (auto removed = services_.repository.remove(ids); !removed) {
        qWarning("download queue: %s", qPrintable(removed.error().message));
        return;
    }
    for (const auto id : ids) {
        if (const auto it = tasks_.find(id); it != tasks_.end()) {
            removeFromEpisodeIndex(*it);
            tasks_.erase(it);
        }
        live_.remove(id);
        emit taskRemoved(id);
    }
}

void DownloadManager::pauseAll() {
    if (pauseBatch(tasks_.keys(), true)) {
        pump();
    }
}

void DownloadManager::resumeAll() {
    if (!transfers_enabled_ || stopping_) {
        return;
    }
    // What pausing all stopped goes on; what was paused on its own waits, unless nothing still
    // paused was paused all together (one cancelled since keeps its mark).
    const bool together = std::ranges::any_of(tasks_, [](const Task& task) {
        return task.state == TaskState::Paused && task.pausedWithAll;
    });
    QList<qint64> ids;
    for (const auto id : tasks_.keys()) {
        if (!together || tasks_.value(id).pausedWithAll) {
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
    if (pauseBatch(idsOf(slug), false)) {
        pump();
    }
}

void DownloadManager::resumeSeries(const QString& slug) {
    if (resumeBatch(idsOf(slug))) {
        pump();
    }
}

void DownloadManager::retryFailed(const QString& slug) {
    for (const auto id : idsOf(slug)) {
        retryTask(id);
    }
    pump();
}

void DownloadManager::cancelSeries(const QString& slug) {
    if (cancelBatch(idsOf(slug))) {
        pump();
    }
}

void DownloadManager::forgetSeries(const QString& slug) {
    for (const auto id : idsOf(slug)) {
        forget(id);
    }
}

void DownloadManager::reorder(const QStringList& slugs) {
    if (!transfers_enabled_)
        return;
    const auto current = seriesOrder();
    QStringList order;
    for (const auto& slug : slugs) {
        if (current.contains(slug) && !order.contains(slug)) {
            order.append(slug);
        }
    }
    for (const auto& slug : current) {
        if (!order.contains(slug)) {
            order.append(slug);
        }
    }
    applySeriesOrder(order);
}

void DownloadManager::prioritize(const QString& slug) {
    if (!transfers_enabled_)
        return;
    auto order = seriesOrder();
    if (!order.removeOne(slug)) {
        return;
    }
    order.prepend(slug);
    applySeriesOrder(order);
    for (const auto id : idsOf(slug)) {
        resumeTask(id);
    }
    // It takes the native slots it can fill. A MEGA file being decrypted keeps its slot: that is
    // local work about to end. JDownloader's tasks hold none and give none.
    const int limit = std::max(1, settings_().maxConcurrent);
    int own_running = 0;
    int own_queued = 0;
    int verifying = 0;
    int other_forced = 0;
    QList<Task> others;
    for (const auto& task : tasks_) {
        if (task.engine != DownloadEngine::Native) {
            continue;
        }
        const bool own = task.slug == slug;
        switch (task.state) {
        case TaskState::Queued:
            own_queued += own ? 1 : 0;
            break;
        case TaskState::Resolving:
        case TaskState::Downloading:
            if (own) {
                ++own_running;
            } else if (task.forced) {
                ++other_forced;
            } else {
                others.append(task);
            }
            break;
        case TaskState::Verifying:
            ++(own ? own_running : verifying);
            break;
        default:
            break;
        }
    }
    const int usable =
        std::min(own_queued, std::max(0, limit - own_running - verifying - other_forced));
    int to_free = usable - std::max(0, limit - running(true));
    sortByQueue(others);
    while (to_free-- > 0 && !others.isEmpty()) {
        requeue(others.takeLast().id); // the last in line gives way first
    }
    pump();
}

} // namespace animehub::downloads
