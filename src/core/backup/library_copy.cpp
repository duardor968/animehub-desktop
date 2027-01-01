#include "library_copy.h"

#include "library/change_log.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QSqlRecord>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <chrono>

namespace animehub::backup {
namespace {

using storage::Database;

// When each work was last looked up at the API: it changes on its own. So does what is known of
// its changes, in rows of `maintenance` a copy carries and its digest leaves out.
const QStringList& refreshColumns() {
    static const QStringList kColumns{QStringLiteral("refreshed_at"),
                                      QStringLiteral("episodes_synced_at")};
    return kColumns;
}

storage::Stored<QByteArray> digestOf(const Database& library) {
    auto tables = library.run(QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' "
                                             "AND name NOT LIKE 'sqlite_%' ORDER BY name"));
    if (!tables)
        return std::unexpected(tables.error());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (tables->next()) {
        const auto table = tables->value(0).toString();
        hash.addData(table.toUtf8());
        auto sql = QStringLiteral("SELECT * FROM \"%1\"").arg(table);
        QVariantList values;
        if (table == u"maintenance") {
            sql += QStringLiteral(" WHERE substr(name, 1, ?) <> ?");
            values = {library::kChangeRows.size(), QString(library::kChangeRows)};
        }
        auto rows = library.run(sql, values);
        if (!rows)
            return std::unexpected(rows.error());
        QList<int> columns;
        const auto record = rows->record();
        for (int column = 0; column < record.count(); ++column) {
            if (!refreshColumns().contains(record.fieldName(column)))
                columns.append(column);
        }
        while (rows->next()) {
            QByteArray row;
            QDataStream stream(&row, QIODevice::WriteOnly);
            for (const int column : std::as_const(columns))
                stream << rows->value(column);
            hash.addData(row);
        }
    }
    return hash.result().toHex();
}

storage::Stored<int> count(const Database& library, const QString& sql) {
    auto rows = library.run(sql);
    if (!rows)
        return std::unexpected(rows.error());
    return rows->next() ? rows->value(0).toInt() : 0;
}

// Never in a copy: each table whole, or only those columns of it.
struct Stays {
    QString table;
    QStringList columns;
};
const QList<Stays>& whatStays() {
    static const QList<Stays> kStays{
        {QStringLiteral("download"), {}},
        {QStringLiteral("download_request_receipt"), {}},
        {QStringLiteral("jd_pending_cancel"), {}},
        {QStringLiteral("anilist_account"), {}},
        {QStringLiteral("anilist_pending"), {}},
        {QStringLiteral("anilist_match"),
         {QStringLiteral("sent_progress"), QStringLiteral("sent_score")}},
    };
    return kStays;
}

// SQLite's extended result codes: https://sqlite.org/rescode.html
constexpr int kFull = 13;
constexpr int kReadOnly = 8;
constexpr std::array kReadFailures{266, 522};                     // IOERR_READ, IOERR_SHORT_READ
constexpr std::array kWriteFailures{778, 1034, 1290, 1546, 4874}; // _WRITE, _FSYNC, _DIR_FSYNC,
                                                                  // _TRUNCATE, _SHMSIZE

// The rows of `schema`.sqlite_master, without what SQLite makes by itself.
storage::Stored<QStringList> objectsOf(const Database& library, const QString& schema) {
    auto rows = library.run(
        QStringLiteral("SELECT type, name, tbl_name, sql FROM %1.sqlite_master WHERE NOT (type = "
                       "'index' AND sql IS NULL AND name GLOB 'sqlite_autoindex_*') AND NOT (type "
                       "= 'table' AND name IN ('sqlite_sequence', 'sqlite_stat1', "
                       "'sqlite_stat4')) ORDER BY type, name")
            .arg(schema));
    if (!rows)
        return std::unexpected(rows.error());
    QStringList objects;
    while (rows->next()) {
        objects << rows->value(0).toString() + u' ' + rows->value(1).toString() + u' ' +
                       rows->value(2).toString() + u' ' + rows->value(3).toString().simplified();
    }
    if (rows->lastError().isValid())
        return std::unexpected(storage::failure(rows->lastError()));
    return objects;
}

} // namespace

const QStringList& queueTables() {
    static const QStringList kTables{QStringLiteral("download"),
                                     QStringLiteral("download_request_receipt"),
                                     QStringLiteral("jd_pending_cancel")};
    return kTables;
}

storage::Stored<void> leaveOutWhatStays(const Database& library) {
    for (const auto& [table, columns] : whatStays()) {
        auto found = library.run(QStringLiteral("SELECT name FROM pragma_table_info(?)"), {table});
        if (!found)
            return std::unexpected(found.error());
        QStringList there;
        while (found->next())
            there << found->value(0).toString();
        if (there.isEmpty())
            continue;
        if (columns.isEmpty()) {
            if (auto cleared = library.run(QStringLiteral("DELETE FROM %1").arg(table)); !cleared)
                return std::unexpected(cleared.error());
        }
        for (const auto& column : columns) {
            if (!there.contains(column))
                continue;
            if (auto cleared =
                    library.run(QStringLiteral("UPDATE %1 SET %2 = NULL").arg(table, column));
                !cleared)
                return std::unexpected(cleared.error());
        }
    }
    return {};
}

BackupIssue issueOf(const storage::StorageError& error) {
    if (error.corrupt())
        return BackupIssue::LibraryDamaged;
    if (error.busy())
        return BackupIssue::LibraryBusy;
    if ((error.code & 0xff) == kFull || (error.code & 0xff) == kReadOnly ||
        std::ranges::contains(kWriteFailures, error.code))
        return BackupIssue::CannotWrite;
    return BackupIssue::LibraryUnavailable;
}

std::unexpected<BackupError> failed(BackupIssue issue, const storage::StorageError& error) {
    // Without a code it is not SQLite's: a newer library stays so.
    const bool may_pass = error.code != 0 && !error.corrupt() && (error.code & 0xff) != kFull;
    return std::unexpected(
        BackupError{.issue = issue, .detail = error.message, .mayPass = may_pass});
}

Backed<std::unique_ptr<Database>> openLibrary(const QString& library) {
    auto opened = Database::open(library);
    if (!opened)
        return failed(issueOf(opened.error()), opened.error());
    return std::move(*opened);
}

int currentSchema() {
    static const int kSchema = [] {
        const auto empty = Database::open(QStringLiteral(":memory:"));
        return empty ? (*empty)->schemaVersion() : 0;
    }();
    return kSchema;
}

std::optional<int> schemaOf(const QString& library) {
    // https://sqlite.org/fileformat.html#the_database_header: the text that opens every file, and
    // `user_version` as a big-endian integer at byte 60.
    constexpr QByteArrayView kHeader("SQLite format 3\0", 16);
    QFile file(library);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const auto header = file.read(100);
    if (header.size() < 100 || !header.startsWith(kHeader))
        return std::nullopt;
    return static_cast<int>(qFromBigEndian<quint32>(header.constData() + 60));
}

Backed<bool> hasOurTables(const QString& library, int schema) {
    // Attached, nothing of it runs: only its list of objects is read.
    const auto ours = Database::create(QStringLiteral(":memory:"), schema);
    if (!ours)
        return failed(BackupIssue::CannotRead, ours.error().message);
    if (auto attached = (*ours)->run(QStringLiteral("ATTACH DATABASE ? AS theirs"), {library});
        !attached)
        return failed(BackupIssue::CannotRead, attached.error().message);
    const auto wanted = objectsOf(**ours, QStringLiteral("main"));
    const auto there = objectsOf(**ours, QStringLiteral("theirs"));
    if (!wanted)
        return failed(BackupIssue::CannotRead, wanted.error().message);
    if (!there && !there.error().corrupt())
        return failed(BackupIssue::CannotRead, there.error().message);
    return there && *there == *wanted;
}

bool isDamaged(const QString& library) {
    if (!QFile::exists(library))
        return false;
    const auto opened = Database::open(library);
    return !opened && opened.error().corrupt();
}

storage::Stored<BackupManifest> describeLibrary(const Database& library) {
    const auto works =
        count(library, QStringLiteral("SELECT COUNT(*) FROM anime WHERE in_library = 1"));
    const auto seen =
        count(library, QStringLiteral("SELECT COUNT(*) FROM episode JOIN anime USING (slug) WHERE "
                                      "episode.state = 2 AND anime.in_library = 1"));
    const auto digest = digestOf(library);
    if (!works)
        return std::unexpected(works.error());
    if (!seen)
        return std::unexpected(seen.error());
    if (!digest)
        return std::unexpected(digest.error());
    BackupManifest manifest;
    manifest.appVersion = QStringLiteral(ANIMEHUB_VERSION);
    manifest.schema = library.schemaVersion();
    manifest.createdAt = QDateTime::currentDateTimeUtc();
    manifest.works = *works;
    manifest.episodesSeen = *seen;
    manifest.digest = *digest;
    return manifest;
}

Backed<BackupManifest> copyLibrary(const Database& library, const QString& target) {
    QFile::remove(target); // left by one that was cut short; VACUUM INTO wants no file there
    if (auto copied = library.run(QStringLiteral("VACUUM INTO ?"), {target}); !copied) {
        const auto& error = copied.error();
        const bool about_library = error.corrupt() || error.busy();
        const bool unreadable = std::ranges::contains(kReadFailures, error.code);
        return failed(about_library ? issueOf(error)
                      : unreadable  ? BackupIssue::LibraryUnavailable
                                    : BackupIssue::CannotWrite,
                      error);
    }
    // From here on the library is read, whole: what fails is the copy.
    const auto unwritable = [](const storage::StorageError& error) {
        return failed(BackupIssue::CannotWrite, error);
    };
    const auto copy = Database::open(target);
    if (!copy)
        return unwritable(copy.error());
    if (auto cleared = leaveOutWhatStays(**copy); !cleared)
        return unwritable(cleared.error());
    // What was deleted leaves the file too.
    if (auto packed = (*copy)->run(QStringLiteral("VACUUM")); !packed)
        return unwritable(packed.error());
    const auto manifest = describeLibrary(**copy);
    if (!manifest)
        return unwritable(manifest.error());
    if (auto closed = closeJournal(**copy); !closed) {
        closed.error().issue = BackupIssue::CannotWrite;
        return std::unexpected(closed.error());
    }
    return *manifest;
}

Backed<void> closeJournal(const Database& library, std::chrono::milliseconds patience) {
    using namespace std::chrono_literals;
    const QDeadlineTimer limit(patience);
    while (true) {
        auto mode = library.run(QStringLiteral("PRAGMA journal_mode = DELETE"));
        // Refused, it answers with an error or with the mode it stays in.
        if (mode && mode->next() && mode->value(0).toString() == u"delete")
            return {};
        auto refused = failed(BackupIssue::LibraryBusy, QStringLiteral("open somewhere else"));
        refused.error().mayPass = true;
        if (!mode && !mode.error().busy())
            refused = failed(issueOf(mode.error()), mode.error());
        if (!refused.error().mayPass || limit.hasExpired())
            return refused;
        QThread::sleep(100ms);
    }
}

} // namespace animehub::backup
