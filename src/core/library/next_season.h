#ifndef ANIMEHUB_CORE_LIBRARY_NEXT_SEASON_H
#define ANIMEHUB_CORE_LIBRARY_NEXT_SEASON_H

#include "library_types.h"

#include <QList>
#include <QString>

#include <functional>
#include <optional>

namespace animehub::library {

// A work as the story of another one goes on with it: what is stored of it and how far it is seen.
struct StoryWork {
    QString slug;
    QString title;
    QUrl posterUrl;
    QUrl backdropUrl;
    api::AnimeStatus status = api::AnimeStatus::Unknown;
    std::optional<int> startYear;
    std::optional<int> episodeCount;
    bool inLibrary = false;
    bool archived = false;
    bool watchLater = false;
    bool excluded = false; // taken out of the library by hand
    bool synced = false;   // its episode list was read at least once
    int knownEpisodes = 0;
    int watchedEpisodes = 0;
    bool inProgress = false;

    // Everything there is to see of it is seen, and nothing more is coming.
    [[nodiscard]] bool seen() const;
    [[nodiscard]] bool started() const {
        return watchedEpisodes > 0 || inProgress;
    }
    bool operator==(const StoryWork&) const = default;
};

[[nodiscard]] StoryWork storyWorkOf(const LibraryEntry& entry);

struct NextSeason {
    StoryWork work;
    bool available = false; // has an episode to watch; otherwise it has not started yet
};

// The direct sequels of a work.
using Sequels = std::function<QList<StoryWork>(const QString& slug)>;

// What to watch once `slug` is seen: the sequel under way, else the first one not seen, following
// the story through those already seen (a film between two seasons). With nothing to watch yet,
// the sequel announced. A work taken out of the library, or put in the Archivo, ends its branch:
// the person set it aside; `from_archive` lets the archived ones in, for a work that is there too.
[[nodiscard]] std::optional<NextSeason> nextSeason(const QString& slug, bool from_archive,
                                                   const Sequels& sequels);

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_NEXT_SEASON_H
