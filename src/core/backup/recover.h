#ifndef ANIMEHUB_CORE_BACKUP_RECOVER_H
#define ANIMEHUB_CORE_BACKUP_RECOVER_H

#include "backup_archive.h"

#include <QList>

// The damaged libraries that restores put aside, in the folder of the copies: each one as it was
// (`library-before-restore-<id>.sqlite3` and its journal), with the settings of that moment in
// `<same name>.json`. Nothing deletes them by itself: they are all there is of that library.
namespace animehub::backup {

// Where the restore called `id` puts one.
[[nodiscard]] QString asideLibrary(const QString& data, const QString& id);
[[nodiscard]] bool isAside(const QString& path);

struct Aside {
    QString path;
    qint64 size = 0;
    QDateTime at;
};
[[nodiscard]] QList<Aside> librariesAside(const QString& data);

// Builds in `target` a library with all that can still be read of `damaged`, which is not touched,
// and says what it holds. LibraryDamaged when nothing of it can be read.
Backed<BackupManifest> recoverLibrary(const QString& damaged, const QString& target,
                                      std::stop_token stop = {});

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_RECOVER_H
