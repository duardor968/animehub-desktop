#ifndef ANIMEHUB_CORE_BACKUP_LIBRARY_COPY_H
#define ANIMEHUB_CORE_BACKUP_LIBRARY_COPY_H

#include "backup_archive.h"
#include "storage/database.h"

#include <QStringList>

#include <optional>

namespace animehub::backup {

// What belongs to this PC in the library file: the download queue, whose tasks point at this PC's
// folders and at what its engines have half done. Copies never carry it, and a restore leaves the
// one in use as it is.
[[nodiscard]] const QStringList& queueTables();

// The newest library schema this AnimeHub knows.
[[nodiscard]] int currentSchema();
// The schema of a library file that nobody has open; nothing when it is not one.
[[nodiscard]] std::optional<int> schemaOf(const QString& library);

// Whether there is a library that cannot be read any more; not one that is only busy, forbidden or
// written by a newer AnimeHub. Nobody else may have it open.
[[nodiscard]] bool isDamaged(const QString& library);

// Leaves at `target` the library as it is at this moment, without the queue, while others go on
// reading and writing it; the manifest says what it holds. `library` may be the one in use.
Backed<BackupManifest> copyLibrary(const storage::Database& library, const QString& target);

// Leaves the library in one file, with no journal beside it. Only whoever has it alone can: while
// others keep it open it insists for some seconds and gives up as LibraryBusy.
Backed<void> closeJournal(const storage::Database& library);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_LIBRARY_COPY_H
