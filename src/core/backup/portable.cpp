#include "portable.h"

#include "downloads/download_repository.h"
#include "file_search.h"
#include "library/library_repository.h"
#include "library_copy.h"
#include "restore.h"
#include "settings_copy.h"
#include "util/file_names.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QTemporaryFile>
#include <QUuid>

#include <chrono>

namespace animehub::backup {
namespace {

const auto kFolder = QStringLiteral("portable/folder");
const auto kId = QStringLiteral("portable/id");
const auto kDownloads = QStringLiteral("downloads/directory");

// At the root of a drive only its data folder is AnimeHub's.
std::pair<QString, QString> moved(const QString& before, const QString& now) {
    if (!QDir(before).isRoot() && !QDir(now).isRoot())
        return {before, now};
    return {QDir(before).filePath(QStringLiteral("data")),
            QDir(now).filePath(QStringLiteral("data"))};
}

} // namespace

QString portableFolder(const QString& data) {
    return QSettings(settingsPath(data), QSettings::IniFormat).value(kFolder).toString();
}

QString portableId(const QString& data) {
    return QSettings(settingsPath(data), QSettings::IniFormat).value(kId).toString();
}

storage::Stored<void> relocateLibrary(storage::Database& library, const QString& before,
                                      const QString& now) {
    const auto [from, to] = moved(before, now);
    library::LibraryRepository files(library);
    downloads::DownloadRepository queue(library);
    return library.transaction([&]() -> storage::Stored<void> {
        if (auto links = files.relocateFiles(from, to); !links)
            return std::unexpected(links.error());
        if (auto tasks = queue.relocate(from, to); !tasks)
            return std::unexpected(tasks.error());
        return {};
    });
}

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
    using namespace std::chrono_literals;
    // Held by another program, it would look like a first start.
    if (const auto readable = readSettings(settingsPath(portable.data)); !readable)
        return std::unexpected(readable.error());
    QSettings settings(settingsPath(portable.data), QSettings::IniFormat);
    const auto before = settings.value(kFolder).toString();
    if (before == portable.folder && settings.contains(kId))
        return false;
    if (!settings.contains(kId))
        settings.setValue(kId, QUuid::createUuid().toString(QUuid::Id128));
    const bool has_moved = !before.isEmpty() && before != portable.folder;
    if (has_moved) {
        const auto [from, to] = moved(before, portable.folder);
        if (QFileInfo::exists(libraryPath(portable.data))) {
            const auto relocated = withLibrary(
                libraryPath(portable.data), 5s, [&](storage::Database& library) -> Backed<void> {
                    if (auto done = relocateLibrary(library, before, portable.folder); !done)
                        return failed(issueOf(done.error()), done.error());
                    return {};
                });
            if (!relocated)
                return std::unexpected(relocated.error());
        }
        if (auto done = relocateRecords(portable.data, from, to); !done)
            return std::unexpected(done.error());
        const auto downloads = QDir::cleanPath(settings.value(kDownloads).toString());
        if (settings.contains(kDownloads) && util::isInside(downloads, from))
            settings.setValue(kDownloads, to + downloads.mid(from.size()));
    }
    // Last: cut short before this, the next start does it again. What it already moved is no longer
    // under the old folder, unless the new one is inside it: those paths would go one folder too
    // far, and their videos would have to be looked for from Ajustes.
    settings.setValue(kFolder, portable.folder);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return failed(BackupIssue::CannotWrite, settings.fileName());
    return has_moved;
}

} // namespace animehub::backup
