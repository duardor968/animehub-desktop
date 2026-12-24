#include "file_use.h"

#include <QFile>

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <memory>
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

} // namespace

bool isFileInUse(const QString& path) {
    struct stat wanted{};
    if (stat(QFile::encodeName(path).constData(), &wanted) != 0) {
        return errno != ENOENT && errno != ENOTDIR;
    }
    // What each process of this user has open; other users' cannot be read, nor play these files.
    const Directory processes(opendir("/proc"));
    if (!processes) {
        return true;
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
                return true;
            }
        }
    }
    return false;
}

} // namespace animehub::platform
