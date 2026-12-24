#include "file_use.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace animehub::platform {
namespace {

struct CloseDirectory {
    void operator()(DIR* directory) const {
        closedir(directory);
    }
};
using Directory = std::unique_ptr<DIR, CloseDirectory>;

// What each process of this user has open; other users' cannot be read, nor play these files.
// Whether `matches` took one of those that have this file; nothing when it cannot be told.
template <class Matches>
std::optional<bool> anyProcessUsing(const struct stat& wanted, Matches matches) {
    const Directory processes(opendir("/proc"));
    if (!processes) {
        return std::nullopt;
    }
    while (const auto* process = readdir(processes.get())) {
        const std::string_view id(process->d_name);
        if (!std::ranges::all_of(id, [](unsigned char c) { return std::isdigit(c) != 0; })) {
            continue;
        }
        const auto folder = "/proc/" + std::string(id) + "/fd/";
        const Directory files(opendir(folder.c_str()));
        if (!files) {
            continue;
        }
        while (const auto* file = readdir(files.get())) {
            struct stat open{};
            if (file->d_name[0] != '.' && stat((folder + file->d_name).c_str(), &open) == 0 &&
                open.st_dev == wanted.st_dev && open.st_ino == wanted.st_ino) {
                if (matches(QString::fromLatin1(id))) {
                    return true;
                }
                break;
            }
        }
    }
    return false;
}

} // namespace

bool isFileInUse(const QString& path) {
    struct stat wanted{};
    if (stat(QFile::encodeName(path).constData(), &wanted) != 0) {
        return errno != ENOENT && errno != ENOTDIR;
    }
    return anyProcessUsing(wanted, [](const QString&) { return true; }).value_or(true);
}

QList<qint64> processesUsing(const QString& path, const QString& program) {
    QList<qint64> found;
    struct stat wanted{};
    if (stat(QFile::encodeName(path).constData(), &wanted) == 0) {
        (void)anyProcessUsing(wanted, [&](const QString& id) {
            // The kernel adds " (deleted)" to one that was replaced while it ran.
            auto name =
                QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(id))).fileName();
            if (name.endsWith(QLatin1StringView(" (deleted)"))) {
                name.chop(10);
            }
            if (name == program && id.toLongLong() != QCoreApplication::applicationPid()) {
                found.append(id.toLongLong());
            }
            return false;
        });
    }
    return found;
}

void endProcess(qint64 process) {
    ::kill(static_cast<pid_t>(process), SIGKILL);
}

} // namespace animehub::platform
