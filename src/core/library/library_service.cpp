#include "library_service.h"

#include "platform/trash.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QThreadPool>

#include <algorithm>
#include <ranges>

namespace animehub::library {
namespace {

using namespace std::chrono_literals;

constexpr int kEpisodesPerPage = 50;

bool isUnrefreshed(const QDateTime& refreshed_at) {
    return !refreshed_at.isValid() || refreshed_at.toMSecsSinceEpoch() <= 0;
}

} // namespace

LibraryService::LibraryService(LibraryRepository& repository, api::ApiClient& api, QObject* parent,
                               MoveToTrash move_to_trash, RestoreFromTrash restore_from_trash)
    : QObject(parent), repository_(repository), api_(api),
      move_to_trash_(move_to_trash ? std::move(move_to_trash) : platform::moveToTrash),
      restore_from_trash_(restore_from_trash ? std::move(restore_from_trash)
                                             : platform::restoreFromTrash),
      alive_(std::make_shared<LibraryService*>(this)) {
    recent_timer_.setInterval(3min);
    connect(&recent_timer_, &QTimer::timeout, this, &LibraryService::checkNow);
    sweep_timer_.setInterval(6h);
    connect(&sweep_timer_, &QTimer::timeout, this, &LibraryService::sweep);
    sweep_dispatch_timer_.setSingleShot(true);
    connect(&sweep_dispatch_timer_, &QTimer::timeout, this, &LibraryService::drainSweepQueue);
    franchise_bfs_timer_.setSingleShot(true);
    connect(&franchise_bfs_timer_, &QTimer::timeout, this,
            &LibraryService::drainFranchiseExpansion);
    media_repair_timer_.setSingleShot(true);
    connect(&media_repair_timer_, &QTimer::timeout, this, &LibraryService::drainMediaRepairs);
}

LibraryService::~LibraryService() {
    alive_.reset();
}

Stored<void> LibraryService::changed(Stored<void> result, const QString& slug, bool list) {
    if (result) {
        emit animeChanged(slug);
        if (list) {
            emit listChanged();
        }
    }
    return result;
}

Stored<void> LibraryService::remember(const AnimeRecord& snapshot) {
    return changed(repository_.saveSnapshot(snapshot, false), snapshot.slug);
}

Stored<void> LibraryService::add(const AnimeRecord& snapshot) {
    if (auto saved = repository_.saveSnapshot(snapshot, false); !saved) {
        return saved;
    }
    auto added = changed(repository_.setInLibrary(snapshot.slug, true), snapshot.slug, true);
    if (added) {
        refresh(snapshot.slug, false);
    }
    return added;
}

Stored<void> LibraryService::remove(const QString& slug) {
    return changed(repository_.removePersonalRecord(slug), slug, true);
}

Stored<void> LibraryService::archive(const QString& slug, bool archived) {
    return changed(repository_.setArchived(slug, archived), slug, true);
}

Stored<void> LibraryService::setFlag(const QString& slug, Flag flag, bool value) {
    auto record = repository_.anime(slug);
    if (!record) {
        return std::unexpected(record.error());
    }
    const bool joins = value && *record && !(*record)->inLibrary;
    if (joins) { // marking something is a way of keeping it
        if (auto added = repository_.setInLibrary(slug, true); !added) {
            return added;
        }
    }
    return changed(repository_.setFlag(slug, flag, value), slug, joins);
}

Stored<void> LibraryService::markWatched(const QString& slug, double number) {
    return changed(repository_.setWatchState(slug, number, WatchState::Watched), slug, true);
}

Stored<void> LibraryService::markUnwatched(const QString& slug, double number) {
    return changed(repository_.setWatchState(slug, number, WatchState::Unwatched), slug, true);
}

Stored<void> LibraryService::markWatching(const QString& slug, double number, qint64 position_ms) {
    const auto episode = repository_.episode(slug, number);
    const qint64 duration = episode && *episode ? (*episode)->durationMs : 0;
    return changed(
        repository_.setWatchState(slug, number, WatchState::Watching, position_ms, duration), slug,
        true);
}

Stored<void> LibraryService::markWatchedThrough(const QString& slug, double number) {
    return changed(repository_.setWatchedThrough(slug, number), slug, true);
}

Stored<void> LibraryService::markAllUnwatched(const QString& slug) {
    return changed(repository_.setAllUnwatched(slug), slug, true);
}

Stored<void> LibraryService::seen(const QString& slug) {
    return changed(repository_.clearNew(slug), slug, true);
}

Stored<Trashed> LibraryService::trashWatched(const QString& slug) {
    return trash(
        slug, [](const EpisodeRecord& episode) { return episode.state == WatchState::Watched; },
        true);
}

Stored<Trashed> LibraryService::trashFiles(const QString& slug, const QList<double>& numbers) {
    return trash(slug, [&numbers](const EpisodeRecord& episode) {
        return numbers.contains(episode.number);
    });
}

Stored<Trashed> LibraryService::trash(const QString& slug,
                                      const std::function<bool(const EpisodeRecord&)>& chosen,
                                      bool skip_shared) {
    const auto episodes = repository_.episodes(slug);
    if (!episodes) {
        return std::unexpected(episodes.error());
    }
    // Preflight the entire request before touching disk: a physical edition may represent
    // several episodes or works, and the selection must cover every one of its mappings.
    QSet<QString> protected_paths;
    QSet<QString> checked_paths;
    for (const auto& episode : *episodes) {
        if (!chosen(episode))
            continue;
        const auto locations = repository_.episodeLocations(slug, episode.number);
        if (!locations)
            return std::unexpected(locations.error());
        for (const auto& location : *locations) {
            if (checked_paths.contains(location.path))
                continue;
            checked_paths.insert(location.path);
            const auto mappings = repository_.episodeFileMappings(location.path);
            if (!mappings)
                return std::unexpected(mappings.error());
            for (const auto& [mapped_slug, mapped_number] : *mappings) {
                const auto mapped = repository_.episode(mapped_slug, mapped_number);
                if (!mapped)
                    return std::unexpected(mapped.error());
                if (mapped_slug != slug || !*mapped || !chosen(**mapped)) {
                    if (!skip_shared) {
                        return std::unexpected(storage::StorageError{
                            QStringLiteral(
                                "El archivo %1 contiene otros episodios fuera de la selección. "
                                "Selecciona todos sus episodios para moverlo a la Papelera.")
                                .arg(QFileInfo(location.path).fileName())});
                    }
                    protected_paths.insert(location.path);
                    break;
                }
            }
        }
    }
    Trashed trashed;
    std::optional<storage::StorageError> error;
    bool touched = false;
    for (const auto& episode : *episodes) {
        if (!chosen(episode))
            continue;
        const auto locations = repository_.episodeLocations(slug, episode.number);
        if (!locations)
            return std::unexpected(locations.error());
        for (const auto& location : *locations) {
            if (protected_paths.contains(location.path))
                continue;
            const QFileInfo file(location.path);
            const auto already_moved =
                std::ranges::find(trashed.files, location.path, &TrashedFile::path);
            if (already_moved != trashed.files.end()) {
                auto mapping = *already_moved;
                mapping.number = episode.number;
                trashed.files.append(std::move(mapping));
            }
            if (file.exists()) {
                const auto size = file.size();
                const auto trash_path = move_to_trash_(location.path);
                if (!trash_path) {
                    ++trashed.failed;
                    continue;
                }
                ++trashed.count;
                trashed.bytes += size;
                trashed.files.append({.number = episode.number,
                                      .path = location.path,
                                      .trashPath = *trash_path,
                                      .size = size});
            }
            touched = true;
            if (auto cleared = repository_.removeEpisodeFile(slug, episode.number, location.path);
                !cleared) {
                error = cleared.error();
                break;
            }
        }
        if (error)
            break;
    }
    // A work's folder its last file left goes too; anything still in it keeps it.
    QSet<QString> folders;
    for (const auto& file : std::as_const(trashed.files)) {
        folders.insert(QFileInfo(file.path).absolutePath());
    }
    for (const auto& folder : std::as_const(folders)) {
        if (QDir(folder).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System |
                                 QDir::NoDotAndDotDot)) {
            QDir().rmdir(folder);
        }
    }
    if (touched) {
        emit animeChanged(slug);
        emit listChanged();
    }
    if (error) {
        return std::unexpected(*error);
    }
    return trashed;
}

Stored<int> LibraryService::restore(const QString& slug, const QList<TrashedFile>& files) {
    int restored = 0;
    QSet<QString> restored_paths;
    std::optional<storage::StorageError> error;
    for (const auto& file : files) {
        if (file.trashPath.isEmpty()) {
            continue;
        }
        if (!restored_paths.contains(file.path)) {
            // Its folder may have gone with its last file.
            QDir().mkpath(QFileInfo(file.path).absolutePath());
            if (!restore_from_trash_(file.trashPath, file.path))
                continue;
            restored_paths.insert(file.path);
            ++restored;
        }
        if (auto stored = repository_.setEpisodeFile(slug, file.number, file.path, file.size);
            !stored) {
            error = stored.error();
            break;
        }
    }
    if (restored > 0) {
        emit animeChanged(slug);
        emit listChanged();
    }
    if (error) {
        return std::unexpected(*error);
    }
    return restored;
}

void LibraryService::refresh(const QString& slug, bool flag_new) {
    startRefresh(slug, flag_new, false);
}

void LibraryService::startRefresh(const QString& slug, bool flag_new, bool full_episodes) {
    if (refreshing_.contains(slug)) {
        return;
    }
    refreshing_.insert(slug);
    if (full_episodes) {
        full_episodes_refreshing_.insert(slug);
    }
    api_.anime(
        slug, this,
        [this, slug, flag_new, full_episodes](const api::Result<api::AnimeDetail>& detail) {
            if (!detail) {
                refreshing_.remove(slug);
                full_episodes_refreshing_.remove(slug);
                emit refreshFailed(slug, detail.error().message);
                finishFranchiseExpansion(slug);
                finishMediaRepair(slug, false, detail.error().kind, detail.error().retryAfter);
                scheduleMediaRepairDrain();
                return;
            }
            store(detail->value, flag_new, full_episodes);
        },
        api::CachePolicy::NetworkOnly);
}

void LibraryService::refreshShown(const QString& slug, QObject* context,
                                  api::ApiClient::Callback<api::AnimeDetail> shown) {
    ++shown_details_[slug];
    api_.anime(
        slug, this,
        [this, slug, receiver = QPointer<QObject>(context),
         shown = std::move(shown)](const api::Result<api::AnimeDetail>& detail) {
            const bool fresh = detail && detail->origin == api::Origin::Network;
            if (fresh) {
                if (auto saved = repository_.saveSnapshot(snapshotOf(detail->value), false);
                    !saved) {
                    qWarning("library: %s", qPrintable(saved.error().message));
                } else {
                    fresh_media_slugs_.insert(slug);
                }
                emit animeChanged(slug);
            }
            // A saved copy comes first; the network's answer, or its failure, is the last one.
            if (fresh || !detail) {
                if (--shown_details_[slug] == 0) {
                    shown_details_.remove(slug);
                }
                storeHeld(slug);
            }
            if (receiver) {
                shown(detail);
            }
        },
        api::CachePolicy::CacheThenNetwork);
    if (!refreshing_.contains(slug)) {
        refreshing_.insert(slug);
        const auto start = episodesStart(slug);
        if (start.page == 1) {
            full_episodes_refreshing_.insert(slug);
        }
        fetchEpisodes(slug, start.page, false, {});
    }
}

void LibraryService::store(const api::AnimeDetail& detail, bool flag_new, bool full_episodes) {
    const auto& slug = detail.slug;
    if (const auto discovered = repository_.discoverFranchiseRelations(detail); !discovered) {
        qWarning("library: %s", qPrintable(discovered.error().message));
    } else {
        fresh_media_slugs_.insert(slug);
        QStringList all_discovered = *discovered;
        bool group_created = false;
        if (const auto grouped = repository_.groupLinkedWorks(); !grouped) {
            qWarning("library: %s", qPrintable(grouped.error().message));
        } else {
            group_created = *grouped > 0;
        }
        if (group_created) {
            // `detail` may now belong to a newly created franchise: re-run relation admission in
            // SQLite (zero extra network calls) so its own installment neighbors enter BFS now.
            if (const auto second_pass = repository_.discoverFranchiseRelations(detail);
                !second_pass) {
                qWarning("library: %s", qPrintable(second_pass.error().message));
            } else {
                for (const auto& added : *second_pass) {
                    if (!all_discovered.contains(added)) {
                        all_discovered.append(added);
                    }
                }
            }
        }
        QStringList notify;
        for (const auto& added : all_discovered) {
            emit animeChanged(added);
            const auto record = repository_.anime(added);
            if (record && *record && (*record)->notify)
                notify.append(added);
        }
        if (!notify.isEmpty())
            emit newFranchiseMembers(notify);
        emit listChanged(); // franchises may have changed
        enqueueFranchiseExpansion(slug, all_discovered, group_created);
    }
    emit animeChanged(slug);
    const auto start = episodesStart(slug);
    const int first_page = full_episodes ? 1 : start.page;
    if (first_page == 1) {
        full_episodes_refreshing_.insert(slug);
    }
    fetchEpisodes(slug, first_page, flag_new && start.synced, {});
}

LibraryService::EpisodesStart LibraryService::episodesStart(const QString& slug) const {
    // Episodes arrive in ascending pages of fifty.
    const auto record = repository_.anime(slug);
    const bool synced = record && *record && (*record)->episodesSyncedAt.isValid();
    const auto known = repository_.episodes(slug);
    return {.page = synced && known
                        ? std::max(1, static_cast<int>(known->size()) / kEpisodesPerPage)
                        : 1,
            .synced = synced};
}

void LibraryService::fetchEpisodes(const QString& slug, int page, bool flag_new,
                                   QList<double> added) {
    api_.episodes(
        slug, page, this,
        [this, slug, page, flag_new, added](const api::Result<api::EpisodePage>& result) mutable {
            if (!result) {
                held_.remove(slug);
                refreshing_.remove(slug);
                full_episodes_refreshing_.remove(slug);
                emit animeChanged(slug);
                emit refreshFailed(slug, result.error().message);
                finishFranchiseExpansion(slug);
                finishMediaRepair(slug, false, result.error().kind, result.error().retryAfter);
                scheduleMediaRepairDrain();
                return;
            }
            const bool last = page >= result->value.totalPages;
            if (const auto anime = repository_.anime(slug); anime && !*anime) {
                // Not saved yet: they wait for the detail of its page.
                auto& held = held_[slug];
                held.episodes += result->value.items;
                held.complete = last;
                if (last) {
                    storeHeld(slug);
                } else {
                    fetchEpisodes(slug, page + 1, flag_new, added);
                }
                return;
            }
            auto stored = repository_.syncEpisodes(
                slug, held_.take(slug).episodes + result->value.items, flag_new);
            if (!stored) {
                refreshing_.remove(slug);
                full_episodes_refreshing_.remove(slug);
                emit refreshFailed(slug, stored.error().message);
                finishFranchiseExpansion(slug);
                finishMediaRepair(slug, false, api::ApiError::Kind::Server, {});
                scheduleMediaRepairDrain();
                return;
            }
            added += *stored;
            if (!last) {
                emit animeChanged(slug); // the first pages show while the rest arrive
                fetchEpisodes(slug, page + 1, flag_new, added);
                return;
            }
            finishRefresh(slug, flag_new, added);
        },
        api::CachePolicy::NetworkOnly);
}

void LibraryService::storeHeld(const QString& slug) {
    const auto held = held_.constFind(slug);
    if (held == held_.cend() || !held->complete) {
        return; // the pages on their way find the anime saved, or not
    }
    if (const auto anime = repository_.anime(slug); anime && !*anime) {
        if (!shown_details_.contains(slug)) { // nothing left to save it
            held_.remove(slug);
            refreshing_.remove(slug);
            full_episodes_refreshing_.remove(slug);
            emit animeChanged(slug);
            scheduleMediaRepairDrain();
        }
        return;
    }
    // Only a page's refresh holds episodes, and it flags none as new.
    auto stored = repository_.syncEpisodes(slug, held_.take(slug).episodes, false);
    if (!stored) {
        refreshing_.remove(slug);
        full_episodes_refreshing_.remove(slug);
        emit refreshFailed(slug, stored.error().message);
        scheduleMediaRepairDrain();
        return;
    }
    finishRefresh(slug, false, *stored);
}

void LibraryService::finishRefresh(const QString& slug, bool flag_new, const QList<double>& added) {
    refreshing_.remove(slug);
    if (full_episodes_refreshing_.remove(slug)) {
        full_episodes_synced_.insert(slug);
    }
    emit animeChanged(slug);
    emit listChanged();
    if (flag_new && !added.isEmpty()) {
        emit newEpisodes(slug, added);
    }
    finishFranchiseExpansion(slug);
    finishMediaRepair(slug, true, std::nullopt, {});
    scheduleMediaRepairDrain();
}

void LibraryService::enqueueFranchiseExpansion(const QString& root_slug,
                                               const QStringList& discovered, bool group_created) {
    const qsizetype cap = std::max<qsizetype>(1, policy_.maxFranchiseExpansionSlugs);
    QStringList candidates = discovered;
    if (const auto unrefreshed = repository_.unrefreshedFranchiseMembers(root_slug); unrefreshed) {
        candidates += *unrefreshed;
    }
    if (group_created) {
        if (const auto members = repository_.franchiseMembers(root_slug); members) {
            candidates += *members;
        }
    }
    candidates.removeDuplicates();
    candidates.removeAll(root_slug);
    if (candidates.isEmpty()) {
        return;
    }

    franchise_bfs_visited_.insert(root_slug);
    for (const auto& candidate : std::as_const(candidates)) {
        if (franchise_bfs_visited_.size() + franchise_bfs_queue_.size() >= cap) {
            break;
        }
        if (franchise_bfs_visited_.contains(candidate) ||
            franchise_bfs_queued_.contains(candidate) || refreshing_.contains(candidate)) {
            continue;
        }
        franchise_bfs_queue_.append(candidate);
        franchise_bfs_queued_.insert(candidate);
    }
    if (!franchise_bfs_queue_.isEmpty() && !franchise_bfs_timer_.isActive()) {
        const int spacing =
            static_cast<int>(std::max<qint64>(0, policy_.franchiseExpansionSpacing.count()));
        franchise_bfs_timer_.start(spacing);
    } else if (franchise_bfs_queue_.isEmpty() && franchise_bfs_active_.isEmpty() &&
               !franchise_bfs_timer_.isActive()) {
        franchise_bfs_visited_.clear();
    }
}

void LibraryService::drainFranchiseExpansion() {
    while (!franchise_bfs_queue_.isEmpty()) {
        const QString slug = franchise_bfs_queue_.takeFirst();
        franchise_bfs_queued_.remove(slug);
        if (franchise_bfs_visited_.contains(slug) || refreshing_.contains(slug)) {
            continue;
        }
        const auto current = repository_.anime(slug);
        if (!current || !*current || !(*current)->inLibrary) {
            continue;
        }
        franchise_bfs_visited_.insert(slug);
        franchise_bfs_active_.insert(slug);
        startRefresh(slug, false, false);
        break;
    }
    if (!franchise_bfs_queue_.isEmpty()) {
        const int spacing =
            static_cast<int>(std::max<qint64>(0, policy_.franchiseExpansionSpacing.count()));
        franchise_bfs_timer_.start(spacing);
    } else if (franchise_bfs_active_.isEmpty()) {
        franchise_bfs_visited_.clear();
    }
}

void LibraryService::finishFranchiseExpansion(const QString& slug) {
    franchise_bfs_active_.remove(slug);
    if (franchise_bfs_queue_.isEmpty() && franchise_bfs_active_.isEmpty() &&
        !franchise_bfs_timer_.isActive()) {
        franchise_bfs_visited_.clear();
    }
}

void LibraryService::startWatching(std::chrono::milliseconds initial_delay) {
    recent_timer_.start();
    sweep_timer_.start();
    if (initial_delay.count() <= 0) {
        checkNow();
    } else {
        QTimer::singleShot(initial_delay, this, &LibraryService::checkNow);
    }
    QTimer::singleShot(2min, this, &LibraryService::sweep);
}

void LibraryService::checkNow() {
    if (checking_recent_) {
        return;
    }
    checking_recent_ = true;
    // The home's recent episodes cover the whole catalog in one request.
    api_.home(
        this,
        [this](const api::Result<api::Home>& home) {
            checking_recent_ = false;
            if (!home) {
                return;
            }
            const auto followed = repository_.followedSlugs();
            if (!followed || followed->isEmpty()) {
                return;
            }
            QSet<QString> refreshed;
            for (const auto& recent : home->value.recentEpisodes) {
                const auto& slug = recent.anime.slug;
                if (!followed->contains(slug) || refreshed.contains(slug)) {
                    continue;
                }
                const auto known = repository_.hasEpisode(slug, recent.episode.number);
                if (known && !*known) {
                    refreshed.insert(slug);
                    refresh(slug, true);
                }
            }
        },
        api::CachePolicy::NetworkOnly);
}

void LibraryService::sweep() {
    // Cancel any pending dispatches from an earlier sweep before scheduling a fresh pass.
    sweep_dispatch_timer_.stop();
    sweep_queue_.clear();

    // One-time repair for pre-BFS auto-added stubs that had `refreshed_at` stamped without
    // fetching their own detail/episodes, so partial franchises heal on the first sweep.
    if (const auto reset = repository_.resetLegacyRelationStubsOnce(); !reset) {
        qWarning("library: %s", qPrintable(reset.error().message));
    }

    // Also groups the links stored before automatic grouping existed.
    if (const auto grouped = repository_.groupLinkedWorks(); !grouped)
        qWarning("library: %s", qPrintable(grouped.error().message));
    else if (*grouped > 0)
        emit listChanged();
    const auto entries = repository_.entries(true);
    if (!entries) {
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    QList<const LibraryEntry*> unexpanded;
    QList<const LibraryEntry*> stale;
    for (const auto& entry : *entries) {
        const bool active = entry.status == api::AnimeStatus::Airing ||
                            entry.status == api::AnimeStatus::Upcoming ||
                            entry.status == api::AnimeStatus::Paused;
        if (active && (entry.notify || entry.autoDownload)) {
            sweep_queue_.append(SweepItem{.slug = entry.slug, .active = true});
            continue;
        }
        if (isUnrefreshed(entry.refreshedAt)) {
            unexpanded.append(&entry);
            continue;
        }
        if (entry.refreshedAt.secsTo(now) >= policy_.finishedRefreshAge.count()) {
            stale.append(&entry);
        }
    }
    // Prioritize unexpanded stubs (refreshed_at IS NULL or <= 0) ahead of normal 7-day stale
    // rotation so partially-explored franchises finish expanding on the very next sweep.
    std::ranges::sort(unexpanded, [](const LibraryEntry* a, const LibraryEntry* b) {
        if (a->archived != b->archived) {
            return !a->archived;
        }
        return a->slug < b->slug;
    });
    const auto unexpanded_cap = std::min<qsizetype>(
        unexpanded.size(), std::max<qsizetype>(1, policy_.maxFranchiseExpansionSlugs));
    for (qsizetype index = 0; index < unexpanded_cap; ++index) {
        sweep_queue_.append(SweepItem{
            .slug = unexpanded.at(index)->slug, .active = false, .onlyIfUnrefreshed = true});
    }

    // Rotate stale finished/unfollowed entries by persisted `refreshed_at ASC` so restarts
    // continue where the previous sweep left off and standalone finished anime converge too.
    std::ranges::sort(stale, [](const LibraryEntry* a, const LibraryEntry* b) {
        if (a->archived != b->archived) {
            return !a->archived;
        }
        if (a->refreshedAt != b->refreshedAt) {
            return a->refreshedAt < b->refreshedAt;
        }
        return a->slug < b->slug;
    });
    const auto count =
        std::min<qsizetype>(stale.size(), std::max<qsizetype>(0, policy_.finishedSweepBatch));
    for (qsizetype index = 0; index < count; ++index) {
        sweep_queue_.append(SweepItem{.slug = stale.at(index)->slug, .active = false});
    }
    if (!sweep_queue_.isEmpty()) {
        sweep_dispatch_timer_.start(0);
    }
}

void LibraryService::drainSweepQueue() {
    while (!sweep_queue_.isEmpty()) {
        const SweepItem item = sweep_queue_.takeFirst();
        const auto current = repository_.anime(item.slug);
        if (!current || !*current || !(*current)->inLibrary) {
            continue;
        }
        if (item.onlyIfUnrefreshed && !isUnrefreshed((*current)->refreshedAt)) {
            continue;
        }
        refresh(item.slug, item.active ? true : ((*current)->notify || (*current)->autoDownload));
        break;
    }
    if (!sweep_queue_.isEmpty()) {
        sweep_dispatch_timer_.start(
            static_cast<int>(std::max<qint64>(0, policy_.sweepSpacing.count())));
    }
}

void LibraryService::repairMediaUrl(const QUrl& url) {
    if (!url.isValid() || (url.scheme() != u"http" && url.scheme() != u"https")) {
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    if (media_repair_paused_until_.isValid() && now < media_repair_paused_until_) {
        return;
    }
    const auto owners = repository_.mediaOwners(url);
    if (!owners || owners->isEmpty()) {
        return;
    }
    bool enqueued = false;
    for (const auto& owner : *owners) {
        const bool already_fresh = owner.fromEpisode ? full_episodes_synced_.contains(owner.slug)
                                                     : fresh_media_slugs_.contains(owner.slug);
        if (already_fresh) {
            continue;
        }
        if (auto existing = media_repair_queued_.find(owner.slug);
            existing != media_repair_queued_.end()) {
            if (owner.fromEpisode && !existing.value()) {
                existing.value() = true;
                for (auto& queued : media_repair_queue_) {
                    if (queued.slug == owner.slug) {
                        queued.fullEpisodes = true;
                        break;
                    }
                }
            }
            continue;
        }
        if (refreshing_.contains(owner.slug) &&
            (!owner.fromEpisode || full_episodes_refreshing_.contains(owner.slug))) {
            continue;
        }
        media_repair_queue_.append({.slug = owner.slug, .fullEpisodes = owner.fromEpisode});
        media_repair_queued_.insert(owner.slug, owner.fromEpisode);
        enqueued = true;
    }
    if (enqueued) {
        scheduleMediaRepairDrain();
    }
}

void LibraryService::scheduleMediaRepairDrain() {
    if (media_repair_queue_.isEmpty()) {
        return;
    }
    const int limit = std::max(1, policy_.maxConcurrentMediaRepairs);
    if (static_cast<int>(media_repair_active_.size()) >= limit || media_repair_timer_.isActive()) {
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    if (media_repair_paused_until_.isValid() && now < media_repair_paused_until_) {
        return;
    }
    const bool has_ready = std::ranges::any_of(
        media_repair_queue_, [this](const auto& item) { return !refreshing_.contains(item.slug); });
    if (!has_ready) {
        return;
    }
    const qint64 interval_ms = std::max<qint64>(0, policy_.mediaRepairInterval.count());
    if (!media_repair_last_dispatch_.isValid() ||
        media_repair_last_dispatch_.elapsed() >= interval_ms) {
        drainMediaRepairs();
        return;
    }
    const qint64 remaining =
        std::max<qint64>(1, interval_ms - media_repair_last_dispatch_.elapsed());
    media_repair_timer_.start(static_cast<int>(remaining));
}

void LibraryService::drainMediaRepairs() {
    const auto now = QDateTime::currentDateTimeUtc();
    if (media_repair_paused_until_.isValid() && now < media_repair_paused_until_) {
        media_repair_queue_.clear();
        media_repair_queued_.clear();
        return;
    }
    const int limit = std::max(1, policy_.maxConcurrentMediaRepairs);
    if (static_cast<int>(media_repair_active_.size()) >= limit) {
        return;
    }
    for (qsizetype index = 0; index < media_repair_queue_.size(); ++index) {
        const auto item = media_repair_queue_.at(index);
        if (refreshing_.contains(item.slug)) {
            continue;
        }
        media_repair_queue_.removeAt(index);
        media_repair_queued_.remove(item.slug);
        const bool already_fresh = item.fullEpisodes ? full_episodes_synced_.contains(item.slug)
                                                     : fresh_media_slugs_.contains(item.slug);
        if (already_fresh) {
            --index;
            continue;
        }
        media_repair_active_.insert(item.slug, item.fullEpisodes);
        media_repair_last_dispatch_.restart();
        startRefresh(item.slug, false, item.fullEpisodes);
        break;
    }
    if (!media_repair_queue_.isEmpty() && static_cast<int>(media_repair_active_.size()) < limit &&
        !media_repair_timer_.isActive()) {
        const bool has_ready = std::ranges::any_of(media_repair_queue_, [this](const auto& item) {
            return !refreshing_.contains(item.slug);
        });
        if (has_ready) {
            media_repair_timer_.start(
                static_cast<int>(std::max<qint64>(0, policy_.mediaRepairInterval.count())));
        }
    }
}

void LibraryService::finishMediaRepair(const QString& slug, bool ok,
                                       std::optional<api::ApiError::Kind> error_kind,
                                       std::chrono::seconds retry_after) {
    const auto active = media_repair_active_.constFind(slug);
    if (active == media_repair_active_.cend()) {
        return;
    }
    const bool full_episodes = active.value();
    media_repair_active_.erase(active);
    if (ok) {
        media_repair_consecutive_failures_ = 0;
        return;
    }
    if (error_kind && (*error_kind == api::ApiError::Kind::NotFound ||
                       *error_kind == api::ApiError::Kind::Contract)) {
        fresh_media_slugs_.insert(slug);
        if (full_episodes) {
            full_episodes_synced_.insert(slug);
        }
        media_repair_consecutive_failures_ = 0;
        return;
    }
    if (error_kind && *error_kind == api::ApiError::Kind::RateLimited) {
        const auto duration =
            std::max(policy_.mediaRepairCooldown,
                     std::chrono::duration_cast<std::chrono::milliseconds>(retry_after));
        tripMediaRepairBreaker(duration);
        return;
    }
    if (++media_repair_consecutive_failures_ >= 2) {
        tripMediaRepairBreaker(policy_.mediaRepairCooldown);
    }
}

void LibraryService::tripMediaRepairBreaker(std::chrono::milliseconds duration) {
    media_repair_consecutive_failures_ = 0;
    media_repair_timer_.stop();
    media_repair_queue_.clear();
    media_repair_queued_.clear();
    if (duration.count() > 0) {
        media_repair_paused_until_ = QDateTime::currentDateTimeUtc().addMSecs(duration.count());
    }
}

void LibraryService::announce(const QString& slug) {
    emit animeChanged(slug);
    emit listChanged();
}

void LibraryService::verifyFiles() {
    const auto files = repository_.episodeFiles();
    if (!files) {
        return;
    }
    QSet<QString> touched;
    for (const auto& [slug, number, path] : *files) {
        if (!QFileInfo::exists(path) && repository_.removeEpisodeFile(slug, number, path)) {
            touched.insert(slug);
        }
    }
    for (const auto& slug : touched) {
        emit animeChanged(slug);
    }
    if (!touched.isEmpty()) {
        emit listChanged();
    }
}

void LibraryService::verifyFilesAsync() {
    if (verifying_files_) {
        return;
    }
    const auto files = repository_.episodeFiles();
    if (!files || files->isEmpty()) {
        return;
    }
    auto* app = QCoreApplication::instance();
    if (!app) {
        verifyFiles();
        return;
    }
    verifying_files_ = true;
    using FileTuple = std::tuple<QString, double, QString>;
    auto snapshot = *files;
    QPointer<LibraryService> self(this);
    std::weak_ptr<LibraryService*> token(alive_);
    QThreadPool::globalInstance()->start([app, self, token, snapshot = std::move(snapshot)] {
        QList<FileTuple> missing;
        for (const auto& item : snapshot) {
            if (token.expired()) {
                return;
            }
            if (!QFileInfo::exists(std::get<2>(item))) {
                missing.append(item);
            }
        }
        QMetaObject::invokeMethod(
            app,
            [self, token, missing = std::move(missing)] {
                if (!self || token.expired()) {
                    return;
                }
                self->verifying_files_ = false;
                if (missing.isEmpty()) {
                    return;
                }
                QSet<QString> touched;
                for (const auto& [slug, number, path] : missing) {
                    if (self->repository_.removeEpisodeFile(slug, number, path)) {
                        touched.insert(slug);
                    }
                }
                for (const auto& slug : touched) {
                    emit self->animeChanged(slug);
                }
                if (!touched.isEmpty()) {
                    emit self->listChanged();
                }
            },
            Qt::QueuedConnection);
    });
}

} // namespace animehub::library
