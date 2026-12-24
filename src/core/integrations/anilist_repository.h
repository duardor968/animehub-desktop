#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_REPOSITORY_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_REPOSITORY_H

#include "anilist_match.h"
#include "storage/database.h"

#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QUrl>

#include <optional>

namespace animehub::integrations::anilist {

using storage::Stored;

// A work of the library as AniList needs it: what it is and how far it is watched.
struct LocalWork {
    QString slug;
    Title title;
    QUrl posterUrl;
    std::optional<int> score; // the person's, 1 to 10
    // Its episodes with a whole number: the first, the last and the last one watched.
    std::optional<int> firstNumber;
    std::optional<int> lastNumber;
    std::optional<int> watchedThrough;
};

enum class MatchState {
    Linked,   // its works of AniList are known
    Doubtful, // the person has to say which one it is
    Missing,  // nothing alike was found
    Excluded, // the person says it is not on AniList, or does not want it there
};

// What the person did with a work here: the last episode watched, as it is numbered here, and
// the score, 0 for none.
struct Reach {
    int watched = -1; // -1: none
    int score = 0;
    bool operator==(const Reach&) const = default;
};

[[nodiscard]] inline Reach reachOf(const LocalWork& work) {
    return {.watched = work.watchedThrough.value_or(-1), .score = work.score.value_or(0)};
}

struct Match {
    QString slug;
    MatchState state = MatchState::Missing;
    bool manual = false; // the person chose it: never looked for again
    Candidate parts;     // the works it is there, in order; only when linked
    QList<Candidate> candidates;
    // What was here when AniList was last told, or compared; nothing while the person has not
    // seen what telling it would change there. Only what they do here from then on goes up by
    // itself: what they edit there stays as they left it.
    std::optional<Reach> sent;
    qint64 checkedAt = 0;
};

struct Account {
    qint64 userId = 0;
    QString name;
    bool expired = false; // its session ended: the person signs in again
};

struct Pending {
    QString slug;
    Reach wanted; // what changed; another value while it is being sent keeps it here
};

// What episodes had before their progress was brought from AniList.
struct EpisodeBefore {
    QString slug;
    double number = 0;
    int state = 0;
    qint64 positionMs = 0;
    std::optional<qint64> stateAt;
    bool isNew = false;
};

// AniList's tables, and what it reads and writes of the library's own.
class Repository {
public:
    explicit Repository(storage::Database& database) : database_(database) {}

    [[nodiscard]] Stored<QList<LocalWork>> works() const;
    // Nothing when it is not in the library.
    [[nodiscard]] Stored<std::optional<LocalWork>> work(const QString& slug) const;

    [[nodiscard]] Stored<QHash<QString, Match>> matches() const;
    [[nodiscard]] Stored<std::optional<Match>> match(const QString& slug) const;
    Stored<void> saveMatch(const Match& match);
    Stored<void> saveSent(const QHash<QString, Reach>& sent);
    Stored<void> removeMatch(const QString& slug);
    // Works that left the library, with what was waiting for them.
    Stored<void> forgetRemoved();
    // The works of the library nobody has looked for yet, in the order they were added.
    [[nodiscard]] Stored<QStringList> unmatched() const;

    // The queue: works whose progress or score AniList does not have yet, one row each, so their
    // changes never cross. What is sent is read from the library when its turn comes.
    Stored<void> enqueue(const Pending& pending);
    // The one that waited longest, without the refused ones.
    [[nodiscard]] Stored<std::optional<Pending>> nextPending() const;
    // Those waiting, refused or not.
    [[nodiscard]] Stored<QSet<QString>> pendingSlugs() const;
    [[nodiscard]] Stored<int> pendingCount() const;
    // Works AniList refused, waiting for the person.
    [[nodiscard]] Stored<QStringList> refused() const;
    Stored<void> refuse(const Pending& pending);
    Stored<void> retryRefused();
    // Sent; it stays when it changed meanwhile.
    Stored<void> dequeue(const Pending& pending);
    Stored<void> dropPending(const QString& slug);

    [[nodiscard]] Stored<std::optional<Account>> account() const;
    Stored<void> saveAccount(const Account& account);
    // What waits to go up and what the list was told: everything is to be compared again.
    Stored<void> startOver();
    // The person's, with what startOver() forgets. The matches stay.
    Stored<void> forgetAccount();

    // Marks as watched every episode of `slug` up to `number`. When is not known, so the history
    // says nothing of them. What they had, for undo.
    Stored<QList<EpisodeBefore>> bringProgress(const QHash<QString, int>& through);
    // Only episodes still as bringProgress() left them.
    Stored<void> undoProgress(const QList<EpisodeBefore>& before);

private:
    Stored<void> runAll(const QStringList& statements); // or none of them
    [[nodiscard]] Stored<QList<LocalWork>> queryWorks(const QString& condition,
                                                      const QVariantList& bindings) const;
    [[nodiscard]] Stored<QHash<QString, Match>> queryMatches(const QString& condition,
                                                             const QVariantList& bindings) const;

    storage::Database& database_;
};

} // namespace animehub::integrations::anilist

#endif // ANIMEHUB_CORE_INTEGRATIONS_ANILIST_REPOSITORY_H
