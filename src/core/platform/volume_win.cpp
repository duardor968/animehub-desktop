#include "volume.h"

#include <QDir>
#include <QFileInfo>
#include <QStorageInfo>

#include <algorithm>
#include <array>

#include <qt_windows.h>

namespace animehub::platform {
namespace {

// "\\?\" takes paths past 260 characters.
QString nativeName(const QString& path) {
    const auto native =
        QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    return native.startsWith(QLatin1StringView("\\\\"))
               ? QStringLiteral("\\\\?\\UNC") + native.sliced(1)
               : QStringLiteral("\\\\?\\") + native;
}

} // namespace

Volume volumeOf(const QString& path) {
    // Opened, a junction or a disk mounted in a folder is what it leads to.
    const auto name = nativeName(path);
    const HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(name.utf16()), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    DWORD serial = 0;
    std::array<wchar_t, MAX_PATH + 1> system{};
    const bool asked = GetVolumeInformationByHandleW(file, nullptr, 0, &serial, nullptr, nullptr,
                                                     system.data(), DWORD{MAX_PATH + 1}) != 0;
    CloseHandle(file);
    if (!asked) {
        return {};
    }
    return {.id = QStringLiteral("serial:") + QString::fromWCharArray(system.data()) + u':' +
                  QString::number(serial, 16),
            .root = QStorageInfo(path).rootPath()};
}

qint64 bytesTaken(const QString& path) {
    const QFileInfo file(path);
    if (!file.exists()) {
        return 0;
    }
    const auto name = nativeName(path);
    DWORD high = 0;
    SetLastError(NO_ERROR);
    const DWORD low = GetCompressedFileSizeW(reinterpret_cast<LPCWSTR>(name.utf16()), &high);
    if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) {
        return file.size();
    }
    return std::min<qint64>(file.size(), (qint64{high} << 32) | qint64{low});
}

} // namespace animehub::platform
