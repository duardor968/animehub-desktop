#ifndef ANIMEHUB_CORE_LIBRARY_REPOSITORY_H
#define ANIMEHUB_CORE_LIBRARY_REPOSITORY_H

#include "library_types.h"
#include "storage/database.h"

#include <QList>
#include <QSet>

namespace animehub::library {

using storage::Stored;

enum class Flag { Favorite, Notify, AutoDownload };

// SQLite access for anime snapshots, the user's flags and per-episode state.
class LibraryRepository {
public:
    explicit LibraryRepository(storage::Database& database);

    // Upserts metadata; never touches the user's flags or progress. Empty fields of a lighter
    // snapshot (a catalog summary) keep what a fuller one (the detail) already stored. When
    // `mark_refreshed` is false (e.g. a relation summary stub whose detail has not been fetched),
    // new rows leave `refreshed_at` unset and existing rows preserve their timestamp.
    Stored<void> saveSnapshot(const AnimeRecord& snapshot, bool mark_refreshed = true);
    Stored<void> setInLibrary(const QString& slug, bool in_library);
    Stored<void> setFlag(const QString& slug, Flag flag, bool value);

    [[nodiscard]] Stored<std::optional<AnimeRecord>> anime(const QString& slug) const;
    [[nodiscard]] Stored<QList<LibraryEntry>> entries(bool include_archived = false) const;
    [[nodiscard]] Stored<QList<LibraryEntry>> followedEntries() const;
    [[nodiscard]] Stored<QSet<QString>> followedSlugs() const;
    [[nodiscard]] Stored<QList<MediaOwner>> mediaOwners(const QUrl& url) const;
    [[nodiscard]] Stored<bool> hasEpisode(const QString& slug, double number) const;
    // Archive is a view of the personal library, independent from follow and watch state.
    Stored<void> setArchived(const QString& slug, bool archived);
    // Clears personal library data and file mappings, as if it had never been added; never
    // modifies physical media.
    Stored<void> removePersonalRecord(const QString& slug);
    Stored<qint64> createFranchise(const QString& title);
    Stored<qint64> createFranchise(const QString& title, const QString& initial_slug);
    [[nodiscard]] Stored<QList<FranchiseRecord>> franchises() const;
    Stored<void> setFranchiseMember(qint64 id, const QString& slug, bool included);
    // From the detail of an anime the user follows (nothing otherwise): updates its installment
    // edges (prequel, sequel, side, main and full story), then adds the related works that belong
    // to exactly one personal group. Returns newly added slugs; never changes existing manual
    // membership or download settings.
    Stored<QStringList> discoverFranchiseRelations(const api::AnimeDetail& detail);
    // Followed works linked as installments, none of them in a franchise nor near one, form a new
    // franchise named after the earliest. A work taken out of a franchise by hand never joins one
    // this way. Returns how many franchises were created.
    Stored<int> groupLinkedWorks();
    // Included in-library members of the franchise containing `slug` (empty if ungrouped).
    [[nodiscard]] Stored<QStringList> franchiseMembers(const QString& slug) const;
    // Included in-library members of `slug`'s franchise whose full detail has never been fetched
    // (`refreshed_at` is NULL or <= 0).
    [[nodiscard]] Stored<QStringList> unrefreshedFranchiseMembers(const QString& slug) const;
    [[nodiscard]] Stored<std::optional<LibraryEntry>> entry(const QString& slug) const;

    // Stores the episode list; returns the numbers that were not known before. With `flag_new`
    // those are marked new (the watcher found them, the user has not seen them yet).
    Stored<QList<double>> syncEpisodes(const QString& slug, const QList<api::Episode>& episodes,
                                       bool flag_new);
    [[nodiscard]] Stored<QList<EpisodeRecord>> episodes(const QString& slug) const;
    [[nodiscard]] Stored<std::optional<EpisodeRecord>> episode(const QString& slug,
                                                               double number) const;

    Stored<void> setWatchState(const QString& slug, double number, WatchState state,
                               qint64 position_ms = 0, qint64 duration_ms = 0);
    // Watched up to `number` included; later episodes stay as they are.
    Stored<void> setWatchedThrough(const QString& slug, double number);
    Stored<void> setAllUnwatched(const QString& slug);
    Stored<void> setEpisodeFile(const QString& slug, double number, const QString& path,
                                qint64 size);
    Stored<void> clearEpisodeFile(const QString& slug, double number);
    [[nodiscard]] Stored<QList<EpisodeLocation>> episodeLocations(const QString& slug,
                                                                  double number) const;
    Stored<void> removeEpisodeFile(const QString& slug, double number, const QString& path);
    [[nodiscard]] Stored<QList<std::tuple<QString, double>>>
    episodeFileMappings(const QString& path) const;
    // Explicit episode mapping only. Importing an unwatched duplicate cannot erase watch state.
    Stored<void> importEpisodeFile(const QString& slug, double number, const QString& path,
                                   qint64 size, bool watched);
    Stored<void> clearNew(const QString& slug);

    // Every stored file path, to check which still exist on disk.
    [[nodiscard]] Stored<QList<std::tuple<QString, double, QString>>> episodeFiles() const;

    // The folder under `directory` for the work's new episodes (see `library::workFolder`).
    [[nodiscard]] Stored<QString> workFolder(const QString& directory, const QString& slug,
                                             const QString& title) const;
    // Stored file paths inside folder `from` move to `to`; returns how many. Guarded by a SQLite
    // savepoint so it is atomic both standalone and inside a caller's transaction.
    Stored<int> relocateFiles(const QString& from, const QString& to);
    // One-time maintenance (tracked in `maintenance`): clears `refreshed_at` on legacy pre-BFS
    // auto-added franchise stubs (`manual = 0`, `episodes_synced_at IS NULL`) so startup sweep
    // finishes expanding partial franchises without bumping the SQLite schema version.
    Stored<int> resetLegacyRelationStubsOnce();

private:
    Stored<void> writeFranchiseMember(qint64 id, const QString& slug, bool included);
    Stored<void> ensureEpisode(const QString& slug, double number);
    Stored<void> touch(const QString& slug);
    Stored<LibraryEntry> withProgress(LibraryEntry entry) const;
    Stored<QList<LibraryEntry>> queryEntries(const QString& predicate) const;
    Stored<void> storeEpisodeFile(const QString& slug, double number, const QString& path,
                                  qint64 size);
    Stored<void> updateLegacyFile(const QString& slug, double number);
    Stored<void> pruneUnreferencedFile(const QString& path);
    Stored<void> selectBestFile(const QString& slug, EpisodeRecord& episode) const;

    storage::Database& database_;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_REPOSITORY_H
