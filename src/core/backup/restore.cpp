#include "restore.h"

#include "library_copy.h"
#include "settings_copy.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QTimeZone>

#include <algorithm>
#include <chrono>

namespace animehub::backup {
namespace {

using storage::Database;
using storage::Stored;

QString stagingFolder(const QString& data) {
    return QDir(data).filePath(QStringLiteral("restore"));
}
QString stagedLibrary(const QString& data) {
    return QDir(stagingFolder(data)).filePath(QStringLiteral("library.sqlite3"));
}
QString markerPath(const QString& data) {
    return QDir(stagingFolder(data)).filePath(QStringLiteral("restore.json"));
}

// The marker first: without it the rest is rubbish that the next start removes.
bool discard(const QString& data) {
    QFile marker(markerPath(data));
    if (marker.exists() && !marker.remove())
        return false;
    QDir(stagingFolder(data)).removeRecursively();
    return true;
}

// The queue of the library in use passes to the staged one, with the works its tasks belong to:
// they go on where they were. Both files were just opened, so both have this version's schema.
Stored<void> keepQueue(Database& staged, const QString& current) {
    if (auto attached = staged.run(QStringLiteral("ATTACH DATABASE ? AS \"current\""), {current});
        !attached)
        return std::unexpected(attached.error());
    auto kept = staged.transaction([&]() -> Stored<void> {
        QStringList statements;
        for (const auto& table : queueTables()) {
            statements
                << QStringLiteral("DELETE FROM main.%1").arg(table)
                << QStringLiteral("INSERT INTO main.%1 SELECT * FROM \"current\".%1").arg(table);
        }
        // Task numbers are never used twice: a request already received names its task by them.
        statements
            << QStringLiteral("DELETE FROM main.sqlite_sequence WHERE name = 'download'")
            << QStringLiteral("INSERT INTO main.sqlite_sequence (name, seq) SELECT name, seq FROM "
                              "\"current\".sqlite_sequence WHERE name = 'download'")
            << QStringLiteral(
                   "CREATE TEMP TABLE queued AS SELECT DISTINCT slug FROM "
                   "\"current\".download WHERE slug NOT IN (SELECT slug FROM main.anime)")
            << QStringLiteral("INSERT INTO main.anime SELECT * FROM \"current\".anime WHERE slug "
                              "IN (SELECT slug FROM queued)")
            << QStringLiteral("UPDATE main.anime SET in_library = 0, archived = 0, favorite = 0, "
                              "auto_download = 0, watch_later = 0, keep_ahead = 0 WHERE slug IN "
                              "(SELECT slug FROM queued)")
            << QStringLiteral("DROP TABLE queued");
        for (const auto& statement : std::as_const(statements)) {
            if (auto done = staged.run(statement); !done)
                return std::unexpected(done.error());
        }
        return {};
    });
    if (auto detached = staged.run(QStringLiteral("DETACH DATABASE \"current\""));
        kept && !detached)
        return std::unexpected(detached.error());
    return kept;
}

struct Pending {
    BackupManifest manifest;
    QString previousCopy;
    QString asideLibrary;
};

Backed<Pending> readMarker(const QString& data) {
    QFile marker(markerPath(data));
    if (!marker.open(QIODevice::ReadOnly))
        return failed(BackupIssue::CannotRead, marker.errorString());
    const auto object = QJsonDocument::fromJson(marker.readAll()).object();
    const auto id = object.value(QStringLiteral("id")).toString();
    if (id.isEmpty())
        return failed(BackupIssue::Damaged, markerPath(data));
    const QDir copies(copiesFolder(data));
    Pending pending;
    pending.manifest.appVersion = object.value(QStringLiteral("appVersion")).toString();
    pending.manifest.createdAt = QDateTime::fromMSecsSinceEpoch(
        object.value(QStringLiteral("createdAt")).toInteger(), QTimeZone::UTC);
    pending.manifest.works = object.value(QStringLiteral("works")).toInt();
    pending.manifest.episodesSeen = object.value(QStringLiteral("episodesSeen")).toInt();
    pending.manifest.settings = object.value(QStringLiteral("settings")).toObject();
    pending.previousCopy = copies.filePath(QStringLiteral("before-restore-%1.ahbackup").arg(id));
    pending.asideLibrary =
        copies.filePath(QStringLiteral("library-before-restore-%1.sqlite3").arg(id));
    return pending;
}

// Everything before the rename that puts the staged library in place.
Backed<void> saveCurrent(const QString& data, const Pending& pending, const Checkpoint& reached) {
    const auto current = libraryPath(data);
    if (!QFileInfo::exists(current))
        return {};
    if (!QDir().mkpath(copiesFolder(data)))
        return failed(BackupIssue::CannotWrite, copiesFolder(data));
    const auto unpacked = QDir(stagingFolder(data)).filePath(QStringLiteral("previous.sqlite3"));
    Backed<BackupManifest> saved = failed(BackupIssue::LibraryDamaged);
    if (const auto library = Database::open(current)) {
        // Alone with it from here on: what the copy holds is the last thing written to it.
        const auto closed = closeJournal(**library);
        saved = closed ? copyLibrary(**library, unpacked) : std::unexpected(closed.error());
    } else if (library.error().message.contains(u"locked", Qt::CaseInsensitive)) {
        return failed(BackupIssue::LibraryBusy, library.error().message);
    }
    if (saved) {
        saved->kind = BackupKind::BeforeRestore;
        saved->settings = readSettings(settingsPath(data));
        if (auto written = writeArchive(pending.previousCopy, *saved, unpacked); !written)
            return written;
        QFile::remove(unpacked);
        reached("saved");
        const auto staged = Database::open(stagedLibrary(data));
        if (!staged)
            return failed(BackupIssue::Damaged, staged.error().message);
        if (auto kept = keepQueue(**staged, current); !kept)
            return failed(BackupIssue::CannotWrite, kept.error().message);
        if (auto closed = closeJournal(**staged); !closed)
            return closed;
        reached("queue");
        return {};
    }
    if (saved.error().issue != BackupIssue::LibraryDamaged)
        return std::unexpected(saved.error());
    // It cannot be copied nor its queue read: it is set aside as it is, its journal first, since
    // SQLite would replay one left behind over the restored library.
    for (const auto* suffix : {"-wal", "-shm", ""}) {
        const auto file = current + QLatin1StringView(suffix);
        if (QFileInfo::exists(file) &&
            !replaceFile(file, pending.asideLibrary + QLatin1StringView(suffix)))
            return failed(BackupIssue::CannotWrite, file);
    }
    reached("aside");
    return {};
}

} // namespace

QString libraryPath(const QString& data) {
    return QDir(data).filePath(QStringLiteral("library.sqlite3"));
}
QString settingsPath(const QString& data) {
    return QDir(data).filePath(QStringLiteral("settings.ini"));
}
QString copiesFolder(const QString& data) {
    return QDir(data).filePath(QStringLiteral("backups"));
}

QStringList restartArguments(QStringList arguments) {
    if (const auto token = arguments.indexOf(QStringLiteral("--post-update-verify")); token >= 0)
        arguments.remove(token, std::min<qsizetype>(2, arguments.size() - token));
    arguments.removeIf([](const QString& argument) {
        return argument == u"--tray" || argument == u"--notification" ||
               argument.compare(u"-Embedding", Qt::CaseInsensitive) == 0;
    });
    return arguments;
}

Backed<BackupManifest> stageRestore(const QString& data, const QString& copy, std::stop_token stop,
                                    const Checkpoint& reached) {
    const auto step = [&reached](const char* name) {
        if (reached)
            reached(name);
    };
    if (!discard(data) || !QDir().mkpath(stagingFolder(data)))
        return failed(BackupIssue::CannotWrite, stagingFolder(data));
    const auto give_up = [&data](BackupError error) {
        discard(data);
        return std::unexpected(std::move(error));
    };
    const auto library = stagedLibrary(data);
    auto manifest = readArchive(copy, library, stop);
    if (!manifest)
        return give_up(manifest.error());
    step("unpacked");
    // The file's own word, not the manifest's.
    const auto schema = schemaOf(library);
    if (!schema || *schema < 1)
        return give_up({BackupIssue::Damaged, QStringLiteral("not a library")});
    if (*schema > currentSchema())
        return give_up({BackupIssue::NewerVersion, QStringLiteral("schema %1").arg(*schema),
                        manifest->appVersion});
    {
        const auto staged = Database::open(library); // migrates an older one
        if (!staged)
            return give_up({BackupIssue::Damaged, staged.error().message});
        auto check = (*staged)->run(QStringLiteral("PRAGMA integrity_check"));
        if (!check || !check->next() || check->value(0).toString() != u"ok")
            return give_up({BackupIssue::Damaged, QStringLiteral("integrity check")});
        check->finish();
        for (const auto& table : queueTables()) {
            if (auto cleared = (*staged)->run(QStringLiteral("DELETE FROM %1").arg(table));
                !cleared)
                return give_up({BackupIssue::CannotWrite, cleared.error().message});
        }
        if (auto closed = closeJournal(**staged); !closed)
            return give_up(closed.error());
    }
    if (stop.stop_requested())
        return give_up({BackupIssue::Cancelled});
    step("staged");
    const QJsonObject marker{{QStringLiteral("id"), QDateTime::currentDateTime().toString(
                                                        QStringLiteral("yyyyMMdd-HHmmss"))},
                             {QStringLiteral("appVersion"), manifest->appVersion},
                             {QStringLiteral("createdAt"), manifest->createdAt.toMSecsSinceEpoch()},
                             {QStringLiteral("works"), manifest->works},
                             {QStringLiteral("episodesSeen"), manifest->episodesSeen},
                             {QStringLiteral("settings"), manifest->settings}};
    QSaveFile file(markerPath(data));
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(marker).toJson(QJsonDocument::Compact)) < 0 || !file.commit())
        return give_up({BackupIssue::CannotWrite, file.errorString()});
    step("committed");
    return manifest;
}

RestoreOutcome applyPendingRestore(const QString& data, const Checkpoint& reached) {
    if (!QFileInfo::exists(stagingFolder(data)))
        return {};
    const Checkpoint step = [&reached](const char* name) {
        if (reached)
            reached(name);
    };
    RestoreOutcome outcome;
    const auto fail = [&outcome, &data](BackupError error) {
        discard(data);
        outcome.state = RestoreOutcome::State::Failed;
        outcome.error = std::move(error);
        return outcome;
    };
    // Two AnimeHub started at once: the second waits, and finds nothing left to do.
    QLockFile lock(QDir(data).filePath(QStringLiteral("restore.lock")));
    if (!lock.tryLock(std::chrono::seconds(60)))
        return {};
    if (!QFileInfo::exists(markerPath(data))) {
        discard(data);
        return outcome;
    }
    const auto pending = readMarker(data);
    if (!pending)
        return fail(pending.error());
    outcome.restored = pending->manifest;
    // The staged library is gone from its folder once it is in place.
    const auto staged = stagedLibrary(data);
    const auto current = libraryPath(data);
    if (QFileInfo::exists(staged)) {
        auto saved = saveCurrent(data, *pending, step);
        if (saved && !replaceFile(staged, current))
            saved = failed(BackupIssue::CannotWrite, current);
        if (!saved) {
            // One set aside, now or by a start that was cut short, goes back.
            for (const auto* suffix : {"-wal", "-shm", ""}) {
                const auto file = pending->asideLibrary + QLatin1StringView(suffix);
                const auto place = current + QLatin1StringView(suffix);
                if (QFileInfo::exists(file) && !QFileInfo::exists(place))
                    (void)replaceFile(file, place);
            }
            return fail(saved.error());
        }
        step("replaced");
    }
    if (QFileInfo::exists(pending->previousCopy))
        outcome.previousCopy = pending->previousCopy;
    if (QFileInfo::exists(pending->asideLibrary))
        outcome.damagedLibrary = pending->asideLibrary;
    outcome.settingsRestored = writeSettings(settingsPath(data), pending->manifest.settings);
    step("settings");
    discard(data);
    outcome.state = RestoreOutcome::State::Restored;
    return outcome;
}

} // namespace animehub::backup
