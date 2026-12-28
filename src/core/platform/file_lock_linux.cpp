#include "file_lock.h"

#include <QFile>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

namespace animehub::platform {

FileLock::Take FileLock::take() {
    if (file_ != kNone) {
        return Take::Taken;
    }
    // Not for the programs AnimeHub starts: a player that outlives it would keep the lock.
    const auto path = QFile::encodeName(path_);
    // Never through a link: another account could have left one to a file that is only this one's.
    constexpr int how = O_CLOEXEC | O_NOFOLLOW;
    int file = ::open(path.constData(), O_RDWR | O_CREAT | how, 0666);
    if (file < 0 && errno == EACCES) {
        file = ::open(path.constData(), O_RDWR | how); // another's, in a folder like /tmp
    }
    if (file >= 0) {
        // For every account, whatever this one keeps from the others in its files: in a folder of
        // the network only who can write a file can lock it. Refused for one that is another's.
        (void)::fchmod(file, 0666);
    } else if (errno == EACCES) {
        // One that another account left for itself: a disk of this computer asks for no more.
        file = ::open(path.constData(), O_RDONLY | how);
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
