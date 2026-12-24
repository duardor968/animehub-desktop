#ifndef ANIMEHUB_CORE_PLATFORM_NATIVE_PATH_WIN_H
#define ANIMEHUB_CORE_PLATFORM_NATIVE_PATH_WIN_H

#include <QDir>
#include <QString>

#include <qt_windows.h>

namespace animehub::platform {

// A path as the functions of Windows take it, also past 260 characters ("\\?\").
inline QString nativePath(const QString& path) {
    const auto native = QDir::toNativeSeparators(QDir::cleanPath(path));
    return native.startsWith(QLatin1StringView("\\\\"))
               ? QStringLiteral("\\\\?\\UNC") + native.sliced(1)
               : QStringLiteral("\\\\?\\") + native;
}

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_NATIVE_PATH_WIN_H
