#ifndef ANIMEHUB_CORE_BACKUP_PORTABLE_H
#define ANIMEHUB_CORE_BACKUP_PORTABLE_H

#include "backup_archive.h"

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

// The folder may be somewhere else since the last start, on another drive letter for one: what
// the library, the queue and the settings keep inside it moves along. Call before anything opens
// the library. Returns whether it had moved.
Backed<bool> followPortable(const Portable& portable);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_PORTABLE_H
