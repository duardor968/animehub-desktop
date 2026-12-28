#include "file_lock.h"

#include <QFile>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>

namespace animehub::platform {

FileLock::Take FileLock::take() {
    if (file_ != kNone) {
        return Take::Taken;
    }
    // Not for the programs AnimeHub starts: a player that outlives it would keep the lock.
    const auto path = QFile::encodeName(path_);
    int file = ::open(path.constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (file < 0 && errno == EACCES) {
        file = ::open(path.constData(), O_RDONLY | O_CLOEXEC); // one that root left is as good
    }
    if (file < 0) {
        error_ = qt_error_string(errno);
        return Take::Failed;
    }
    if (::flock(file, LOCK_EX | LOCK_NB) != 0) {
        const int code = errno;
        error_ = qt_error_string(code);
        ::close(file);
        return code == EWOULDBLOCK || code == EINTR ? Take::Busy : Take::Failed;
    }
    file_ = file;
    return Take::Taken;
}

void FileLock::release() {
    if (file_ != kNone) {
        ::close(static_cast<int>(file_));
        file_ = kNone;
    }
}

} // namespace animehub::platform
