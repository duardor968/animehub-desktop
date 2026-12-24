#include "backup_archive.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QThread>
#include <QtEndian>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <system_error>

namespace animehub::backup {
namespace {

constexpr QByteArrayView kMagic("AHBACKUP");
constexpr int kFormat = 1;
constexpr quint32 kMaxManifest = 1024 * 1024;
constexpr qint64 kBlock = 1024 * 1024;
constexpr quint32 kMaxPackedBlock = 2 * 1024 * 1024; // zlib never grows a block this much
constexpr qsizetype kSha256Size = 32;

QString kindKey(BackupKind kind) {
    switch (kind) {
    case BackupKind::Manual:
        return QStringLiteral("manual");
    case BackupKind::Automatic:
        return QStringLiteral("automatic");
    case BackupKind::BeforeRestore:
        return QStringLiteral("before-restore");
    case BackupKind::Damaged:
        break; // never written
    }
    return {};
}

QByteArray manifestJson(const BackupManifest& manifest) {
    return QJsonDocument(
               QJsonObject{
                   {QStringLiteral("format"), kFormat},
                   {QStringLiteral("kind"), kindKey(manifest.kind)},
                   {QStringLiteral("appVersion"), manifest.appVersion},
                   {QStringLiteral("schema"), manifest.schema},
                   {QStringLiteral("createdAt"),
                    manifest.createdAt.toUTC().toString(Qt::ISODateWithMs)},
                   {QStringLiteral("works"), manifest.works},
                   {QStringLiteral("episodesSeen"), manifest.episodesSeen},
                   {QStringLiteral("digest"), QString::fromLatin1(manifest.digest)},
                   {QStringLiteral("settings"), manifest.settings},
                   {QStringLiteral("folder"), manifest.folder},
                   {QStringLiteral("librarySize"), manifest.librarySize},
                   {QStringLiteral("librarySha256"), QString::fromLatin1(manifest.librarySha256)},
               })
        .toJson(QJsonDocument::Compact);
}

Backed<BackupManifest> parseManifest(const QByteArray& json) {
    const auto object = QJsonDocument::fromJson(json).object();
    BackupManifest manifest;
    manifest.appVersion = object.value(QStringLiteral("appVersion")).toString();
    const int format = object.value(QStringLiteral("format")).toInt();
    if (format > kFormat)
        return failed(BackupIssue::NewerVersion, QStringLiteral("format %1").arg(format),
                      manifest.appVersion);
    const auto kind = object.value(QStringLiteral("kind")).toString();
    manifest.kind = kind == kindKey(BackupKind::Automatic)       ? BackupKind::Automatic
                    : kind == kindKey(BackupKind::BeforeRestore) ? BackupKind::BeforeRestore
                                                                 : BackupKind::Manual;
    manifest.schema = object.value(QStringLiteral("schema")).toInt();
    manifest.createdAt = QDateTime::fromString(object.value(QStringLiteral("createdAt")).toString(),
                                               Qt::ISODateWithMs);
    manifest.works = object.value(QStringLiteral("works")).toInt();
    manifest.episodesSeen = object.value(QStringLiteral("episodesSeen")).toInt();
    manifest.digest = object.value(QStringLiteral("digest")).toString().toLatin1();
    manifest.settings = object.value(QStringLiteral("settings")).toObject();
    manifest.folder = object.value(QStringLiteral("folder")).toString();
    manifest.librarySize = object.value(QStringLiteral("librarySize")).toInteger();
    manifest.librarySha256 = object.value(QStringLiteral("librarySha256")).toString().toLatin1();
    if (format < 1 || manifest.schema < 1 || !manifest.createdAt.isValid() ||
        manifest.librarySize < 1 || manifest.librarySha256.size() != 2 * kSha256Size)
        return failed(BackupIssue::Damaged, QStringLiteral("incomplete manifest"));
    return manifest;
}

// Exactly `size` bytes; a shorter file is a cut one, unless reading it fails.
Backed<QByteArray> take(QFile& file, qint64 size) {
    auto bytes = file.read(size);
    if (file.error() != QFileDevice::NoError)
        return failed(BackupIssue::CannotRead, file.errorString());
    if (bytes.size() != size)
        return failed(BackupIssue::Damaged, QStringLiteral("cut short"));
    return bytes;
}

Backed<quint32> takeSize(QFile& file) {
    const auto bytes = take(file, sizeof(quint32));
    if (!bytes)
        return std::unexpected(bytes.error());
    return qFromBigEndian<quint32>(bytes->constData());
}

QByteArray sized(const QByteArray& bytes) {
    QByteArray size(sizeof(quint32), Qt::Uninitialized);
    qToBigEndian(static_cast<quint32>(bytes.size()), size.data());
    return size + bytes;
}

Backed<BackupManifest> takeManifest(QFile& file) {
    if (!file.open(QIODevice::ReadOnly))
        return failed(BackupIssue::CannotRead, file.errorString());
    const auto magic = file.read(kMagic.size());
    if (file.error() != QFileDevice::NoError)
        return failed(BackupIssue::CannotRead, file.errorString());
    if (magic != kMagic)
        return failed(BackupIssue::NotABackup, file.fileName());
    const auto size = takeSize(file);
    if (!size)
        return std::unexpected(size.error());
    if (*size > kMaxManifest)
        return failed(BackupIssue::Damaged, QStringLiteral("manifest size"));
    const auto json = take(file, *size);
    if (!json)
        return std::unexpected(json.error());
    const auto hash = take(file, kSha256Size);
    if (!hash)
        return std::unexpected(hash.error());
    if (*hash != QCryptographicHash::hash(*json, QCryptographicHash::Sha256))
        return failed(BackupIssue::Damaged, QStringLiteral("manifest hash"));
    return parseManifest(*json);
}

} // namespace

bool replaceFile(const QString& from, const QString& to) {
    using namespace std::chrono_literals;
    const QDeadlineTimer limit(3s);
    std::error_code error;
    while (true) {
        std::filesystem::rename(QFileInfo(from).filesystemFilePath(),
                                QFileInfo(to).filesystemFilePath(), error);
        if (!error)
            return true;
        if (limit.hasExpired() || !QFileInfo::exists(from))
            return false;
        QThread::sleep(50ms);
    }
}

Backed<void> writeArchive(const QString& destination, BackupManifest manifest,
                          const QString& library, std::stop_token stop) {
    QFile source(library);
    if (!source.open(QIODevice::ReadOnly))
        return failed(BackupIssue::CannotRead, source.errorString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&source))
        return failed(BackupIssue::CannotRead, source.errorString());
    manifest.librarySize = source.size();
    manifest.librarySha256 = hash.result().toHex();
    if (!source.seek(0))
        return failed(BackupIssue::CannotRead, source.errorString());

    const auto written = destination + QStringLiteral(".tmp");
    QSaveFile out(written); // flushed to the disk when it is committed
    if (!out.open(QIODevice::WriteOnly))
        return failed(BackupIssue::CannotWrite, out.errorString());
    const auto json = manifestJson(manifest);
    out.write(kMagic.data(), kMagic.size());
    out.write(sized(json));
    out.write(QCryptographicHash::hash(json, QCryptographicHash::Sha256));
    while (!source.atEnd()) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        const auto block = source.read(kBlock);
        if (block.isEmpty())
            return failed(BackupIssue::CannotRead, source.errorString());
        out.write(sized(qCompress(block)));
        if (out.error() != QFileDevice::NoError)
            return failed(BackupIssue::CannotWrite, out.errorString());
    }
    if (!out.commit())
        return failed(BackupIssue::CannotWrite, out.errorString());

    const auto discard = [&written](BackupError error) {
        QFile::remove(written);
        return std::unexpected(std::move(error));
    };
    if (const auto whole = readArchive(written, {}, stop); !whole)
        return discard(whole.error().issue == BackupIssue::Cancelled
                           ? whole.error()
                           : BackupError{BackupIssue::CannotWrite, whole.error().detail});
    if (!replaceFile(written, destination))
        return discard({BackupIssue::CannotWrite, destination});
    return {};
}

Backed<BackupManifest> readManifest(const QString& path) {
    QFile file(path);
    return takeManifest(file);
}

Backed<BackupManifest> readArchive(const QString& path, const QString& library,
                                   std::stop_token stop) {
    QFile file(path);
    auto manifest = takeManifest(file);
    if (!manifest)
        return manifest;
    QSaveFile out(library);
    if (!library.isEmpty() && !out.open(QIODevice::WriteOnly))
        return failed(BackupIssue::CannotWrite, out.errorString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (qint64 left = manifest->librarySize; left > 0;) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        const auto size = takeSize(file);
        if (!size)
            return std::unexpected(size.error());
        if (*size <= sizeof(quint32) || *size > kMaxPackedBlock)
            return failed(BackupIssue::Damaged, QStringLiteral("block size"));
        const auto packed = take(file, *size);
        if (!packed)
            return std::unexpected(packed.error());
        // qUncompress() reserves what the block's first bytes declare.
        const auto declared = qFromBigEndian<quint32>(packed->constData());
        if (declared == 0 || declared > std::min(kBlock, left))
            return failed(BackupIssue::Damaged, QStringLiteral("block content"));
        const auto block = qUncompress(*packed);
        if (block.size() != declared)
            return failed(BackupIssue::Damaged, QStringLiteral("block content"));
        hash.addData(block);
        left -= block.size();
        if (!library.isEmpty() && out.write(block) != block.size())
            return failed(BackupIssue::CannotWrite, out.errorString());
    }
    if (!file.atEnd() || hash.result().toHex() != manifest->librarySha256)
        return failed(BackupIssue::Damaged, QStringLiteral("library hash"));
    if (!library.isEmpty() && !out.commit())
        return failed(BackupIssue::CannotWrite, out.errorString());
    return manifest;
}

} // namespace animehub::backup
