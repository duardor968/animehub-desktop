#ifndef ANIMEHUB_CORE_LIBRARY_SERVICE_H
#define ANIMEHUB_CORE_LIBRARY_SERVICE_H

#include "api/api_client.h"
#include "library_repository.h"
#include "platform/trash.h"
#include "waiting_undos.h"
#include "whereabouts.h"

#include <QDateTime>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QMultiHash>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

namespace animehub::library {

// An episode's file in the Recycle Bin, and where it goes back to.
struct TrashedFile {
    double number = 0;
    QString path;
    QString trashPath;
    qint64 size = 0;
    qint64 id = 0; // the one it had, to go back before or after the other copies
};

// Where they go back to.
[[nodiscard]] inline QStringList pathsOf(const QList<TrashedFile>& files) {
    QStringList paths;
    for (const auto& file : files) {
        paths.append(file.path);
    }
    return paths;
}

// Why a file is left where it is.
enum class Kept {
    Unwatched, // an episode it holds is not watched
    Shared,    // it holds several episodes, or serves several works
    Queued,    // one of its episodes is in the download queue
    Outside,   // it is not in the downloads folder
    InUse,     // a program has it open, or the system did not let it go
    TooBig,    // the bin would not hold it beside the others of the same action
    NoBin,     // its disk has no bin
    Away,      // its disk is not there
    Replaced,  // another one has the place of its disk
    Missing,   // it is not on disk
};

// Why one that is not Here is.
[[nodiscard]] Kept keptOn(FileState state);

// Files moved to the Recycle Bin. `failed` ones are still on disk, `kept` says why.
struct Trashed {
    int count = 0;
    qint64 bytes = 0;
    int failed = 0;
    std::map<Kept, int> kept;
    QList<TrashedFile> files;
    QString replaced; // one kept because another disk has the place of its own
};

// How many files and episodes they are: a file with several episodes is there once for each.
[[nodiscard]] qsizetype filesIn(const QList<TrashedFile>& files);
[[nodiscard]] int episodesIn(const QList<TrashedFile>& files);

// The paths of the library that may lead to one same file through a link on their way: those of
// one same file name. Which ones do, the disk says.
class NameSakes {
public:
    explicit NameSakes(const QList<StoredFile>& files);
    // `path` itself is not among them.
    [[nodiscard]] QStringList of(const QString& path) const;

private:
    QMultiHash<QString, QString> by_name_;
};
[[nodiscard]] bool isSameFile(const QString& path, const QString& other);

// The library's rules on top of its storage: keeping snapshots and episode lists in sync with
// the API, manual watch-state edits, and noticing episodes that appear while AnimeHub runs.
class LibraryService final : public QObject {
    Q_OBJECT

public:
    // Moving a file to the Recycle Bin (where it went, or why it stays) and back, as
    // platform::moveToTrash(); tests put something harmless in their place.
    using MoveToTrash = std::function<std::expected<QString, platform::TrashProblem>(
        const QString& path, qint64 beside)>;
    using RestoreFromTrash = std::function<bool(const QString& trash_path, const QString& path)>;

    // Whether a program has the file open.
    using InUse = std::function<bool(const QString& path)>;

    // What moves files, called from any thread.
    struct Disk {
        MoveToTrash moveToTrash;
        RestoreFromTrash restoreFromTrash;
        InUse inUse;

        // The one way a file of the library leaves its place. Without knowing where it went, it
        // did not go. `beside`: the bytes the same action already moved, which stay in the bin.
        [[nodiscard]] std::expected<QString, Kept> toBin(const QString& path, qint64 beside) const;
    };

    LibraryService(LibraryRepository& repository, api::ApiClient& api, QObject* parent = nullptr,
                   MoveToTrash move_to_trash = {}, RestoreFromTrash restore_from_trash = {},
                   InUse in_use = {});
    ~LibraryService() override;

    [[nodiscard]] LibraryRepository& repository() const {
        return repository_;
    }

    [[nodiscard]] const Disk& disk() const {
        return disk_;
    }

    // The folder downloads go to, which stays when its last file goes.
    void setDownloadDirectory(std::function<QString()> directory) {
        download_directory_ = std::move(directory);
    }
    // Without it, a file that is not there was deleted.
    void setWhereabouts(Whereabouts whereabouts) {
        whereabouts_ = std::move(whereabouts);
    }
    // A work's folder its last file left goes too; anything still in it keeps it.
    void leaveFolder(const QString& folder) const;

    Stored<void> add(const AnimeRecord& snapshot);
    // Keeps the anime for some other time, joining the library if it is not there: nothing of it
    // is followed (see AnimeRecord::followed).
    Stored<void> saveForLater(const AnimeRecord& snapshot);
    // The work is started, or followed again: from here on it is like any other. Nothing happens
    // to one not saved for later.
    Stored<void> follow(const QString& slug);
    Stored<void> setAudio(const QString& slug, std::optional<api::Audio> audio);
    Stored<void> remove(const QString& slug);
    Stored<void> archive(const QString& slug, bool archived);
    Stored<void> setFlag(const QString& slug, Flag flag, bool value);
    // The person's own score, 1 to 10 or none, and note. Scoring or writing about an anime is a
    // way of keeping it, as marking it is.
    Stored<void> setScore(const QString& slug, std::optional<int> score);
    Stored<void> setNote(const QString& slug, const QString& note);
    // Remembers the metadata of an anime seen in the catalog without adding it.
    Stored<void> remember(const AnimeRecord& snapshot);
    // Remembers the anime not stored yet (a page's related works), all at once; none of them is
    // a library work, so nothing is announced.
    Stored<int> rememberNew(const QList<AnimeRecord>& snapshots);

    Stored<void> markWatched(const QString& slug, double number);
    Stored<void> markUnwatched(const QString& slug, double number);
    Stored<void> markWatching(const QString& slug, double number, qint64 position_ms);
    Stored<void> markWatchedThrough(const QString& slug, double number);
    Stored<void> markUnwatchedFrom(const QString& slug, double number);
    Stored<void> markAllUnwatched(const QString& slug);
    Stored<void> markEpisodes(const QString& slug, const QList<double>& numbers, bool watched);
    // What `act` does to a work, kept to take it back whole: what it was, and what it brought.
    Stored<WorkChange> change(const QString& slug, const std::function<Stored<void>()>& act);
    // Whether something of it was still to be taken back.
    Stored<bool> undo(const WorkChange& change);
    // Puts in the library, by itself, a work the videos in a folder are of; one that is there
    // already stays as it is. Refreshed either way.
    Stored<void> addFound(const AnimeRecord& snapshot);
    // See LibraryRepository::takeOut.
    Stored<void> takeOut(const QStringList& works, const WorkChange::Around& before);
    // Tells of the works that have gone out of the library another way.
    void wentOut(const QStringList& works);
    Stored<void> seen(const QString& slug); // the user looked at its new episodes

    // Puts episodes of a work in the playlist (UpNext), in that order, or moves them there; the
    // work joins the library if it is not in it.
    Stored<void> addToPlaylist(const QString& slug, const QList<double>& numbers,
                               UpNext::Place place);

    // Viewings that leave the history, and back; what is watched does not change. See History.
    Stored<int> removeHistory(const QList<qint64>& ids);
    void clearHistory(QObject* context, std::function<void(Stored<int>)> done);
    void undoHistory(int removal, QObject* context, std::function<void(Stored<void>)> done);

    // Moves the files of the watched episodes but those of `keep` (still in the queue), or of
    // `numbers`, to the Recycle Bin; their episodes no longer have a file. Files already gone only
    // lose their path; those a program has open stay, and count as failed.
    Stored<Trashed> trashWatched(const QString& slug, const QList<double>& keep = {});
    Stored<Trashed> trashFiles(const QString& slug, const QList<double>& numbers);
    // Those of several works in one action, each with what became of it: what fails in one stops no
    // other, and the bin has to hold all of them at once.
    using Numbers = std::pair<QString, QList<double>>; // of a work
    QList<Stored<Trashed>> trashFiles(const QList<Numbers>& works);
    // Brings trashed files back to their episodes; says how many came back (those already on disk
    // in the library included, counted in `already` if given).
    Stored<int> restore(const QString& slug, const QList<TrashedFile>& files,
                        int* already = nullptr);

    // Refreshes metadata and episodes from the API, and the franchises a followed anime grows
    // into. What came out since it is followed (ChangeLog::Since) is told; the rest, stored.
    void refresh(const QString& slug);
    // The refresh of the anime a page shows: its detail (`shown` gets it, the saved copy first)
    // and its episodes are requested at once. Episodes that arrive first wait for the detail to
    // save the anime they belong to, and are dropped when it fails. Looking at an anime never
    // adds it, or anything related to it, to the library; the episodes it finds of a followed one
    // are new arrivals.
    void refreshShown(const QString& slug, QObject* context,
                      api::ApiClient::Callback<api::AnimeDetail> shown);
    [[nodiscard]] bool isRefreshing(const QString& slug) const {
        return refreshing_.contains(slug);
    }

    // Background sweep, franchise BFS expansion and broken-media repair timing; tests shrink
    // these so suites finish fast.
    struct MaintenancePolicy {
        std::chrono::milliseconds startupSweepDelay{std::chrono::seconds(3)};
        std::chrono::milliseconds sweepInterval{std::chrono::hours(1)};
        std::chrono::milliseconds sweepSpacing{std::chrono::seconds(3)};
        std::chrono::milliseconds finishedSweepSpacing{std::chrono::seconds(30)};
        std::chrono::milliseconds rescanSpacing{std::chrono::seconds(3)};
        std::chrono::seconds activeRefreshAge{std::chrono::hours(6)};
        std::chrono::seconds finishedRefreshAge{std::chrono::hours(24)};
        // 0 = smooth unlimited drip across all stale finished entries; >0 = bounded batch.
        qsizetype finishedSweepBatch{0};
        std::chrono::milliseconds mediaRepairInterval{150};
        std::chrono::milliseconds mediaRepairCooldown{std::chrono::minutes(2)};
        int maxConcurrentMediaRepairs{2};
        std::chrono::milliseconds franchiseExpansionSpacing{1500};
        qsizetype maxFranchiseExpansionSlugs{128};
        std::chrono::seconds defaultRateLimitBackoff{std::chrono::seconds(30)};
        std::chrono::milliseconds homeInterval{std::chrono::minutes(3)};
        // Between two looks at the home, what the clock moves only if the computer slept.
        std::chrono::milliseconds sleepGap{std::chrono::minutes(6)};
        // One question for the whole library: which works changed. While it is answered, a work
        // no answer names is looked at again only at `netRefreshAge`; while it is not, all of them
        // are at `activeRefreshAge` and `finishedRefreshAge`.
        std::chrono::milliseconds changesInterval{std::chrono::minutes(30)};
        std::chrono::milliseconds changesRetry{std::chrono::minutes(5)}; // doubles up to the above
        std::chrono::seconds netRefreshAge{std::chrono::hours(24 * 7)};
        // This computer's clock, which can be wrong or jump: it only says how old something is,
        // and what no answer of the API was there to date (see ChangeLog::heard).
        std::function<QDateTime()> now = [] { return QDateTime::currentDateTimeUtc(); };
        // How long ago this computer started, which nothing moves (see uptimeMs).
        std::function<qint64()> uptime = uptimeMs;
    };

    void setMaintenancePolicy(MaintenancePolicy policy);
    void setRelationPolicy(RelationPolicy policy);
    [[nodiscard]] RelationPolicy relationPolicy() const {
        return relation_policy_;
    }
    // Politely re-scans followed library works in the background (e.g. after enabling spin-offs
    // or alternative versions) without hammering the API.
    void rescanForNewRelations();

    // Starts to follow the API: its home and what changed in it, each on its own interval, also
    // when the computer wakes up or the connection comes back.
    void startWatching(std::chrono::milliseconds initial_delay = std::chrono::milliseconds{0});
    void checkNow();
    // Looks now at the works that are due by their age.
    void sweep();
    // Self-heals stale/dead poster, backdrop or episode thumbnail URLs for library anime.
    void repairMediaUrl(const QUrl& url);

    // Forgets the files deleted outside AnimeHub. Those on a disk that is not there, or that nobody
    // can tell, stay in the library: absence() says it of them from then on.
    void verifyFiles();
    void verifyFilesAsync();
    // Why the file is not there, as it was found last; Here when it is.
    [[nodiscard]] FileState absence(const QString& path) const {
        return absent_.value(path, FileState::Here);
    }
    // The same for a file somebody has just missed, looked at now: forgotten if it was deleted.
    FileState missed(const QString& path);
    // Where the file is, looked at now: what is not Here does not go to the bin.
    [[nodiscard]] FileState stateOf(const QString& path) const;
    // Whether it can be shown, played, dragged or counted as on disk, looked at now. A file of its
    // name on another disk is not it: nothing else may ask whether a video of the library exists.
    [[nodiscard]] bool isThere(const QString& path) const {
        return !path.isEmpty() && library::isThere(stateOf(path));
    }
    // The same question for a round of files, on one thread that may be another.
    [[nodiscard]] Whereabouts::Ask asker() const;
    // Why the first of `files` that is not on its disk is not, if there is one.
    [[nodiscard]] std::optional<FileState> awayOf(const QStringList& files) const;
    // Does something once the disks it needs answer, so that the window does not wait for them:
    // DiskRequests::ask. At once when nobody knows the disks.
    bool ask(DiskRequests::Request request);
    // Forgets one that waits: DiskRequests::cancel.
    void cancel(const QObject* who, const QString& what);
    // What brings files back from the bin.
    [[nodiscard]] WaitingUndos& undos() {
        return undos_;
    }
    // Something outside the service (playback, a finished download) changed this anime.
    void announce(const QString& slug);
    // A download brought `file`, which may be one that was not there.
    void arrived(const QString& slug, const QString& file);

signals:
    // What is stored about a library work changed: its record, episodes, files or membership.
    // A refresh that finds nothing new, or a work outside the library, says nothing.
    void animeChanged(const QString& slug);
    // The library's shape changed: works joined or left it, were archived, or franchises and their
    // titles changed. A batch of changes (files checked at startup) says it once.
    void listChanged();
    // Something left the history, or came back to it, and nothing else changed.
    void historyChanged();
    // absence() says something else of some files, whose works are as they were.
    void absencesChanged();
    // Somebody wanted something with `file`, and another disk has the place of its own.
    void replaced(const QString& file);
    // A refresh of `slug` stored a fresher copy or a page of episodes, or ended, without saying
    // so with `animeChanged` (nothing changed, or the anime is not in the library): a page
    // showing it reads it on either signal, once per event.
    void refreshed(const QString& slug);
    void refreshFailed(const QString& slug, const animehub::api::ApiError& error);
    void newEpisodes(const QString& slug, const QList<double>& numbers);
    void newFranchiseMembers(const QStringList& slugs);

private:
    // Episodes not written yet: of an anime its page's detail is about to save, or those that are
    // news, until the last page.
    struct Held {
        QList<api::Episode> episodes;
        bool complete = false; // every page is in
    };

    struct MediaRepairItem {
        QString slug;
        bool fullEpisodes = false;
    };

    enum class SweepTier { Changed, Unvisited, Active, Rescan, Finished };

    struct SweepItem {
        QString slug;
        SweepTier tier = SweepTier::Finished;
        bool onlyIfUnrefreshed = false;
        bool rateLimitRetry = false;
        bool pass = false; // of the pass over every work, until the work holds its moment
    };

    // What puts a work in the library or changes whether it is followed: a refresh follows if it
    // begins to be either.
    Stored<void> move(const QString& slug, const std::function<Stored<void>()>& act);
    // A step of it: puts it there if it is not, and it is the person's from then on.
    Stored<void> keep(const QString& slug);
    void left(const QString& slug);
    void startRefresh(const QString& slug, bool full_episodes);
    void failRefresh(const QString& slug, const api::ApiError& error);
    void store(const api::AnimeDetail& detail, bool full_episodes);
    [[nodiscard]] int firstPage(const QString& slug) const;
    void fetchEpisodes(const QString& slug, int page, const QString& as_of);
    void storeHeld(const QString& slug);
    void finishRefresh(const QString& slug, bool told, const QList<double>& added);
    void finishJoin(const QString& slug, int joins);
    // What is stored about `slug` now, to tell later whether a refresh changed it; none when it
    // cannot be read, which counts as changed.
    [[nodiscard]] std::optional<QByteArray> storedDigest(const QString& slug) const;
    // Announces `slug` when it is a library work and what is stored differs from `before`;
    // whether it did.
    bool announceIfChanged(const QString& slug, const std::optional<QByteArray>& before);
    // The end of a refresh, whatever it brought: announced as above, and to the page that waits.
    void settle(const QString& slug);
    void handleRefreshFailure(const QString& slug, const api::ApiError& error);
    void askChanges();
    void learnChanges(const api::AnimeChanges& answer, bool from_kept);
    void changesFailed(const api::ApiError& error, bool from_kept);
    // The question has no answer to go on with: the works are looked at by their age.
    void distrustChanges(std::chrono::milliseconds next_question);
    void retryChanges();
    [[nodiscard]] std::chrono::milliseconds changesRetryDelay() const;
    void queueChanged();
    // Keeps the last answer once all its works are written, and ends the pass that reached all.
    void settleChanges();
    // What is stored of `slug` holds what had changed by `moment`.
    void reached(const QString& slug, const api::Instant& moment);
    [[nodiscard]] const api::AnimeChange* changeOf(const QString& slug) const;
    [[nodiscard]] std::optional<api::Instant> asOf(const QString& slug) const;
    [[nodiscard]] bool isOlder(const QDateTime& then, std::chrono::seconds age) const;
    void watchHome();
    void enqueueFranchiseExpansion(const QString& root_slug, const QStringList& discovered,
                                   bool group_created, bool prepend_priority = true);
    void enqueueFranchiseSlugs(const QStringList& slugs, bool prepend_priority);
    void drainFranchiseExpansion();
    void finishFranchiseExpansion(const QString& slug);
    void recordFranchiseNotifications(const QStringList& slugs);
    void flushSettledFranchiseNotifications();
    void runSweep(bool include_active, bool preserve_rescan);
    void onPeriodicSweep();
    void drainSweepQueue();
    void scheduleNextSweepTick();
    void hastenSweep(std::chrono::milliseconds spacing);
    void pauseRequests(std::chrono::seconds retry_after);
    [[nodiscard]] int rateLimitRemainingMs() const;
    void scheduleMediaRepairDrain();
    void drainMediaRepairs();
    void finishMediaRepair(const QString& slug, bool ok,
                           std::optional<api::ApiError::Kind> error_kind,
                           std::chrono::seconds retry_after);
    void tripMediaRepairBreaker(std::chrono::milliseconds duration);
    Stored<void> changed(Stored<void> result, const QString& slug, bool list = false);
    using EpisodeFile = std::tuple<QString, double, QString>;
    void noteAbsences(const QList<EpisodeFile>& files, const FileStates& found);
    // Whether it is another answer than before.
    bool setAbsent(const FileStates& absent);
    void forgetAbsence(const QString& path);
    Stored<Trashed> trash(const QString& slug,
                          const std::function<bool(const EpisodeRecord&)>& chosen,
                          bool skip_shared = false);
    // Offers the disk that has the place of one of theirs, unless something of `all` did move:
    // then what is offered is to take that back.
    void offerDisk(const QList<Stored<Trashed>>& all);
    // `beside`: what the same action has put in the bin already.
    Stored<Trashed> trash(const QString& slug, const NameSakes& name_sakes, qint64 beside,
                          const std::function<bool(const EpisodeRecord&)>& chosen,
                          bool skip_shared = false);

    LibraryRepository& repository_;
    api::ApiClient& api_;
    Disk disk_;
    std::function<QString()> download_directory_;
    Whereabouts whereabouts_;
    WaitingUndos undos_{*this};
    FileStates absent_;
    MaintenancePolicy policy_;
    RelationPolicy relation_policy_;
    QHash<QString, int> refreshing_; // and how many times each had joined when it began
    QSet<QString> full_episodes_refreshing_;
    QSet<QString> fresh_media_slugs_;
    QSet<QString> full_episodes_synced_;
    QList<MediaRepairItem> media_repair_queue_;
    QHash<QString, bool> media_repair_queued_;
    QHash<QString, bool> media_repair_active_;
    QTimer media_repair_timer_;
    QElapsedTimer media_repair_last_dispatch_;
    QDateTime media_repair_paused_until_;
    int media_repair_consecutive_failures_ = 0;
    QHash<QString, int> shown_details_; // a page's detail requests on their way, by anime
    // What was stored when each refresh started; none when it could not be read.
    QHash<QString, std::optional<QByteArray>> refresh_digests_;
    QHash<QString, Held> held_;
    QTimer recent_timer_;
    QDateTime last_home_tick_;
    QTimer changes_timer_;
    // Of the last answer, the works still to be written, the oldest change first, and its `until`,
    // kept when none is left.
    QList<api::AnimeChange> changed_;
    std::optional<api::Instant> answered_;
    // By the refresh on its way: what its answers hold.
    QHash<QString, api::Instant> refresh_as_of_;
    QSet<QString> gone_; // the API said it does not have them; one that comes back has changed
    QDateTime last_pass_at_;
    int changes_failures_ = 0;
    bool asking_changes_ = false;
    bool changes_answered_ = false; // the last question was: it says what to look at
    bool left_changes_ = false;     // a work of the last answer could not be refreshed
    bool home_offline_ = false;
    QTimer startup_sweep_timer_;
    QTimer sweep_timer_;
    QTimer sweep_dispatch_timer_;
    QDateTime last_active_sweep_at_;
    QList<SweepItem> sweep_queue_;
    QHash<QString, SweepItem> sweep_active_;
    QTimer franchise_bfs_timer_;
    QStringList franchise_bfs_queue_;
    QSet<QString> franchise_bfs_queued_;
    QSet<QString> franchise_bfs_visited_;
    QSet<QString> franchise_bfs_active_;
    QHash<qint64, QStringList> pending_franchise_notify_;
    QDeadlineTimer rate_limit_pause_;
    QHash<QString, int> rate_limit_retries_;
    bool checking_recent_ = false;
    bool verifying_files_ = false;
    bool verify_again_ = false; // asked for while it was doing it
    bool sweep_yielded_to_bfs_ = false;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_SERVICE_H
