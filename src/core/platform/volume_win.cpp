#include "volume.h"

#include "native_path_win.h"

#include <QFileInfo>
#include <QStorageInfo>

#include <algorithm>
#include <array>

namespace animehub::platform {
namespace {

// The server and the share of a network folder, whatever its letter; empty for what is not one.
QString shareOf(HANDLE file) {
    std::array<wchar_t, 32768> name{};
    const auto size = GetFinalPathNameByHandleW(file, name.data(), DWORD{name.size()}, 0);
    const auto path = size < name.size() ? QString::fromWCharArray(name.data(), size) : QString();
    constexpr QLatin1StringView kUnc("\\\\?\\UNC\\");
    return path.startsWith(kUnc) ? path.sliced(kUnc.size()).section(u'\\', 0, 1).toLower()
                                 : QString();
}

} // namespace

Volume volumeOf(const QString& path) {
    // Opened, a junction or a disk mounted in a folder is what it leads to.
    const auto name = nativePath(QFileInfo(path).absoluteFilePath());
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
    // Some network folders have no serial number: they are where they are.
    const auto share = asked && serial == 0 ? shareOf(file) : QString();
    CloseHandle(file);
    if (!asked) {
        return {};
    }
    Volume volume{.root = QStorageInfo(path).rootPath()};
    if (serial != 0) {
        volume.id = QStringLiteral("serial:") + QString::fromWCharArray(system.data()) + u':' +
                    QString::number(serial, 16);
    } else if (!share.isEmpty()) {
        volume.id = QStringLiteral("share:") + share;
    }
    return volume;
}

qint64 bytesTaken(const QString& path) {
    const QFileInfo file(path);
    if (!file.exists()) {
        return 0;
    }
    const auto name = nativePath(QFileInfo(path).absoluteFilePath());
    DWORD high = 0;
    SetLastError(NO_ERROR);
    const DWORD low = GetCompressedFileSizeW(reinterpret_cast<LPCWSTR>(name.utf16()), &high);
    if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) {
        return file.size();
    }
    return std::min<qint64>(file.size(), (qint64{high} << 32) | qint64{low});
}

} // namespace animehub::platform
