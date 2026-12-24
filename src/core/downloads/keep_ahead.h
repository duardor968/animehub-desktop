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
// The number is `anime.keep_ahead`. The rest has no column of its own yet and lives in
// `maintenance`, a row each with the time it was said: `keep_ahead.bin/<slug>`,
// `keep_ahead.skip/<slug>/<episode>` and `keep_ahead.keep/<slug>/<episode>`.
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

    // Reads the rules. With `acts` false (a profile without transfers) they are only shown.
    // Call it before anything may change the files on disk.
    void start(bool acts = true);

    [[nodiscard]] KeepAheadRule rule(const QString& slug) const;
    // Asked for anew, a work starts with nothing refused; turned off, it forgets everything.
    library::Stored<void> setRule(const QString& slug, KeepAheadRule rule);
    // Undoes a trip to the bin; those episodes stay from then on. Says how many files came back.
    library::Stored<int> bringBack(const BinnedEpisodes& binned);

signals:
    void ruleChanged(const QString& slug);
    void binned(const animehub::downloads::BinnedEpisodes& episodes);

private:
    // One work with a rule, as it was the last time it was looked at.
    struct Work {
        KeepAheadRule rule;
        QSet<double> skipped; // the person does not want it downloaded by itself
        QSet<double> kept;    // the person wants it on disk, watched or not
        QSet<double> onDisk;
        QSet<double> watched;
        int known = 0; // how many episodes it has
        // Downloads AnimeHub started by itself that finished since the last look.
        QSet<double> arrived;
        QList<library::TrashedFile> binned; // by this service, since AnimeHub started
        bool wanted = false;                // the rule was just set
    };
    using Episodes = QList<library::EpisodeRecord>;

    void later(const QString& slug);
    void look(const QString& slug);
    void snapshot(Work& work, const Episodes& episodes) const;
    // What the person did with the files since the last look.
    void learn(const QString& slug, Work& work, const Episodes& episodes);
    void fill(const QString& slug, const QString& title, api::Audio audio, Work& work,
              const Episodes& episodes);
    void bin(const QString& slug, const QString& title, const Episodes& episodes);
    [[nodiscard]] bool mayGo(const QString& slug, const library::EpisodeRecord& episode,
                             const QString& directory) const;
    void remember(const char* kind, const QString& slug, double number);
    void forget(const char* kind, const QString& slug, double number);
    library::Stored<void> forgetWork(const QString& slug);

    Services services_;
    QHash<QString, Work> works_;
    QSet<QString> due_;
    QTimer timer_;
    bool acts_ = false;
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_KEEP_AHEAD_H
