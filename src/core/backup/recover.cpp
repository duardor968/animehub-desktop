#include "recover.h"

#include "library_copy.h"
#include "restore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>

namespace animehub::backup {
namespace {

using storage::Database;
using storage::Stored;

const auto kPrefix = QStringLiteral("library-before-restore-");
const auto kSuffix = QStringLiteral(".sqlite3");
const auto kLibrary = QStringLiteral("library.sqlite3");
const auto kBeforeUpdate = QStringLiteral(".bak");

QDateTime putAsideAt(const QFileInfo& file) {
    if (!isAside(file.filePath()))
        return file.lastModified().toUTC();
    const auto at = QDateTime::fromString(file.completeBaseName().sliced(kPrefix.size()),
                                          QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    return (at.isValid() ? at : file.lastModified()).toUTC();
}

// The rows of `table` that can be read go from the damaged library, attached to `source`, to the
// new one. One that cannot ends the reading; from the other end it gives those after it.
Backed<void> takeRows(const Database& source, const Database& library, const QString& table,
                      std::stop_token stop) {
    auto info = library.run(QStringLiteral("SELECT name FROM pragma_table_info(?)"), {table});
    if (!info)
        return failed(BackupIssue::CannotWrite, info.error().message);
    QStringList columns;
    while (info->next())
        columns << u'"' + info->value(0).toString() + u'"';
    const auto names = columns.join(QStringLiteral(", "));
    auto insert = library.prepare(
        QStringLiteral("INSERT OR IGNORE INTO %1 (%2) VALUES (%3)")
            .arg(table, names, QStringList(columns.size(), QStringLiteral("?")).join(u',')));
    if (!insert)
        return failed(BackupIssue::CannotWrite, insert.error().message);
    for (const auto* order : {"", " ORDER BY rowid DESC"}) {
        auto rows =
            source.run(QStringLiteral("SELECT %1 FROM damaged.%2 NOT INDEXED").arg(names, table) +
                       QLatin1StringView(order));
        if (!rows)
            continue;
        while (rows->next()) {
            if (stop.stop_requested())
                return failed(BackupIssue::Cancelled);
            QVariantList values;
            for (qsizetype column = 0; column < columns.size(); ++column)
                values << rows->value(static_cast<int>(column));
            // A row that is not what the table takes any more is left out.
            if (const auto kept = library.execute(*insert, values);
                !kept && issueOf(kept.error()) == BackupIssue::CannotWrite)
                return failed(BackupIssue::CannotWrite, kept.error().message);
        }
        if (!rows->lastError().isValid())
            break;
    }
    return {};
}

// Rows whose work or episode was lost.
Stored<void> dropOrphans(const Database& library) {
    while (true) {
        auto orphans = library.run(QStringLiteral("PRAGMA foreign_key_check"));
        if (!orphans)
            return std::unexpected(orphans.error());
        QList<std::pair<QString, qint64>> rows;
        while (orphans->next())
            rows.append({orphans->value(0).toString(), orphans->value(1).toLongLong()});
        orphans->finish();
        if (rows.isEmpty())
            return {};
        for (const auto& [table, row] : std::as_const(rows)) {
            if (auto gone =
                    library.run(QStringLiteral("DELETE FROM %1 WHERE rowid = ?").arg(table), {row});
                !gone)
                return std::unexpected(gone.error());
        }
    }
}

Backed<void> rebuild(const QString& damaged, const QString& target, std::stop_token stop) {
    const auto unwritable = [](const storage::StorageError& error) {
        return failed(BackupIssue::CannotWrite, error.message);
    };
    // Attached to an empty one, nothing is done to it but reading; apart from the new library,
    // whose changes would fail with it.
    const auto source = Database::create(QStringLiteral(":memory:"), 0);
    if (!source)
        return unwritable(source.error());
    auto attached = (*source)->run(QStringLiteral("ATTACH DATABASE ? AS damaged"), {damaged});
    auto version = attached ? (*source)->run(QStringLiteral("PRAGMA damaged.user_version"))
                            : std::move(attached);
    if (!version)
        return failed(issueOf(version.error()), version.error().message);
    const int schema = version->next() ? version->value(0).toInt() : 0;
    version->finish();
    if (schema > currentSchema())
        return failed(BackupIssue::NewerVersion, QStringLiteral("schema %1").arg(schema));
    if (schema < 1)
        return failed(BackupIssue::LibraryDamaged, QStringLiteral("no schema"));
    const auto library = Database::create(target, schema);
    if (!library)
        return unwritable(library.error());
    if (auto off = (*library)->run(QStringLiteral("PRAGMA foreign_keys = OFF")); !off)
        return unwritable(off.error());
    auto names = (*library)->run(QStringLiteral(
        "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'"));
    if (!names)
        return unwritable(names.error());
    QStringList tables;
    while (names->next())
        tables << names->value(0).toString();
    names->finish();
    Backed<void> taken;
    const auto stored = (*library)->transaction([&]() -> Stored<void> {
        for (const auto& table : std::as_const(tables)) {
            taken = takeRows(**source, **library, table, stop);
            if (!taken)
                return std::unexpected(storage::StorageError{taken.error().detail});
        }
        return dropOrphans(**library);
    });
    if (!taken)
        return taken;
    return stored ? Backed<void>() : unwritable(stored.error());
}

// The one in use is "the library"; of any other, kept beside it, among the copies or anywhere else,
// it is the copy that is damaged or that cannot be read, and whoever chose it chooses another.
BackupError about(bool in_use, BackupError error) {
    if (in_use)
        return error;
    if (error.issue == BackupIssue::LibraryDamaged)
        error.issue = BackupIssue::Damaged;
    else if (error.issue == BackupIssue::LibraryUnavailable ||
             error.issue == BackupIssue::LibraryBusy)
        error.issue = BackupIssue::CannotRead;
    return error;
}

} // namespace

QString asideLibrary(const QString& data, const QString& id) {
    return QDir(copiesFolder(data)).filePath(kPrefix + id + kSuffix);
}

bool isAside(const QString& path) {
    const auto name = QFileInfo(path).fileName();
    return name.startsWith(kPrefix) && name.endsWith(kSuffix);
}

bool isLibrary(const QString& path) {
    const auto name = QFileInfo(path).fileName();
    return isAside(path) || name == kLibrary ||
           (name.startsWith(kLibrary + u'.') && name.endsWith(kBeforeUpdate));
}

QStringList librariesBeforeUpdates(const QString& data) {
    QStringList libraries;
    const auto files = QDir(data).entryInfoList({kLibrary + QStringLiteral(".*") + kBeforeUpdate},
                                                QDir::Files, QDir::Time);
    for (const auto& file : files)
        libraries << file.absoluteFilePath();
    return libraries;
}

QList<Aside> librariesAside(const QString& data) {
    QList<Aside> libraries;
    const auto files =
        QDir(copiesFolder(data)).entryInfoList({kPrefix + u'*' + kSuffix}, QDir::Files);
    for (const auto& file : files) {
        const QFileInfo journal(file.absoluteFilePath() + QStringLiteral("-wal"));
        libraries.append({file.absoluteFilePath(), file.size() + journal.size(), putAsideAt(file)});
    }
    return libraries;
}

Backed<BackupManifest> recoverLibrary(const QString& damaged, const QString& target,
                                      std::stop_token stop, std::optional<bool> in_use) {
    const bool library_itself = in_use.value_or(QFileInfo(damaged).fileName() == kLibrary);
    if (!QFileInfo::exists(damaged))
        return failed(BackupIssue::CannotRead, damaged);
    // On a copy: opening it with its journal writes in both.
    QTemporaryDir work(QFileInfo(target).dir().filePath(QStringLiteral("recover-XXXXXX")));
    const auto source = work.filePath(QStringLiteral("library.sqlite3"));
    for (const auto* suffix : {"", "-wal"}) {
        const auto file = damaged + QLatin1StringView(suffix);
        if (QFileInfo::exists(file) && !QFile::copy(file, source + QLatin1StringView(suffix)))
            return failed(BackupIssue::CannotWrite, target);
    }
    QFile::remove(target);
    if (auto rebuilt = rebuild(source, target, stop); !rebuilt)
        return std::unexpected(about(library_itself, rebuilt.error()));
    const auto library = Database::open(target); // brings it to this version's schema
    auto manifest = library ? describeLibrary(**library) : std::unexpected(library.error());
    if (!manifest)
        return failed(BackupIssue::CannotWrite, manifest.error().message);
    if (manifest->works == 0)
        return std::unexpected(
            about(library_itself,
                  {BackupIssue::LibraryDamaged, QStringLiteral("nothing can be read"), {}}));
    if (const auto closed = closeJournal(**library); !closed)
        return std::unexpected(closed.error());
    manifest->kind = BackupKind::Damaged;
    manifest->appVersion.clear();
    // Only one put aside has its settings beside it.
    QFile settings(QFileInfo(damaged).dir().filePath(QFileInfo(damaged).completeBaseName() +
                                                     QStringLiteral(".json")));
    manifest->hasSettings = isAside(damaged) && settings.open(QIODevice::ReadOnly);
    if (manifest->hasSettings)
        manifest->settings = QJsonDocument::fromJson(settings.readAll()).object();
    manifest->createdAt = putAsideAt(QFileInfo(damaged));
    return *manifest;
}

} // namespace animehub::backup
