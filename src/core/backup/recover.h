#ifndef ANIMEHUB_CORE_BACKUP_RECOVER_H
#define ANIMEHUB_CORE_BACKUP_RECOVER_H

#include "backup_archive.h"

#include <QList>

#include <optional>

// The damaged libraries that restores put aside, in the folder of the copies: each one as it was
// (`library-before-restore-<id>.sqlite3` and its journal), with the settings of that moment in
// `<same name>.json`. Nothing deletes them by itself: they are all there is of that library.
// Beside the library in use, the ones kept before an update (`library.sqlite3.<why>.bak`) are read
// the same way, and so is itself when it does not open.
namespace animehub::backup {

// Where the restore called `id` puts one.
[[nodiscard]] QString asideLibrary(const QString& data, const QString& id);
[[nodiscard]] bool isAside(const QString& path);
// A library as SQLite keeps it, and not a copy of ours: one put aside, one kept before an update or
// the one in use.
[[nodiscard]] bool isLibrary(const QString& path);
// The ones kept before an update, the newest first.
[[nodiscard]] QStringList librariesBeforeUpdates(const QString& data);

struct Aside {
    QString path;
    qint64 size = 0;
    QDateTime at;
};
[[nodiscard]] QList<Aside> librariesAside(const QString& data);

// Builds in `target` a library with all that can still be read of `damaged`, which is not touched,
// and says what it holds. When nothing of it can be read, LibraryDamaged for the one in use and
// Damaged for the others: they are copies. `in_use` tells which it is; without it, its name does.
Backed<BackupManifest> recoverLibrary(const QString& damaged, const QString& target,
                                      std::stop_token stop = {},
                                      std::optional<bool> in_use = std::nullopt);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_RECOVER_H
