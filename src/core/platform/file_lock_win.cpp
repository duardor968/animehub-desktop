#include "file_lock.h"

#include "native_path_win.h"

namespace animehub::platform {

FileLock::Take FileLock::take() {
    if (file_ != kNone) {
        return Take::Taken;
    }
    // Not shared for deleting: another file in its place would be another lock.
    const HANDLE file = CreateFileW(
        reinterpret_cast<LPCWSTR>(nativePath(path_).utf16()), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const auto code = GetLastError();
        error_ = qt_error_string(static_cast<int>(code));
        return code == ERROR_SHARING_VIOLATION ? Take::Busy : Take::Failed;
    }
    OVERLAPPED at{};
    if (LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at) ==
        FALSE) {
        const auto code = GetLastError();
        error_ = qt_error_string(static_cast<int>(code));
        CloseHandle(file);
        return code == ERROR_LOCK_VIOLATION || code == ERROR_IO_PENDING ? Take::Busy : Take::Failed;
    }
    file_ = reinterpret_cast<std::intptr_t>(file);
    return Take::Taken;
}

void FileLock::release() {
    if (file_ != kNone) {
        const auto file = reinterpret_cast<HANDLE>(file_);
        // Closing the file frees it too, but not always at once.
        OVERLAPPED at{};
        UnlockFileEx(file, 0, 1, 0, &at);
        CloseHandle(file);
        file_ = kNone;
    }
}

} // namespace animehub::platform
