#ifndef ANIMEHUB_CORE_BACKUP_PORTABLE_H
#define ANIMEHUB_CORE_BACKUP_PORTABLE_H

#include "backup_archive.h"
#include "storage/database.h"

#include <optional>

namespace animehub::backup {

// Portable mode: a file or folder called `portable` (or `portable.txt`: Windows hides the
// extension it adds) beside the executable, or beside the AppImage, keeps the library, settings
// and caches in `data`, in that same folder. Secrets stay in the system's store.
struct Portable {
    QString folder;
    QString data;
    bool writable = false;
};

// `launcher` is the file that starts AnimeHub. Creates the data folder; nothing when there is no
// marker.
[[nodiscard]] std::optional<Portable> findPortable(const QString& launcher);

// The folder a portable AnimeHub was in at its last start, from its settings; empty in a normal
// install.
[[nodiscard]] QString portableFolder(const QString& data);
// Changes in a library what was inside the portable folder `before` to where it is now.
storage::Stored<void> relocateLibrary(storage::Database& library, const QString& before,
                                      const QString& now);

// Names this portable copy in the system's store, where it keeps its accounts: it stays the same
// when the folder moves. Empty until followPortable() gives it one.
[[nodiscard]] QString portableId(const QString& data);

// The folder may be somewhere else since the last start, on another drive letter for one: what
// the library, the queue and the settings keep inside it moves along. Call before anything opens
// the library. Returns whether it had moved; after a failure the library still names the folder of
// before, so nothing in it may be given up as lost.
Backed<bool> followPortable(const Portable& portable);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_PORTABLE_H
