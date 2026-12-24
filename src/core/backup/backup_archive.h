#ifndef ANIMEHUB_CORE_BACKUP_ARCHIVE_H
#define ANIMEHUB_CORE_BACKUP_ARCHIVE_H

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QString>

#include <expected>
#include <functional>
#include <stop_token>

namespace animehub::backup {

enum class BackupIssue {
    Cancelled,
    CannotRead,     // the file is missing or its disk fails
    NotABackup,     // some other file
    Damaged,        // cut or altered
    NewerVersion,   // written by an AnimeHub with a newer format or library schema
    CannotWrite,    // no space, no permission
    LibraryDamaged, // the library in use cannot be read
    LibraryBusy,    // another AnimeHub has it open
    FolderMissing,
    FolderUnreadable,   // it is there, and the system does not let AnimeHub look inside
    LibraryUnavailable, // the library or its settings cannot be opened now; nothing says damage
};

struct BackupError {
    BackupIssue issue = BackupIssue::CannotRead;
    QString detail;       // for the log, or the path it is about
    QString version;      // NewerVersion: the AnimeHub that wrote it
    bool mayPass = false; // SQLite's, of a file another program may hold for a moment
};

template <class T> using Backed = std::expected<T, BackupError>;

[[nodiscard]] inline std::unexpected<BackupError> failed(BackupIssue issue, QString detail = {},
                                                         QString version = {}) {
    return std::unexpected(BackupError{issue, std::move(detail), std::move(version)});
}

enum class BackupKind {
    Manual,
    Automatic,
    BeforeRestore,
    // Not a `.ahbackup`: a damaged library a restore put aside, as it was (recover.h).
    Damaged,
};

// What a copy says about itself, readable without unpacking it.
struct BackupManifest {
    BackupKind kind = BackupKind::Manual;
    QString appVersion;
    int schema = 0;
    QDateTime createdAt;
    int works = 0;        // in the library, archived ones included
    int episodesSeen = 0; // of those works
    // Equal digests: nothing a person did or sees changed between two copies.
    QByteArray digest;
    QJsonObject settings;
    bool hasSettings = true; // false: not known, so the ones in use stay
    QString folder;          // portable mode: where AnimeHub was, to follow what is inside it
    qint64 librarySize = 0;
    QByteArray librarySha256; // hex
};

// The `.ahbackup` file: "AHBACKUP", the manifest's size (32-bit big endian), the manifest (JSON),
// its SHA-256, and the library (a whole SQLite file) as zlib blocks of up to 1 MiB, each after its
// size. The manifest carries the library's size and SHA-256: a copy gives back the same library, to
// the byte, or none.

// Writes the copy next to `destination`, reads it back, and only then puts it there: a failure
// leaves whatever was at `destination`. `manifest`'s library size and hash are filled in here.
Backed<void> writeArchive(const QString& destination, BackupManifest manifest,
                          const QString& library, std::stop_token stop = {});

// Only the manifest: the library may still turn out damaged.
[[nodiscard]] Backed<BackupManifest> readManifest(const QString& path);

// Checks the whole copy and, with `library`, leaves its library there.
Backed<BackupManifest> readArchive(const QString& path, const QString& library = {},
                                   std::stop_token stop = {});

// `from` takes the place of `to` in one step, there or not; both in the same folder tree. Insists
// for a moment, as an antivirus may hold a file just written.
[[nodiscard]] bool replaceFile(const QString& from, const QString& to);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_ARCHIVE_H
