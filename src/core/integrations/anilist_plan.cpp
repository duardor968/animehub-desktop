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

// What to add to an episode's number here to get its number there. In doubt, the lowest: what is
// there can only be raised later.
int shiftOf(const LocalWork& work, int total) {
    if (!work.firstNumber || !work.lastNumber) {
        return 0;
    }
    const int first = *work.firstNumber;
    const int count = *work.lastNumber - first + 1;
    if (first == 0) {
        // From 0 to 11 are its twelve episodes; from 0 to 12, twelve and a prologue. Until it ends,
        // what has aired says nothing of which. A film may be its episode 0.
        const bool film = count == 1 && total <= 1;
        return film || (work.title.finished && count == total) ? 1 : 0;
    }
    return 1 - first;
}

int countedThere(const LocalWork& work, int total) {
    return work.watchedThrough ? std::max(0, *work.watchedThrough + shiftOf(work, total)) : 0;
}

} // namespace

std::optional<int> progressOf(const LocalWork& work, const Candidate& parts) {
    const int total = totalOf(parts);
    const int progress = countedThere(work, total);
    if (total == 0 || progress <= total) {
        return progress;
    }
    const bool everything = work.title.finished && work.watchedThrough == work.lastNumber;
    return everything ? std::optional(total) : std::nullopt;
}

bool goesPast(const LocalWork& work, const Candidate& parts) {
    const int total = totalOf(parts);
    // One more is a special counted apart.
    return total > 0 && countedThere(work, total) > total + 1;
}

QList<Write> planWrites(const LocalWork& work, const Match& match, const Entries& entries) {
    const auto here = reachOf(work);
    const bool watched = !match.sent || here.watched > match.sent->watched;
    const bool scored = here.score > 0 && (!match.sent || here.score != match.sent->score);
    QList<Write> writes;
    int left = progressOf(work, match.parts).value_or(0);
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
        if (watched && before.status != u"COMPLETED" && before.status != u"REPEATING") {
            if (progress > before.progress) {
                write.progress = progress;
                const auto status = whole ? QStringLiteral("COMPLETED") : QStringLiteral("CURRENT");
                write.status = status == before.status ? QString() : status;
            } else if (whole && progress == before.progress && before.status == u"CURRENT") {
                write.status = QStringLiteral("COMPLETED");
            }
        }
        const int score = here.score * kScoreScale;
        if (scored && score != before.score && (before.score == 0 || match.sent)) {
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
    if (progress <= countedThere(work, total) || !work.lastNumber || !work.firstNumber) {
        return std::nullopt;
    }
    const int number = progress - shiftOf(work, total);
    if (number < *work.firstNumber || number <= work.watchedThrough.value_or(-1)) {
        return std::nullopt;
    }
    return std::min(number, *work.lastNumber);
}

} // namespace animehub::integrations::anilist
