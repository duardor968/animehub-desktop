#include "restore.h"

#include "file_search.h"
#include "library_copy.h"
#include "portable.h"
#include "recover.h"
#include "settings_copy.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QSettings>
#include <QThread>
#include <QTimeZone>

#include <algorithm>
#include <array>
#include <chrono>

namespace animehub::backup {
namespace {

using storage::Database;
using storage::Stored;

// How long a start waits for a library that another program holds.
constexpr std::chrono::seconds kPatience{5};
// And how much of it goes in one attempt to be alone with it, before opening it again.
constexpr std::chrono::seconds kAttempt{1};

QString stagingFolder(const QString& data) {
    return QDir(data).filePath(QStringLiteral("restore"));
}
QString stagedLibrary(const QString& data) {
    return QDir(stagingFolder(data)).filePath(QStringLiteral("library.sqlite3"));
}
QString markerPath(const QString& data) {
    return QDir(stagingFolder(data)).filePath(QStringLiteral("restore.json"));
}

// The restore that was seen to its end last: were its marker to stay, it is not done again. `kAny`
// after one that failed, whose marker may be as impossible to read as to remove.
const auto kDone = QStringLiteral("restore/done");
const auto kAny = QStringLiteral("any");

// What SQLite keeps beside a library, and would put over the one that takes its place.
constexpr std::array kJournals{"-wal", "-shm", "-journal"};

// Tries `attempt` for a moment: an antivirus or a sync program may hold a file just written.
bool insist(const std::function<bool()>& attempt) {
    using namespace std::chrono_literals;
    const QDeadlineTimer limit(3s);
    while (!attempt()) {
        if (limit.hasExpired())
            return false;
        QThread::sleep(50ms);
    }
    return true;
}

// Whether what `restore/done` says stays written.
bool noteDone(const QString& data, const QString& id) {
    QSettings settings(settingsPath(data), QSettings::IniFormat);
    if (id.isEmpty())
        settings.remove(kDone);
    else
        settings.setValue(kDone, id);
    settings.sync();
    return settings.status() == QSettings::NoError;
}

// The marker first: without it the rest is rubbish that the next start removes.
bool discard(const QString& data) {
    QFile marker(markerPath(data));
    if (!insist([&marker] { return !marker.exists() || marker.remove(); }))
        return false;
    QDir(stagingFolder(data)).removeRecursively();
    return true;
}

// What the library in use has of this PC passes to the staged one. The queue, with the works its
// tasks belong to: they go on where they were. The AniList session, with the works whose changes
// were agreed and not sent yet, as long as they are still told to the same ones there. Both files
// were just opened, so both have this version's schema.
Stored<void> keepWhatStays(Database& staged, const QString& current) {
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
            << QStringLiteral("DROP TABLE queued")
            << QStringLiteral("DELETE FROM main.anilist_account")
            << QStringLiteral(
                   "INSERT INTO main.anilist_account SELECT * FROM \"current\".anilist_account")
            // One the copy knows nothing of goes with what AniList calls it.
            << QStringLiteral(
                   "CREATE TEMP TABLE agreed AS SELECT slug, slug NOT IN (SELECT slug FROM "
                   "main.anilist_match) AS unknown FROM \"current\".anilist_pending WHERE slug IN "
                   "(SELECT slug FROM main.anime WHERE in_library = 1)")
            << QStringLiteral(
                   "INSERT INTO main.anilist_match (slug, state, manual, candidates, checked_at) "
                   "SELECT slug, state, manual, candidates, checked_at FROM "
                   "\"current\".anilist_match WHERE slug IN (SELECT slug FROM agreed WHERE "
                   "unknown)")
            << QStringLiteral(
                   "INSERT INTO main.anilist_part SELECT * FROM \"current\".anilist_part WHERE "
                   "slug IN (SELECT slug FROM agreed WHERE unknown)")
            << QStringLiteral("DELETE FROM main.anilist_pending")
            << QStringLiteral(
                   "INSERT INTO main.anilist_pending SELECT * FROM \"current\".anilist_pending AS "
                   "p "
                   "WHERE slug IN (SELECT slug FROM agreed) AND (SELECT group_concat(media_id) "
                   "FROM (SELECT media_id FROM main.anilist_part WHERE slug = p.slug ORDER BY "
                   "part)) = (SELECT group_concat(media_id) FROM (SELECT media_id FROM "
                   "\"current\".anilist_part WHERE slug = p.slug ORDER BY part))")
            << QStringLiteral("DROP TABLE agreed");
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

// Changes the staged library, in one file again at the end. What fails is what is being restored,
// never the library in use.
Backed<void> changeStaged(const QString& data,
                          const std::function<Stored<void>(Database& staged)>& change) {
    auto done = withLibrary(stagedLibrary(data), kPatience, [&](Database& staged) -> Backed<void> {
        if (const auto changed = change(staged); !changed)
            return failed(BackupIssue::CannotWrite, changed.error());
        return closeJournal(staged, kAttempt);
    });
    if (!done)
        done.error().issue = BackupIssue::CannotWrite;
    return done;
}

// The library that was there cannot say whether it had an AniList session, whose token is not in
// it: an account of nobody has AniList's service look for one (Service::settleSession()).
Backed<void> leaveSessionInDoubt(const QString& data) {
    return changeStaged(data, [](const Database& staged) -> Stored<void> {
        if (auto left = staged.run(QStringLiteral(
                "INSERT OR REPLACE INTO anilist_account (id, user_id, name) VALUES (1, 0, '')"));
            !left)
            return std::unexpected(left.error());
        return {};
    });
}

// Waits up to a minute for another start that is restoring. Its lock counts for as long as that
// process lives, whatever a slow disk takes. One that says no process was left by a start that was
// cut short as it made it.
bool lockAlone(QLockFile& lock) {
    using namespace std::chrono_literals;
    const QDeadlineTimer limit(60s);
    while (true) {
        qint64 process = 0;
        QString host;
        QString app;
        lock.setStaleLockTime(lock.getLockInfo(&process, &host, &app) ? 0s : 2s);
        if (lock.tryLock(100ms))
            return true;
        if (lock.error() != QLockFile::LockFailedError || limit.hasExpired())
            return false;
    }
}

struct Pending {
    QString id;
    BackupManifest manifest;
    QString previousCopy;
    QString asideLibrary;
};

Backed<Pending> readMarker(const QString& data) {
    QFile marker(markerPath(data));
    if (!insist([&marker] { return marker.open(QIODevice::ReadOnly); }))
        return failed(BackupIssue::CannotRead, marker.errorString());
    const auto object = QJsonDocument::fromJson(marker.readAll()).object();
    const auto id = object.value(QStringLiteral("id")).toString();
    if (id.isEmpty())
        return failed(BackupIssue::Damaged, markerPath(data));
    const QDir copies(copiesFolder(data));
    Pending pending;
    pending.id = id;
    pending.manifest.appVersion = object.value(QStringLiteral("appVersion")).toString();
    pending.manifest.createdAt = QDateTime::fromMSecsSinceEpoch(
        object.value(QStringLiteral("createdAt")).toInteger(), QTimeZone::UTC);
    pending.manifest.works = object.value(QStringLiteral("works")).toInt();
    pending.manifest.episodesSeen = object.value(QStringLiteral("episodesSeen")).toInt();
    pending.manifest.hasSettings = object.contains(QStringLiteral("settings"));
    pending.manifest.settings = object.value(QStringLiteral("settings")).toObject();
    pending.previousCopy = copies.filePath(QStringLiteral("before-restore-%1.ahbackup").arg(id));
    pending.asideLibrary = asideLibrary(data, id);
    return pending;
}

QString asideSettings(const QString& aside) {
    const QFileInfo file(aside);
    return file.dir().filePath(file.completeBaseName() + QStringLiteral(".json"));
}

// Everything before the rename that puts the staged library in place.
Backed<void> saveCurrent(const QString& data, const Pending& pending, const Checkpoint& reached) {
    const auto current = libraryPath(data);
    if (!QFileInfo::exists(current)) {
        for (const auto* suffix : kJournals) {
            QFile journal(current + QLatin1StringView(suffix));
            if (!insist([&journal] { return !journal.exists() || journal.remove(); }))
                return failed(BackupIssue::CannotWrite, journal.fileName());
        }
        return leaveSessionInDoubt(data);
    }
    if (!QDir().mkpath(copiesFolder(data)))
        return failed(BackupIssue::CannotWrite, copiesFolder(data));
    const auto unpacked = QDir(stagingFolder(data)).filePath(QStringLiteral("previous.sqlite3"));
    Backed<QJsonObject> settings;
    if (!insist([&settings, &data] {
            settings = readSettings(settingsPath(data));
            return settings.has_value();
        }))
        return std::unexpected(settings.error());
    auto saved = withLibrary(current, kPatience,
                             [&unpacked](const Database& library) -> Backed<BackupManifest> {
                                 // Alone with it from here on: what the copy holds is the last
                                 // thing written to it.
                                 if (const auto closed = closeJournal(library, kAttempt); !closed)
                                     return std::unexpected(closed.error());
                                 return copyLibrary(library, unpacked);
                             });
    if (saved) {
        saved->kind = BackupKind::BeforeRestore;
        saved->settings = *settings;
        saved->folder = portableFolder(data);
        if (auto written = writeArchive(pending.previousCopy, *saved, unpacked); !written)
            return written;
        QFile::remove(unpacked);
        reached("saved");
        if (auto kept = changeStaged(
                data, [&current](Database& staged) { return keepWhatStays(staged, current); });
            !kept)
            return kept;
        reached("queue");
        return {};
    }
    if (saved.error().issue != BackupIssue::LibraryDamaged)
        return std::unexpected(saved.error());
    if (auto left = leaveSessionInDoubt(data); !left)
        return left;
    QSaveFile beside(asideSettings(pending.asideLibrary));
    if (!beside.open(QIODevice::WriteOnly) ||
        beside.write(QJsonDocument(*settings).toJson(QJsonDocument::Compact)) < 0 ||
        !beside.commit())
        return failed(BackupIssue::CannotWrite, beside.errorString());
    // It cannot be copied nor its queue read: it is set aside as it is, its journal first, since
    // SQLite would replay one left behind over the restored library.
    for (const auto* suffix : {"-wal", "-shm", "-journal", ""}) {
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
    auto manifest =
        isLibrary(copy)
            ? recoverLibrary(copy, library, stop, QFileInfo(copy) == QFileInfo(libraryPath(data)))
            : readArchive(copy, library, stop);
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
    // Before anything of it runs.
    const auto ours = hasOurTables(library, *schema);
    if (!ours)
        return give_up(ours.error());
    if (!*ours)
        return give_up({BackupIssue::Damaged, QStringLiteral("other tables")});
    {
        // The file is whole, so what it says is damage is; the rest, no room to work on it.
        const auto wrong = [](const storage::StorageError& error) {
            return BackupError{error.corrupt() ? BackupIssue::Damaged : BackupIssue::CannotWrite,
                               error.message};
        };
        const auto staged = Database::open(library); // migrates an older one
        if (!staged)
            return give_up(wrong(staged.error()));
        auto check = (*staged)->run(QStringLiteral("PRAGMA integrity_check"));
        if (!check)
            return give_up(wrong(check.error()));
        if (!check->next() || check->value(0).toString() != u"ok")
            return give_up({BackupIssue::Damaged, QStringLiteral("integrity check")});
        check->finish();
        if (const auto cleared = leaveOutWhatStays(**staged); !cleared)
            return give_up(wrong(cleared.error()));
        // A copy made where the portable folder was before.
        const auto folder = portableFolder(data);
        if (!folder.isEmpty() && !manifest->folder.isEmpty() && manifest->folder != folder) {
            if (const auto moved = relocateLibrary(**staged, manifest->folder, folder); !moved)
                return give_up(wrong(moved.error()));
        }
        if (const auto closed = closeJournal(**staged); !closed)
            return give_up({BackupIssue::CannotWrite, closed.error().detail});
    }
    if (stop.stop_requested())
        return give_up({BackupIssue::Cancelled});
    step("staged");
    QJsonObject marker{{QStringLiteral("id"), QDateTime::currentDateTime().toString(
                                                  QStringLiteral("yyyyMMdd-HHmmss-zzz"))},
                       {QStringLiteral("appVersion"), manifest->appVersion},
                       {QStringLiteral("createdAt"), manifest->createdAt.toMSecsSinceEpoch()},
                       {QStringLiteral("works"), manifest->works},
                       {QStringLiteral("episodesSeen"), manifest->episodesSeen}};
    if (manifest->hasSettings)
        marker.insert(QStringLiteral("settings"), manifest->settings);
    // Neither one that failed nor one of this same instant is a reason not to do this one; their
    // marker is already gone.
    if (QSettings(settingsPath(data), QSettings::IniFormat).contains(kDone) && !noteDone(data, {}))
        return give_up({BackupIssue::CannotWrite, settingsPath(data)});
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
        outcome.again = !discard(data) && !noteDone(data, kAny);
        outcome.state = RestoreOutcome::State::Failed;
        outcome.error = std::move(error);
        return outcome;
    };
    // Two AnimeHub started at once: the second waits, and finds nothing left to do.
    QLockFile lock(QDir(data).filePath(QStringLiteral("restore.lock")));
    if (!lockAlone(lock)) {
        // Without room for the lock there is none for the rest; and left pending, it would come by
        // surprise some other day. With the library in place, a later start ends it.
        const bool pending =
            QFileInfo::exists(markerPath(data)) && QFileInfo::exists(stagedLibrary(data));
        return lock.error() == QLockFile::LockFailedError || !pending
                   ? outcome
                   : fail({BackupIssue::CannotWrite, lock.fileName()});
    }
    if (!QFileInfo::exists(markerPath(data))) {
        discard(data);
        return outcome;
    }
    const auto done = QSettings(settingsPath(data), QSettings::IniFormat).value(kDone).toString();
    if (done == kAny) {
        if (discard(data))
            (void)noteDone(data, {});
        return outcome;
    }
    // The staged library is gone from its folder once it is in place.
    const auto staged = stagedLibrary(data);
    const auto pending = readMarker(data);
    if (!pending) {
        // With the library in place there is something left to do, for a start that can read it.
        return pending.error().issue == BackupIssue::CannotRead && !QFileInfo::exists(staged)
                   ? outcome
                   : fail(pending.error());
    }
    if (done == pending->id) {
        discard(data);
        return outcome;
    }
    outcome.restored = pending->manifest;
    const auto current = libraryPath(data);
    if (QFileInfo::exists(staged)) {
        auto saved = saveCurrent(data, *pending, step);
        if (saved && !replaceFile(staged, current))
            saved = failed(BackupIssue::CannotWrite, current);
        if (!saved) {
            // One set aside, now or by a start that was cut short, goes back.
            for (const auto* suffix : {"-wal", "-shm", "-journal", ""}) {
                const auto file = pending->asideLibrary + QLatin1StringView(suffix);
                const auto place = current + QLatin1StringView(suffix);
                if (QFileInfo::exists(file) && !QFileInfo::exists(place))
                    (void)replaceFile(file, place);
            }
            // The library is the one there was: a copy of it would push out one worth more.
            QFile::remove(pending->previousCopy);
            if (!QFileInfo::exists(pending->asideLibrary))
                QFile::remove(asideSettings(pending->asideLibrary));
            return fail(saved.error());
        }
        step("replaced");
    }
    if (QFileInfo::exists(pending->previousCopy))
        outcome.previousCopy = pending->previousCopy;
    if (QFileInfo::exists(pending->asideLibrary))
        outcome.damagedLibrary = pending->asideLibrary;
    outcome.settingsRestored = !pending->manifest.hasSettings ||
                               writeSettings(settingsPath(data), pending->manifest.settings);
    step("settings");
    forgetLastLink(data); // that was in the other library
    (void)noteDone(data, pending->id);
    discard(data);
    outcome.state = RestoreOutcome::State::Restored;
    return outcome;
}

} // namespace animehub::backup
