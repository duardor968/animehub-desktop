#include "next_season.h"

#include <QSet>

#include <algorithm>
#include <tuple>

namespace animehub::library {
namespace {

// How a sequel found is preferred over another one, best first.
enum class Rank { UnderWay, AfterSeen, First, Announced };

struct Found {
    Rank rank = Rank::Announced;
    NextSeason next;
};

bool released(const StoryWork& work) {
    if (work.knownEpisodes > 0) {
        return true;
    }
    // Its list was read and is empty: it has not started, whatever its status says.
    return !work.synced &&
           (work.status == api::AnimeStatus::Airing || work.status == api::AnimeStatus::Finished ||
            work.status == api::AnimeStatus::Paused);
}

class Walk {
public:
    Walk(bool from_archive, const Sequels& sequels)
        : from_archive_(from_archive), sequels_(sequels) {}

    void from(const QString& slug, bool after_seen) {
        visited_.insert(slug);
        for (const auto& work : sequels_(slug)) {
            if (work.slug.isEmpty() || visited_.contains(work.slug) || work.excluded ||
                (work.archived && !from_archive_)) {
                continue;
            }
            if (work.seen()) {
                from(work.slug, true);
            } else if (released(work)) {
                visited_.insert(work.slug);
                if (work.knownEpisodes == 0 || work.watchedEpisodes < work.knownEpisodes) {
                    found_.append({.rank = work.started() ? Rank::UnderWay
                                           : after_seen   ? Rank::AfterSeen
                                                          : Rank::First,
                                   .next = {.work = work, .available = true}});
                } // else up to date with a series still airing: nothing to go on with
            } else if (work.status == api::AnimeStatus::Upcoming || work.synced) {
                visited_.insert(work.slug);
                found_.append({.rank = Rank::Announced, .next = {.work = work}});
            }
        }
    }

    [[nodiscard]] std::optional<NextSeason> best() {
        if (found_.isEmpty()) {
            return std::nullopt;
        }
        const auto key = [](const Found& found) {
            const auto& work = found.next.work;
            return std::tuple(found.rank, work.startYear.value_or(9999), work.title, work.slug);
        };
        std::ranges::sort(found_, {}, key);
        auto first = found_.cbegin();
        // Of the same year, the one the other follows goes first.
        for (auto it = std::next(first); it != found_.cend(); ++it) {
            if (it->rank == first->rank && it->next.work.startYear == first->next.work.startYear &&
                std::ranges::contains(sequels_(it->next.work.slug), first->next.work.slug,
                                      &StoryWork::slug)) {
                first = it;
            }
        }
        return first->next;
    }

private:
    bool from_archive_;
    const Sequels& sequels_;
    QSet<QString> visited_;
    QList<Found> found_;
};

} // namespace

bool StoryWork::seen() const {
    if (status == api::AnimeStatus::Airing || status == api::AnimeStatus::Upcoming) {
        return false;
    }
    const int total =
        status == api::AnimeStatus::Finished ? episodeCount.value_or(knownEpisodes) : knownEpisodes;
    return watchedEpisodes > 0 &&
           (watchedEpisodes >= knownEpisodes || (total > 0 && watchedEpisodes >= total));
}

StoryWork storyWorkOf(const LibraryEntry& entry) {
    return {.slug = entry.slug,
            .title = entry.title,
            .posterUrl = entry.posterUrl,
            .backdropUrl = entry.backdropUrl,
            .status = entry.status,
            .startYear = entry.startYear,
            .episodeCount = entry.episodeCount,
            .inLibrary = entry.inLibrary,
            .archived = entry.archived,
            .watchLater = entry.watchLater,
            .synced = entry.episodesSyncedAt.isValid(),
            .knownEpisodes = entry.knownEpisodes,
            .watchedEpisodes = entry.watchedEpisodes,
            .inProgress = entry.resumePositionMs > 0};
}

std::optional<NextSeason> nextSeason(const QString& slug, bool from_archive,
                                     const Sequels& sequels) {
    Walk walk(from_archive, sequels);
    walk.from(slug, false);
    return walk.best();
}

} // namespace animehub::library
