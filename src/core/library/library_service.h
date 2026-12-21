#ifndef ANIMEHUB_CORE_LIBRARY_SERVICE_H
#define ANIMEHUB_CORE_LIBRARY_SERVICE_H

#include "api/api_client.h"
#include "library_repository.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace animehub::library {

// An episode's file in the Recycle Bin, and where it goes back to.
struct TrashedFile {
    double number = 0;
    QString path;
    QString trashPath; // empty when the bin did not say
    qint64 size = 0;
};

// Files moved to the Recycle Bin. `failed` ones are still on disk (in use, no permission).
struct Trashed {
    int count = 0;
    qint64 bytes = 0;
    int failed = 0;
    QList<TrashedFile> files;
};

// The library's rules on top of its storage: keeping snapshots and episode lists in sync with
// the API, manual watch-state edits, and noticing episodes that appear while AnimeHub runs.
class LibraryService final : public QObject {
    Q_OBJECT

public:
    // Moving a file to the Recycle Bin (where it went, nothing when it stays) and back; tests
    // put something harmless in their place.
    using MoveToTrash = std::function<std::optional<QString>(const QString& path)>;
    using RestoreFromTrash = std::function<bool(const QString& trash_path, const QString& path)>;

    LibraryService(LibraryRepository& repository, api::ApiClient& api, QObject* parent = nullptr,
                   MoveToTrash move_to_trash = {}, RestoreFromTrash restore_from_trash = {});
    ~LibraryService() override;

    [[nodiscard]] LibraryRepository& repository() const {
        return repository_;
    }

    Stored<void> add(const AnimeRecord& snapshot);
    Stored<void> remove(const QString& slug);
    Stored<void> archive(const QString& slug, bool archived);
    Stored<void> setFlag(const QString& slug, Flag flag, bool value);
    // Remembers the metadata of an anime seen in the catalog without adding it.
    Stored<void> remember(const AnimeRecord& snapshot);

    Stored<void> markWatched(const QString& slug, double number);
    Stored<void> markUnwatched(const QString& slug, double number);
    Stored<void> markWatching(const QString& slug, double number, qint64 position_ms);
    Stored<void> markWatchedThrough(const QString& slug, double number);
    Stored<void> markAllUnwatched(const QString& slug);
    Stored<void> seen(const QString& slug); // the user looked at its new episodes

    // Moves the files of the watched episodes, or of `numbers`, to the Recycle Bin; their
    // episodes no longer have a file. Files already gone only lose their path.
    Stored<Trashed> trashWatched(const QString& slug);
    Stored<Trashed> trashFiles(const QString& slug, const QList<double>& numbers);
    // Brings trashed files back to their episodes; says how many came back.
    Stored<int> restore(const QString& slug, const QList<TrashedFile>& files);

    // Refreshes metadata and episodes from the API, and the franchises a followed anime grows
    // into. With `flag_new`, episodes unknown so far are new arrivals (the watcher); otherwise
    // they are simply stored (first sync).
    void refresh(const QString& slug, bool flag_new);
    // The refresh of the anime a page shows: its detail (`shown` gets it, the saved copy first)
    // and its episodes are requested at once. Episodes that arrive first wait for the detail to
    // save the anime they belong to, and are dropped when it fails. Looking at an anime never
    // adds it, or anything related to it, to the library.
    void refreshShown(const QString& slug, QObject* context,
                      api::ApiClient::Callback<api::AnimeDetail> shown);
    [[nodiscard]] bool isRefreshing(const QString& slug) const {
        return refreshing_.contains(slug);
    }

    // Background sweep, franchise BFS expansion and broken-media repair timing; tests shrink
    // these so suites finish fast.
    struct MaintenancePolicy {
        std::chrono::milliseconds sweepSpacing{3000};
        std::chrono::seconds finishedRefreshAge{std::chrono::hours(24 * 7)};
        qsizetype finishedSweepBatch{12};
        std::chrono::milliseconds mediaRepairInterval{150};
        std::chrono::milliseconds mediaRepairCooldown{std::chrono::minutes(2)};
        int maxConcurrentMediaRepairs{2};
        std::chrono::milliseconds franchiseExpansionSpacing{200};
        qsizetype maxFranchiseExpansionSlugs{64};
    };

    void setMaintenancePolicy(MaintenancePolicy policy) {
        policy_ = policy;
    }

    // Starts periodic checks for new episodes of the library's airing anime.
    void startWatching(std::chrono::milliseconds initial_delay = std::chrono::milliseconds{0});
    void checkNow();
    void sweep();
    // Self-heals stale/dead poster, backdrop or episode thumbnail URLs for library anime.
    void repairMediaUrl(const QUrl& url);

    // Forgets files deleted outside AnimeHub.
    void verifyFiles();
    void verifyFilesAsync();
    // Something outside the service (playback, a finished download) changed this anime.
    void announce(const QString& slug);

signals:
    void animeChanged(const QString& slug);
    void listChanged();
    void refreshFailed(const QString& slug, const QString& message);
    void newEpisodes(const QString& slug, const QList<double>& numbers);
    void newFranchiseMembers(const QStringList& slugs);

private:
    // Episodes of an anime not saved yet: its page's detail saves it.
    struct Held {
        QList<api::Episode> episodes;
        bool complete = false; // every page is in
    };

    // Where its episodes start: a known list only needs its tail.
    struct EpisodesStart {
        int page = 1;
        bool synced = false;
    };

    struct MediaRepairItem {
        QString slug;
        bool fullEpisodes = false;
    };

    struct SweepItem {
        QString slug;
        bool active = false;
        bool onlyIfUnrefreshed = false;
    };

    void startRefresh(const QString& slug, bool flag_new, bool full_episodes);
    void store(const api::AnimeDetail& detail, bool flag_new, bool full_episodes);
    [[nodiscard]] EpisodesStart episodesStart(const QString& slug) const;
    void fetchEpisodes(const QString& slug, int page, bool flag_new, QList<double> added);
    void storeHeld(const QString& slug);
    void finishRefresh(const QString& slug, bool flag_new, const QList<double>& added);
    void enqueueFranchiseExpansion(const QString& root_slug, const QStringList& discovered,
                                   bool group_created);
    void drainFranchiseExpansion();
    void finishFranchiseExpansion(const QString& slug);
    void drainSweepQueue();
    void scheduleMediaRepairDrain();
    void drainMediaRepairs();
    void finishMediaRepair(const QString& slug, bool ok,
                           std::optional<api::ApiError::Kind> error_kind,
                           std::chrono::seconds retry_after);
    void tripMediaRepairBreaker(std::chrono::milliseconds duration);
    Stored<void> changed(Stored<void> result, const QString& slug, bool list = false);
    Stored<Trashed> trash(const QString& slug,
                          const std::function<bool(const EpisodeRecord&)>& chosen,
                          bool skip_shared = false);

    LibraryRepository& repository_;
    api::ApiClient& api_;
    MoveToTrash move_to_trash_;
    RestoreFromTrash restore_from_trash_;
    MaintenancePolicy policy_;
    QSet<QString> refreshing_;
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
    QHash<QString, Held> held_;
    QTimer recent_timer_;
    QTimer sweep_timer_;
    QTimer sweep_dispatch_timer_;
    QList<SweepItem> sweep_queue_;
    QTimer franchise_bfs_timer_;
    QStringList franchise_bfs_queue_;
    QSet<QString> franchise_bfs_queued_;
    QSet<QString> franchise_bfs_visited_;
    QSet<QString> franchise_bfs_active_;
    bool checking_recent_ = false;
    bool verifying_files_ = false;
    std::shared_ptr<LibraryService*> alive_;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_SERVICE_H
