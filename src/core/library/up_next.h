#ifndef ANIMEHUB_CORE_LIBRARY_UP_NEXT_H
#define ANIMEHUB_CORE_LIBRARY_UP_NEXT_H

#include "library_types.h"
#include "storage/database.h"

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <limits>
#include <optional>

namespace animehub::library {

using storage::Stored;

// One of the playlist, with what a row and a player need of it.
struct UpNextEpisode {
    EpisodeKey key;
    QString title; // of the work
    QUrl posterUrl;
    QString episodeTitle;
    QUrl imageUrl;
    bool film = false;   // a film: its length is another
    bool single = false; // a film, or a work of one episode: it goes by the work's title
    WatchState state = WatchState::Unwatched;
    qint64 positionMs = 0;
    qint64 durationMs = 0; // 0: nobody played it yet
    qint64 usualMs = 0;    // of the work's episodes with a known length, or 0
    QStringList files;     // its copies; empty, not downloaded

    bool operator==(const UpNextEpisode&) const = default;
};

// Episodes of the playlist and the order around them, to put them back in their place.
struct UpNextBackup {
    struct Entry {
        EpisodeKey key;
        qint64 addedAt = 0;
    };
    QList<Entry> order; // all of it, as it was
    QSet<EpisodeKey> chosen;

    [[nodiscard]] bool empty() const {
        return chosen.isEmpty();
    }
};

// The playlist: the episodes the person puts in order, of any work, to watch one after another.
// Each is in it once. What is watched leaves it (LibraryRepository does that with the mark), and
// so does what leaves the library; archived, it is only out of sight, in its place.
//
// Every change is one transaction that holds the write lock before it reads: two at once, or one
// cut halfway, leave an order with everything in it once.
class UpNext {
public:
    enum class Place { First, Last };

    explicit UpNext(storage::Database& database) : database_(database) {}

    [[nodiscard]] Stored<QList<UpNextEpisode>> episodes() const;
    // Those of `slug`, in order.
    [[nodiscard]] Stored<QList<UpNextEpisode>> episodesOf(const QString& slug) const;
    [[nodiscard]] Stored<bool> contains(const EpisodeKey& key) const;

    // One that is in it already moves there. Several keep the order they are given in.
    Stored<void> put(const EpisodeKey& key, Place place);
    Stored<void> put(const QList<EpisodeKey>& keys, Place place);
    // Before `next`, or to the end without it. Fails when either is no longer in it.
    Stored<void> move(const EpisodeKey& key, const std::optional<EpisodeKey>& next);
    Stored<UpNextBackup> remove(const EpisodeKey& key);
    Stored<UpNextBackup> clear();
    // What a removal, a mark or a work that leaves the library would take.
    [[nodiscard]] Stored<UpNextBackup> backUp(const QString& slug) const;
    [[nodiscard]] Stored<UpNextBackup> backUp(const QString& slug,
                                              const QList<double>& numbers) const;
    // Each one goes back after the one it was after, or the closest before that is still there,
    // from wherever it is now. What else changed meanwhile stays.
    Stored<void> restore(const UpNextBackup& backup);

    // The same within the caller's transaction.
    static Stored<void> putBack(const storage::Database& database, const UpNextBackup& backup);
    // The episodes `first` to `last` of `slug` were watched, or will not be: they leave.
    // `only_new`: but those watched before, which are there to be watched again. Called before
    // their state is written.
    static Stored<void> leave(const storage::Database& database, const QString& slug,
                              double first = std::numeric_limits<double>::lowest(),
                              double last = std::numeric_limits<double>::max(),
                              bool only_new = false);

private:
    storage::Database& database_;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_UP_NEXT_H
