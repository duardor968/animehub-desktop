#ifndef ANIMEHUB_CORE_LIBRARY_TYPES_H
#define ANIMEHUB_CORE_LIBRARY_TYPES_H

#include "api/api_types.h"

#include <QDateTime>
#include <QHashFunctions>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <optional>

namespace animehub::library {

enum class WatchState { Unwatched = 0, Watching = 1, Watched = 2 };

// An episode of the library, by what names it.
struct EpisodeKey {
    QString slug;
    double number = 0;

    bool operator==(const EpisodeKey&) const = default;
};
[[nodiscard]] inline size_t qHash(const EpisodeKey& key, size_t seed = 0) {
    return qHashMulti(seed, key.slug, key.number);
}

// What the library keeps of an anime: a metadata snapshot (so it works offline) plus the
// user's own flags.
struct AnimeRecord {
    QString slug;
    QString title;
    QString alternativeTitle;
    QString synopsis;
    QUrl posterUrl;
    QUrl backdropUrl;
    QString category;
    api::AnimeStatus status = api::AnimeStatus::Unknown;
    std::optional<int> episodeCount;
    QString genres; // display names joined by ", "
    std::optional<int> startYear;

    bool inLibrary = false;
    bool archived = false;
    bool favorite = false;
    bool notify = true;
    bool autoDownload = false;
    std::optional<int> score; // the person's own, 1 to 10
    QString note;             // the person's own
    QDateTime addedAt;
    QDateTime lastActivityAt;
    QDateTime refreshedAt;
    QDateTime episodesSyncedAt;
    // What its downloads ask for; none: what Ajustes says.
    std::optional<api::Audio> audio;
    // Kept in the library for some other time: nothing of it is followed until it is started.
    bool watchLater = false;

    // Its new episodes are noticed, downloaded if asked to, and its new seasons join it.
    [[nodiscard]] bool followed() const {
        return inLibrary && !watchLater && (notify || autoDownload);
    }
};

// A library row whose stored poster, backdrop or episode thumbnail matches a media URL.
struct MediaOwner {
    QString slug;
    bool fromEpisode = false;
};

// A library row with what the list and the home shelves need.
struct LibraryEntry : AnimeRecord {
    int knownEpisodes = 0;
    int watchedEpisodes = 0;
    int downloadedEpisodes = 0;
    qint64 downloadedBytes = 0; // what the episodes on disk take up
    int newEpisodes = 0;
    // Episode "Continuar" plays: the one in progress, else the first unwatched after the last
    // watched one.
    std::optional<double> resumeNumber;
    qint64 resumePositionMs = 0;
    qint64 resumeDurationMs = 0;
    // From the resume episode on, the unwatched episodes: how many are on disk, and which not.
    bool resumeOnDisk = false;
    int unwatchedOnDisk = 0;
    QList<double> missingEpisodes;

    [[nodiscard]] bool finished() const;
};

struct EpisodeRecord {
    double number = 0;
    QString sourceEpisodeId;
    QString title;
    QUrl imageUrl;
    QDateTime publishedAt;
    bool isNew = false;
    WatchState state = WatchState::Unwatched;
    qint64 positionMs = 0;
    qint64 durationMs = 0;
    QDateTime stateAt;
    QString filePath;
    qint64 fileSize = 0;
};

// What is watched and stored of an episode, for whoever looks at many works at once.
struct EpisodeState {
    double number = 0;
    WatchState state = WatchState::Unwatched;
    QDateTime stateAt;
    QString filePath;
    qint64 fileSize = 0;
    QStringList filePaths; // every copy in episode_file, by media_file id
};

// A video on disk and every episode it holds.
struct StoredFile {
    struct Episode {
        QString slug;
        double number = 0;
        bool watched = false;
    };
    QString path;
    qint64 size = 0;
    QList<Episode> episodes;
    qint64 id = 0;
};

// One of the copies of an episode: the first to come, by its id, is the one that opens.
struct EpisodeLocation {
    QString path;
    qint64 size = 0;
    qint64 id = 0;
};

// The video of an episode, to be stored.
struct EpisodeVideo {
    QString slug;
    double number = 0;
    QString path;
    qint64 size = 0;
};

struct FranchiseRecord {
    qint64 id = 0;
    QString title;
    QStringList members;
};

// Whether playing an episode up to `position` leaves it started: two minutes of it, or a twentieth.
// Less is opening it by mistake, or to look at it.
[[nodiscard]] bool countsAsStarted(qint64 position_ms, qint64 duration_ms);

// "12", "12.5": how episode numbers are shown and written in file names.
[[nodiscard]] QString formatEpisodeNumber(double number);

// Snapshot of the API metadata worth keeping for an anime.
[[nodiscard]] AnimeRecord snapshotOf(const api::AnimeSummary& anime);
[[nodiscard]] AnimeRecord snapshotOf(const api::AnimeDetail& anime);

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_TYPES_H
