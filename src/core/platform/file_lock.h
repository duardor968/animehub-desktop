#ifndef ANIMEHUB_CORE_PLATFORM_FILE_LOCK_H
#define ANIMEHUB_CORE_PLATFORM_FILE_LOCK_H

#include <QString>

#include <cstdint>

namespace animehub::platform {

// A file that one process has at a time. The system keeps the lock, not the file: it is free again
// as soon as whoever has it ends, however it ends, and the empty file left behind means nothing. It
// holds between accounts and, in a shared folder, between computers.
class FileLock final {
public:
    enum class Take {
        Taken,
        Busy,   // another process has it
        Failed, // the file cannot be made there, or nothing can be locked there: error()
    };

    explicit FileLock(QString path) : path_(std::move(path)) {}
    ~FileLock() {
        release();
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    // Never waits. Taken as well when it already is this one's.
    [[nodiscard]] Take take();
    void release();

    [[nodiscard]] const QString& path() const {
        return path_;
    }
    [[nodiscard]] const QString& error() const {
        return error_;
    }

private:
    static constexpr std::intptr_t kNone = -1;

    QString path_;
    QString error_;
    std::intptr_t file_ = kNone; // the system's handle of the file
};

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_FILE_LOCK_H
