#ifndef ANIMEHUB_CORE_DOWNLOADS_KEEP_AHEAD_H
#define ANIMEHUB_CORE_DOWNLOADS_KEEP_AHEAD_H

#include "download_manager.h"
#include "library/library_service.h"
#include "storage/database.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <chrono>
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
// What became of a file is for stateOf() alone to say, by the disk each one was seen on (see
// KnownDisks). Only one that is not there with that disk in place was deleted. With another disk in
// its place, or none, it is away: that counts as downloaded, and the library gets it again once it
// is back. Meanwhile nothing is queued where it was. One that is lost, never seen on the disk there
// is, counts for nothing: neither downloaded nor refused. Nor does what goes to the bin leave any
// disk but its own, looked at when it goes.
//
// A video already in the work's folder under the name a download gives it is taken as it is, once
// nobody is writing it and unless the folder is also another work's.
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
        std::function<QDateTime()> now = {};
        // How often what could not be written is written again.
        std::chrono::milliseconds saveRetryInterval = std::chrono::seconds(5);
        // When a video found while it was being written is looked at again; one that did not
        // change in that time is whole. A copy may stop for a while and let the file go.
        std::chrono::milliseconds lookAgainInterval = std::chrono::seconds(30);
        // What one turn of the event loop gives to the works that changed: the window keeps its
        // pace.
        std::chrono::milliseconds turn = std::chrono::milliseconds(8);
    };

    explicit KeepAhead(Services services, QObject* parent = nullptr);
    ~KeepAhead() override; // the last chance for what could not be written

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
    // mark that sent them. Says how many files came back (`already`: those already back on disk).
    library::Stored<int> bringBack(const BinnedEpisodes& binned, bool stay = true,
                                   int* already = nullptr);
    // The trips to the bin not told yet, those of an earlier session included; told from now on.
    [[nodiscard]] QList<BinnedEpisodes> takeUntold();
    // Looks at the work once its disks answer, which is at once when they are awake, after a mark
    // by hand; `then` is given what that sent to the bin, for the notice of the mark: binned()
    // says nothing of it. Of several marks that wait, the last one is told of all.
    using Told = std::function<void(const std::optional<BinnedEpisodes>&)>;
    void lookNow(const QString& slug, Told then);
    // A trip to the bin that nobody told after all: see takeUntold().
    void leaveUntold(const BinnedEpisodes& episodes);
    // The mark was undone: what was queued since that look, and the rule no longer asks for,
    // leaves the queue as if it had never been in it. A finished video stays.
    void takeBack(const QString& slug);

    [[nodiscard]] Memory memory(const QString& slug) const;
    library::Stored<void> restore(const QString& slug, const Memory& memory);

signals:
    void ruleChanged(const QString& slug);
    // Something went to the bin by itself: see takeUntold().
    void binned(const animehub::downloads::BinnedEpisodes& episodes);

private:
    // One work with a rule, as it was the last time it was looked at.
    struct Work {
        QString title;
        std::optional<int> year;
        KeepAheadRule rule;
        QSet<double> skipped; // the person does not want it downloaded by itself
        QSet<double> kept;    // the person wants it on disk, watched or not
        QHash<double, QString> onDisk;
        QSet<QString> extraFiles;    // added to the library since snapshot(), before next look
        QHash<double, QString> away; // on a disk that was not there
        QSet<double> lost;           // named by the copy restored at this start, and not there
        bool unseen = false;         // the copy names some, and they have not been looked for yet
        QSet<double> watched;
        int known = 0; // how many episodes it has
        // Downloads AnimeHub started by itself that finished since the last look.
        QSet<double> arrived;
        // Of the downloads it asked for, and the person did not after it: those since the last
        // lookNow(), those of files that were lost, and the finished row each one replaced.
        QSet<qint64> queued;
        QSet<qint64> again;
        QHash<qint64, Task> replaced;
        // By this service, since AnimeHub started or not told yet.
        QList<library::TrashedFile> binned;
        // Watched since the bin was last thought of: some may go there, once the disks are known.
        QSet<double> finished;
        bool wanted = false;   // there may be something to queue
        bool reunited = false; // the library got files of it back, and has not been told
    };
    // A video somebody may still be writing, as it was when it was last seen to change.
    struct Growing {
        qint64 size = 0;
        QDateTime modified;
        QDateTime since; // it is whole if it stays the same for a while
    };
    using Episodes = QList<library::EpisodeState>;
    // What the library says of a work, read for many at once and in two turns: first its episodes.
    struct Reading {
        Episodes episodes;
        bool complete = false; // with the rest
        bool learnt = false;   // catchUp() has seen it
        bool asked = false;    // in the library and with a number
        bool forLater = false;
        QString title;
        std::optional<double> resume; // the episode "Continuar" plays
    };
    // A row of `maintenance` to write, or to delete with those under its name.
    struct Note {
        QString name;
        bool said = false;
    };

    void later(const QString& slug);
    // Does `act` with those of `slugs` whose disks answer, each group on its own disks so one that
    // sleeps keeps no other. Works whose paths change meanwhile stay for `retry`.
    void onceTheirDisksAnswer(const QString& what, const QStringList& slugs,
                              const std::function<void(const QStringList&)>& act,
                              const std::function<void()>& retry);
    // The files and folders of a work, and the download folder.
    [[nodiscard]] library::DiskRequests::Paths pathsOf(const QString& slug) const;
    // Where the disks of those are.
    [[nodiscard]] QString disksOf(const QString& slug) const;
    // The works that changed, a few in each turn of the event loop.
    void lookAtDue();
    void lookAtDisksChanged();
    void lookAtThese(const QStringList& slugs);
    [[nodiscard]] library::Stored<Episodes> episodesOf(const QString& slug) const;
    // Into `read_`, in a number of queries that does not depend on the works.
    library::Stored<void> readEpisodes(const QStringList& slugs);
    library::Stored<void> readEntries(const QStringList& slugs);
    library::Stored<Reading> readNow(const QString& slug);
    // Learns what became of the files of `slugs`, which have been read, and gives the library, in
    // one write, those whose disk is back. Returns the ones there was time for in `turn`.
    QStringList catchUp(const QStringList& slugs, const QElapsedTimer* turn = nullptr);
    // What the rule asks for once it has caught up. What it sent to the bin, if anything.
    std::optional<BinnedEpisodes> look(const QString& slug);
    void snapshot(Work& work, const Episodes& episodes) const;
    // The files that are no longer there. At once, not at the next look: closed in between,
    // AnimeHub would download again what the person deleted.
    void missGone(const QString& slug, Work& work, const Episodes& episodes);
    // What the person did with the files since the last look.
    void learn(const QString& slug, Work& work, const Episodes& episodes);
    // Those of the work's that were away and are there again.
    QList<library::EpisodeVideo> backWithTheirDisk(const QString& slug, Work& work,
                                                   const Episodes& episodes);
    // What became of the file at `path`: every decision about a file starts here. One that was
    // `found`, and not left by a download, is Here only once it is whole.
    [[nodiscard]] FileState stateOf(const QString& path, bool found);
    // Whether downloads may go to `folder` by themselves.
    [[nodiscard]] bool isUsable(const QString& folder);
    // Whether a download would take the place of files that are away: `directory` or a folder of
    // the work's is on another disk, or went with what it had.
    [[nodiscard]] bool wouldHide(const QString& directory, const Work& work);
    // The disks may not be the ones they were: what waited for one is looked at.
    void disksChanged();
    void disksOfChanged(const QString& slug);
    // Looks at the work again in a while: something in its folder is being written.
    void lookAgain(const QString& slug);
    void refuse(const QString& slug, Work& work, double number);
    // The episodes the rule wants on disk now, without those the person refused or left for later.
    [[nodiscard]] QList<double> wantedOf(const QString& slug, const Work& work,
                                         const Reading& reading) const;
    // Whether an episode is on disk, away or on its way. One nobody can find is not: whatever
    // became of its file, the rule goes on.
    [[nodiscard]] bool isHeld(const QString& slug, const Work& work,
                              const library::EpisodeState& episode) const;
    // Takes out of the queue `ids`, which nobody asked for but the rule.
    void withdraw(Work& work, const QList<qint64>& ids);
    // Whether the library got a video that was on disk.
    bool fill(const QString& slug, Work& work, const Reading& reading);
    // Gives the library those of `missing` that are in the work's `folder`, and leaves the rest.
    // One that is still being written leaves `missing` too: it is on its way.
    library::Stored<bool> linkPresent(const QString& slug, const QString& title,
                                      const QString& folder, QList<double>& missing, Work& work);
    // `waits` says whether some may go once their disk is there.
    std::optional<BinnedEpisodes> bin(const QString& slug, const QString& title,
                                      const Episodes& episodes, bool& waits);
    [[nodiscard]] bool mayGo(const QString& slug, const library::EpisodeState& episode,
                             const QString& directory);
    // Files that are no longer in the bin have nothing to tell.
    void forgetUntold(const QList<library::TrashedFile>& files);
    void saveUntold();
    void together(const std::function<void()>& turn);
    // Now, at the end of together() or, if the database refuses, until it takes them.
    void note(const QString& name, bool said);
    void save();
    library::Stored<void> writeNotes();
    void remember(const char* kind, const QString& slug, double number, const QString& path = {});
    void forget(const char* kind, const QString& slug, double number);
    library::Stored<void> forgetWork(const QString& slug);
    void dropNotes(const QString& slug); // of a work that starts over

    Services services_;
    QHash<QString, Work> works_;
    QSet<QString> due_;
    QSet<QString> disks_changed_;
    QHash<QString, Reading> read_; // of the works in `due_`, until they change again
    QList<BinnedEpisodes> untold_;
    QTimer timer_;
    QHash<QString, Growing> growing_;
    QSet<QString> written_; // the works with a video somebody is writing
    QTimer look_again_timer_;
    // What the database does not have yet, in the order it was said.
    QList<Note> unsaved_;
    bool untold_unsaved_ = false;
    bool took_up_ = false;     // the queue of the last time
    bool taking_back_ = false; // what leaves the queue meanwhile was not refused
    bool save_failed_ = false;
    bool holding_ = false; // together()
    QTimer save_retry_timer_;
    bool acts_ = false;
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_KEEP_AHEAD_H
