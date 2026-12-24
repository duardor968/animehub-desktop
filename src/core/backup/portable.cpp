#include "portable.h"

#include "downloads/download_repository.h"
#include "library/library_repository.h"
#include "restore.h"
#include "util/file_names.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QTemporaryFile>

namespace animehub::backup {
namespace {

const auto kFolder = QStringLiteral("portable/folder");
const auto kDownloads = QStringLiteral("downloads/directory");

} // namespace

std::optional<Portable> findPortable(const QString& launcher) {
    const QDir folder = QFileInfo(launcher).absoluteDir();
    if (!folder.exists(QStringLiteral("portable")) &&
        !folder.exists(QStringLiteral("portable.txt")))
        return std::nullopt;
    Portable portable{QDir::cleanPath(folder.absolutePath()),
                      QDir::cleanPath(folder.filePath(QStringLiteral("data")))};
    // Permissions lie on network drives and under Program Files: writing tells.
    if (QDir().mkpath(portable.data)) {
        QTemporaryFile probe(QDir(portable.data).filePath(QStringLiteral("write-XXXXXX.tmp")));
        portable.writable = probe.open();
    }
    return portable;
}

Backed<bool> followPortable(const Portable& portable) {
    QSettings settings(settingsPath(portable.data), QSettings::IniFormat);
    const auto before = settings.value(kFolder).toString();
    if (before == portable.folder)
        return false;
    if (!before.isEmpty()) {
        // At the root of a drive only its data folder is AnimeHub's.
        const bool root = QDir(before).isRoot() || QDir(portable.folder).isRoot();
        const auto from = root ? QDir(before).filePath(QStringLiteral("data")) : before;
        const auto to = root ? portable.data : portable.folder;
        if (QFileInfo::exists(libraryPath(portable.data))) {
            const auto database = storage::Database::open(libraryPath(portable.data));
            if (!database)
                return failed(BackupIssue::LibraryDamaged, database.error().message);
            library::LibraryRepository library(**database);
            downloads::DownloadRepository queue(**database);
            const auto moved = (*database)->transaction([&]() -> storage::Stored<void> {
                if (auto files = library.relocateFiles(from, to); !files)
                    return std::unexpected(files.error());
                if (auto tasks = queue.relocate(from, to); !tasks)
                    return std::unexpected(tasks.error());
                return {};
            });
            if (!moved)
                return failed(BackupIssue::CannotWrite, moved.error().message);
        }
        const auto downloads = QDir::cleanPath(settings.value(kDownloads).toString());
        if (settings.contains(kDownloads) && util::isInside(downloads, from))
            settings.setValue(kDownloads, to + downloads.mid(from.size()));
    }
    // Last: cut short before this, the next start does it again, with nothing left to move.
    settings.setValue(kFolder, portable.folder);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return failed(BackupIssue::CannotWrite, settings.fileName());
    return !before.isEmpty();
}

} // namespace animehub::backup
