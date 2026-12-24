#include "anilist_plan.h"

#include <algorithm>

namespace animehub::integrations::anilist {
namespace {

constexpr int kScoreScale = 10; // 1 to 10 here, 1 to 100 there

// The episodes of all the parts; 0 when one is not known.
int totalOf(const Candidate& parts) {
    int total = 0;
    for (const auto& media : parts) {
        if (media.episodes == 0) {
            return 0;
        }
        total += media.episodes;
    }
    return total;
}

// What to add to an episode's number here to get its number there.
int shiftOf(const LocalWork& work, int total) {
    if (!work.firstNumber || !work.lastNumber) {
        return 0;
    }
    const int first = *work.firstNumber;
    const int last = *work.lastNumber;
    const int count = last - first + 1;
    // Only once it ended: until then, what has aired says nothing of how it is numbered.
    const bool whole = work.title.finished && count == total;
    if (first == 0) {
        // From 0 to 11 are its twelve episodes; from 0 to 12, twelve and a prologue. A film may
        // be its episode 0.
        return whole || count == 1 ? 1 : 0;
    }
    return first > 1 && whole ? 1 - first : 0;
}

int progressOf(const LocalWork& work, int total) {
    return work.watchedThrough ? std::max(0, *work.watchedThrough + shiftOf(work, total)) : 0;
}

} // namespace

Reach reachOf(const LocalWork& work, const Candidate& parts) {
    const int total = totalOf(parts);
    const int progress = progressOf(work, total);
    return {.progress = total > 0 ? std::min(progress, total) : progress,
            .score = work.score.value_or(0)};
}

bool goesPast(const LocalWork& work, const Candidate& parts) {
    const int total = totalOf(parts);
    // One more is a special counted apart.
    return total > 0 && progressOf(work, total) > total + 1;
}

QList<Write> planWrites(const LocalWork& work, const Match& match, const Entries& entries) {
    const auto reach = reachOf(work, match.parts);
    const bool rescored = match.sent && match.sent->score != reach.score;
    QList<Write> writes;
    int left = reach.progress;
    for (const auto& media : match.parts) {
        const int progress = media.episodes > 0 ? std::min(left, media.episodes) : left;
        left -= progress;
        Write write{.media = media};
        if (const auto entry = entries.constFind(media.id); entry != entries.cend()) {
            write.before = *entry;
        }
        if (progress == 0 && !write.before) {
            continue; // not started, and not on the list: nothing to say
        }
        const auto before = write.before.value_or(Entry{});
        const bool whole = media.episodes > 0 && progress >= media.episodes;
        if (before.status != u"COMPLETED") {
            if (progress > before.progress) {
                write.progress = progress;
                // Watched again there: its status says so, and stays.
                if (before.status != u"REPEATING") {
                    const auto status =
                        whole ? QStringLiteral("COMPLETED") : QStringLiteral("CURRENT");
                    write.status = status == before.status ? QString() : status;
                }
            } else if (whole && progress == before.progress && before.status == u"CURRENT") {
                write.status = QStringLiteral("COMPLETED");
            }
        }
        const int score = reach.score * kScoreScale;
        if (score > 0 && score != before.score && (before.score == 0 || rescored)) {
            write.score = score;
        }
        if (write.progress || !write.status.isEmpty() || write.score) {
            writes.append(write);
        }
    }
    return writes;
}

std::optional<int> planBring(const LocalWork& work, const Candidate& parts,
                             const Entries& entries) {
    int progress = 0;
    for (const auto& media : parts) {
        const auto entry = entries.constFind(media.id);
        if (entry == entries.cend()) {
            break;
        }
        const bool seen = entry->status == u"COMPLETED" || entry->status == u"REPEATING";
        const int there = seen ? std::max(entry->progress, media.episodes) : entry->progress;
        progress += media.episodes > 0 ? std::min(there, media.episodes) : there;
        if (media.episodes == 0 || there < media.episodes) {
            break;
        }
    }
    const int total = totalOf(parts);
    if (progress <= progressOf(work, total) || !work.lastNumber || !work.firstNumber) {
        return std::nullopt;
    }
    const int number = progress - shiftOf(work, total);
    if (number < *work.firstNumber || number <= work.watchedThrough.value_or(-1)) {
        return std::nullopt;
    }
    return std::min(number, *work.lastNumber);
}

} // namespace animehub::integrations::anilist
