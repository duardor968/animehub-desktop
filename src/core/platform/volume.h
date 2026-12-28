#ifndef ANIMEHUB_CORE_PLATFORM_VOLUME_H
#define ANIMEHUB_CORE_PLATFORM_VOLUME_H

#include <QString>

namespace animehub::platform {

// The disk a path is on.
struct Volume {
    // What tells it from any other one that takes its letter or its mount point: the serial number
    // or the UUID its format gave it, or the address of a network folder. It is the same after a
    // restart and on another port; never the letter nor the name the person or the system gave it.
    // Empty when it cannot be asked, or does not say it.
    QString id;
    QString root;           // its letter or its mount point
    bool temporary = false; // in memory: gone at the next start of the computer
};

// `path` exists, and what counts is where its links lead. Any thread may ask.
[[nodiscard]] Volume volumeOf(const QString& path);

// The bytes a file takes on its disk, never more than its size: a transfer may leave holes in it.
// 0 when it is not there.
[[nodiscard]] qint64 bytesTaken(const QString& path);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_VOLUME_H
