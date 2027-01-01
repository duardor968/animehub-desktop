#include "library_service.h"

#include "platform/file_use.h"
#include "util/file_names.h"
#include "util/in_pool.h"

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QRandomGenerator>

#include <algorithm>
#include <ranges>
#include <utility>

namespace animehub::library {
namespace {

// Without anybody who knows the disks.
FileState onAnyDisk(const QString& path) {
    return QFileInfo::exists(path) ? FileState::Here : FileState::Deleted;
}

using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

constexpr int kEpisodesPerPage = 50;

// The first question, with no moment of the server's yet: further back than it answers, so it says
// where to go on from. The same for every AnimeHub, whose answer is then shared.
constexpr auto kSinceEver = "1970-01-01T00:00:00.000Z"_L1;

bool isUnrefreshed(const QDateTime& refreshed_at) {
    return !refreshed_at.isValid() || refreshed_at.toMSecsSinceEpoch() <= 0;
}

} // namespace

LibraryService::LibraryService(LibraryRepository& repository, api::ApiClient& api, QObject* parent,
                               MoveToTrash move_to_trash, RestoreFromTrash restore_from_trash,
                               InUse in_use)
    : QObject(parent), repository_(repository), api_(api),
      disk_{.moveToTrash = move_to_trash ? std::move(move_to_trash) : platform::moveToTrash,
            .restoreFromTrash =
                restore_from_trash ? std::move(restore_from_trash) : platform::restoreFromTrash,
            .inUse = in_use ? std::move(in_use) : platform::isFileInUse} {
    recent_timer_.setInterval(policy_.homeInterval);
    connect(&recent_timer_, &QTimer::timeout, this, &LibraryService::watchHome);
    changes_timer_.setSingleShot(true);
    connect(&changes_timer_, &QTimer::timeout, this, &LibraryService::askChanges);
    startup_sweep_timer_.setSingleShot(true);
    connect(&startup_sweep_timer_, &QTimer::timeout, this, [this] {
        askChanges(); // what it says decides the first sweep
        sweep_timer_.start();
    });
    sweep_timer_.setInterval(
        static_cast<int>(std::max<qint64>(1000, policy_.sweepInterval.count())));
    connect(&sweep_timer_, &QTimer::timeout, this, &LibraryService::onPeriodicSweep);
    sweep_dispatch_timer_.setSingleShot(true);
    connect(&sweep_dispatch_timer_, &QTimer::timeout, this, &LibraryService::drainSweepQueue);
    franchise_bfs_timer_.setSingleShot(true);
    connect(&franchise_bfs_timer_, &QTimer::timeout, this,
            &LibraryService::drainFranchiseExpansion);
    media_repair_timer_.setSingleShot(true);
    connect(&media_repair_timer_, &QTimer::timeout, this, &LibraryService::drainMediaRepairs);
    connect(&api_, &api::ApiClient::answered, this, [this](const QDateTime& date) {
        if (const auto heard = repository_.changeLog().heard(date); !heard) {
            qWarning("library: %s", qPrintable(heard.error().message));
        }
    });
}

void LibraryService::setMaintenancePolicy(MaintenancePolicy policy) {
    policy_ = std::move(policy);
    repository_.changeLog().setClocks(policy_.now, policy_.uptime);
    recent_timer_.setInterval(policy_.homeInterval);
    sweep_timer_.setInterval(
        static_cast<int>(std::max<qint64>(1000, policy_.sweepInterval.count())));
}

void LibraryService::setRelationPolicy(RelationPolicy policy) {
    relation_policy_ = policy;
}

void LibraryService::rescanForNewRelations() {
    const auto followed = repository_.followedEntries();
    if (!followed || followed->isEmpty()) {
        return;
    }
    QSet<QString> followed_slugs;
    followed_slugs.reserve(followed->size());
    for (const auto& entry : *followed) {
        followed_slugs.insert(entry.slug);
    }
    // Upgrade any followed works currently trapped in the slow 30 s Finished drip so they rescan
    // at polite Rescan pacing (3 s) instead of waiting 30 s per anime.
    sweep_queue_.removeIf([&followed_slugs](const SweepItem& item) {
        return item.tier == SweepTier::Finished && followed_slugs.contains(item.slug);
    });
    QSet<QString> already_queued;
    for (const auto& item : std::as_const(sweep_queue_)) {
        already_queued.insert(item.slug);
    }
    qsizetype insert_at = sweep_queue_.size();
    for (qsizetype i = 0; i < sweep_queue_.size(); ++i) {
        if (sweep_queue_.at(i).tier == SweepTier::Finished) {
            insert_at = i;
            break;
        }
    }
    bool added = false;
    for (const auto& entry : *followed) {
        if (already_queued.contains(entry.slug) || franchise_bfs_queued_.contains(entry.slug) ||
            refreshing_.contains(entry.slug)) {
            continue;
        }
        sweep_queue_.insert(insert_at++, SweepItem{.slug = entry.slug, .tier = SweepTier::Rescan});
        already_queued.insert(entry.slug);
        added = true;
    }
    if (added) {
        hastenSweep(policy_.rescanSpacing);
    }
}

// The next one now, unless it already was at most `spacing` away.
void LibraryService::hastenSweep(std::chrono::milliseconds spacing) {
    const int pause = rateLimitRemainingMs();
    const int cap = std::max(static_cast<int>(std::max<qint64>(0, spacing.count())), pause);
    if (!sweep_dispatch_timer_.isActive() || sweep_dispatch_timer_.remainingTime() > cap) {
        sweep_dispatch_timer_.start(pause);
    }
}

LibraryService::~LibraryService() = default;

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
    const auto before = storedDigest(snapshot.slug);
    auto saved = repository_.saveSnapshot(snapshot, false);
    if (saved) {
        announceIfChanged(snapshot.slug, before);
    }
    return saved;
}

Stored<int> LibraryService::rememberNew(const QList<AnimeRecord>& snapshots) {
    return repository_.rememberNew(snapshots);
}

Stored<void> LibraryService::move(const QString& slug, const std::function<Stored<void>()>& act) {
    const auto before = repository_.anime(slug);
    if (!before) {
        return std::unexpected(before.error());
    }
    const auto& log = repository_.changeLog();
    const int joins = log.joins(slug);
    auto done = act();
    const auto now = done ? repository_.anime(slug) : before;
    const auto listed = [](const Stored<std::optional<AnimeRecord>>& record) {
        return record && *record && (*record)->inLibrary && !(*record)->archived;
    };
    auto moved = changed(std::move(done), slug, listed(before) != listed(now));
    if (moved && log.joins(slug) != joins) {
        refresh(slug); // what it lacks, and the seasons it did not bring while it was not followed
    }
    return moved;
}

Stored<void> LibraryService::add(const AnimeRecord& snapshot) {
    if (auto saved = repository_.saveSnapshot(snapshot, false); !saved) {
        return saved;
    }
    auto added = move(snapshot.slug, [&] { return repository_.join(snapshot.slug); });
    if (added) {
        refresh(snapshot.slug); // also one that was there already
    }
    return added;
}

Stored<void> LibraryService::addFound(const AnimeRecord& snapshot) {
    const auto record = repository_.anime(snapshot.slug);
    if (!record) {
        return std::unexpected(record.error());
    }
    if (!*record || !(*record)->inLibrary) {
        if (auto saved = repository_.saveSnapshot(snapshot, false); !saved) {
            return saved;
        }
        if (auto added =
                move(snapshot.slug,
                     [&] { return repository_.join(snapshot.slug, LibraryRepository::By::App); });
            !added) {
            return added;
        }
    }
    refresh(snapshot.slug);
    return {};
}

Stored<void> LibraryService::saveForLater(const AnimeRecord& snapshot) {
    if (auto saved = repository_.saveSnapshot(snapshot, false); !saved) {
        return saved;
    }
    // Before its refresh: a work not followed brings nobody with it.
    return move(snapshot.slug, [&]() -> Stored<void> {
        if (auto kept = keep(snapshot.slug); !kept) {
            return kept;
        }
        return repository_.setWatchLater(snapshot.slug, true);
    });
}

Stored<void> LibraryService::follow(const QString& slug) {
    const auto record = repository_.anime(slug);
    if (!record) {
        return std::unexpected(record.error());
    }
    return *record && (*record)->watchLater
               ? move(slug, [&] { return repository_.setWatchLater(slug, false); })
               : Stored<void>();
}

Stored<void> LibraryService::setAudio(const QString& slug, std::optional<api::Audio> audio) {
    return changed(repository_.setAudio(slug, audio), slug);
}

Stored<void> LibraryService::remove(const QString& slug) {
    for (auto it = pending_franchise_notify_.begin(); it != pending_franchise_notify_.end();) {
        it.value().removeAll(slug);
        if (it.value().isEmpty()) {
            it = pending_franchise_notify_.erase(it);
        } else {
            ++it;
        }
    }
    auto removed = repository_.removePersonalRecord(slug);
    if (removed) {
        left(slug);
    }
    return changed(std::move(removed), slug, true);
}

// It is no longer in the library: no answer waits for it, and a refresh of it on its way does not
// count for when it comes back.
void LibraryService::left(const QString& slug) {
    refresh_as_of_.remove(slug);
    changed_.removeIf([&slug](const api::AnimeChange& change) { return change.slug == slug; });
    settleChanges();
}

Stored<void> LibraryService::archive(const QString& slug, bool archived) {
    return changed(repository_.setArchived(slug, archived), slug, true);
}

Stored<void> LibraryService::keep(const QString& slug) {
    const auto record = repository_.anime(slug);
    if (!record) {
        return std::unexpected(record.error());
    }
    return *record && !(*record)->inLibrary ? repository_.join(slug) : repository_.markByHand(slug);
}

Stored<void> LibraryService::setFlag(const QString& slug, Flag flag, bool value) {
    return move(slug, [&]() -> Stored<void> {
        if (value) {
            // Marking something is a way of keeping it.
            if (auto kept = keep(slug); !kept) {
                return kept;
            }
            // Asking for its notices or its episodes is following it.
            const auto record = repository_.anime(slug);
            if (!record) {
                return std::unexpected(record.error());
            }
            if (flag != Flag::Favorite && *record && (*record)->watchLater) {
                if (auto followed = repository_.setWatchLater(slug, false); !followed) {
                    return followed;
                }
            }
        }
        return repository_.setFlag(slug, flag, value);
    });
}

Stored<void> LibraryService::setScore(const QString& slug, std::optional<int> score) {
    return move(slug, [&]() -> Stored<void> {
        if (auto kept = score ? keep(slug) : Stored<void>(); !kept) {
            return kept;
        }
        return repository_.setScore(slug, score);
    });
}

Stored<void> LibraryService::setNote(const QString& slug, const QString& note) {
    const auto text = note.trimmed();
    return move(slug, [&]() -> Stored<void> {
        if (auto kept = !text.isEmpty() ? keep(slug) : Stored<void>(); !kept) {
            return kept;
        }
        return repository_.setNote(slug, text);
    });
}

Stored<void> LibraryService::markWatched(const QString& slug, double number) {
    return markEpisodes(slug, {number}, true);
}

Stored<void> LibraryService::markUnwatched(const QString& slug, double number) {
    return markEpisodes(slug, {number}, false);
}

Stored<void> LibraryService::markWatching(const QString& slug, double number, qint64 position_ms) {
    const auto episode = repository_.episode(slug, number);
    const qint64 duration = episode && *episode ? (*episode)->durationMs : 0;
    return changed(
        repository_.setWatchState(slug, number, WatchState::Watching, position_ms, duration), slug);
}

Stored<void> LibraryService::markWatchedThrough(const QString& slug, double number) {
    return changed(repository_.setWatchedThrough(slug, number), slug);
}

Stored<void> LibraryService::markUnwatchedFrom(const QString& slug, double number) {
    return changed(repository_.setUnwatchedFrom(slug, number), slug);
}

Stored<void> LibraryService::markAllUnwatched(const QString& slug) {
    return changed(repository_.setAllUnwatched(slug), slug);
}

Stored<void> LibraryService::markEpisodes(const QString& slug, const QList<double>& numbers,
                                          bool watched) {
    return changed(repository_.markEpisodes(slug, numbers, watched), slug);
}

Stored<WorkChange> LibraryService::change(const QString& slug,
                                          const std::function<Stored<void>()>& act) {
    return repository_.change(slug, act);
}

Stored<bool> LibraryService::undo(const WorkChange& change) {
    const auto& slug = change.slug;
    const auto& log = repository_.changeLog();
    const int joins = log.joins(slug);
    const auto undone = repository_.undo(change);
    if (!undone) {
        return std::unexpected(undone.error());
    }
    for (const auto& brought : undone->out) {
        left(brought);
        emit animeChanged(brought);
    }
    const auto now = repository_.anime(slug);
    if (now && *now && !(*now)->inLibrary) {
        left(slug);
    }
    // One it did not follow may have joined, or gone out of "Ver más tarde".
    (void)changed({}, slug, change.around || change.moved());
    if (log.joins(slug) != joins) {
        refresh(slug); // what came out meanwhile
    }
    return undone->any;
}

Stored<void> LibraryService::takeOut(const QStringList& works, const WorkChange::Around& before) {
    const auto out = repository_.takeOut(works, before);
    if (!out) {
        return std::unexpected(out.error());
    }
    wentOut(*out);
    return {};
}

void LibraryService::wentOut(const QStringList& works) {
    for (const auto& work : works) {
        left(work);
        emit animeChanged(work);
    }
    if (!works.isEmpty()) {
        emit listChanged();
    }
}

Stored<void> LibraryService::seen(const QString& slug) {
    return changed(repository_.clearNew(slug), slug);
}

Stored<void> LibraryService::addToPlaylist(const QString& slug, const QList<double>& numbers,
                                           UpNext::Place place) {
    const auto record = repository_.anime(slug);
    if (!record) {
        return std::unexpected(record.error());
    }
    if (!*record) {
        return std::unexpected(storage::StorageError{QStringLiteral("unknown anime")});
    }
    if (!(*record)->inLibrary || (*record)->archived) {
        if (auto added = add(**record); !added) {
            return added;
        }
    } else if (auto marked = repository_.markByHand(slug); !marked) {
        return marked;
    }
    QList<EpisodeKey> episodes;
    for (const auto number : numbers) {
        episodes.append({.slug = slug, .number = number});
    }
    return changed(repository_.upNext().put(episodes, place), slug);
}

Stored<int> LibraryService::removeHistory(const QList<qint64>& ids) {
    auto removal = repository_.history().remove(ids);
    if (removal) {
        emit historyChanged();
    }
    return removal;
}

void LibraryService::clearHistory(QObject* context, std::function<void(Stored<int>)> done) {
    repository_.history().clear(this, [this, context = QPointer<QObject>(context),
                                       done = std::move(done)](const Stored<int>& removal) {
        if (removal) {
            emit historyChanged();
        }
        if (context) {
            done(removal);
        }
    });
}

void LibraryService::undoHistory(int removal, QObject* context,
                                 std::function<void(Stored<void>)> done) {
    repository_.history().undo(removal, this,
                               [this, context = QPointer<QObject>(context),
                                done = std::move(done)](const Stored<void>& undone) {
                                   if (undone) {
                                       emit historyChanged();
                                   }
                                   if (context) {
                                       done(undone);
                                   }
                               });
}

std::expected<QString, Kept> LibraryService::Disk::toBin(const QString& path, qint64 beside) const {
    if (inUse(path)) {
        return std::unexpected(Kept::InUse);
    }
    auto place = moveToTrash(path, beside);
    if (!place) {
        switch (place.error()) {
        case platform::TrashProblem::TooBig:
            return std::unexpected(Kept::TooBig);
        case platform::TrashProblem::NoBin:
            return std::unexpected(Kept::NoBin);
        case platform::TrashProblem::Refused:
            return std::unexpected(Kept::InUse);
        }
    }
    if (place->isEmpty()) {
        return std::unexpected(Kept::InUse);
    }
    return *std::move(place);
}

NameSakes::NameSakes(const QList<StoredFile>& files) {
    by_name_.reserve(files.size());
    for (const auto& file : files) {
        by_name_.insert(QFileInfo(file.path).fileName().toCaseFolded(), file.path);
    }
}

QStringList NameSakes::of(const QString& path) const {
    auto paths = by_name_.values(QFileInfo(path).fileName().toCaseFolded());
    paths.removeAll(path);
    return paths;
}

bool isSameFile(const QString& path, const QString& other) {
    const auto real = util::realPath(path);
    return !real.isEmpty() && real.compare(util::realPath(other), util::kPathCase) == 0;
}

void LibraryService::leaveFolder(const QString& folder) const {
    const QFileInfo info(folder);
    // A link is not what its video left empty: the person made it.
    if (info.isSymLink() || info.isJunction() ||
        (download_directory_ && QDir(folder) == QDir(download_directory_()))) {
        return;
    }
    if (QDir(folder).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System |
                             QDir::NoDotAndDotDot)) {
        QDir().rmdir(folder);
    }
}

qsizetype filesIn(const QList<TrashedFile>& files) {
    QSet<QString> paths;
    for (const auto& file : files) {
        paths.insert(file.path);
    }
    return paths.size();
}

int episodesIn(const QList<TrashedFile>& files) {
    QSet<double> episodes;
    for (const auto& file : files) {
        episodes.insert(file.number);
    }
    return static_cast<int>(episodes.size());
}

Stored<Trashed> LibraryService::trashWatched(const QString& slug, const QList<double>& keep) {
    return trash(
        slug,
        [&keep](const EpisodeRecord& episode) {
            return episode.state == WatchState::Watched && !keep.contains(episode.number);
        },
        true);
}

Stored<Trashed> LibraryService::trashFiles(const QString& slug, const QList<double>& numbers) {
    return trash(slug, [&numbers](const EpisodeRecord& episode) {
        return numbers.contains(episode.number);
    });
}

QList<Stored<Trashed>> LibraryService::trashFiles(const QList<Numbers>& works) {
    QList<Stored<Trashed>> all;
    const auto stored = repository_.storedFiles();
    if (!stored) {
        all.resize(works.size(), std::unexpected(stored.error()));
        return all;
    }
    const NameSakes name_sakes(*stored);
    qint64 beside = 0;
    for (const auto& [slug, numbers] : works) {
        all.append(trash(slug, name_sakes, beside, [&numbers](const EpisodeRecord& episode) {
            return numbers.contains(episode.number);
        }));
        beside += all.last() ? all.last()->bytes : 0;
    }
    offerDisk(all);
    return all;
}

void LibraryService::offerDisk(const QList<Stored<Trashed>>& all) {
    QString at;
    for (const auto& trashed : all) {
        if (trashed && trashed->count > 0) {
            return;
        }
        at = trashed && at.isEmpty() ? trashed->replaced : at;
    }
    if (!at.isEmpty()) {
        emit replaced(at);
    }
}

Stored<Trashed> LibraryService::trash(const QString& slug,
                                      const std::function<bool(const EpisodeRecord&)>& chosen,
                                      bool skip_shared) {
    const auto stored = repository_.storedFiles();
    if (!stored)
        return std::unexpected(stored.error());
    auto trashed = trash(slug, NameSakes(*stored), 0, chosen, skip_shared);
    offerDisk({trashed});
    return trashed;
}

Stored<Trashed> LibraryService::trash(const QString& slug, const NameSakes& name_sakes,
                                      qint64 beside,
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
            auto mappings = repository_.episodeFileMappings(location.path);
            if (!mappings)
                return std::unexpected(mappings.error());
            for (const auto& other : name_sakes.of(location.path)) {
                if (!isSameFile(location.path, other))
                    continue;
                const auto more = repository_.episodeFileMappings(other);
                if (!more)
                    return std::unexpected(more.error());
                mappings->append(*more);
            }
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
    if (!protected_paths.isEmpty()) {
        trashed.kept[Kept::Shared] = static_cast<int>(protected_paths.size());
    }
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
            // Only what is there on its own disk goes, and only what was deleted is forgotten.
            const auto state = stateOf(location.path);
            if (state != FileState::Here && state != FileState::Deleted) {
                if (state != FileState::Lost) {
                    ++trashed.failed;
                    ++trashed.kept[keptOn(state)];
                    trashed.replaced =
                        state == FileState::Replaced ? location.path : trashed.replaced;
                }
                continue;
            }
            const auto already_moved =
                std::ranges::find(trashed.files, location.path, &TrashedFile::path);
            if (already_moved != trashed.files.end()) {
                auto mapping = *already_moved;
                mapping.number = episode.number;
                trashed.files.append(std::move(mapping));
            }
            if (state == FileState::Here) {
                const auto size = file.size();
                const auto trash_path = disk_.toBin(location.path, beside + trashed.bytes);
                if (!trash_path) {
                    ++trashed.failed;
                    ++trashed.kept[trash_path.error()];
                    continue;
                }
                if (whereabouts_.noteFile) {
                    whereabouts_.noteFile(location.path, FileState::Deleted);
                }
                ++trashed.count;
                trashed.bytes += size;
                trashed.files.append({.number = episode.number,
                                      .path = location.path,
                                      .trashPath = *trash_path,
                                      .size = size,
                                      .id = location.id});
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
    QSet<QString> folders;
    for (const auto& file : std::as_const(trashed.files)) {
        folders.insert(QFileInfo(file.path).absolutePath());
    }
    for (const auto& folder : std::as_const(folders)) {
        leaveFolder(folder);
    }
    if (touched) {
        emit animeChanged(slug);
    }
    if (error) {
        return std::unexpected(*error);
    }
    return trashed;
}

Kept keptOn(FileState state) {
    switch (state) {
    case FileState::Away:
        return Kept::Away;
    case FileState::Replaced:
        return Kept::Replaced;
    case FileState::Deleted:
    case FileState::Lost:
        return Kept::Missing;
    case FileState::Here:
    case FileState::BeingWritten:
    case FileState::Unknown:
        break;
    }
    return Kept::InUse;
}

FileState LibraryService::stateOf(const QString& path) const {
    return whereabouts_.of ? whereabouts_.of(path) : onAnyDisk(path);
}

bool LibraryService::ask(DiskRequests::Request request) {
    if (whereabouts_.ask) {
        return whereabouts_.ask(std::move(request));
    }
    if (!request.stands || request.stands()) {
        request.act();
    }
    return true;
}

void LibraryService::cancel(const QObject* who, const QString& what) {
    if (whereabouts_.cancel) {
        whereabouts_.cancel(who, what);
    }
}

Whereabouts::Ask LibraryService::asker() const {
    return whereabouts_.asker ? whereabouts_.asker() : onAnyDisk;
}

Stored<int> LibraryService::restore(const QString& slug, const QList<TrashedFile>& files,
                                    int* already) {
    if (already) {
        *already = 0;
    }
    if (std::ranges::any_of(
            files, [this](const TrashedFile& file) { return isAway(stateOf(file.path)); })) {
        // They would come back to whatever has the place of their disk.
        return std::unexpected(
            storage::StorageError{QStringLiteral("the disk of the files is not there")});
    }
    int restored = 0;
    int already_back = 0;
    QSet<QString> restored_paths;
    std::optional<storage::StorageError> error;
    for (const auto& file : files) {
        if (!restored_paths.contains(file.path)) {
            // Its folder may have gone with its last file.
            QDir().mkpath(QFileInfo(file.path).absolutePath());
            if (!disk_.restoreFromTrash(file.trashPath, file.path)) {
                const auto known = repository_.storedFile(file.path);
                if (known && *known && stateOf(file.path) == FileState::Here) {
                    restored_paths.insert(file.path); // it is back already, by another way
                    ++already_back;
                    ++restored;
                }
                continue;
            }
            if (whereabouts_.noteFile) {
                whereabouts_.noteFile(file.path, FileState::Here);
            }
            restored_paths.insert(file.path);
            ++restored;
        }
        if (auto stored =
                repository_.setEpisodeFile(slug, file.number, file.path, file.size, file.id);
            !stored) {
            error = stored.error();
            break;
        }
    }
    if (already) {
        *already = already_back;
    }
    if (restored > already_back) {
        emit animeChanged(slug);
    }
    if (error) {
        return std::unexpected(*error);
    }
    return restored;
}

void LibraryService::refresh(const QString& slug) {
    startRefresh(slug, false);
}

void LibraryService::startRefresh(const QString& slug, bool full_episodes) {
    if (refreshing_.contains(slug)) {
        return;
    }
    refreshing_.insert(slug, repository_.changeLog().joins(slug));
    refresh_digests_.insert(slug, storedDigest(slug));
    if (full_episodes) {
        full_episodes_refreshing_.insert(slug);
    }
    if (const auto moment = asOf(slug)) {
        refresh_as_of_.insert(slug, *moment);
    }
    api_.anime(
        slug, this,
        [this, slug, full_episodes](const api::Result<api::AnimeDetail>& detail) {
            if (!detail) {
                failRefresh(slug, detail.error());
                return;
            }
            store(detail->value, full_episodes);
        },
        api::CachePolicy::NetworkOnly, refresh_as_of_.value(slug).text);
}

void LibraryService::failRefresh(const QString& slug, const api::ApiError& error) {
    refreshing_.remove(slug);
    full_episodes_refreshing_.remove(slug);
    settle(slug);
    emit refreshFailed(slug, error);
    handleRefreshFailure(slug, error);
}

void LibraryService::refreshShown(const QString& slug, QObject* context,
                                  api::ApiClient::Callback<api::AnimeDetail> shown) {
    ++shown_details_[slug];
    const auto as_of = asOf(slug).value_or(api::Instant{}).text;
    api_.anime(
        slug, this,
        [this, slug, receiver = QPointer<QObject>(context),
         shown = std::move(shown)](const api::Result<api::AnimeDetail>& detail) {
            const bool fresh = detail && detail->origin == api::Origin::Network;
            if (fresh) {
                const auto before = storedDigest(slug);
                bool announced = false;
                if (auto saved = repository_.saveSnapshot(snapshotOf(detail->value), false);
                    !saved) {
                    qWarning("library: %s", qPrintable(saved.error().message));
                } else {
                    fresh_media_slugs_.insert(slug);
                    // A refresh still on its way compares with how it started, this included.
                    if (!refreshing_.contains(slug)) {
                        announced = announceIfChanged(slug, before);
                    }
                }
                if (!announced) {
                    emit refreshed(slug);
                }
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
        api::CachePolicy::CacheThenNetwork, as_of);
    // The page waits for the episodes: the ones it asks for now, or those already on their way.
    if (!refreshing_.contains(slug)) {
        refreshing_.insert(slug, repository_.changeLog().joins(slug));
        refresh_digests_.insert(slug, storedDigest(slug));
        const int first_page = firstPage(slug);
        if (first_page == 1) {
            full_episodes_refreshing_.insert(slug);
        }
        fetchEpisodes(slug, first_page, as_of);
    }
}

void LibraryService::store(const api::AnimeDetail& detail, bool full_episodes) {
    const auto& slug = detail.slug;
    const auto franchises_before = repository_.franchiseStamp();
    const auto discovered = repository_.discoverFranchiseRelations(detail, relation_policy_);
    if (!discovered) {
        qWarning("library: %s", qPrintable(discovered.error().message));
        failRefresh(slug, {.message = discovered.error().message});
        return;
    }
    fresh_media_slugs_.insert(slug);
    QStringList all_discovered = discovered->added;
    QStringList updated = discovered->changed;
    bool group_created = false;
    if (const auto grouped = repository_.groupLinkedWorks(); !grouped) {
        qWarning("library: %s", qPrintable(grouped.error().message));
    } else {
        group_created = grouped->created > 0;
        for (const auto& admitted : grouped->admitted) {
            if (!all_discovered.contains(admitted)) {
                all_discovered.append(admitted);
            }
        }
    }
    if (group_created) {
        // `detail` may now belong to a newly created franchise: re-run relation admission in
        // SQLite (zero extra network calls) so its own neighbors enter BFS now.
        if (const auto second_pass =
                repository_.discoverFranchiseRelations(detail, relation_policy_);
            !second_pass) {
            qWarning("library: %s", qPrintable(second_pass.error().message));
        } else {
            for (const auto& added : second_pass->added) {
                if (!all_discovered.contains(added)) {
                    all_discovered.append(added);
                }
            }
            updated += second_pass->changed;
        }
    }
    for (const auto& added : all_discovered) {
        emit animeChanged(added);
    }
    // Its answer also updated the works it links to: their own refresh, later, finds that
    // already stored and says nothing.
    updated.removeDuplicates();
    for (const auto& related : std::as_const(updated)) {
        if (!all_discovered.contains(related)) {
            emit animeChanged(related);
        }
    }
    recordFranchiseNotifications(all_discovered);
    // Works joined, a franchise was born, or an automatic title followed an earlier work.
    const auto franchises_after = repository_.franchiseStamp();
    if (!all_discovered.isEmpty() || group_created || !franchises_before || !franchises_after ||
        *franchises_before != *franchises_after) {
        emit listChanged();
    }
    enqueueFranchiseExpansion(slug, all_discovered, group_created, true);
    // The anime itself is announced once its episodes are in, if anything changed.
    const int first_page = full_episodes ? 1 : firstPage(slug);
    if (first_page == 1) {
        full_episodes_refreshing_.insert(slug);
    }
    fetchEpisodes(slug, first_page, refresh_as_of_.value(slug).text);
}

// Episodes arrive in ascending pages of fifty: a known list only needs its tail.
int LibraryService::firstPage(const QString& slug) const {
    const auto record = repository_.anime(slug);
    const bool synced = record && *record && (*record)->episodesSyncedAt.isValid();
    const auto known = repository_.episodes(slug);
    return synced && known ? std::max(1, static_cast<int>(known->size()) / kEpisodesPerPage) : 1;
}

void LibraryService::fetchEpisodes(const QString& slug, int page, const QString& as_of) {
    api_.episodes(
        slug, page, this,
        [this, slug, page, as_of](const api::Result<api::EpisodePage>& result) {
            const auto failed = [this, slug](const storage::StorageError& error) {
                held_.remove(slug);
                refreshing_.remove(slug);
                full_episodes_refreshing_.remove(slug);
                settle(slug);
                emit refreshFailed(slug, {.message = error.message});
                handleRefreshFailure(slug, {.message = error.message});
            };
            const auto anime = repository_.anime(slug);
            if (!anime) {
                failed(anime.error());
                return;
            }
            const auto& record = *anime;
            // Whether it is followed is asked as each page comes, and not as it was asked for: he
            // may have changed that meanwhile. Since when, the list is compared with as it is
            // written (see LibraryRepository::syncEpisodes).
            const bool news = record && record->followed();
            // It joined with this one on its way: another one follows, and that is the one to tell
            // from.
            const bool tells =
                news && refreshing_.value(slug) == repository_.changeLog().joins(slug);
            if (!result) {
                // The pages that did arrive are written and told together, as all of them are.
                const auto held = held_.take(slug).episodes;
                const auto stored = tells && !held.isEmpty()
                                        ? repository_.syncEpisodes(slug, held, true)
                                        : Stored<QList<double>>();
                refreshing_.remove(slug);
                full_episodes_refreshing_.remove(slug);
                settle(slug);
                if (!stored) {
                    qWarning("library: %s", qPrintable(stored.error().message));
                } else if (!stored->isEmpty()) {
                    emit newEpisodes(slug, *stored);
                }
                emit refreshFailed(slug, result.error());
                handleRefreshFailure(slug, result.error());
                return;
            }
            const bool last = page >= result->value.totalPages;
            if (!record) {
                // They wait for the detail that saves the anime.
                auto& held = held_[slug];
                held.episodes += result->value.items;
                held.complete = last;
                if (last) {
                    storeHeld(slug);
                } else {
                    fetchEpisodes(slug, page + 1, as_of);
                }
                return;
            }
            if (news && !(last && tells)) {
                // What is news waits for the last page: closed before it, the next refresh finds
                // all of it. So does the one that follows this one, if it is not to tell.
                const auto arrived = held_.take(slug).episodes + result->value.items;
                if (const auto stored =
                        repository_.syncEpisodes(slug, arrived, true, &held_[slug].episodes);
                    !stored) {
                    failed(stored.error());
                } else if (last) {
                    held_.remove(slug);
                    refresh_as_of_.remove(slug); // what it brought is not all written
                    finishRefresh(slug, false, {});
                } else {
                    if (!record->episodesSyncedAt.isValid()) {
                        emit refreshed(slug); // a page shows a first list as it arrives
                    }
                    fetchEpisodes(slug, page + 1, as_of);
                }
                return;
            }
            const auto stored = repository_.syncEpisodes(
                slug, held_.take(slug).episodes + result->value.items, news);
            if (!stored) {
                failed(stored.error());
                return;
            }
            if (!last) {
                emit refreshed(slug); // a page shows the first pages while the rest arrive
                fetchEpisodes(slug, page + 1, as_of);
                return;
            }
            finishRefresh(slug, news, *stored);
        },
        api::CachePolicy::NetworkOnly, as_of);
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
            settle(slug);
            flushSettledFranchiseNotifications();
            scheduleMediaRepairDrain();
        }
        return;
    }
    // Only a page's refresh waits for the anime to be saved, and it flags none as new.
    auto stored = repository_.syncEpisodes(slug, held_.take(slug).episodes, false);
    if (!stored) {
        refreshing_.remove(slug);
        full_episodes_refreshing_.remove(slug);
        settle(slug);
        emit refreshFailed(slug, {.message = stored.error().message});
        flushSettledFranchiseNotifications();
        scheduleMediaRepairDrain();
        return;
    }
    finishRefresh(slug, false, *stored);
}

void LibraryService::finishRefresh(const QString& slug, bool told, const QList<double>& added) {
    const int joins = refreshing_.take(slug);
    rate_limit_retries_.remove(slug);
    sweep_active_.remove(slug);
    gone_.remove(slug);
    if (full_episodes_refreshing_.remove(slug)) {
        full_episodes_synced_.insert(slug);
    }
    settle(slug);
    if (told && !added.isEmpty()) {
        emit newEpisodes(slug, added);
    }
    // After its episodes were told: closing before this line looks at it again.
    if (refresh_as_of_.contains(slug)) {
        reached(slug, refresh_as_of_.take(slug));
    }
    finishFranchiseExpansion(slug);
    finishMediaRepair(slug, true, std::nullopt, {});
    scheduleMediaRepairDrain();
    finishJoin(slug, joins);
}

// A refresh ended with nothing left to write. `joins`: how many times the work had joined when it
// began.
void LibraryService::finishJoin(const QString& slug, int joins) {
    auto& log = repository_.changeLog();
    const auto record = repository_.anime(slug);
    const auto joined = log.joined(slug);
    if (!record || !*record || !(*record)->inLibrary || !joined) {
        return;
    }
    if (log.joins(slug) != joins) {
        // It was on its way when the work joined, and may know less than what came out before that,
        // or than the last answer, which did not look at it.
        refresh(slug);
    } else if (*joined) {
        if (const auto ended = log.endJoin(slug); !ended) {
            qWarning("library: %s", qPrintable(ended.error().message));
        }
    }
}

void LibraryService::pauseRequests(std::chrono::seconds retry_after) {
    const QDeadlineTimer pause(std::max<std::chrono::milliseconds>(
        100ms, retry_after.count() > 0 ? retry_after : policy_.defaultRateLimitBackoff));
    rate_limit_pause_ = std::max(rate_limit_pause_, pause);
}

void LibraryService::handleRefreshFailure(const QString& slug, const api::ApiError& error) {
    constexpr int kMaxRateLimitRetries = 2;
    const auto as_of = refresh_as_of_.constFind(slug);
    const auto moment =
        as_of != refresh_as_of_.cend() ? std::optional(refresh_as_of_.take(slug)) : std::nullopt;
    if (error.kind == api::ApiError::Kind::NotFound && error.byApi) {
        gone_.insert(slug);
        if (moment) {
            reached(slug, *moment); // there is nothing to write
        }
    }
    bool requeued = false;
    if (error.kind == api::ApiError::Kind::RateLimited) {
        pauseRequests(error.retryAfter);
        const int delay = std::max(1, rateLimitRemainingMs());
        const int retries = rate_limit_retries_.value(slug, 0);
        if (franchise_bfs_active_.contains(slug)) {
            if (retries < kMaxRateLimitRetries) {
                franchise_bfs_active_.remove(slug);
                rate_limit_retries_.insert(slug, retries + 1);
                franchise_bfs_visited_.remove(slug);
                if (!franchise_bfs_queued_.contains(slug)) {
                    franchise_bfs_queue_.prepend(slug);
                    franchise_bfs_queued_.insert(slug);
                }
                franchise_bfs_timer_.start(delay);
                requeued = true;
            }
        } else if (sweep_active_.contains(slug)) {
            if (retries < kMaxRateLimitRetries) {
                auto item = sweep_active_.take(slug);
                rate_limit_retries_.insert(slug, retries + 1);
                // Clear `onlyIfUnrefreshed` because /anime/<slug> may have succeeded and stamped
                // `refreshed_at` before /episodes hit 429; mark retry so periodic sweeps preserve
                // it.
                item.onlyIfUnrefreshed = false;
                item.rateLimitRetry = true;
                sweep_queue_.removeIf(
                    [&slug](const SweepItem& queued) { return queued.slug == slug; });
                sweep_queue_.prepend(item);
                sweep_dispatch_timer_.start(delay);
                requeued = true;
            }
        }
        if (franchise_bfs_timer_.isActive() && franchise_bfs_timer_.remainingTime() < delay) {
            franchise_bfs_timer_.start(delay);
        }
        if (sweep_dispatch_timer_.isActive() && sweep_dispatch_timer_.remainingTime() < delay) {
            sweep_dispatch_timer_.start(delay);
        }
    }
    if (!requeued) {
        rate_limit_retries_.remove(slug);
        sweep_active_.remove(slug);
        if (changeOf(slug)) {
            retryChanges();
        }
        finishFranchiseExpansion(slug);
    }
    finishMediaRepair(slug, false, error.kind, error.retryAfter);
    scheduleMediaRepairDrain();
}

int LibraryService::rateLimitRemainingMs() const {
    return static_cast<int>(std::min<qint64>(rate_limit_pause_.remainingTime(), 3'600'000));
}

void LibraryService::enqueueFranchiseExpansion(const QString& root_slug,
                                               const QStringList& discovered, bool group_created,
                                               bool prepend_priority) {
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
    enqueueFranchiseSlugs(candidates, prepend_priority);
}

void LibraryService::enqueueFranchiseSlugs(const QStringList& slugs, bool prepend_priority) {
    const qsizetype cap = std::max<qsizetype>(1, policy_.maxFranchiseExpansionSlugs);
    QStringList to_add;
    for (const auto& candidate : slugs) {
        if (franchise_bfs_visited_.size() + franchise_bfs_queue_.size() + to_add.size() >= cap) {
            break;
        }
        if (franchise_bfs_visited_.contains(candidate) ||
            franchise_bfs_queued_.contains(candidate) || refreshing_.contains(candidate) ||
            to_add.contains(candidate)) {
            continue;
        }
        to_add.append(candidate);
    }
    if (prepend_priority) {
        // Keep same-franchise hops together at the front so each franchise completes and notifies
        // cleanly before BFS moves to the next franchise.
        for (qsizetype i = to_add.size() - 1; i >= 0; --i) {
            franchise_bfs_queue_.prepend(to_add.at(i));
            franchise_bfs_queued_.insert(to_add.at(i));
        }
    } else {
        for (const auto& candidate : to_add) {
            franchise_bfs_queue_.append(candidate);
            franchise_bfs_queued_.insert(candidate);
        }
    }
    if (!franchise_bfs_queue_.isEmpty() && !franchise_bfs_timer_.isActive()) {
        const int spacing =
            static_cast<int>(std::max<qint64>(0, policy_.franchiseExpansionSpacing.count()));
        const int delay = std::max(spacing, rateLimitRemainingMs());
        franchise_bfs_timer_.start(delay);
    } else if (franchise_bfs_queue_.isEmpty() && franchise_bfs_active_.isEmpty() &&
               !franchise_bfs_timer_.isActive()) {
        franchise_bfs_visited_.clear();
    }
}

void LibraryService::drainFranchiseExpansion() {
    if (const int pause = rateLimitRemainingMs(); pause > 0) {
        franchise_bfs_timer_.start(pause);
        return;
    }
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
        startRefresh(slug, false);
        break;
    }
    if (!franchise_bfs_queue_.isEmpty()) {
        const int spacing =
            static_cast<int>(std::max<qint64>(0, policy_.franchiseExpansionSpacing.count()));
        franchise_bfs_timer_.start(std::max(spacing, rateLimitRemainingMs()));
    } else if (franchise_bfs_active_.isEmpty()) {
        franchise_bfs_visited_.clear();
        if (sweep_yielded_to_bfs_ && !sweep_queue_.isEmpty()) {
            sweep_yielded_to_bfs_ = false;
            sweep_dispatch_timer_.start(std::max(0, rateLimitRemainingMs()));
        }
        flushSettledFranchiseNotifications();
    }
}

void LibraryService::finishFranchiseExpansion(const QString& slug) {
    const bool was_bfs = franchise_bfs_active_.remove(slug);
    if (franchise_bfs_queue_.isEmpty() && franchise_bfs_active_.isEmpty() &&
        !franchise_bfs_timer_.isActive()) {
        franchise_bfs_visited_.clear();
        // Wake sweep queue immediately ONLY when sweep had explicitly yielded to an active BFS.
        if (was_bfs && sweep_yielded_to_bfs_ && !sweep_queue_.isEmpty()) {
            sweep_yielded_to_bfs_ = false;
            sweep_dispatch_timer_.start(std::max(0, rateLimitRemainingMs()));
        }
    }
    flushSettledFranchiseNotifications();
}

void LibraryService::recordFranchiseNotifications(const QStringList& slugs) {
    for (const auto& slug : slugs) {
        const auto record = repository_.anime(slug);
        if (!record || !*record || !(*record)->notify || (*record)->watchLater) {
            continue;
        }
        qint64 fid = 0;
        if (const auto franchise = repository_.franchiseForSlug(slug); franchise && *franchise) {
            fid = (*franchise)->id;
        }
        auto& list = pending_franchise_notify_[fid];
        if (!list.contains(slug)) {
            list.append(slug);
        }
    }
}

void LibraryService::flushSettledFranchiseNotifications() {
    if (pending_franchise_notify_.isEmpty()) {
        return;
    }
    auto ids = pending_franchise_notify_.keys();
    std::ranges::sort(ids);
    for (const qint64 fid : ids) {
        bool busy = false;
        if (fid > 0) {
            if (const auto members = repository_.franchiseMembers(fid); members) {
                for (const auto& member : *members) {
                    if (franchise_bfs_queued_.contains(member) ||
                        franchise_bfs_active_.contains(member) || refreshing_.contains(member)) {
                        busy = true;
                        break;
                    }
                    const bool unvisited_pending =
                        std::ranges::any_of(sweep_queue_, [&member](const SweepItem& item) {
                            return item.tier == SweepTier::Unvisited && item.slug == member;
                        });
                    if (unvisited_pending) {
                        busy = true;
                        break;
                    }
                }
            }
        } else {
            for (const auto& slug : pending_franchise_notify_.value(fid)) {
                if (franchise_bfs_queued_.contains(slug) || franchise_bfs_active_.contains(slug) ||
                    refreshing_.contains(slug)) {
                    busy = true;
                    break;
                }
            }
        }
        if (busy) {
            continue;
        }
        auto slugs = pending_franchise_notify_.take(fid);
        slugs.removeIf([this](const QString& slug) {
            const auto rec = repository_.anime(slug);
            return !rec || !*rec || !(*rec)->inLibrary;
        });
        if (!slugs.isEmpty()) {
            emit newFranchiseMembers(slugs);
        }
    }
}

void LibraryService::startWatching(std::chrono::milliseconds initial_delay) {
    last_home_tick_ = policy_.now();
    recent_timer_.start();
    sweep_timer_.setInterval(
        static_cast<int>(std::max<qint64>(1000, policy_.sweepInterval.count())));
    if (initial_delay.count() <= 0) {
        checkNow();
    } else {
        QTimer::singleShot(initial_delay, this, &LibraryService::checkNow);
    }
    const int startup_delay =
        static_cast<int>(std::max<qint64>(0, policy_.startupSweepDelay.count()));
    startup_sweep_timer_.start(startup_delay);
}

// The timer stands still while the computer sleeps and its clock does not.
void LibraryService::watchHome() {
    const auto now = policy_.now();
    const auto since_last = std::chrono::milliseconds(last_home_tick_.msecsTo(now));
    last_home_tick_ = now;
    checkNow();
    if (since_last > policy_.sleepGap && !startup_sweep_timer_.isActive()) {
        askChanges();
    }
}

void LibraryService::checkNow() {
    if (checking_recent_ || rateLimitRemainingMs() > 0) {
        return;
    }
    checking_recent_ = true;
    // The home's recent episodes cover the whole catalog in one request.
    api_.home(
        this,
        [this](const api::Result<api::Home>& home) {
            checking_recent_ = false;
            if (!home) {
                home_offline_ = home.error().offline();
                if (home.error().kind == api::ApiError::Kind::RateLimited) {
                    pauseRequests(home.error().retryAfter);
                }
                return;
            }
            if (std::exchange(home_offline_, false) && changes_timer_.isActive()) {
                changes_answered_ = false; // its answer goes on with what the cut left halfway
                askChanges();              // the connection is back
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
                    refresh(slug);
                }
            }
        },
        api::CachePolicy::NetworkOnly);
}

const api::AnimeChange* LibraryService::changeOf(const QString& slug) const {
    const auto found = std::ranges::find(changed_, slug, &api::AnimeChange::slug);
    return found != changed_.end() ? &*found : nullptr;
}

// Of a library work, what an answer has to hold not to undo what is stored; none for any other.
std::optional<api::Instant> LibraryService::asOf(const QString& slug) const {
    if (const auto* change = changeOf(slug)) {
        return change->changedAt;
    }
    const auto record = repository_.anime(slug);
    if (!record || !*record || !(*record)->inLibrary) {
        return std::nullopt;
    }
    const auto& log = repository_.changeLog();
    const auto moment = log.asOf(slug);
    // The last answer did not look at one that joined, and `until` may not be there yet.
    if (answered_ && (!moment || moment->ms < answered_->ms)) {
        if (const auto joined = log.joined(slug); !joined || *joined) {
            return answered_;
        }
    }
    return moment;
}

// By this computer's clock. A time still to come is of a clock that was set back since: it says
// nothing, as none does.
bool LibraryService::isOlder(const QDateTime& then, std::chrono::seconds age) const {
    if (!then.isValid()) {
        return true;
    }
    const auto elapsed = then.secsTo(policy_.now());
    return elapsed < 0 || elapsed >= age.count();
}

void LibraryService::askChanges() {
    if (asking_changes_) {
        return;
    }
    if (const int pause = rateLimitRemainingMs(); pause > 0) {
        changes_timer_.start(pause + QRandomGenerator::global()->bounded(pause / 4 + 1));
        return;
    }
    asking_changes_ = true;
    changes_timer_.stop();
    const auto& kept = repository_.changeLog().until();
    api_.changes(
        kept ? kept->text : QString(kSinceEver), this,
        [this, from_kept = kept.has_value()](const api::Result<api::AnimeChanges>& answer) {
            asking_changes_ = false;
            if (answer) {
                learnChanges(answer->value, from_kept);
            } else {
                changesFailed(answer.error(), from_kept);
            }
        });
}

void LibraryService::learnChanges(const api::AnimeChanges& answer, bool from_kept) {
    auto& log = repository_.changeLog();
    const auto failed = [this](const storage::StorageError& error) {
        qWarning("library: %s", qPrintable(error.message));
        ++changes_failures_;
        distrustChanges(changesRetryDelay());
    };
    if (answer.complete) {
        const auto works = repository_.librarySlugs();
        if (!works) {
            failed(works.error());
            return;
        }
        last_pass_at_ = {};
        changed_.clear();
        for (const auto& change : answer.items) {
            if (!works->contains(change.slug) || log.holds(change.slug, change.changedAt)) {
                continue;
            }
            const auto same = std::ranges::find(changed_, change.slug, &api::AnimeChange::slug);
            if (same == changed_.end()) {
                changed_.append(change);
            } else if (same->changedAt.ms < change.changedAt.ms) {
                same->changedAt = change.changedAt;
            }
        }
        answered_ = answer.until;
    } else {
        // One pass answers for what it could not tell. If it still cannot, since a moment of its
        // own, passes would follow one another: a day goes by before the next.
        if (from_kept && last_pass_at_.isValid() &&
            !isOlder(last_pass_at_, policy_.finishedRefreshAge)) {
            distrustChanges(policy_.changesInterval);
            return;
        }
        if (const auto started = log.startPass(answer.until, policy_.now()); !started) {
            failed(started.error());
            return;
        }
        last_pass_at_ = from_kept ? policy_.now() : QDateTime();
        changed_.clear();
        answered_.reset();
        changes_failures_ = 0;
    }
    const bool resumed = !std::exchange(changes_answered_, true);
    left_changes_ = false;
    last_active_sweep_at_ = policy_.now(); // whatever changed in any of them is known
    settleChanges();
    // A little before its time, by chance: those that started together do not go on together.
    const auto interval = static_cast<int>(std::max<qint64>(1, policy_.changesInterval.count()));
    changes_timer_.start(interval - QRandomGenerator::global()->bounded(interval / 15 + 1));
    if (resumed || !answer.complete) {
        runSweep(false, true);
    } else {
        queueChanged();
    }
}

void LibraryService::changesFailed(const api::ApiError& error, bool from_kept) {
    if (from_kept && error.httpStatus == 400) {
        // The server's clock is behind what it once said, or it no longer reads it.
        if (const auto forgotten = repository_.changeLog().forget(); forgotten) {
            changed_.clear();
            answered_.reset();
            askChanges();
            return;
        }
    }
    if (error.kind == api::ApiError::Kind::RateLimited) {
        pauseRequests(error.retryAfter);
    }
    ++changes_failures_;
    const auto next =
        error.kind == api::ApiError::Kind::NotFound ? policy_.changesInterval : changesRetryDelay();
    distrustChanges(std::max(next, std::chrono::milliseconds(rateLimitRemainingMs())));
}

void LibraryService::distrustChanges(std::chrono::milliseconds next_question) {
    changes_answered_ = false;
    changes_timer_.start(next_question);
    if (!last_active_sweep_at_.isValid()) {
        runSweep(true, true); // the first since AnimeHub started
    }
}

std::chrono::milliseconds LibraryService::changesRetryDelay() const {
    const int doublings = std::clamp(changes_failures_ - 1, 0, 16);
    return std::min(policy_.changesInterval, policy_.changesRetry * (1 << doublings));
}

// A work of the last answer is left: the question is asked again, from where it was, before its
// time.
void LibraryService::retryChanges() {
    if (!std::exchange(left_changes_, true)) {
        ++changes_failures_;
    }
    const auto delay = changesRetryDelay();
    if (changes_timer_.isActive() && changes_timer_.remainingTimeAsDuration() > delay) {
        changes_timer_.start(delay);
    }
}

void LibraryService::queueChanged() {
    sweep_queue_.removeIf([](const SweepItem& item) {
        return item.tier == SweepTier::Changed && !item.rateLimitRetry;
    });
    qsizetype at = 0;
    QSet<QString> retried;
    while (at < sweep_queue_.size() && sweep_queue_.at(at).rateLimitRetry) {
        retried.insert(sweep_queue_.at(at++).slug);
    }
    for (const auto& change : std::as_const(changed_)) {
        if (!retried.contains(change.slug)) {
            sweep_queue_.insert(at++, SweepItem{.slug = change.slug, .tier = SweepTier::Changed});
        }
    }
    if (!changed_.isEmpty()) {
        hastenSweep(policy_.sweepSpacing);
    }
}

void LibraryService::settleChanges() {
    auto& log = repository_.changeLog();
    if (answered_ && changed_.isEmpty()) {
        if (const auto kept = log.advance(*answered_, policy_.now()); !kept) {
            qWarning("library: %s", qPrintable(kept.error().message));
            return;
        }
        answered_.reset();
        changes_failures_ = 0;
    }
    if (!log.pass()) {
        return;
    }
    const auto works = repository_.librarySlugs();
    if (works && std::ranges::all_of(*works, [&log](const QString& slug) {
            return log.holds(slug, *log.pass());
        })) {
        if (const auto ended = log.endPass(); !ended) {
            qWarning("library: %s", qPrintable(ended.error().message));
        }
    }
}

void LibraryService::reached(const QString& slug, const api::Instant& moment) {
    auto& log = repository_.changeLog();
    const bool in_pass = log.pass() && !log.holds(slug, *log.pass());
    if (!in_pass && !changeOf(slug)) {
        return;
    }
    if (const auto held = log.hold(slug, moment); !held) {
        qWarning("library: %s", qPrintable(held.error().message));
        retryChanges();
        return;
    }
    changed_.removeIf([&](const api::AnimeChange& change) {
        return change.slug == slug && change.changedAt.ms <= moment.ms;
    });
    settleChanges();
}

void LibraryService::sweep() {
    runSweep(true, false);
}

void LibraryService::onPeriodicSweep() {
    const auto tolerance = policy_.activeRefreshAge >= std::chrono::minutes(2)
                               ? std::chrono::seconds(60)
                               : std::chrono::seconds(0);
    runSweep(!changes_answered_ &&
                 isOlder(last_active_sweep_at_, policy_.activeRefreshAge - tolerance),
             true);
}

void LibraryService::runSweep(bool include_active, bool preserve_rescan) {
    QList<SweepItem> kept_retries;
    QList<SweepItem> kept_rescan;
    if (preserve_rescan) {
        for (const auto& item : std::as_const(sweep_queue_)) {
            if (item.rateLimitRetry) {
                kept_retries.append(item);
            } else if (item.tier == SweepTier::Rescan) {
                kept_rescan.append(item);
            }
        }
    }
    // Cancel any pending dispatches from an earlier sweep before scheduling a fresh pass.
    sweep_dispatch_timer_.stop();
    sweep_queue_.clear();
    sweep_yielded_to_bfs_ = false;

    // One-time repair for pre-BFS auto-added stubs that had `refreshed_at` stamped without
    // fetching their own detail/episodes, so partial franchises heal on the first sweep.
    if (const auto reset = repository_.resetLegacyRelationStubsOnce(); !reset) {
        qWarning("library: %s", qPrintable(reset.error().message));
    }

    // Group linked followed works (including standalone followed anime with unexcluded
    // non-library installments) and launch fast BFS for every newly admitted member at once.
    if (const auto grouped = repository_.groupLinkedWorks(); !grouped) {
        qWarning("library: %s", qPrintable(grouped.error().message));
    } else if (grouped->created > 0 || !grouped->admitted.isEmpty()) {
        for (const auto& slug : grouped->admitted) {
            emit animeChanged(slug);
        }
        recordFranchiseNotifications(grouped->admitted);
        emit listChanged();
        QStringList to_expand = grouped->admitted;
        for (const auto& slug : grouped->createdMembers) {
            if (to_expand.contains(slug)) {
                continue;
            }
            if (const auto rec = repository_.anime(slug);
                rec && *rec && isUnrefreshed((*rec)->refreshedAt)) {
                to_expand.append(slug);
            }
        }
        enqueueFranchiseSlugs(to_expand, false);
    }

    const auto entries = repository_.entries(true);
    if (!entries) {
        flushSettledFranchiseNotifications();
        return;
    }
    auto& log = repository_.changeLog();
    // Those a pass still has to reach. The rest, by their age: while the API says what changed, a
    // net under its answers; otherwise, since they were looked at or it last said.
    const auto in_pass = [&log](const LibraryEntry& entry) {
        return log.pass() && !log.holds(entry.slug, *log.pass());
    };
    // Those that joined and whose refresh was cut: what they miss, no answer says.
    const auto joined = log.joined();
    if (!joined) {
        qWarning("library: %s", qPrintable(joined.error().message));
    }
    const auto is_cut = [&](const LibraryEntry& entry) {
        return joined && joined->contains(entry.slug) && !gone_.contains(entry.slug);
    };
    const auto by_age = [&](const LibraryEntry& entry) {
        // Its page and its episodes are written apart: it is as old as the older of them.
        const auto is_older = [&](std::chrono::seconds age) {
            return isOlder(entry.refreshedAt, age) ||
                   (entry.episodesSyncedAt.isValid() && isOlder(entry.episodesSyncedAt, age));
        };
        return changes_answered_ ? is_older(policy_.netRefreshAge)
                                 : is_older(policy_.finishedRefreshAge) &&
                                       isOlder(log.askedAt(), policy_.finishedRefreshAge);
    };
    QList<const LibraryEntry*> unvisited;
    QList<const LibraryEntry*> active_items;
    QList<const LibraryEntry*> stale;
    for (const auto& entry : *entries) {
        if (franchise_bfs_queued_.contains(entry.slug) ||
            franchise_bfs_active_.contains(entry.slug) || sweep_active_.contains(entry.slug)) {
            continue;
        }
        if (changes_answered_ && gone_.contains(entry.slug) && !in_pass(entry)) {
            continue;
        }
        if (isUnrefreshed(entry.refreshedAt) || is_cut(entry)) {
            unvisited.append(&entry);
            continue;
        }
        const bool active = entry.status == api::AnimeStatus::Airing ||
                            entry.status == api::AnimeStatus::Upcoming ||
                            entry.status == api::AnimeStatus::Paused;
        if (active && entry.followed()) {
            if (include_active || in_pass(entry)) {
                active_items.append(&entry);
            } else if (changes_answered_ && by_age(entry)) {
                stale.append(&entry);
            }
            continue;
        }
        if (in_pass(entry) || by_age(entry)) {
            stale.append(&entry);
        }
    }
    if (include_active) {
        last_active_sweep_at_ = policy_.now();
    }

    QSet<QString> queued_slugs;
    // 0) Preserved in-flight 429 retry items stay ahead so a periodic tick never drops them.
    for (const auto& item : kept_retries) {
        if (queued_slugs.contains(item.slug)) {
            continue;
        }
        sweep_queue_.append(item);
        queued_slugs.insert(item.slug);
    }

    // 1) What the API said that changed.
    for (const auto& change : std::as_const(changed_)) {
        if (queued_slugs.contains(change.slug)) {
            continue;
        }
        sweep_queue_.append(SweepItem{.slug = change.slug, .tier = SweepTier::Changed});
        queued_slugs.insert(change.slug);
    }

    // 2) Unvisited nodes (refreshed_at IS NULL or <= 0, or cut) visit ASAP ahead of everything
    // else.
    std::ranges::sort(unvisited, [](const LibraryEntry* a, const LibraryEntry* b) {
        if (a->archived != b->archived) {
            return !a->archived;
        }
        return a->slug < b->slug;
    });
    const auto unvisited_cap = std::min<qsizetype>(
        unvisited.size(), std::max<qsizetype>(1, policy_.maxFranchiseExpansionSlugs));
    for (qsizetype index = 0; index < unvisited_cap; ++index) {
        const auto& slug = unvisited.at(index)->slug;
        if (queued_slugs.contains(slug)) {
            continue;
        }
        sweep_queue_.append(
            SweepItem{.slug = slug, .tier = SweepTier::Unvisited, .onlyIfUnrefreshed = true});
        queued_slugs.insert(slug);
    }

    // 3) Active airing/upcoming/paused followed anime.
    for (const auto* entry : active_items) {
        if (queued_slugs.contains(entry->slug)) {
            continue;
        }
        sweep_queue_.append(
            SweepItem{.slug = entry->slug, .tier = SweepTier::Active, .pass = in_pass(*entry)});
        queued_slugs.insert(entry->slug);
    }

    // 4) Preserved user-triggered relation rescan items (e.g. after enabling spin-offs).
    for (const auto& item : kept_rescan) {
        if (queued_slugs.contains(item.slug)) {
            continue;
        }
        sweep_queue_.append(item);
        queued_slugs.insert(item.slug);
    }

    // 5) The rest that is due, rotated oldest `refreshed_at ASC` first across restarts and dripped
    // smoothly at finishedSweepSpacing.
    std::ranges::sort(stale, [](const LibraryEntry* a, const LibraryEntry* b) {
        if (a->archived != b->archived) {
            return !a->archived;
        }
        if (a->refreshedAt != b->refreshedAt) {
            return a->refreshedAt < b->refreshedAt;
        }
        return a->slug < b->slug;
    });
    const auto count = policy_.finishedSweepBatch > 0
                           ? std::min<qsizetype>(stale.size(), policy_.finishedSweepBatch)
                           : stale.size();
    for (qsizetype index = 0; index < count; ++index) {
        const auto& slug = stale.at(index)->slug;
        if (queued_slugs.contains(slug)) {
            continue;
        }
        sweep_queue_.append(SweepItem{
            .slug = slug, .tier = SweepTier::Finished, .pass = in_pass(*stale.at(index))});
        queued_slugs.insert(slug);
    }
    flushSettledFranchiseNotifications();
    if (!sweep_queue_.isEmpty()) {
        sweep_dispatch_timer_.start(std::max(0, rateLimitRemainingMs()));
    }
}

void LibraryService::drainSweepQueue() {
    if (const int pause = rateLimitRemainingMs(); pause > 0) {
        sweep_dispatch_timer_.start(pause);
        return;
    }
    if (!sweep_queue_.isEmpty() &&
        (!franchise_bfs_queue_.isEmpty() || !franchise_bfs_active_.isEmpty())) {
        // Yield background sweep tiers while fast BFS expansion runs so combined throughput stays
        // strictly under the API rate limit (~80 req/min max vs 120 req/min cap).
        sweep_yielded_to_bfs_ = true;
        const int wait =
            static_cast<int>(std::max<qint64>(50, policy_.franchiseExpansionSpacing.count()));
        sweep_dispatch_timer_.start(std::max(wait, rateLimitRemainingMs()));
        return;
    }
    sweep_yielded_to_bfs_ = false;
    bool skipped = false;
    // A refresh already on its way may not hold what these need: they wait for it to end, and
    // nothing slower goes first.
    QList<SweepItem> waiting;
    const auto& log = repository_.changeLog();
    while (!sweep_queue_.isEmpty()) {
        if (!waiting.isEmpty() && sweep_queue_.first().tier != waiting.first().tier) {
            break;
        }
        const SweepItem item = sweep_queue_.takeFirst();
        // Another refresh of it got there first.
        if ((item.tier == SweepTier::Changed && !changeOf(item.slug)) ||
            (item.pass && (!log.pass() || log.holds(item.slug, *log.pass())))) {
            continue;
        }
        if (refreshing_.contains(item.slug)) {
            if (item.tier == SweepTier::Changed || item.pass) {
                waiting.append(item);
            } else {
                skipped = true;
            }
            continue;
        }
        const auto current = repository_.anime(item.slug);
        if (!current || !*current || !(*current)->inLibrary) {
            skipped = true;
            continue;
        }
        if (item.onlyIfUnrefreshed && !isUnrefreshed((*current)->refreshedAt)) {
            if (const auto joined = log.joined(item.slug); joined && !*joined) {
                skipped = true;
                continue;
            }
        }
        sweep_active_.insert(item.slug, item);
        refresh(item.slug);
        break;
    }
    sweep_queue_ = waiting + sweep_queue_;
    if (skipped) {
        flushSettledFranchiseNotifications();
    }
    scheduleNextSweepTick();
}

void LibraryService::scheduleNextSweepTick() {
    if (sweep_queue_.isEmpty()) {
        return;
    }
    const auto tier = sweep_queue_.first().tier;
    qint64 spacing_ms = 0;
    switch (tier) {
    case SweepTier::Changed:
    case SweepTier::Active:
        spacing_ms = policy_.sweepSpacing.count();
        break;
    case SweepTier::Unvisited:
        spacing_ms =
            std::min(policy_.franchiseExpansionSpacing.count(), policy_.sweepSpacing.count());
        break;
    case SweepTier::Rescan:
        spacing_ms = policy_.rescanSpacing.count();
        break;
    case SweepTier::Finished:
        spacing_ms = policy_.finishedSweepSpacing.count();
        break;
    }
    const int delay =
        std::max(static_cast<int>(std::max<qint64>(0, spacing_ms)), rateLimitRemainingMs());
    sweep_dispatch_timer_.start(delay);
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
        startRefresh(item.slug, item.fullEpisodes);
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
}

void LibraryService::arrived(const QString& slug, const QString& file) {
    forgetAbsence(file);
    announce(slug);
}

std::optional<QByteArray> LibraryService::storedDigest(const QString& slug) const {
    const auto stamp = repository_.contentStamp(slug);
    if (!stamp) {
        return std::nullopt;
    }
    return stamp->digest;
}

bool LibraryService::announceIfChanged(const QString& slug,
                                       const std::optional<QByteArray>& before) {
    const auto now = repository_.contentStamp(slug);
    if (!now) {
        qWarning("library: %s", qPrintable(now.error().message));
        emit animeChanged(slug); // cannot tell: say it changed
        return true;
    }
    if (now->inLibrary && (!before || *before != now->digest)) {
        emit animeChanged(slug);
        return true;
    }
    return false;
}

void LibraryService::settle(const QString& slug) {
    const auto started = refresh_digests_.constFind(slug);
    const auto before = started != refresh_digests_.cend() ? *started : std::nullopt;
    refresh_digests_.remove(slug);
    // Once: a page showing it reads it on either signal.
    if (!announceIfChanged(slug, before)) {
        emit refreshed(slug);
    }
}

void LibraryService::verifyFiles() {
    const auto files = repository_.episodeFiles();
    if (!files) {
        return;
    }
    FileStates found;
    for (const auto& [slug, number, path] : *files) {
        if (!found.contains(path)) {
            found.insert(path, stateOf(path));
        }
    }
    noteAbsences(*files, found);
}

void LibraryService::verifyFilesAsync() {
    if (verifying_files_) {
        verify_again_ = true;
        return;
    }
    const auto files = repository_.episodeFiles();
    if (!files || files->isEmpty()) {
        return;
    }
    QStringList paths;
    for (const auto& file : *files) {
        paths.append(std::get<2>(file));
    }
    paths.removeDuplicates();
    const auto note = [self = QPointer(this), files = *files](const FileStates& found) {
        if (!self) {
            return;
        }
        self->verifying_files_ = false;
        self->noteAbsences(files, found);
        if (std::exchange(self->verify_again_, false)) {
            self->verifyFilesAsync();
        }
    };
    verifying_files_ = true;
    if (whereabouts_.find) {
        verifying_files_ = whereabouts_.find(paths, note);
        return;
    }
    util::inPool(
        this,
        [paths] {
            FileStates found;
            for (const auto& path : paths) {
                if (!QFileInfo::exists(path)) {
                    found.insert(path, FileState::Deleted);
                }
            }
            return found;
        },
        note);
}

void LibraryService::noteAbsences(const QList<EpisodeFile>& files, const FileStates& found) {
    QSet<QString> touched;
    FileStates absent;
    for (const auto& [slug, number, path] : files) {
        const auto state = found.value(path, FileState::Here);
        if (state == FileState::Deleted) {
            // Unless it was downloaded again meanwhile.
            if (!QFileInfo::exists(path) && repository_.removeEpisodeFile(slug, number, path)) {
                touched.insert(slug);
            }
        } else if (state != FileState::Here) {
            absent.insert(path, state);
        }
    }
    const bool other = setAbsent(absent);
    for (const auto& slug : std::as_const(touched)) {
        emit animeChanged(slug);
    }
    if (!touched.isEmpty()) {
        emit listChanged();
    }
    if (other) {
        emit absencesChanged();
    }
}

bool LibraryService::setAbsent(const FileStates& absent) {
    if (absent == absent_) {
        return false;
    }
    absent_ = absent;
    if (const auto told = repository_.setAbsent(absent_); !told) {
        qWarning("library: %s", qPrintable(told.error().message));
    }
    return true;
}

std::optional<FileState> LibraryService::awayOf(const QStringList& files) const {
    for (const auto& file : files) {
        if (const auto state = stateOf(file); isAway(state)) {
            return state;
        }
    }
    return std::nullopt;
}

FileState LibraryService::missed(const QString& path) {
    const auto state = stateOf(path);
    if (state == FileState::Deleted) {
        const auto episodes =
            repository_.episodeFileMappings(path).value_or(QList<std::tuple<QString, double>>());
        QSet<QString> works;
        for (const auto& [slug, number] : episodes) {
            if (repository_.removeEpisodeFile(slug, number, path)) {
                works.insert(slug);
            }
        }
        for (const auto& slug : std::as_const(works)) {
            emit animeChanged(slug);
        }
        forgetAbsence(path);
    } else if (state != absence(path)) {
        // Whatever took it may have taken more.
        verifyFilesAsync();
    }
    if (state == FileState::Replaced) {
        emit replaced(path);
    }
    return state;
}

void LibraryService::forgetAbsence(const QString& path) {
    auto absent = absent_;
    absent.remove(path);
    if (setAbsent(absent)) {
        emit absencesChanged();
    }
}

} // namespace animehub::library
