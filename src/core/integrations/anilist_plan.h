#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_PLAN_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_PLAN_H

#include "anilist_repository.h"

#include <QHash>
#include <QList>
#include <QString>

#include <optional>

// What goes up and what comes down between the library and the person's list, without doing it.
namespace animehub::integrations::anilist {

// An entry of the person's list.
struct Entry {
    QString status; // "CURRENT", "COMPLETED"…
    int progress = 0;
    int score = 0; // 0 to 100; 0: none
    bool operator==(const Entry&) const = default;
};

using Entries = QHash<int, Entry>; // by the work's id there

// The episodes watched of `work`, counted as AniList counts `parts`: a prologue numbered 0 is an
// episode only when AniList counts it, and a season numbered from 13 starts at 1. Recaps like 12.5
// are not counted. None when they go past the last one there and something is still unwatched
// here: they are not the same episodes, and nothing can be said of them.
[[nodiscard]] std::optional<int> progressOf(const LocalWork& work, const Candidate& parts);
// Whether it is watched past the end of `parts`: something follows there.
[[nodiscard]] bool goesPast(const LocalWork& work, const Candidate& parts);

// What one entry changes to. Progress and scores are never lowered nor removed, and a work being
// watched again there (REPEATING) keeps the count of that time.
struct Write {
    Media media;
    std::optional<Entry> before;
    std::optional<int> progress;
    QString status; // empty: as it is
    std::optional<int> score;
};

// The writes that take AniList from `entries` to where `work` is: only of what the person did here
// since AniList was last told (`match.sent`), or of everything when it never was; then, a score
// they already have there stays.
[[nodiscard]] QList<Write> planWrites(const LocalWork& work, const Match& match,
                                      const Entries& entries);

// The episode up to which the list there says `work` is watched, numbered as here; nothing when
// that is not further than here.
[[nodiscard]] std::optional<int> planBring(const LocalWork& work, const Candidate& parts,
                                           const Entries& entries);

} // namespace animehub::integrations::anilist

#endif // ANIMEHUB_CORE_INTEGRATIONS_ANILIST_PLAN_H
