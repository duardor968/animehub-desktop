#include "volume.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>

#include <sys/stat.h>
#include <sys/statfs.h>

#include <algorithm>
#include <cstring>

namespace animehub::platform {
using namespace Qt::StringLiterals;

namespace {

// The name udev gives the format of a block device; none in a container.
QString uuidOf(const QByteArray& device) {
    struct stat wanted{};
    if (stat(device.constData(), &wanted) != 0 || !S_ISBLK(wanted.st_mode)) {
        return {};
    }
    const QDir known(u"/dev/disk/by-uuid"_s);
    for (const auto& name : known.entryList(QDir::System | QDir::Files | QDir::NoDotAndDotDot)) {
        struct stat each{};
        if (stat(QFile::encodeName(known.filePath(name)).constData(), &each) == 0 &&
            S_ISBLK(each.st_mode) && each.st_rdev == wanted.st_rdev) {
            return name;
        }
    }
    return {};
}

// Of the file systems that take their id from their UUID; others give the number of the device.
QString formatIdOf(const QString& path) {
    constexpr quint32 kExt = 0xEF53;
    constexpr quint32 kBtrfs = 0x9123683E;
    constexpr quint32 kTmpfs = 0x01021994;
    struct statfs system{};
    if (statfs(QFile::encodeName(path).constData(), &system) != 0) {
        return {};
    }
    const auto type = static_cast<quint32>(system.f_type);
    quint64 id = 0;
    static_assert(sizeof(system.f_fsid) == sizeof(id));
    std::memcpy(&id, &system.f_fsid, sizeof(id));
    return id != 0 && (type == kExt || type == kBtrfs || type == kTmpfs) ? QString::number(id, 16)
                                                                         : QString();
}

} // namespace

Volume volumeOf(const QString& path) {
    const QStorageInfo storage(path);
    if (!QFileInfo::exists(path) || !storage.isValid()) {
        return {};
    }
    const auto type = storage.fileSystemType();
    Volume volume{.root = storage.rootPath(),
                  .temporary = type == "tmpfs" || type == "ramfs" || type == "devtmpfs"};
    // The part of the disk that is mounted here: another one is another place.
    const auto part = u':' + QString::fromUtf8(storage.subvolume());
    if (const auto uuid = uuidOf(storage.device()); !uuid.isEmpty()) {
        volume.id = u"uuid:"_s + uuid + part;
    } else if (const auto id = formatIdOf(path); !id.isEmpty()) {
        volume.id = u"id:"_s + id + part;
    } else if (!storage.device().startsWith("/dev/")) {
        // The address of a network folder; the name of a device is that of any disk put there.
        volume.id = u"device:"_s + QString::fromUtf8(type) + u':' +
                    QString::fromUtf8(storage.device()) + part;
    }
    return volume;
}

qint64 bytesTaken(const QString& path) {
    struct stat file{};
    if (stat(QFile::encodeName(path).constData(), &file) != 0) {
        return 0;
    }
    return std::min<qint64>(file.st_size, qint64{file.st_blocks} * 512);
}

} // namespace animehub::platform
