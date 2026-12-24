#include "trash.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace animehub::platform {

// Qt follows the freedesktop.org trash: the file goes to <trash>/files and where it came from
// to <trash>/info/<name>.trashinfo, which the desktop's file manager lists.
// Without a limit: a trash here is as large as its disk.
std::expected<QString, TrashProblem> moveToTrash(const QString& path, qint64 /*beside*/) {
    QString trash_path;
    if (!QFile::moveToTrash(path, &trash_path)) {
        // Free to go, it was its disk that had no place for it.
        return std::unexpected(QFileInfo(QFileInfo(path).absolutePath()).isWritable()
                                   ? TrashProblem::NoBin
                                   : TrashProblem::Refused);
    }
    return trash_path;
}

bool restoreFromTrash(const QString& trash_path, const QString& path) {
    if (!QFile::rename(trash_path, path)) {
        return false;
    }
    // Its .trashinfo would otherwise stay listed in the trash with nothing behind it.
    const QFileInfo data(trash_path);
    if (QDir trash = data.dir(); trash.dirName() == u"files" && trash.cdUp()) {
        QFile::remove(trash.filePath(QStringLiteral("info/") + data.fileName() +
                                     QStringLiteral(".trashinfo")));
    }
    return true;
}

} // namespace animehub::platform
