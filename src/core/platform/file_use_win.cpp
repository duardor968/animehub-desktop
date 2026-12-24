#include "file_use.h"

#include <QDir>

#include <qt_windows.h>

namespace animehub::platform {

bool isFileInUse(const QString& path) {
    // Asked for alone: Windows refuses while anybody else has it open, whatever they share.
    const auto native = QDir::toNativeSeparators(QDir::cleanPath(path));
    // "\\?\" takes paths past 260 characters.
    const auto name = native.startsWith(QLatin1StringView("\\\\"))
                          ? QStringLiteral("\\\\?\\UNC") + native.sliced(1)
                          : QStringLiteral("\\\\?\\") + native;
    const HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(name.utf16()), GENERIC_READ, 0,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
    }
    CloseHandle(file);
    return false;
}

} // namespace animehub::platform
