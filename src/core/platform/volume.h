#ifndef ANIMEHUB_CORE_PLATFORM_VOLUME_H
#define ANIMEHUB_CORE_PLATFORM_VOLUME_H

#include <QString>

namespace animehub::platform {

// What tells the disk `path` is on from any other one that takes its letter or its mount point:
// the serial number or the UUID its format gave it, or the address of a network folder. It is the
// same after a restart and on another port; never the letter nor the name the person gave it.
// `path` exists, and what counts is where its links lead. Empty when it cannot be asked. Any
// thread may ask.
[[nodiscard]] QString volumeId(const QString& path);

// The bytes a file takes on its disk, never more than its size: a transfer may leave holes in it.
// 0 when it is not there.
[[nodiscard]] qint64 bytesTaken(const QString& path);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_VOLUME_H
