#ifndef ANIMEHUB_CORE_LIBRARY_STORAGE_CLEANER_H
#define ANIMEHUB_CORE_LIBRARY_STORAGE_CLEANER_H

#include "library_service.h"

#include <QObject>
#include <QSet>

#include <functional>
#include <map>
#include <memory>
#include <optional>

namespace animehub::library {

// Why the cleanup leaves a file where it is.
enum class Kept {
    Unwatched, // an episode it holds is not watched
    Shared,    // it holds several episodes, or serves several works
    Queued,    // one of its episodes is in the download queue
    Outside,   // it is not in the downloads folder
    InUse,     // a program has it open, or it cannot be moved
    Missing,   // it is not on disk
};

struct CleanupRules {
    QString downloadDirectory;
    // Whether the episode has a download not finished yet.
    std::function<bool(const QString& slug, double number)> queued;
};

// What keeps a file from being cleaned as far as the library and its path say; nothing: it can go.
// The disk has the last word (Missing, InUse), looked at when its turn comes.
[[nodiscard]] std::optional<Kept> keptBecause(const StoredFile& file, const CleanupRules& rules);

// A file of the cleanup in the bin, with the episode it was.
struct CleanedFile {
    QString slug;
    TrashedFile file;
};

struct Cleanup {
    int count = 0;
    qint64 bytes = 0;
    QList<CleanedFile> files;
    std::map<Kept, int> kept;
    QString error; // the library did not take a change: what is left stays
};

// Moves files of watched episodes to the bin one by one, on a worker: the interface never waits
// for the disk. Each file is judged again right before its turn, by the library as it is then.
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

signals:
    void progress(int done, int total);
    void cleaned(const animehub::library::Cleanup& result);
    void restored(int count, int missing, const QString& error);

private:
    struct Job;

    void cleanNext();
    void restoreNext();
    void leaveFolder(const QString& folder);
    void announce();

    LibraryService& library_;
    std::unique_ptr<Job> job_;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_STORAGE_CLEANER_H
