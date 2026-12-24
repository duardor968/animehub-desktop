#include "library_copy.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDeadlineTimer>
#include <QFile>
#include <QSqlRecord>
#include <QThread>
#include <QtEndian>

#include <chrono>

namespace animehub::backup {
namespace {

using storage::Database;

// When each work was last looked up at the API: it changes on its own every day.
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
        auto rows = library.run(QStringLiteral("SELECT * FROM \"%1\"").arg(table));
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

} // namespace

const QStringList& queueTables() {
    static const QStringList kTables{QStringLiteral("download"),
                                     QStringLiteral("download_request_receipt")};
    return kTables;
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

bool isDamaged(const QString& library) {
    if (!QFile::exists(library))
        return false;
    const auto opened = Database::open(library);
    if (opened)
        return false;
    // SQLITE_NOTADB and SQLITE_CORRUPT in SQLite's words.
    const auto& reason = opened.error().message;
    return reason.contains(u"not a database") || reason.contains(u"malformed");
}

Backed<BackupManifest> copyLibrary(const Database& library, const QString& target) {
    const auto unreadable = [](const storage::StorageError& error) {
        return failed(BackupIssue::LibraryDamaged, error.message);
    };
    const auto unwritable = [](const storage::StorageError& error) {
        return failed(BackupIssue::CannotWrite, error.message);
    };
    QFile::remove(target); // left by one that was cut short; VACUUM INTO wants no file there
    if (auto copied = library.run(QStringLiteral("VACUUM INTO ?"), {target}); !copied) {
        // About where the copy goes, not about the library.
        const auto text = copied.error().message.toLower();
        return text.contains(u"full") || text.contains(u"unable to open") ||
                       text.contains(u"already exists") || text.contains(u"readonly")
                   ? unwritable(copied.error())
                   : unreadable(copied.error());
    }
    const auto copy = Database::open(target);
    if (!copy)
        return unreadable(copy.error());
    for (const auto& table : queueTables()) {
        if (auto cleared = (*copy)->run(QStringLiteral("DELETE FROM %1").arg(table)); !cleared)
            return unwritable(cleared.error());
    }
    // What was deleted leaves the file too.
    if (auto packed = (*copy)->run(QStringLiteral("VACUUM")); !packed)
        return unwritable(packed.error());

    BackupManifest manifest;
    manifest.appVersion = QStringLiteral(ANIMEHUB_VERSION);
    manifest.schema = (*copy)->schemaVersion();
    manifest.createdAt = QDateTime::currentDateTimeUtc();
    const auto works =
        count(**copy, QStringLiteral("SELECT COUNT(*) FROM anime WHERE in_library = 1"));
    const auto seen =
        count(**copy, QStringLiteral("SELECT COUNT(*) FROM episode JOIN anime USING (slug) WHERE "
                                     "episode.state = 2 AND anime.in_library = 1"));
    const auto digest = digestOf(**copy);
    if (!works || !seen || !digest)
        return failed(BackupIssue::LibraryDamaged, QStringLiteral("cannot read the copy"));
    manifest.works = *works;
    manifest.episodesSeen = *seen;
    manifest.digest = *digest;
    if (auto closed = closeJournal(**copy); !closed)
        return std::unexpected(closed.error());
    return manifest;
}

Backed<void> closeJournal(const Database& library) {
    using namespace std::chrono_literals;
    const QDeadlineTimer limit(5s);
    while (true) {
        auto mode = library.run(QStringLiteral("PRAGMA journal_mode = DELETE"));
        // Refused, it answers with an error or with the mode it stays in.
        if (mode && mode->next() && mode->value(0).toString() == u"delete")
            return {};
        if (!mode && !mode.error().message.contains(u"locked", Qt::CaseInsensitive))
            return failed(BackupIssue::LibraryDamaged, mode.error().message);
        if (limit.hasExpired())
            return failed(BackupIssue::LibraryBusy, QStringLiteral("open somewhere else"));
        QThread::sleep(100ms);
    }
}

} // namespace animehub::backup
