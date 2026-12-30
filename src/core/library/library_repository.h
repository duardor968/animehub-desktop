#ifndef ANIMEHUB_CORE_LIBRARY_REPOSITORY_H
#define ANIMEHUB_CORE_LIBRARY_REPOSITORY_H

#include "change_log.h"
#include "history.h"
#include "library_types.h"
#include "next_season.h"
#include "storage/database.h"
#include "up_next.h"
#include "whereabouts.h"

#include <QHash>
#include <QList>
#include <QMap>
#include <QSet>
#include <QVariantList>

#include <functional>

namespace animehub::library {

using storage::Stored;

enum class Flag { Favorite, Notify, AutoDownload };

// Controls which optional non-mainline relation kinds join franchises automatically alongside
// core installments (prequel, sequel, side story, main story, full story).
struct RelationPolicy {
    bool includeSpinOffs = false;
    bool includeAlternatives = false;

    bool operator==(const RelationPolicy&) const = default;
};

// A digest of what is stored about one anime and its episodes, refresh timestamps aside: two
// equal digests mean a refresh changed nothing anyone sees.
struct ContentStamp {
    bool inLibrary = false;
    QByteArray digest; // empty when the anime is not stored
};

struct DiscoveredRelations {
    QStringList added;   // works that joined the library, or its franchise
    QStringList changed; // other library works whose title, status or artwork was updated
};

// Which work follows which, for a whole library at once.
struct SequelLinks {
    QHash<QString, QStringList> sequels; // by the work they follow
    QHash<QString, StoryWork> outside;   // the sequels that are not in the library
};

struct GroupLinkedResult {
    int created = 0;            // newly created franchises
    QStringList admitted;       // non-library works promoted to in_library = 1
    QStringList createdMembers; // all members across newly created franchises
};

// What a work was before the person changed it by hand, and after. Taking it back leaves every
// table as it was before it, or does not answer: what has been done to the work since stays, and so
// does what that needs of the change.
struct WorkChange {
    struct Rows {
        QVariantList anime;                  // the person's columns
        QMap<double, QVariantList> episodes; // by number: what is watched of each
        QMap<qint64, QVariantList> marks;    // the marks by hand in the history, by id
        bool excluded = false;               // taken out by hand: nothing brings it back
        bool byHand = false;                 // put in the library, or arranged there, by hand
        int files = 0;
        QSet<qint64> downloads; // asked for, and neither there nor cancelled
        UpNextBackup upNext;    // its episodes in the playlist
    };
    // The library before a work it did not follow, or several, joined: each brings those of its
    // franchise, once its detail arrives. To leave it as it was; the rest of a work that was there
    // is the person's, and joining another changes nothing of it.
    struct Around {
        QSet<QString> library;
        QSet<QString> excluded;            // taken out by hand: nothing brings them
        QHash<qint64, QString> franchises; // their titles
        QSet<std::pair<qint64, QString>> members;
        QSet<std::pair<QString, QString>> relations;
    };
    QString slug;
    Rows before;
    Rows after;
    std::optional<Around> around; // only if it follows it now
    // Of a work it followed, since when: what came out from then on, taken back, is still news.
    std::optional<ChangeLog::Since> since;
    bool joined = false; // it had joined, and its refresh was still due

    // Whether its place in the library is another one.
    [[nodiscard]] bool moved() const;
};

// The library before works are added all at once, to tell whether something else has changed since
// and to put it back.
struct LibraryImage {
    struct Place {
        bool archived = false;
        bool notify = true;
        bool autoDownload = false;

        bool operator==(const Place&) const = default;
    };
    WorkChange::Around around;
    QHash<QString, Place> outside; // of the works not in it, where not as any other
    QByteArray personal;           // a digest of all that is the person's, but for the files
};

// SQLite access for anime snapshots, the user's flags and per-episode state.
class LibraryRepository {
public:
    explicit LibraryRepository(storage::Database& database);

    // Upserts metadata; never touches the user's flags or progress. Empty fields of a lighter
    // snapshot (a catalog summary) keep what a fuller one (the detail) already stored. When
    // `mark_refreshed` is false (e.g. a relation summary stub whose detail has not been fetched),
    // new rows leave `refreshed_at` unset and existing rows preserve their timestamp.
    Stored<void> saveSnapshot(const AnimeRecord& snapshot, bool mark_refreshed = true);
    // Stores the snapshots of anime not stored yet, in one transaction (a page's related works);
    // known ones stay as they are. Returns how many were new.
    Stored<int> rememberNew(const QList<AnimeRecord>& snapshots);
    [[nodiscard]] Stored<ContentStamp> contentStamp(const QString& slug) const;
    // A digest of every franchise's title and included members: equal digests, same grouping.
    [[nodiscard]] Stored<QByteArray> franchiseStamp() const;
    // Who puts a work in the library or changes something of it: the person, by hand, or the app.
    enum class By { Person, App };
    // The work comes into the library now.
    Stored<void> join(const QString& slug, By by = By::Person);
    // This library work is the person's: they put it there, or did something to it that would
    // have. Whatever else is undone, it stays; it is so until they take it out.
    Stored<void> markByHand(const QString& slug);
    // The row alone, of one that is taken to have always been there.
    Stored<void> setInLibrary(const QString& slug, bool in_library);
    Stored<void> setFlag(const QString& slug, Flag flag, bool value);
    // The person's own: 1 to 10, or none; and a text, empty for none.
    Stored<void> setScore(const QString& slug, std::optional<int> score);
    Stored<void> setNote(const QString& slug, const QString& note);
    // Saved for later, a library work is not followed: no notices, no downloads on their own and
    // no new seasons, whatever its flags say, until it is started (setWatchState) or followed
    // again.
    Stored<void> setWatchLater(const QString& slug, bool value);
    // What the work's downloads ask for; none: what Ajustes says.
    Stored<void> setAudio(const QString& slug, std::optional<api::Audio> audio);

    [[nodiscard]] Stored<std::optional<AnimeRecord>> anime(const QString& slug) const;
    [[nodiscard]] Stored<QList<LibraryEntry>> entries(bool include_archived = false) const;
    [[nodiscard]] Stored<QList<LibraryEntry>> followedEntries() const;
    [[nodiscard]] Stored<QSet<QString>> followedSlugs() const;
    [[nodiscard]] Stored<QSet<QString>> librarySlugs() const;
    [[nodiscard]] Stored<QList<MediaOwner>> mediaOwners(const QUrl& url) const;
    [[nodiscard]] Stored<bool> hasEpisode(const QString& slug, double number) const;
    // Taken out by hand: nothing but the person brings it back.
    [[nodiscard]] Stored<bool> isExcluded(const QString& slug) const;
    // Archive is a view of the personal library, independent from follow and watch state.
    Stored<void> setArchived(const QString& slug, bool archived);
    // Clears personal library data and file mappings, as if it had never been added; never
    // modifies physical media.
    Stored<void> removePersonalRecord(const QString& slug);
    Stored<qint64> createFranchise(const QString& title);
    Stored<qint64> createFranchise(const QString& title, const QString& initial_slug);
    [[nodiscard]] Stored<QList<FranchiseRecord>> franchises() const;
    [[nodiscard]] Stored<std::optional<FranchiseRecord>>
    franchiseForSlug(const QString& slug) const;
    Stored<void> setFranchiseMember(qint64 id, const QString& slug, bool included);
    // What a franchise says of a work, and the same again after it was taken out: in no other
    // meanwhile. Nothing when it says nothing.
    struct FranchiseMember {
        bool included = false;
        bool manual = false;
    };
    [[nodiscard]] Stored<std::optional<FranchiseMember>> franchiseMember(qint64 id,
                                                                         const QString& slug) const;
    Stored<void> restoreFranchiseMember(qint64 id, const QString& slug,
                                        std::optional<FranchiseMember> before);
    // From the detail of an anime the user follows (nothing otherwise): updates its included
    // relation edges (core installments plus optional spin-offs/alternatives per `policy`), then
    // adds related works that belong to exactly one personal group and keeps auto-created
    // franchise titles synced with their earliest member. Its answer also carries those works'
    // summaries, which are stored too. Never changes existing manual membership or download
    // settings.
    Stored<DiscoveredRelations> discoverFranchiseRelations(const api::AnimeDetail& detail,
                                                           RelationPolicy policy = {});
    // Followed works linked via `anime_relation` (whether to other followed works or to unexcluded
    // non-library works), none of them in a franchise nor near one, form a new franchise named
    // after the earliest member. Any linked unexcluded non-library works are promoted into the
    // library (inheriting archive/notify from the followed seed(s), never auto-download, and
    // clearing stale stub `refreshed_at` when episodes were never synced). Works taken out by hand
    // or explicitly unfollowed stay untouched.
    Stored<GroupLinkedResult> groupLinkedWorks();
    // Included in-library members of the franchise containing `slug` (empty if ungrouped).
    [[nodiscard]] Stored<QStringList> franchiseMembers(const QString& slug) const;
    // Included in-library members of the given franchise id.
    [[nodiscard]] Stored<QStringList> franchiseMembers(qint64 franchise_id) const;
    // Included in-library members of `slug`'s franchise whose full detail has never been fetched
    // (`refreshed_at` is NULL or <= 0).
    [[nodiscard]] Stored<QStringList> unrefreshedFranchiseMembers(const QString& slug) const;
    [[nodiscard]] Stored<std::optional<LibraryEntry>> entry(const QString& slug) const;
    // The direct sequels of `slug`, as nextSeason() takes them; the same for every work at once.
    // Only relations refreshed since their kind is kept are known.
    [[nodiscard]] Stored<QList<StoryWork>> sequelsOf(const QString& slug) const;
    [[nodiscard]] Stored<QList<StoryWork>> storyWorks(const QStringList& slugs) const;
    [[nodiscard]] Stored<SequelLinks> sequelLinks() const;

    // Stores the episode list; returns the numbers that were not known before. With `flag_new`,
    // only those that are news, marked new (the watcher found them, the user has not seen them
    // yet): all of them, but in a work that joined the library (see ChangeLog::joined). With
    // `held` it is not the end of the list: the news goes there instead, not stored.
    Stored<QList<double>> syncEpisodes(const QString& slug, const QList<api::Episode>& episodes,
                                       bool flag_new, QList<api::Episode>* held = nullptr);
    [[nodiscard]] Stored<QList<EpisodeRecord>> episodes(const QString& slug) const;
    // By slug, in the order of episodes(); as many queries for any number of works.
    [[nodiscard]] Stored<QHash<QString, QList<EpisodeState>>>
    episodeStates(const QStringList& slugs) const;
    [[nodiscard]] Stored<std::optional<EpisodeRecord>> episode(const QString& slug,
                                                               double number) const;

    // Where the player, or the position a person typed, leaves an episode. Marks by hand are the
    // ones below: those are part of the history too.
    // An unwatched episode may have a minute too: it was left halfway for another one.
    Stored<void> setWatchState(const QString& slug, double number, WatchState state,
                               qint64 position_ms = 0, qint64 duration_ms = 0);
    Stored<void> markEpisodes(const QString& slug, const QList<double>& numbers, bool watched);
    // Watched up to `number` included; later episodes stay as they are.
    Stored<void> setWatchedThrough(const QString& slug, double number);
    // Back to `number`: from it on none is watched nor has a minute kept; those before it stay.
    Stored<void> setUnwatchedFrom(const QString& slug, double number);
    Stored<void> setAllUnwatched(const QString& slug);
    // Does something of the person's to a work, by hand, so that it can be taken back.
    Stored<WorkChange> change(const QString& slug, const std::function<Stored<void>()>& act);
    struct Undone {
        bool any = false; // something of the work is as it was before
        QStringList out;  // the works that go out of the library with it: those it brought
    };
    Stored<Undone> undo(const WorkChange& change);
    // Takes out those of `works` that the app added since `before` and nobody has done anything to,
    // each with what it brought, and answers which. One of a franchise that stays stays with it.
    Stored<QStringList> takeOut(const QStringList& works, const WorkChange::Around& before);
    // What follows is read, or done, within the caller's transaction: see library_before.cpp.
    [[nodiscard]] Stored<LibraryImage> image() const;
    // Whether nothing of the library has changed since `image`, but that the app has added `added`
    // and these have brought their franchise. Of the files it says nothing.
    [[nodiscard]] Stored<bool> onlyAdded(const LibraryImage& image, const QStringList& added) const;
    // The library is again as in `image`, when onlyAdded(); answers the works that go out.
    Stored<QStringList> putBack(const LibraryImage& image);
    Stored<void> storeEpisodeFile(const QString& slug, double number, const QString& path,
                                  qint64 size, qint64 id = 0);
    Stored<void> dropEpisodeFile(const QString& slug, double number, const QString& path);

    // Every report of a player, for the history: how long the episode is really played. The
    // answer: the person marked it as watched since it started, so it is not "Viendo" again.
    Stored<bool> recordPlayback(const PlaybackReport& report, Moment at = Moment::now()) {
        return history_.record(report, at);
    }
    [[nodiscard]] History& history() {
        return history_;
    }
    // The playlist. An episode leaves it as it is marked as watched, by a player or by hand.
    [[nodiscard]] UpNext& upNext() {
        return up_next_;
    }
    [[nodiscard]] ChangeLog& changeLog() {
        return change_log_;
    }

    // With `id`, a file that comes back takes the one it had among the copies of the episode.
    Stored<void> setEpisodeFile(const QString& slug, double number, const QString& path,
                                qint64 size, qint64 id = 0);
    // Those of many episodes, or none of them.
    Stored<void> setEpisodeFiles(const QList<EpisodeVideo>& videos);
    Stored<void> clearEpisodeFile(const QString& slug, double number);
    [[nodiscard]] Stored<QList<EpisodeLocation>> episodeLocations(const QString& slug,
                                                                  double number) const;
    Stored<void> removeEpisodeFile(const QString& slug, double number, const QString& path);
    [[nodiscard]] Stored<QList<std::tuple<QString, double>>>
    episodeFileMappings(const QString& path) const;
    // Whether a file of `slug` holds an episode not watched, or one of another anime.
    [[nodiscard]] Stored<bool> sharesFiles(const QString& slug) const;
    // Explicit episode mapping only. Importing an unwatched duplicate cannot erase watch state.
    Stored<void> importEpisodeFile(const QString& slug, double number, const QString& path,
                                   qint64 size, bool watched);
    Stored<void> clearNew(const QString& slug);

    // Every stored file path, to check which still exist on disk.
    [[nodiscard]] Stored<QList<std::tuple<QString, double, QString>>> episodeFiles() const;

    // Where the files of the library that are not there are, until the next call. A lost one
    // (FileState::Lost) is as good as none: a LibraryEntry counts its episode among the missing
    // ones. With two copies of an episode, the first one that is not among them is its file.
    Stored<void> setAbsent(const FileStates& absent);
    // Whether the episode has a file that may be played, here or once its disk is back.
    [[nodiscard]] bool hasFile(const auto& episode) const {
        return !episode.filePath.isEmpty() && !lost_.contains(episode.filePath);
    }

    // The videos of the work, with every copy of an episode.
    [[nodiscard]] Stored<QStringList> filesOf(const QString& slug) const;
    // Every video on disk with the episodes it holds, or the one at `path` (nothing when unknown).
    [[nodiscard]] Stored<QList<StoredFile>> storedFiles() const;
    [[nodiscard]] Stored<std::optional<StoredFile>> storedFile(const QString& path) const;

    // The folder under `directory` for the work's new episodes (see `library::workFolder`).
    [[nodiscard]] Stored<QString> workFolder(const QString& directory, const QString& slug,
                                             const QString& title, bool on_disk = true) const;
    // Whether `folder` holds what is another work's (see `library::holdsOthers`).
    [[nodiscard]] Stored<bool> holdsOthers(const QString& folder, const QString& slug) const;
    // Stored file paths inside folder `from` move to `to`; returns how many. Guarded by a SQLite
    // savepoint so it is atomic both standalone and inside a caller's transaction.
    Stored<int> relocateFiles(const QString& from, const QString& to);
    // One-time maintenance (tracked in `maintenance`): clears `refreshed_at` on legacy pre-BFS
    // auto-added franchise stubs (`manual = 0`, `episodes_synced_at IS NULL`) so startup sweep
    // finishes expanding partial franchises without bumping the SQLite schema version.
    Stored<int> resetLegacyRelationStubsOnce();
    // One-time maintenance: episodes left "in progress" by opening and closing them (see
    // countsAsStarted) are not started, and what that said of the work's last activity goes.
    Stored<int> forgetFalseStartsOnce();

private:
    // saveSnapshot(); whether it wrote anything: one that brings nothing new does not.
    Stored<bool> writeSnapshot(const AnimeRecord& snapshot, bool mark_refreshed);
    Stored<void> writeFranchiseMember(qint64 id, const QString& slug, bool included);
    Stored<void> syncAutoFranchiseTitle(qint64 franchise_id);
    Stored<void> ensureEpisode(const QString& slug, double number);
    // setWatchState(), within the caller's transaction.
    Stored<void> writeWatchState(const QString& slug, double number, WatchState state,
                                 qint64 position_ms, qint64 duration_ms);
    Stored<void> touch(const QString& slug);
    [[nodiscard]] Stored<WorkChange::Rows> rowsOf(const QString& slug) const;
    Stored<void> undoEpisodes(const WorkChange& change, const WorkChange::Rows& now,
                              const std::function<bool(double)>& played, QList<double>& restored);
    // Of a work `a`, in SQL: as the app leaves it in the library, nobody has done anything to it,
    // whatever files it has.
    static const QLatin1StringView kUntouched;
    // Which works are in the library only because `work` joined it, `before` being the library
    // until then: those it brought, one after another, that the person has done nothing to and
    // nothing of the person's brings too.
    [[nodiscard]] Stored<QStringList> cameWith(const QString& work,
                                               const WorkChange::Around& before) const;
    // `work`, which had joined, is taken back within the caller's transaction: those go out, their
    // relations and their place in a franchise. Answers which.
    Stored<QStringList> leave(const QString& work, const WorkChange::Around& before);
    // `gone` leave a franchise, with those only they linked to it, but for the works that came with
    // them and are the person's now.
    Stored<void> ungroup(qint64 franchise, const QStringList& gone,
                         const WorkChange::Around& before);
    // The library now.
    [[nodiscard]] Stored<WorkChange::Around> around() const;
    // Those works are no longer in it, taken out by hand if they were `before`.
    Stored<void> putOut(const QStringList& works, const WorkChange::Around& before);
    [[nodiscard]] Stored<QByteArray> personal(const QSet<QString>& library) const;
    [[nodiscard]] Stored<QHash<QString, LibraryImage::Place>> outside() const;
    Stored<void> leaveWatchLater(const QString& slug);
    // The one way of writing whether a work is there and followed, within the caller's transaction:
    // what `act` begins, in the library or by what makes AnimeRecord::followed() true, the change
    // log has since now, and what the person writes is marked as by hand. Taking a change back goes
    // by undo(), which knows since when, and whose it was.
    Stored<void> moving(const QString& slug, By by, const std::function<Stored<void>()>& act);
    struct Place {
        bool inLibrary = false;
        bool followed = false;
    };
    [[nodiscard]] Stored<Place> placeOf(const QString& slug) const;
    // The same of a change taken back, from where the work was to where it is.
    Stored<void> undoPlace(const WorkChange& change, const WorkChange::Rows& now, const Place& was,
                           const Place& is, const std::function<bool(double)>& played);
    Stored<bool> forgetSeen(const WorkChange& change, const WorkChange::Rows& now,
                            const std::function<bool(double)>& played);
    Stored<void> forgetNew(const WorkChange& change, const WorkChange::Rows& now);
    Stored<LibraryEntry> withProgress(LibraryEntry entry) const;
    [[nodiscard]] QString notLost() const;
    [[nodiscard]] QString fileOf(const char* episode) const;
    Stored<QList<LibraryEntry>> queryEntries(const QString& predicate) const;
    Stored<QSet<QString>> querySlugs(const QString& predicate) const;
    Stored<QList<StoryWork>> queryStoryWorks(const QString& predicate,
                                             const QVariantList& bindings) const;
    Stored<QList<StoredFile>> queryStoredFiles(const QString& predicate,
                                               const QVariantList& bindings) const;
    // Runs `work` once in the life of a library; how many rows it changed.
    Stored<int> once(const QString& name, const std::function<Stored<int>()>& work);
    Stored<void> updateLegacyFile(const QString& slug, double number);
    Stored<void> pruneUnreferencedFile(const QString& path);
    Stored<void> selectBestFile(const QString& slug, EpisodeRecord& episode) const;

    storage::Database& database_;
    History history_;
    UpNext up_next_;
    ChangeLog change_log_;
    QSet<QString> lost_;
    QSet<QString> absent_; // another copy of the episode goes before
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_REPOSITORY_H
