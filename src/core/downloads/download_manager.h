#ifndef ANIMEHUB_CORE_DOWNLOADS_MANAGER_H
#define ANIMEHUB_CORE_DOWNLOADS_MANAGER_H

#include "api/api_client.h"
#include "download_repository.h"
#include "download_scheduler.h"
#include "jdownloader.h"
#include "known_disks.h"
#include "library/library_repository.h"
#include "mega.h"
#include "pixeldrain.h"
#include "transfer_engine.h"

#include <QHash>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>

namespace animehub::downloads {

inline constexpr int kDefaultMaxExtraForced = 5;

struct DownloadSettings {
    QString directory;
    // The servers the user enabled, in their order. AnimeHub downloads MEGA and Pixeldrain;
    // JDownloader gets every enabled one. 1Fichier is off by default, as on the web.
    QList<api::Provider> providers{api::Provider::Mega, api::Provider::Pixeldrain,
                                   api::Provider::TransferIt, api::Provider::Mp4Upload};
    api::Audio audio = api::Audio::Sub;
    int maxConcurrent = 2;
    DownloadEngine engine = DownloadEngine::Native;
    // While AnimeHub downloads, who takes an episode that neither MEGA nor Pixeldrain has, from
    // the servers AnimeHub does not download: nobody (Native) or JDownloader.
    DownloadEngine otherServers = DownloadEngine::Native;
    QUrl jdEndpoint{QStringLiteral("http://127.0.0.1:3128")};
    QString jdDeviceId;
    // Whether what the person adds here goes in line at once; if not, it is held (Task::held).
    bool enqueueStartsQueue = true;
    // When what is held is released, if the person set an hour: whoever keeps it releases it.
    QDateTime heldStart;
    // Extra concurrent slots above maxConcurrent reserved for forced downloads (JD2 default: 5).
    int maxExtraForced = kDefaultMaxExtraForced;
    DownloadSchedule schedule;
};

// What a request for several episodes did.
struct Enqueued {
    int added = 0;
    int restarted = 0;     // paused or failed ones that go on
    QList<qint64> taskIds; // of the added, of those that go on and of those that wait since
    // Whether every one asked for goes: none waits for the person (paused, held, or failed and
    // still so), for the queue to resume or for its schedule.
    bool started = true;
};

// Runs the download queue: resolves a source through the API, transfers it with aria2, decrypts
// and verifies MEGA files, and records finished episodes in the library. State survives restarts;
// transient failures wait and retry by themselves, the rest stop for the user. An episode that
// neither MEGA nor Pixeldrain has goes, as the same task, to the JDownloader the settings name.
//
// The queue keeps each series together: series go in the order they arrived, or the one set by
// reorder(), and each series goes by episode number, or in the order set by
// reorderEpisodes(). Neither queueing nor a new order stops a running transfer.
class DownloadManager final : public QObject {
    Q_OBJECT

public:
    struct Services {
        api::ApiClient& api;
        ITransferEngine& transfer;
        mega::Api& mega;
        pixeldrain::Api& pixeldrain;
        DownloadRepository& repository;
        library::LibraryRepository& library;
        myjd::Client* myJDownloader = nullptr;
        // Starts the local JDownloader in the background (in the tray) when a hand-over finds
        // its API closed; false when it is not installed. Never called otherwise.
        std::function<bool()> launchJDownloader;
        // How long each start gets to open the API before the next one.
        std::chrono::milliseconds jdLaunchWait = std::chrono::seconds(40);
        // How often the transfer engine and JDownloader are polled while transfers run.
        std::chrono::milliseconds pollInterval = std::chrono::milliseconds(700);
        std::chrono::milliseconds jdPollInterval = std::chrono::seconds(5);
        // Optional local clock override for deterministic scheduler testing.
        std::function<QDateTime()> nowLocal;
        // Optional UTC clock override for deterministic retry/quota/progress testing.
        std::function<QDateTime()> nowUtc;
        // How often a launching local JDownloader is probed until its API opens.
        std::chrono::milliseconds jdStartPoll = std::chrono::seconds(2);
        // Delay before restarting the transfer engine after an unexpected failure.
        std::chrono::milliseconds engineRestartDelay = std::chrono::seconds(5);
        // How often a queue change that could not be saved is saved again.
        std::chrono::milliseconds saveRetryInterval = std::chrono::seconds(5);
        // How long the partial files of what removeAll() took out wait for putBack().
        std::chrono::milliseconds undoTime = std::chrono::seconds(60);
        // The free bytes of the disk a folder is on, below zero when it does not say; the disk's
        // own answer when not given.
        std::function<qint64(const QString& folder)> freeSpace;
        // Which disk a path is on: platform::volumeOf() when not given.
        KnownDisks::VolumeOf volumeOf;
        // How often a disk that is not there is looked for.
        std::chrono::milliseconds diskInterval = std::chrono::seconds(15);
        // How the window waits for a disk to answer: see library::DiskRequests::kPatience.
        library::DiskRequests::Patience diskPatience;
    };

    // MEGA's transfer quota ran out for this IP: MEGA is skipped until `until`. `known` says
    // whether MEGA stated that time; otherwise it is when AnimeHub tries again.
    struct MegaQuota {
        QDateTime until;
        bool known = false;
    };

    DownloadManager(Services services, std::function<DownloadSettings()> settings,
                    QObject* parent = nullptr);
    ~DownloadManager() override;

    [[nodiscard]] static bool isNative(api::Provider provider);
    // The bytes on disk of what is half downloaded to `target`.
    [[nodiscard]] static qint64 heldBy(const QString& target);

    // Read-only startup presents a cloned queue without resolving or controlling either engine.
    void start(bool transfers = true);
    // Gives the transfer engine the chance to save resume data (when `save_session` is true),
    // then calls `done`.
    void shutdown(std::function<void()> done, bool save_session = true);
    // Removes what transfers and decryptions cut half-way left in AnimeHub's own folders, once
    // their episode is no longer in the queue (see findLeftovers); says so with leftoversSwept().
    void sweepLeftovers();
    [[nodiscard]] DownloadSettings settings() const {
        return settings_();
    }
    // Whether start() has read the queue: before it, an empty one says nothing.
    [[nodiscard]] bool isLoaded() const {
        return started_;
    }
    // Whether this profile downloads at all (see start()).
    [[nodiscard]] bool transfersEnabled() const {
        return transfers_enabled_;
    }
    // Re-evaluates queued slots after concurrency settings change without stopping active
    // transfers.
    void reconcileConcurrency();
    // Re-evaluates the configured download schedule (e.g. after settings change or wake).
    void evaluateSchedule();
    // Retries any silent pending JDownloader cancellations immediately (e.g. after JD reconnects
    // or settings change).
    void retryPendingJdCancels();
    [[nodiscard]] int pendingJdCancelCount() const;

    // Global queue switch (Start/Pause). Pausing stops active normal native tasks while keeping
    // forced tasks running. Starting resumes paused-with-all normal tasks and optionally overrides
    // an active schedule block until the next scheduled boundary.
    //
    // Resuming, forcing a paused episode included, happens only once saved: otherwise nothing
    // changes and actionNotSaved() says so; read queueRunning() afterwards. Every other change
    // takes effect even when the queue cannot be saved: the save is retried, also on shutdown(),
    // and saveFailed() reports it once.
    void setQueueRunning(bool running, bool override_schedule = false);
    void clearScheduleOverride();

    // JDownloader 2-style Force Download: bypasses queue order, global queue pause, schedule
    // window, and normal maxConcurrent cap (up to maxConcurrent + maxExtraForced), while still
    // counting toward active native slots for normal queued items.
    void forceTask(qint64 id);
    void forceSeries(const QString& slug);

    std::expected<qint64, QString> enqueue(const QString& slug, double number,
                                           const QString& anime_title, TaskOrigin origin,
                                           EnqueuePolicy policy = EnqueuePolicy::FollowSettings);
    // Queues the episodes without a task and restarts the paused or failed ones. Neither pauses
    // the queue, whatever the policy. One with `sourceRequestId` comes from another device: it is
    // never held, and the first time it releases those of its episodes that are.
    std::expected<Enqueued, QString>
    enqueueMany(const QString& slug, const QList<double>& numbers, const QString& anime_title,
                TaskOrigin origin, const QString& sourceRequestId = {},
                std::optional<DownloadSettings> fixedSettings = std::nullopt,
                EnqueuePolicy policy = EnqueuePolicy::FollowSettings);
    void pause(qint64 id);
    void resume(qint64 id);
    // What is held goes in line, last or with the episodes of its series there, or is forced.
    // Nothing else puts it there: neither resuming the queue, all that is paused or its series,
    // nor AnimeHub asking for it by itself.
    void release(const QList<qint64>& ids, bool force = false);
    // Whether it can be held: in the queue, not yet being checked nor in JDownloader's hands.
    [[nodiscard]] static bool canMoveToLater(const Task& task);
    // Out of the queue and held, stopped with what it has downloaded; the rest of the queue stays
    // as it is. moveBack() undoes it: each goes on as it was, given as it was before.
    void moveToLater(const QList<qint64>& ids);
    void moveBack(const QList<Task>& before);
    // How much a held one takes, once somebody asked its server.
    void noteSize(qint64 id, qint64 size);
    void cancel(qint64 id);
    // Those not finished, held or in line, all at once; partial files go.
    void cancelAll(const QList<qint64>& ids);
    void retry(qint64 id);
    void retryAll(const QList<qint64>& ids);
    // Out of the list in one transaction, whatever their state: the unfinished ones are cancelled
    // and their partial files go after `Services::undoTime`, at the next start, or before if a
    // download has no other room; the finished ones keep their video. Returns them as they were,
    // for putBack(); what JDownloader already has leaves once JDownloader lets it go.
    QList<Task> removeAll(const QList<qint64>& ids);
    // Undoes removeAll(): each task is back in its place and goes on from the bytes it had, or
    // from the start once its partial files are gone and for what JDownloader had. An episode
    // asked for again meanwhile, or that JDownloader is still cancelling, stays as it is. Returns
    // how many came back.
    int putBack(const QList<Task>& tasks);
    // Takes `ids` out of the queue as if they had never been in it: the finished rows they
    // replaced are back, and none of them is left as cancelled.
    void withdraw(const QList<qint64>& ids, const QList<Task>& replaced);
    void pauseAll();
    // What pausing all stopped goes on; with nothing left of that, all that is paused.
    void resumeAll();

    // Of a series, what is in the queue: not what is held.
    void pauseSeries(const QString& slug);
    void resumeSeries(const QString& slug);
    void retryFailed(const QString& slug); // failed and waiting tasks of the series
    // The same of several series, saved as one change.
    void pauseSeries(const QStringList& slugs);
    void resumeSeries(const QStringList& slugs);
    void retryFailed(const QStringList& slugs);
    void forceSeries(const QStringList& slugs);
    // "Reintentar ahora": what waits tries again without waiting for its time. A retry of what
    // waits for MEGA's quota (retry(), retryFailed() as well) lifts it, since the user may have
    // changed IP: every episode waiting for MEGA goes, and if MEGA still refuses they wait again
    // until the time it gives.
    void retryWaiting(const QString& slug);
    void retryWaiting(const QStringList& slugs);
    // Every task not finished; partial files go.
    void cancelSeries(const QString& slug);
    // New order of the series in the queue; series left out follow in their current order.
    void reorder(const QStringList& slugs);
    // New order of the series' unfinished episodes; the ones left out follow in their current
    // order. In the order of their numbers again, new episodes find their place by number.
    void reorderEpisodes(const QString& slug, const QList<qint64>& ids);

    // In queue order the tasks still in line (waiting, running, paused or failed), the held ones
    // in the order they were left, then the completed and cancelled ones, newest first.
    [[nodiscard]] QList<Task> tasks() const;
    [[nodiscard]] std::optional<Task> task(qint64 id) const;
    [[nodiscard]] std::optional<Task> activeTaskFor(const QString& slug, double number) const;
    [[nodiscard]] std::optional<MegaQuota> megaQuota() const;
    // The bytes missing to finish everything in line for the disk the series goes to; of the one
    // that misses the most when it goes to several. 0 when it fits, or when the disk or its room is
    // not known. A disk without the room every download leaves free says so before any size is
    // known. By what readRoom() found: it does not look at the disk.
    [[nodiscard]] qint64 missingSpace(const QString& slug) const;
    // Looks, off this thread, at the room of the disks the line goes to, and runs `then` while
    // `receiver` lives: with what was found or, when a disk does not answer in a second, knowing
    // nothing of any.
    void readRoom(QObject* receiver, std::function<void()> then);
    [[nodiscard]] bool queueRunning() const;
    [[nodiscard]] bool scheduleBlocked() const;
    [[nodiscard]] bool scheduleAllowsNormal() const;
    [[nodiscard]] QDateTime nextScheduleStart() const;
    // Whether what the schedule rules, which goes now, stops for it before those seconds go by.
    [[nodiscard]] bool scheduleStopsWithin(qint64 seconds) const;
    [[nodiscard]] bool scheduleOverridden() const;
    [[nodiscard]] int forcedActiveCount() const;
    // In progress, over or next in line: nothing has to happen before it but its turn.
    [[nodiscard]] bool goes(const Task& task) const;
    [[nodiscard]] int heldCount() const; // see Task::held
    // Completed, but the library could not record its video yet: that is tried again.
    [[nodiscard]] bool recordPending(qint64 id) const;
    [[nodiscard]] bool recordPending(const QString& slug, double number) const;
    // The disks of the download folder the settings name now, and of the rest of the library.
    [[nodiscard]] KnownDisks& disks();
    // The person says that the disk that has the place of the one `folder` was on is one of its own
    // from now on, by its button or because they have `chosen` the folder: what waits for it goes
    // on. False when there is none.
    bool useDisk(const QString& folder, bool chosen = false);
    // By the button, that of each of `files` and of the `targets` of downloads, once they answer;
    // `gone` runs when there is none for one of them.
    void useDisks(const QStringList& files, const QStringList& targets, QObject* who,
                  std::function<void()> gone);

signals:
    void loaded(); // the queue saved by the previous session is ready
    void taskAdded(qint64 id);
    void taskChanged(qint64 id);
    void taskRemoved(qint64 id);
    void taskCompleted(qint64 id);
    void taskFailed(qint64 id);
    // The person cancelled these episodes, or took them out of the queue without their video.
    void dismissed(const QString& slug, const QList<double>& numbers);
    // The person asked for an episode that was already in the queue, or forced it.
    void askedFor(qint64 id);
    void megaQuotaChanged();
    void queueStateChanged();
    // The settings hold what is added, or no longer do: whoever has them says so.
    void addingChanged();
    void scheduleStateChanged();
    void oneShotScheduleExpired();
    // The queue could not be saved; emitted once until a save goes through again.
    void saveFailed(const QString& message);
    void leftoversSwept(int removed);
    // What the person asked for was not done because it could not be saved. Emitted every time,
    // in place of saveFailed().
    void actionNotSaved();
    // One or more user-cancelled JDownloader jobs could not reach JDownloader now and were
    // queued silently to be cancelled on reconnect (coalesced per batch/target).
    void jdCancelDeferred();

private:
    struct Live {
        quint64 generation = 0;
        QString gid;
        std::optional<mega::FileLink> megaLink;
        QUrl megaUrl; // the temporary URL being downloaded; memory only
        QString partialPath;
        QString disk; // where `gid` writes
        std::shared_ptr<std::atomic<bool>> cancel;
        QDateTime savedAt;
        bool jdBusy = false;
        int jdLaunches = 0; // times this hand-over started JDownloader
        // The next request for its source asks the API to look again (a retry by the user).
        bool refresh = false;
        // This start deleted the partial files there were: it goes on once none is left.
        bool fresh = false;
    };
    // What one action changes, saved in one transaction before it is applied.
    struct Plan {
        QMap<qint64, Task> tasks; // as they end
        QSet<qint64> resumed;     // go on only if the plan can be saved
        QSet<qint64> released;    // of those, the ones that were held: new in line
        QSet<qint64> refreshed;   // ask the API to look again
        bool liftsQuotas = false;
    };
    // A video on disk, for the library.
    struct FinishedFile {
        QString slug;
        double number = 0;
        QString path;
        qint64 size = 0;
    };
    enum class Recorded {
        Yes,
        Refused, // the library does not take this video
        Later,   // the database takes no writes now
    };
    struct PendingJdKey {
        DownloadEngine engine = DownloadEngine::Native;
        QString endpoint;
        QString device;
        qint64 jobId = 0;

        bool operator==(const PendingJdKey&) const = default;
    };
    struct PendingJdTarget {
        DownloadEngine engine = DownloadEngine::Native;
        QString endpoint;
        QString device;

        bool operator==(const PendingJdTarget&) const = default;
    };
    struct PendingJdLive {
        PendingJdCancel item;
        bool busy = false;
        bool notifyIfOffline = false;
        int failures = 0;
        int protocolFailures = 0;
        QDateTime nextAttemptAt;
    };
    friend size_t qHash(const PendingJdKey& key, size_t seed) noexcept {
        return qHashMulti(seed, static_cast<int>(key.engine), key.endpoint, key.device, key.jobId);
    }
    friend size_t qHash(const PendingJdTarget& target, size_t seed) noexcept {
        return qHashMulti(seed, static_cast<int>(target.engine), target.endpoint, target.device);
    }

    // The audio of the work's downloads: its own, or the one the settings ask for.
    [[nodiscard]] api::Audio audioFor(const QString& slug, const DownloadSettings& settings) const;
    void pump();
    void resolve(qint64 id);
    void tryCandidate(qint64 id, quint64 generation, QList<api::ResolvedLink> candidates, int index,
                      TaskIssue last_issue);
    // Once its disk answers, which may have gone to sleep since its turn came.
    void startTransfer(qint64 id, api::Provider provider, const QString& source_id, const QUrl& url,
                       qint64 size, const QString& provider_name,
                       std::optional<mega::FileLink> mega_link);
    void writeTransfer(qint64 id, api::Provider provider, const QString& source_id, const QUrl& url,
                       qint64 size, const QString& provider_name,
                       std::optional<mega::FileLink> mega_link);
    void poll();
    void pollJdTasks();
    // Points a task JDownloader does not have yet at the JDownloader the settings name; false
    // when they name none.
    bool connectJd(qint64 id, const DownloadSettings& settings);
    // Every link goes in one package: JDownloader takes them as mirrors of one file and picks
    // the server itself.
    void submitJd(qint64 id, const QList<api::ResolvedLink>& links);
    void handOver(qint64 id, const QList<api::ResolvedLink>& links); // with its disk there
    // The links JDownloader found: offline ones and ones of another size leave, and the rest
    // share one name so JDownloader downloads only one of them.
    void keepMirrors(qint64 id, QJsonArray links);
    // Removes `drop`, renames, then moves the kept links to the download list and starts them.
    void prepareJd(qint64 id, QList<qint64> drop, QList<std::pair<qint64, QString>> renames);
    // Starts JDownloader and repeats `path` once its API answers; starts it again while it does
    // not, a few times.
    void launchJd(qint64 id, const QString& path, const QJsonArray& params,
                  myjd::Client::Callback<QJsonValue> done);
    void awaitJd(qint64 id, quint64 generation, QDateTime deadline, const QString& path,
                 const QJsonArray& params, myjd::Client::Callback<QJsonValue> done);
    // JDownloader does not have the episode: the task lets the hand-over go, so a retry sends it
    // again.
    void releaseJd(qint64 id);
    // The hand-over never reached JDownloader: the task stops with the reason and what to do.
    void unreachedJd(qint64 id, myjd::Failure failure);
    // The task's JDownloader folder goes if nothing is in it.
    void dropStaging(qint64 id);
    void dropStagingIfUnused(const QString& destination);
    void pollJd(qint64 id);
    void collectJd(qint64 id);
    void jdRequest(qint64 id, const QString& path, const QJsonArray& params,
                   myjd::Client::Callback<QJsonValue> done);
    void observeJd(qint64 id, const QJsonArray& links);
    void takeFromJd(qint64 id); // what it has downloaded
    void cancelJd(qint64 id, bool collector = false);
    void cancelled(qint64 id); // JDownloader has nothing of it
    [[nodiscard]] static PendingJdKey keyOf(const PendingJdCancel& item);
    [[nodiscard]] static PendingJdTarget targetOf(const PendingJdCancel& item);
    [[nodiscard]] static PendingJdTarget targetOf(const Task& task);
    [[nodiscard]] static bool isValidPendingJdTarget(const PendingJdCancel& item);
    [[nodiscard]] static bool isExpiredPendingJdCancel(const PendingJdCancel& item,
                                                       const QDateTime& now);
    [[nodiscard]] PendingJdCancel pendingCancelFrom(const Task& task, const QDateTime& now) const;
    [[nodiscard]] bool stagingInUse(const QString& destination, qint64 exclude_id = -1) const;
    void deferTargetJdCancels(const PendingJdTarget& target);
    void drainPendingJdCancels();
    void startPendingJdCancel(const PendingJdKey& key);
    void removePendingJdLinks(const PendingJdKey& key, bool collector);
    void finishPendingJdCancel(const PendingJdKey& key);
    void failPendingJdCancel(const PendingJdKey& key, myjd::Failure failure);
    void schedulePendingJdCancels();
    void retryPendingJdCancelsFor(const PendingJdTarget& target);
    void finishTransfer(qint64 id);
    void takeTransfer(qint64 id); // what aria2 has downloaded
    void verifyMega(qint64 id);
    void takeVerified(qint64 id, const QString& source, const QString& destination,
                      const std::expected<void, mega::CryptoError>& result);
    // The video this task already left under its final name, if the disk proves it.
    [[nodiscard]] std::optional<QString> finishedFile(const Task& task, qint64 size) const;
    Recorded record(const FinishedFile& file, bool wait);
    void complete(qint64 id, const QString& path, bool already_recorded = false);
    void finish(qint64 id, const QString& path, bool already_recorded = false); // without pump()
    void failUnrecorded(qint64 id, const QString& path);
    void transferFailed(qint64 id, int code, const QString& message);
    // MEGA said its quota ran out, with the time it frees if it said so.
    void megaOverQuota(std::optional<std::chrono::seconds> time_left);
    [[nodiscard]] bool megaBlocked() const;
    // transfer.it runs on MEGA's API and storage, yet its quota is its own until it shows
    // otherwise: each is skipped only while it said it ran out.
    void transferItOverQuota(std::optional<std::chrono::seconds> time_left);
    [[nodiscard]] bool transferItBlocked() const;

    void wait(qint64 id, TaskIssue issue, const QDateTime& until, const QString& detail = {});
    void retryLater(qint64 id, TaskIssue issue, const QString& detail = {});
    void fail(qint64 id, TaskIssue issue, const QString& detail = {});
    void failNow(qint64 id, TaskIssue issue, const QString& detail);
    // Does `act` with a task once the disk its video goes to answers (KnownDisks::requests), if
    // nothing else has become of it by then. `more`: other folders it needs.
    void onceItsDiskAnswers(qint64 id, const QString& what, std::function<void()> act,
                            const QStringList& more = {});
    // The files in those that finished right before AnimeHub closed.
    void settle(const QStringList& folders);
    // Whether the disk the task's video goes to is not there: its folder is not made again on
    // whatever has its place. The task waits, and goes on by itself once the disk is back.
    [[nodiscard]] bool diskAway(const Task& task);
    // Notes that `id`, which JDownloader is letting go of, was asked for again. False for any
    // other.
    bool askAgain(qint64 id, TaskOrigin origin, bool held, bool forced);
    [[nodiscard]] static Task waitingForDisk(Task task, FileState why);
    // Looks for the disk of `id`, which is about to write on it or to take what is there: if it is
    // not there, it waits for it from now on.
    bool leftWithItsDisk(qint64 id);
    void wakeForDisk();
    void wakeThoseIn(const QStringList& folders);
    // Whether episodes may be asked for into `directory`, made if it has to be.
    [[nodiscard]] bool reachable(const QString& directory);
    void setState(qint64 id, TaskState state);
    void store(const Task& task, bool announce = true);
    // Keeps `batch`, then puts it in memory and announces it: a taskChanged slot reads what it
    // names.
    void storeAll(const QList<Task>& batch, bool announce = true);
    // One action: saves the plan and applies it. If it cannot be saved, `build(false)` gives what
    // applies anyway, without what resumes, and that is kept. False when something was refused.
    bool act(const std::function<Plan(bool resume)>& build);
    void apply(const Plan& plan);

    // Every change of the queue ends in keep(), or in write() when it must not happen unsaved.
    // One transaction, applied by the caller only if it succeeds.
    Stored<void> write(const QueueWrite& changes);
    Stored<void> write(const QueueWrite& changes, bool wait);
    void markWritten(const QueueWrite& changes);
    // Saves the changes now or, if the database refuses, until it takes them.
    void keep(const QueueWrite& changes);
    void hold(const QueueWrite& changes, const QString& reason);
    void scheduleFlush();
    void flush(bool wait); // saves what is still to be saved
    [[nodiscard]] bool savesPending() const;
    // Whether the database can take new rows for these episodes: false while it still has the
    // ones they replace.
    bool settleEpisodes(const QString& slug, const QList<double>& numbers);
    // Stops whatever moves the task's bytes; `stopped` runs once the files are free.
    void dropTransfer(qint64 id, std::function<void()> stopped = {});
    void deletePartials(const QString& final_path);
    // What cannot be removed yet is in `removing_` until it is, or until the attempts run out:
    // meanwhile nothing may be written under those names.
    void removeFiles(const QStringList& paths, int attempts_left);
    // The same for the episodes that leave the queue, maybe a thousand, after `wait`: which of
    // them have any is asked off the interface's thread.
    void discardPartials(const QList<AbandonedPartials>& left, std::chrono::milliseconds wait = {});
    void searchPartials(quint64 search, const QList<AbandonedPartials>& left);
    // The partial files of these go now, and with them their undo.
    void releaseDiscarded(const QList<AbandonedPartials>& gone);
    // Whether the disk of `folder` is getting the `missing` bytes from partial files that only
    // wait for an undo: the oldest go first, and none when all of them would not be enough.
    bool makeRoom(const QString& folder, qint64 missing);
    // Folders of discarded partials that may share a disk with `folder`.
    [[nodiscard]] QStringList discardedOn(const QString& folder) const;
    // The free bytes the task's transfer into `partial` needs, with room to decrypt what MEGA
    // sends.
    [[nodiscard]] static qint64 neededSpace(const QString& partial, qint64 size);
    // The rest of readRoom(): one look at a time, for all who asked before it began.
    void lookAtRoom();
    // Their partial files are gone, or a task's again: nothing left to do at the next start.
    void settlePartials(const QList<AbandonedPartials>& left);
    // The folder under `directory` for the series' new episodes.
    [[nodiscard]] std::expected<QString, QString>
    folderFor(const QString& slug, const QString& title, const QString& directory);
    void removeLeftovers(const QString& directory, const QList<Leftover>& found);
    [[nodiscard]] bool isCurrent(qint64 id, quint64 generation, TaskState state) const;
    // Tasks holding one of the `maxConcurrent` slots of their kind: native ones looking for
    // their file, transferring or being checked; for JDownloader, the ones being handed over.
    // What JDownloader already has runs on its own and holds none.
    [[nodiscard]] int running(bool native) const;

    // The single-task steps behind the public calls; the callers pump once at the end.
    enum class Stop {
        Alone,
        WithAll, // resumeAll() brings it back
        Held,    // see moveToLater()
    };
    bool pauseTask(qint64 id);
    bool pauseBatch(const QList<qint64>& ids, Stop how);
    bool resumeBatch(const QList<qint64>& ids);
    void forceBatch(const QList<qint64>& ids);
    // `forget`: they leave the list too, with `also`, in the same transaction.
    // `silent`: background withdrawal (never emits jdCancelDeferred()).
    bool cancelBatch(const QList<qint64>& ids, bool forget, const QList<qint64>& also = {},
                     bool silent = false);
    QList<Task> removeBatch(const QList<qint64>& ids, bool silent);
    void announceDismissed(const QList<Task>& tasks);
    [[nodiscard]] QList<qint64> completedOf(const QString& slug,
                                            const QList<double>& numbers) const;
    void dropRows(const QList<qint64>& ids); // from memory, once kept

    // The task in the plan, taken from memory the first time.
    Task& edit(Plan& plan, qint64 id) const;
    void planResume(Plan& plan, qint64 id) const;
    // Where one of the series goes when it joins the queue: the place its series has, or the end.
    [[nodiscard]] qint64 lastPlace(const Plan& plan, const QString& slug) const;
    void planRetry(Plan& plan, qint64 id) const;
    void planRestart(Plan& plan, qint64 id, bool resume) const;
    // A paused or failed episode that is added again: it goes on, or is `held` as a new one is.
    void planAgain(Plan& plan, qint64 id, bool resume, TaskOrigin origin, bool held) const;
    void planForce(Plan& plan, qint64 id, bool resume) const;
    // What waits for MEGA's or transfer.it's quota goes back in line at once.
    void planQuotaLift(Plan& plan) const;
    // Numbers the queue as in `order`, every series in line. `arrange` may put the episodes of a
    // series, given in their current order, in another.
    void planOrder(
        Plan& plan, const QStringList& order,
        const std::function<void(const QString& slug, QList<Task>& episodes)>& arrange = {}) const;
    // Once queued, `added` go behind the episodes of their series that someone put in an order of
    // their own.
    void placeNew(const QString& slug, const QList<Task>& added);

    [[nodiscard]] QDateTime currentLocalTime() const;
    [[nodiscard]] QDateTime currentUtcTime() const;
    void evaluateScheduleInternal(const QDateTime& now_local);
    void holdNormalTasksForSchedule();
    void syncForcedActiveCount(bool announce = true);

    [[nodiscard]] bool hasPendingNativeWork() const;
    void ensureTransferEngineStarted();
    void syncEpisodeIndex(const Task& task);
    void removeFromEpisodeIndex(const Task& task);

    [[nodiscard]] QList<qint64> idsOf(const QStringList& slugs) const;
    void sortByQueue(QList<Task>& tasks) const;
    // The tasks in line, in queue order; `held`, those kept out of it.
    [[nodiscard]] QList<Task> line(bool held = false) const;
    [[nodiscard]] QStringList seriesOrder() const;

    Services services_;
    std::function<DownloadSettings()> settings_;
    QHash<qint64, Task> tasks_;
    QHash<QString, QHash<double, QList<qint64>>> active_by_episode_;
    QHash<qint64, Live> live_;
    QTimer poll_timer_;
    QTimer jd_poll_timer_;
    QTimer jd_cancel_timer_;
    QTimer wake_timer_;
    QTimer save_retry_timer_;
    // What the database does not have yet: the state of these tasks, the removal of these rows,
    // pending silent JDownloader cancellations, and in the library, the videos of these finished
    // tasks.
    QSet<qint64> unsaved_;
    QHash<qint64, Task> undeleted_;
    QHash<qint64, FinishedFile> unrecorded_;
    QHash<PendingJdKey, PendingJdLive> pending_jd_cancels_;
    QHash<PendingJdKey, PendingJdCancel> unsaved_jd_cancels_;
    QHash<PendingJdKey, PendingJdCancel> undeleted_jd_cancels_;
    bool save_failure_reported_ = false;
    // withdraw() waits for JDownloader to let go of these.
    QHash<qint64, QList<Task>> withdrawn_;
    // removeAll() asked for these handed-over JDownloader tasks to leave the list if offline.
    QSet<qint64> forgotten_;
    struct Discarded {
        QString slug;
        quint64 search = 0; // the one that looks for its files
    };
    // Targets of episodes that left the queue with their partial files maybe still on disk. One
    // brought back keeps them; one asked for again deletes them before its transfer starts, and
    // starts from nothing.
    QHash<QString, Discarded> discarded_;
    quint64 discard_search_ = 0;
    // Files to delete that aria2 has not let go of yet.
    QSet<QString> removing_;
    // What readRoom() found.
    struct Room {
        QHash<QString, QString> disks; // by the folder: those that could be told
        QHash<QString, qint64> free;   // by the disk: those that said it
        QHash<QString, qint64> taken;  // by the partial file that makeRoom() would give back
    };
    Room room_;
    QList<std::function<void()>> room_askers_;
    bool reading_room_ = false;
    KnownDisks disks_;
    // The folders of the queue as it was left whose disks have not answered yet: nothing of them
    // starts until then.
    QSet<QString> unsettled_;
    QNetworkAccessManager jd_network_;
    bool started_ = false;
    bool transfers_enabled_ = true;
    bool stopping_ = false;
    bool queue_running_ = true;
    DownloadSchedule last_schedule_;
    bool has_last_schedule_ = false;
    bool schedule_blocked_ = false;
    QDateTime next_schedule_start_;
    QDateTime next_schedule_change_;
    bool schedule_overridden_ = false;
    QDateTime schedule_override_until_;
    bool one_shot_expired_notified_ = false;
    QDateTime last_expired_one_shot_;
    int last_forced_active_ = 0;
    QDateTime mega_until_;
    bool mega_until_known_ = false;
    QDateTime transfer_it_until_;
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_MANAGER_H
