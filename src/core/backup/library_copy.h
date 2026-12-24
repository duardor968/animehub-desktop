#ifndef ANIMEHUB_CORE_BACKUP_LIBRARY_COPY_H
#define ANIMEHUB_CORE_BACKUP_LIBRARY_COPY_H

#include "backup_archive.h"
#include "storage/database.h"

#include <QDeadlineTimer>
#include <QStringList>
#include <QThread>

#include <chrono>
#include <optional>
#include <type_traits>

namespace animehub::backup {

// The download queue: its tasks point at this PC's folders and at what its engines have half done.
// A restore leaves the one in use as it is.
[[nodiscard]] const QStringList& queueTables();
// Takes out of a library what never travels in a copy: the queue, and what other services were
// told, which would be sent again. The list is one, in library_copy.cpp; what this library does
// not have is skipped.
storage::Stored<void> leaveOutWhatStays(const storage::Database& library);

// What an error with the library in use means. Only what SQLite says about its content is damage:
// a full disk or a file another program holds pass, and nothing is decided on them.
[[nodiscard]] BackupIssue issueOf(const storage::StorageError& error);
// An error of SQLite's, as `issue`.
[[nodiscard]] std::unexpected<BackupError> failed(BackupIssue issue,
                                                  const storage::StorageError& error);
// Opens the library in use.
Backed<std::unique_ptr<storage::Database>> openLibrary(const QString& library);
// Opens a library and does `work` with it, and all of it again for `patience` while another program
// may have it. One that takes it or lets it go halfway makes SQLite fail at whatever it was doing,
// not only as busy, and leaves a connection that may be of no more use.
template <class Work>
std::invoke_result_t<Work, storage::Database&>
withLibrary(const QString& library, std::chrono::milliseconds patience, const Work& work) {
    const QDeadlineTimer limit(patience);
    while (true) {
        const auto opened = openLibrary(library);
        auto done = opened ? work(**opened) : std::unexpected(opened.error());
        if (done || !done.error().mayPass || limit.hasExpired())
            return done;
        QThread::sleep(std::chrono::milliseconds(100));
    }
}

// The newest library schema this AnimeHub knows.
[[nodiscard]] int currentSchema();
// The schema of a library file that nobody has open; nothing when it is not one.
[[nodiscard]] std::optional<int> schemaOf(const QString& library);
// Whether a library file has exactly the tables, indexes and the rest that AnimeHub makes for that
// schema. Another one could lack what the app reads, or carry triggers that run in it.
[[nodiscard]] Backed<bool> hasOurTables(const QString& library, int schema);

// Whether there is a library that cannot be read any more; not one that is only busy, forbidden or
// written by a newer AnimeHub. Nobody else may have it open.
[[nodiscard]] bool isDamaged(const QString& library);

// Leaves at `target` the library as it is at this moment, without what stays, while others go on
// reading and writing it; the manifest says what it holds. `library` may be the one in use.
Backed<BackupManifest> copyLibrary(const storage::Database& library, const QString& target);
// Counts what a library holds.
storage::Stored<BackupManifest> describeLibrary(const storage::Database& library);

// Leaves the library in one file, with no journal beside it. Only whoever has it alone can: while
// others keep it open it insists for `patience` and gives up as LibraryBusy.
Backed<void> closeJournal(const storage::Database& library,
                          std::chrono::milliseconds patience = std::chrono::seconds(5));

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_LIBRARY_COPY_H
