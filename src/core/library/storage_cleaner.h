#ifndef ANIMEHUB_CORE_LIBRARY_STORAGE_CLEANER_H
#define ANIMEHUB_CORE_LIBRARY_STORAGE_CLEANER_H

#include "library_service.h"

#include <QObject>
#include <QSet>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace animehub::library {

struct CleanupRules {
    QString downloadDirectory;
    // Whether the episode has a download not finished yet.
    std::function<bool(const QString& slug, double number)> queued;
};

// What keeps a file from being cleaned as far as the library and its path say; nothing: it can go.
// The disk has the last word (a link, the bin), looked at when its turn comes.
[[nodiscard]] std::optional<Kept> keptBecause(const StoredFile& file, const CleanupRules& rules);

// An episode, however many files it has: slug, number.
using EpisodeKey = std::pair<QString, double>;

// How many episodes stay and why, one with two copies once. Of a file with several, the file.
class KeptCount {
public:
    void add(Kept reason, const StoredFile& file);
    [[nodiscard]] const std::map<Kept, int>& byReason() const {
        return by_reason_;
    }

private:
    QSet<std::pair<int, EpisodeKey>> seen_;
    std::map<Kept, int> by_reason_;
};

// A file of the cleanup in the bin, with the episode it was.
struct CleanedFile {
    QString slug;
    TrashedFile file;
};
[[nodiscard]] int episodesIn(const QList<CleanedFile>& files);

struct Cleanup {
    int count = 0; // episodes
    qint64 bytes = 0;
    QList<CleanedFile> files;
    std::map<Kept, int> kept;
    QString error; // the library did not take a change: what is left stays
};

// Moves files of watched episodes to the bin one by one, on a worker: the interface never waits
// for the disk. Each file is judged again right before its turn, by the library as it is then.
// Deleted halfway, it waits for the file under way and writes down where it ended.
class StorageCleaner final : public QObject {
    Q_OBJECT

public:
    explicit StorageCleaner(LibraryService& library, QObject* parent = nullptr);
    ~StorageCleaner() override;

    [[nodiscard]] bool busy() const {
        return job_ != nullptr;
    }
    // One at a time: nothing starts while busy.
    void clean(const QStringList& paths, CleanupRules rules);
    // Brings back the files the bin still has.
    void restore(const QList<CleanedFile>& files);
    // Ends after the file being moved; what was done stays done.
    void stop();

signals:
    void progress(int done, int total);
    void cleaned(const animehub::library::Cleanup& result);
    // `count`: episodes; `missing`: files the bin no longer has. `left`: the ones not tried,
    // stopped or after an error.
    void restored(int count, int missing, const QString& error,
                  const QList<animehub::library::CleanedFile>& left);

private:
    struct Job;
    struct Moved;

    void cleanNext();
    void restoreNext();
    void noteCleaned(const StoredFile& file, const Moved& moved);
    void noteRestored(const CleanedFile& cleaned, bool back);
    // Before what is moved of `slug`: the work before it is done.
    void follow(const QString& slug);
    void announce();

    LibraryService& library_;
    std::unique_ptr<Job> job_;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_STORAGE_CLEANER_H
