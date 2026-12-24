#ifndef ANIMEHUB_CORE_DOWNLOADS_KEEP_AHEAD_H
#define ANIMEHUB_CORE_DOWNLOADS_KEEP_AHEAD_H

#include "download_manager.h"
#include "library/library_service.h"
#include "storage/database.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <functional>
#include <optional>

namespace animehub::downloads {

// What the person asked for a work: how many of its next episodes stay downloaded (0: none), and
// whether the watched ones go to the bin by themselves.
struct KeepAheadRule {
    int episodes = 0;
    bool binWatched = false;

    bool operator==(const KeepAheadRule&) const = default;
};

// Watched episodes that went to the bin by themselves, for the notice and its undo.
struct BinnedEpisodes {
    QString slug;
    QString title;
    int count = 0;
    qint64 bytes = 0;
    QList<library::TrashedFile> files;
};

// Keeps the next episodes of a work on disk. When one is finished, the next missing ones join the
// queue until the wanted number of unwatched episodes, from where the person is, are on disk or
// on their way. They are ordinary automatic downloads: the queue's pause, schedule, limits and
// quotas rule them.
//
// It never insists: an episode the person cancelled, took out of the queue or deleted unwatched
// is not queued again. Nor does it touch what may still be wanted: of the watched episodes, the
// last one, one that is open or in the queue or in "A continuación", one the person brought back,
// a file with other episodes in it, and whatever is outside the download folder all stay.
//
// A disk that is not there deletes nothing: its files are away, which counts as downloaded, and
// the library gets them again once the disk is back.
//
// The number is `anime.keep_ahead`. The rest has no column of its own yet and lives in
// `maintenance`, a row each with the time it was said: `keep_ahead.bin/<slug>`,
// `keep_ahead.skip/<slug>/<episode>`, `keep_ahead.keep/<slug>/<episode>`,
// `keep_ahead.away/<slug>/<episode>/<path>` and `keep_ahead.binned/<BinnedEpisodes as JSON>`.
class KeepAhead final : public QObject {
    Q_OBJECT

public:
    static constexpr int kMostEpisodes = 5;

    struct Services {
        storage::Database& database;
        library::LibraryService& library;
        DownloadManager& downloads;
        std::function<DownloadSettings()> settings;
        // The system's by default; tests put theirs.
        std::function<bool(const QString& path)> inUse = {};
        std::function<qint64(const QString& directory)> freeSpace = {};
    };

    explicit KeepAhead(Services services, QObject* parent = nullptr);

    // What it knows of a work, to give it back when leaving the library is undone.
    struct Memory {
        KeepAheadRule rule;
        QSet<double> skipped;
        QSet<double> kept;
        QHash<double, QString> away;
    };

    // Reads the rules and makes up for what was still to be done when AnimeHub closed. With `acts`
    // false (a profile without transfers) the rules are only shown. Call it before anything may
    // change the files on disk, and before the downloads start, in the same turn of the event loop.
    // The files a restored copy names that are not there were not deleted by the person, who may
    // still say where they are: with `restored`, their work waits for its next change or the next
    // start.
    void start(bool acts = true, bool restored = false);

    [[nodiscard]] KeepAheadRule rule(const QString& slug) const;
    // Asked for anew, a work starts with nothing refused; turned off, it forgets everything.
    library::Stored<void> setRule(const QString& slug, KeepAheadRule rule);
    // Undoes a trip to the bin. Those episodes stay from then on, unless what is undone is the
    // mark that sent them. Says how many files came back.
    library::Stored<int> bringBack(const BinnedEpisodes& binned, bool stay = true);
    // The trips to the bin not told yet, those of an earlier session included; told from now on.
    [[nodiscard]] QList<BinnedEpisodes> takeUntold();
    // Looks at the work at once, after a mark by hand, and returns what that sent to the bin for
    // the notice of the mark: binned() says nothing of it.
    std::optional<BinnedEpisodes> lookNow(const QString& slug);

    [[nodiscard]] Memory memory(const QString& slug) const;
    library::Stored<void> restore(const QString& slug, const Memory& memory);

signals:
    void ruleChanged(const QString& slug);
    // Something went to the bin by itself: see takeUntold().
    void binned(const animehub::downloads::BinnedEpisodes& episodes);

private:
    // One work with a rule, as it was the last time it was looked at.
    struct Work {
        KeepAheadRule rule;
        QSet<double> skipped; // the person does not want it downloaded by itself
        QSet<double> kept;    // the person wants it on disk, watched or not
        QHash<double, QString> onDisk;
        QHash<double, QString> away; // on a disk that was not there
        QSet<double> lost;           // named by the copy restored at this start, and not there
        QSet<double> watched;
        int known = 0; // how many episodes it has
        // Downloads AnimeHub started by itself that finished since the last look.
        QSet<double> arrived;
        // By this service, since AnimeHub started or not told yet.
        QList<library::TrashedFile> binned;
        bool wanted = false; // there may be something to queue
    };
    using Episodes = QList<library::EpisodeRecord>;

    void later(const QString& slug);
    // What it sent to the bin, if anything.
    std::optional<BinnedEpisodes> look(const QString& slug);
    void snapshot(Work& work, const Episodes& episodes) const;
    // The files that are no longer there. At once, not at the next look: closed in between,
    // AnimeHub would download again what the person deleted.
    void missGone(const QString& slug, Work& work, const Episodes& episodes);
    // What the person did with the files since the last look.
    void learn(const QString& slug, Work& work, const Episodes& episodes);
    // Gives the library the files whose disk is back; true if there was any.
    bool reunite(const QString& slug, Work& work, const Episodes& episodes);
    // Whether the disk or the folder `path` was in is not there, rather than the file alone.
    [[nodiscard]] bool isAway(const QString& path) const;
    void refuse(const QString& slug, Work& work, double number);
    void fill(const QString& slug, const QString& title, Work& work, const Episodes& episodes);
    std::optional<BinnedEpisodes> bin(const QString& slug, const QString& title,
                                      const Episodes& episodes);
    [[nodiscard]] bool mayGo(const QString& slug, const library::EpisodeRecord& episode,
                             const QString& directory) const;
    // Files that are no longer in the bin have nothing to tell.
    void forgetUntold(const QList<library::TrashedFile>& files);
    void saveUntold();
    void remember(const char* kind, const QString& slug, double number, const QString& path = {});
    void forget(const char* kind, const QString& slug, double number);
    library::Stored<void> forgetWork(const QString& slug);

    Services services_;
    QHash<QString, Work> works_;
    QSet<QString> due_;
    QList<BinnedEpisodes> untold_;
    QTimer timer_;
    bool acts_ = false;
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_KEEP_AHEAD_H
