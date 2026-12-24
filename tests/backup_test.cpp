#include "backup/backup_service.h"
#include "backup/library_copy.h"
#include "backup/portable.h"
#include "backup/restore.h"
#include "backup/settings_copy.h"
#include "downloads/download_repository.h"
#include "library/library_repository.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <thread>
#ifdef Q_OS_WIN
#define NOMINMAX
#include <Windows.h>
#else
#include <csignal>
#endif

using namespace animehub;
using namespace animehub::backup;
using namespace Qt::StringLiterals;
using storage::Database;

namespace {

// The process ends here, with nothing flushed nor closed, as when it is killed or the power goes.
[[noreturn]] void die() {
#ifdef Q_OS_WIN
    TerminateProcess(GetCurrentProcess(), 9);
#else
    ::raise(SIGKILL);
#endif
    std::abort();
}

// `--stage <data> <copy> <step>` and `--apply <data> <step>`: one half of a restore, dying at a
// step, or run to its end when the step is empty.
int runHalf(const QStringList& arguments) {
    const auto at = [step = arguments.last().toLatin1()](const char* reached) {
        if (step == reached)
            die();
    };
    if (arguments.at(1) == u"--stage")
        return stageRestore(arguments.at(2), arguments.at(3), {}, at) ? 0 : 1;
    return applyPendingRestore(arguments.at(2), at).state == RestoreOutcome::State::Failed ? 1 : 0;
}

library::AnimeRecord work(const QString& slug, const QString& title) {
    library::AnimeRecord anime;
    anime.slug = slug;
    anime.title = title;
    return anime;
}

} // namespace

class BackupTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> temp_;
    QString data_;

    QString path(const QString& name) const {
        return temp_->filePath(name);
    }

    static QByteArray read(const QString& file) {
        QFile in(file);
        return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
    }
    static void write(const QString& file, const QByteArray& bytes) {
        QVERIFY(QDir().mkpath(QFileInfo(file).path()));
        QFile out(file);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QCOMPARE(out.write(bytes), bytes.size());
    }

    // `count` works called `<name> 1`…, each with `episodes` episodes, all but the last seen.
    static void fill(const QString& data, const QString& name, int count, int episodes) {
        QVERIFY(QDir().mkpath(data));
        const auto database = Database::open(libraryPath(data));
        QVERIFY(database);
        library::LibraryRepository library(**database);
        const auto filled = (*database)->transaction([&]() -> storage::Stored<void> {
            for (int index = 1; index <= count; ++index) {
                const auto title = name + u' ' + QString::number(index);
                const auto slug = title.toLower().replace(u' ', u'-');
                auto anime = work(slug, title);
                anime.synopsis = title.repeated(40);
                if (auto saved = library.saveSnapshot(anime); !saved)
                    return saved;
                if (auto added = library.setInLibrary(slug, true); !added)
                    return added;
                for (int number = 1; number <= episodes; ++number) {
                    auto episode = (*database)->run(
                        u"INSERT INTO episode (slug, number, known_at, state) VALUES (?, ?, 1, ?)"_s,
                        {slug, double(number), number < episodes ? 2 : 0});
                    if (!episode)
                        return std::unexpected(episode.error());
                }
            }
            return {};
        });
        QVERIFY2(filled, filled ? "" : qPrintable(filled.error().message));
    }

    static QStringList titles(const QString& data) {
        const auto database = Database::open(libraryPath(data));
        if (!database)
            return {u"<unreadable>"_s};
        auto check = (*database)->run(u"PRAGMA integrity_check"_s);
        if (!check || !check->next() || check->value(0).toString() != u"ok")
            return {u"<damaged>"_s};
        auto rows = (*database)->run(u"SELECT title FROM anime WHERE in_library = 1 ORDER BY 1"_s);
        QStringList list;
        while (rows && rows->next())
            list << rows->value(0).toString();
        return list;
    }

    // Runs each statement of a fixture into a new file, as that version of AnimeHub left it.
    static void loadSql(const QString& file, const QStringList& fixtures) {
        const auto name = QUuid::createUuid().toString();
        {
            auto database = QSqlDatabase::addDatabase(u"QSQLITE"_s, name);
            database.setDatabaseName(file);
            QVERIFY(database.open());
            for (const auto& fixture : fixtures) {
                const auto sql = read(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/backup/") + fixture);
                QVERIFY(!sql.isEmpty());
                for (const auto& statement :
                     QString::fromUtf8(sql).split(u";\n"_s, Qt::SkipEmptyParts)) {
                    QSqlQuery query(database);
                    QVERIFY2(query.exec(statement), qPrintable(statement));
                }
            }
        }
        QSqlDatabase::removeDatabase(name);
    }

    // A copy of a library called `name`, made in its own data folder.
    QString copyOf(const QString& name, int count = 2, int episodes = 3) {
        const auto data = path(u"source-"_s + name);
        fill(data, name, count, episodes);
        const auto copy = path(name + u".ahbackup"_s);
        const auto made = createCopy(data, copy, BackupKind::Manual);
        return made ? copy : QString();
    }

    static int run(const QStringList& arguments) {
        QProcess process;
        process.start(QCoreApplication::applicationFilePath(), arguments);
        if (!process.waitForFinished(60000))
            return -1;
        return process.exitStatus() == QProcess::CrashExit ? 9 : process.exitCode();
    }

    // Every file under `folder`, with its size and date.
    static QStringList listing(const QString& folder) {
        QStringList files;
        QDirIterator it(folder, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const auto info = it.nextFileInfo();
            files << QStringLiteral("%1 %2 %3")
                         .arg(info.filePath())
                         .arg(info.size())
                         .arg(info.lastModified().toMSecsSinceEpoch());
        }
        files.sort();
        return files;
    }

private slots:
    void init() {
        temp_ = std::make_unique<QTemporaryDir>();
        QVERIFY(temp_->isValid());
        data_ = path(u"data"_s);
        QVERIFY(QDir().mkpath(data_));
    }

    void copyComesBackWhole() {
        const auto copy = copyOf(u"Copia"_s);
        QVERIFY(!copy.isEmpty());
        const auto manifest = readManifest(copy);
        QVERIFY(manifest);
        QCOMPARE(manifest->works, 2);
        QCOMPARE(manifest->episodesSeen, 4);
        QCOMPARE(manifest->schema, currentSchema());
        QCOMPARE(manifest->appVersion, QStringLiteral(ANIMEHUB_VERSION));
        const auto library = path(u"out.sqlite3"_s);
        const auto whole = readArchive(copy, library);
        QVERIFY(whole);
        QCOMPARE(QFileInfo(library).size(), whole->librarySize);
        QCOMPARE(schemaOf(library), std::optional(currentSchema()));
        // Only the copy is left where the person wanted it.
        QCOMPARE(QDir(temp_->path()).entryList({u"*.tmp"_s}, QDir::Files), QStringList());
        QVERIFY(!QFileInfo::exists(copiesFolder(path(u"source-Copia"_s)) + u"/work"));
    }

    void damagedCopyIsAlwaysTold() {
        const auto copy = copyOf(u"Copia"_s, 40, 20);
        const auto bytes = read(copy);
        QVERIFY(bytes.size() > 5000);
        const auto broken = path(u"broken.ahbackup"_s);
        const auto library = path(u"out.sqlite3"_s);
        fill(data_, u"Actual"_s, 1, 1);
        const auto refused = [&](const QByteArray& content) {
            write(broken, content);
            const auto taken = readArchive(broken, library);
            return !taken && !QFileInfo::exists(library) && !stageRestore(data_, broken) &&
                   applyPendingRestore(data_).state == RestoreOutcome::State::None;
        };
        for (qsizetype cut = 0; cut < bytes.size(); cut += bytes.size() / 60)
            QVERIFY2(refused(bytes.first(cut)), qPrintable(QString::number(cut)));
        QVERIFY(refused(bytes.first(bytes.size() - 1)));
        QVERIFY(refused(bytes + 'x'));
        // Some changes inside a compressed block give the same library back: a repetition taken
        // from another place that says the same. Those are no damage.
        QVERIFY(readArchive(copy, library));
        const auto good = read(library);
        for (qsizetype at = 0; at < bytes.size(); at += bytes.size() / 60) {
            auto altered = bytes;
            altered[at] = static_cast<char>(altered[at] ^ 0x40);
            QFile::remove(library);
            write(broken, altered);
            if (readArchive(broken, library))
                QVERIFY2(read(library) == good, qPrintable(QString::number(at)));
            else
                QVERIFY2(refused(altered), qPrintable(QString::number(at)));
        }
        QFile::remove(library);
        write(broken, "not a copy at all");
        QCOMPARE(checkCopy(broken).error().issue, BackupIssue::NotABackup);
        QCOMPARE(checkCopy(path(u"nowhere"_s)).error().issue, BackupIssue::CannotRead);
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
    }

    void failedCopyKeepsTheOneThere() {
        const auto copy = copyOf(u"Copia"_s);
        const auto before = read(copy);
        // The library cannot be read any more.
        write(libraryPath(data_), QByteArray(8192, 'x'));
        const auto made = createCopy(data_, copy, BackupKind::Manual);
        QVERIFY(!made);
        QCOMPARE(made.error().issue, BackupIssue::LibraryDamaged);
        // Stopped half way.
        std::stop_source stop;
        stop.request_stop();
        QCOMPARE(createCopy(path(u"source-Copia"_s), copy, BackupKind::Manual, stop.get_token())
                     .error()
                     .issue,
                 BackupIssue::Cancelled);
        // A folder that cannot be written.
        QCOMPARE(
            createCopy(path(u"source-Copia"_s), path(u"no/where.ahbackup"_s), BackupKind::Manual)
                .error()
                .issue,
            BackupIssue::CannotWrite);
        QCOMPARE(read(copy), before);
    }

    // Two rows always written together never come apart in a copy.
    void copiesAnInstantOfALibraryInUse() {
        fill(data_, u"Obra"_s, 200, 20);
        std::atomic_bool stop = false;
        std::atomic_int written = 0;
        std::thread writer([&] {
            const auto database = Database::open(libraryPath(data_));
            for (int turn = 1; !stop; ++turn) {
                const auto done = (*database)->transaction([&]() -> storage::Stored<void> {
                    for (const auto* slug : {"obra-1", "obra-200"}) {
                        if (auto row = (*database)->run(
                                u"UPDATE anime SET start_year = ? WHERE slug = ?"_s,
                                {turn, QString::fromLatin1(slug)});
                            !row)
                            return std::unexpected(row.error());
                    }
                    return {};
                });
                if (done)
                    ++written;
            }
        });
        QTRY_VERIFY(written > 0);
        for (int round = 0; round < 5; ++round) {
            const int before = written;
            const auto copy = path(u"live.ahbackup"_s);
            const auto made = createCopy(data_, copy, BackupKind::Manual);
            QTRY_VERIFY(written > before); // writing never stopped
            const auto library = path(u"live.sqlite3"_s);
            const bool whole = made && readArchive(copy, library);
            int years = 0;
            if (whole) {
                const auto database = Database::open(library);
                auto rows = (*database)->run(u"SELECT COUNT(DISTINCT start_year) FROM anime WHERE "
                                             "slug IN ('obra-1', 'obra-200')"_s);
                years = rows && rows->next() ? rows->value(0).toInt() : 0;
            }
            if (!whole || years != 1)
                stop = true;
            if (stop)
                writer.join();
            QVERIFY(whole);
            QCOMPARE(years, 1);
        }
        stop = true;
        writer.join();
    }

    void leavesOutWhatBelongsToThisPc() {
        fill(data_, u"Obra"_s, 1, 2);
        {
            const auto database = Database::open(libraryPath(data_));
            QVERIFY(database);
            downloads::DownloadRepository queue(**database);
            QVERIFY((*database)->run(
                u"INSERT INTO download (slug, number, anime_title, state, target_path, "
                "queue_order, created_at, updated_at, engine_device) VALUES ('obra-1', 1, 'Obra', "
                "'queued', 'D:/SECRETQUEUE/x', 1, 1, 1, 'SECRETDEVICE')"_s));
            QVERIFY((*database)->run(u"INSERT INTO download_request_receipt VALUES "
                                     "('SECRETREQUEST', 1, 'SUB', 'obra-1', 1)"_s));
        }
        {
            QSettings settings(settingsPath(data_), QSettings::IniFormat);
            settings.setValue(u"downloads/directory"_s, u"D:/SECRETFOLDER"_s);
            settings.setValue(u"proxy/username"_s, u"SECRETUSER"_s);
            settings.setValue(u"jdownloader/device"_s, u"SECRETJD"_s);
            settings.setValue(u"jdownloader/executable"_s, u"C:/SECRETEXE"_s);
            settings.setValue(u"remote/profileFingerprint"_s, u"SECRETPRINT"_s);
            settings.setValue(u"ui/window/width"_s, 777);
            settings.setValue(u"downloads/dubbed"_s, true);
            settings.setValue(u"downloads/disabledProviders"_s, QStringList());
            settings.setValue(u"downloads/providers"_s, QStringList{u"PIXELDRAIN"_s, u"MEGA"_s});
        }
        const auto copy = path(u"copy.ahbackup"_s);
        const auto made = createCopy(data_, copy, BackupKind::Manual);
        QVERIFY(made);
        const auto library = path(u"out.sqlite3"_s);
        QVERIFY(readArchive(copy, library));
        const auto everything = read(copy) + read(library);
        QVERIFY(!everything.contains("SECRET"));
        QCOMPARE(QStringList(made->settings.keys()),
                 (QStringList{u"downloads/disabledProviders"_s, u"downloads/dubbed"_s,
                              u"downloads/providers"_s}));

        // On the other PC: its own stay, the copied ones come, the rest go back to their default.
        const auto other = path(u"other.ini"_s);
        {
            QSettings settings(other, QSettings::IniFormat);
            settings.setValue(u"downloads/directory"_s, u"E:/Anime"_s);
            settings.setValue(u"downloads/concurrent"_s, 5);
        }
        QVERIFY(writeSettings(other, made->settings));
        const QSettings restored(other, QSettings::IniFormat);
        QCOMPARE(restored.value(u"downloads/directory"_s).toString(), u"E:/Anime"_s);
        QVERIFY(!restored.contains(u"downloads/concurrent"_s));
        QCOMPARE(restored.value(u"downloads/dubbed"_s).toBool(), true);
        QVERIFY(restored.contains(u"downloads/disabledProviders"_s));
        QCOMPARE(restored.value(u"downloads/disabledProviders"_s).toStringList(), QStringList());
        QCOMPARE(restored.value(u"downloads/providers"_s).toStringList(),
                 (QStringList{u"PIXELDRAIN"_s, u"MEGA"_s}));
    }

    // A new setting has to be placed: in copiedSettings(), or here when it belongs to this PC.
    void everySettingIsPlaced() {
        const QStringList this_pc{
            u"downloads/directory"_s,         u"downloads/queueRunning"_s,
            u"downloads/scheduleStartAtMs"_s, u"downloads/jdownloader"_s,
            u"window/trayNoticeShown"_s,      u"ui/library/listWidth"_s,
            u"ui/library/filter"_s,           u"ui/library/onDiskOnly"_s,
            u"ui/downloads/queueFolded"_s,    u"ui/downloads/completedFolded"_s,
            u"ui/downloads/activeFolded"_s,   u"playback/playerSuggestionAnswered"_s};
        const QStringList this_pc_groups{u"proxy/"_s, u"jdownloader/"_s, u"remote/"_s,
                                         u"ui/window/"_s};
        QStringList keys;
        const auto collect = [&keys](const QString& file, const QString& pattern,
                                     const QString& prefix) {
            const auto source =
                QString::fromUtf8(read(QStringLiteral(ANIMEHUB_SOURCE_DIR "/") + file));
            QRegularExpression expression(pattern);
            for (const auto& match : expression.globalMatch(source))
                keys << prefix + match.captured(1);
        };
        const auto literal = u"QStringLiteral\\(\"([a-z]+/[A-Za-z]+)\"\\)"_s;
        collect(u"src/app/app_settings.cpp"_s, literal, {});
        collect(u"src/app/proxy_view.cpp"_s, literal, {});
        QDirIterator qml(QStringLiteral(ANIMEHUB_SOURCE_DIR "/qml"), {u"*.qml"_s}, QDir::Files,
                         QDirIterator::Subdirectories);
        while (qml.hasNext())
            collect(QDir(QStringLiteral(ANIMEHUB_SOURCE_DIR)).relativeFilePath(qml.next()),
                    u"settings\\.(?:setV|v)alue\\(\\s*\"([^\"]+)\""_s, u"ui/"_s);
        keys.removeAll(u"health/ready"_s); // an API path in proxy_view.cpp
        QVERIFY(keys.size() > 40);
        for (const auto& key : std::as_const(keys)) {
            const bool local = this_pc.contains(key) ||
                               std::ranges::any_of(this_pc_groups, [&key](const QString& group) {
                                   return key.startsWith(group);
                               });
            QVERIFY2(copiedSettings().contains(key) != local,
                     qPrintable(key + u" is in neither list, or in both"_s));
        }
        for (const auto& key : copiedSettings())
            QVERIFY2(keys.contains(key), qPrintable(key + u" is no setting"_s));
    }

    void restoresEveryVersionsLibrary_data() {
        QTest::addColumn<QStringList>("sql");
        QTest::addColumn<int>("schema");
        QTest::newRow("0.7.1") << QStringList{u"library-schema-9.sql"_s} << 9;
        QTest::newRow("schema 10")
            << QStringList{u"library-schema-9.sql"_s, u"schema-10.sql"_s} << 10;
        QTest::newRow("schema 11")
            << QStringList{u"library-schema-9.sql"_s, u"schema-10.sql"_s, u"schema-11.sql"_s} << 11;
        QTest::newRow("a newer one")
            << QStringList{u"library-schema-9.sql"_s, u"schema-99.sql"_s} << 99;
    }
    void restoresEveryVersionsLibrary() {
        QFETCH(QStringList, sql);
        QFETCH(int, schema);
        const auto library = path(u"old.sqlite3"_s);
        loadSql(library, sql);
        QCOMPARE(schemaOf(library), std::optional(schema));
        BackupManifest manifest;
        manifest.appVersion = u"0.7.1"_s;
        manifest.schema = schema;
        manifest.createdAt = QDateTime::currentDateTimeUtc();
        const auto copy = path(u"old.ahbackup"_s);
        QVERIFY(writeArchive(copy, manifest, library));
        fill(data_, u"Actual"_s, 1, 1);

        if (schema > currentSchema()) {
            const auto refused = checkCopy(copy);
            QCOMPARE(refused.error().issue, BackupIssue::NewerVersion);
            QCOMPARE(refused.error().version, u"0.7.1"_s);
            // The file's word counts, whatever its manifest says.
            manifest.schema = currentSchema();
            QVERIFY(writeArchive(copy, manifest, library));
            QCOMPARE(stageRestore(data_, copy).error().issue, BackupIssue::NewerVersion);
            QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
            QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
            return;
        }
        QVERIFY(checkCopy(copy));
        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s}); // not before the next start
        const auto outcome = applyPendingRestore(data_);
        QVERIFY2(outcome.state == RestoreOutcome::State::Restored,
                 qPrintable(outcome.error.detail));
        QCOMPARE(titles(data_), QStringList{u"Sousou no Frieren"_s});
        const auto database = Database::open(libraryPath(data_));
        QCOMPARE((*database)->schemaVersion(), currentSchema());
        library::LibraryRepository repository(**database);
        const auto episode = repository.episode(u"sousou-no-frieren"_s, 2);
        QCOMPARE((*episode)->positionMs, 60000);
        QVERIFY(!QFileInfo::exists(data_ + u"/restore"));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
    }

    void newerFormatIsRefused() {
        auto bytes = read(copyOf(u"Copia"_s));
        const auto size = qFromBigEndian<quint32>(bytes.constData() + 8);
        auto json = bytes.mid(12, size).replace("\"format\":1", "\"format\":2");
        write(path(u"new.ahbackup"_s),
              bytes.first(12) + json + QCryptographicHash::hash(json, QCryptographicHash::Sha256) +
                  bytes.mid(12 + size + 32));
        const auto refused = checkCopy(path(u"new.ahbackup"_s));
        QCOMPARE(refused.error().issue, BackupIssue::NewerVersion);
        QCOMPARE(refused.error().version, QStringLiteral(ANIMEHUB_VERSION));
    }

    void keepsTheQueueAndCanBeUndone() {
        const auto copy = copyOf(u"Copia"_s);
        fill(data_, u"Actual"_s, 3, 4);
        const auto run = [this](const QString& sql) {
            const auto database = Database::open(libraryPath(data_));
            auto rows = (*database)->run(sql);
            return rows && rows->next() ? rows->value(0) : QVariant(u"<failed>"_s);
        };
        run(u"INSERT INTO download (id, slug, number, anime_title, state, target_path, "
            "bytes_done, queue_order, created_at, updated_at) VALUES (41, 'actual-2', 4, "
            "'Actual 2', 'paused', 'D:/x/Actual 2 - 04', 500, 1, 1, 1), (57, 'copia-1', 3, "
            "'Copia 1', 'queued', 'D:/x/Copia 1 - 03', 0, 2, 1, 1)"_s);
        run(u"DELETE FROM download WHERE id = 57"_s);
        run(u"INSERT INTO download_request_receipt VALUES ('req', 4, 'SUB', 'actual-2', 41)"_s);
        const auto before = createCopy(data_, path(u"before.ahbackup"_s), BackupKind::Manual);
        QVERIFY(before);

        QVERIFY(stageRestore(data_, copy));
        auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Restored);
        QCOMPARE(outcome.restored.works, 2);
        QCOMPARE(titles(data_), (QStringList{u"Copia 1"_s, u"Copia 2"_s}));
        QCOMPARE(run(u"SELECT id FROM download"_s).toInt(), 41);
        QCOMPARE(run(u"SELECT bytes_done FROM download"_s).toInt(), 500);
        QCOMPARE(run(u"SELECT task_id FROM download_request_receipt"_s).toInt(), 41);
        QCOMPARE(run(u"SELECT seq FROM sqlite_sequence WHERE name = 'download'"_s).toInt(), 57);
        // Its download can still be recorded, though the work is not in this library.
        QCOMPARE(run(u"SELECT in_library FROM anime WHERE slug = 'actual-2'"_s).toInt(), 0);
        QCOMPARE(run(u"SELECT COUNT(*) FROM anime"_s).toInt(), 3);

        // Back to what there was, all of it.
        QVERIFY(QFileInfo::exists(outcome.previousCopy));
        QCOMPARE(readManifest(outcome.previousCopy)->kind, BackupKind::BeforeRestore);
        QVERIFY(stageRestore(data_, outcome.previousCopy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        const auto after = createCopy(data_, path(u"after.ahbackup"_s), BackupKind::Manual);
        QVERIFY(after);
        QCOMPARE(after->digest, before->digest);
        QCOMPARE(run(u"SELECT id FROM download"_s).toInt(), 41);
    }

    void restoresWhereThereIsNoLibrary() {
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        const auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Restored);
        QVERIFY(outcome.previousCopy.isEmpty());
        QVERIFY(outcome.damagedLibrary.isEmpty());
        QCOMPARE(titles(data_), (QStringList{u"Copia 1"_s, u"Copia 2"_s}));
    }

    void damagedLibraryIsSetAside() {
        const auto copy = copyOf(u"Copia"_s);
        const QByteArray wreck(20000, 'x');
        // The journal of the lost library, with changes not yet in it: whole, SQLite would put
        // them over the restored one.
        const auto lost = path(u"lost"_s);
        fill(lost, u"Perdida"_s, 40, 10);
        QByteArray journal;
        {
            const auto open = Database::open(libraryPath(lost));
            QVERIFY(open);
            QVERIFY((*open)->run(u"UPDATE anime SET synopsis = 'x', title = title || '!'"_s));
            journal = read(libraryPath(lost) + u"-wal"_s);
        }
        QVERIFY(journal.size() > 4096);
        write(libraryPath(data_), wreck);
        write(libraryPath(data_) + u"-wal"_s, journal);
        QVERIFY(isDamaged(libraryPath(data_)));
        QVERIFY(stageRestore(data_, copy));
        const auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Restored);
        QVERIFY(outcome.previousCopy.isEmpty());
        QCOMPARE(read(outcome.damagedLibrary), wreck);
        QCOMPARE(read(outcome.damagedLibrary + u"-wal"_s), journal);
        QCOMPARE(titles(data_), (QStringList{u"Copia 1"_s, u"Copia 2"_s}));
        QVERIFY(!isDamaged(libraryPath(data_)));
        QVERIFY(!isDamaged(path(u"nothing.sqlite3"_s)));
    }

    // Pages in the middle are garbage: it opens, but not all of it can be read.
    void partlyDamagedLibraryIsSetAside() {
        fill(data_, u"Actual"_s, 60, 20);
        auto bytes = read(libraryPath(data_));
        QVERIFY(bytes.size() > 100000);
        for (qsizetype at = 40960; at < bytes.size(); ++at)
            bytes[at] = 'x';
        write(libraryPath(data_), bytes);
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        const auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Restored);
        QCOMPARE(read(outcome.damagedLibrary).size(), bytes.size());
        QCOMPARE(titles(data_), (QStringList{u"Copia 1"_s, u"Copia 2"_s}));
    }

    void libraryInUseIsNotReplaced() {
        fill(data_, u"Actual"_s, 1, 1);
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        {
            const auto other = Database::open(libraryPath(data_));
            QVERIFY((*other)->run(u"SELECT * FROM anime"_s));
            const auto outcome = applyPendingRestore(data_);
            QCOMPARE(outcome.state, RestoreOutcome::State::Failed);
            QCOMPARE(outcome.error.issue, BackupIssue::LibraryBusy);
            QVERIFY((*other)->run(u"UPDATE anime SET favorite = 1"_s));
        }
        // And it does not come by surprise at some later start.
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
    }

    // Someone has just asked to restore: the window opens, whatever this one was started for.
    void startsAgainInSight() {
        QCOMPARE(restartArguments({u"--data-dir"_s, u"D:/perfil"_s, u"--tray"_s}),
                 QStringList({u"--data-dir"_s, u"D:/perfil"_s}));
        QCOMPARE(restartArguments({u"--notification"_s, u"-Embedding"_s}), QStringList());
        QCOMPARE(restartArguments({u"--post-update-verify"_s, u"token"_s, u"--api-base"_s,
                                   u"http://127.0.0.1:1"_s}),
                 QStringList({u"--api-base"_s, u"http://127.0.0.1:1"_s}));
        QCOMPARE(restartArguments({u"--post-update-verify"_s}), QStringList());
    }

    void killedAtEachStep_data() {
        QTest::addColumn<QString>("half");
        QTest::addColumn<QString>("step");
        QTest::addColumn<bool>("damaged");
        QTest::addColumn<bool>("restored"); // by the start that follows
        const auto row = [](const char* half, const char* step, bool damaged, bool restored) {
            QTest::addRow("%s %s%s", half, step, damaged ? " (damaged library)" : "")
                << QString::fromLatin1(half) << QString::fromLatin1(step) << damaged << restored;
        };
        row("--stage", "unpacked", false, false);
        row("--stage", "staged", false, false);
        row("--stage", "committed", false, true);
        for (const auto* step : {"saved", "queue", "replaced", "settings"})
            row("--apply", step, false, true);
        for (const auto* step : {"aside", "replaced", "settings"})
            row("--apply", step, true, true);
    }
    void killedAtEachStep() {
        QFETCH(QString, half);
        QFETCH(QString, step);
        QFETCH(bool, damaged);
        QFETCH(bool, restored);
        const auto copy = copyOf(u"Copia"_s, 30, 12);
        if (damaged)
            write(libraryPath(data_), QByteArray(20000, 'x'));
        else
            fill(data_, u"Actual"_s, 30, 12);
        const auto old_titles = titles(data_);
        const auto new_titles = titles(path(u"source-Copia"_s));
        QCOMPARE(new_titles.size(), 30);
        if (half == u"--apply")
            QCOMPARE(run({u"--stage"_s, data_, copy, u""_s}), 0);
        const auto arguments = half == u"--stage" ? QStringList{half, data_, copy, step}
                                                  : QStringList{half, data_, step};
        QCOMPARE(run(arguments), 9);

        const auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state,
                 restored ? RestoreOutcome::State::Restored : RestoreOutcome::State::None);
        QCOMPARE(titles(data_), restored ? new_titles : old_titles);
        if (restored && damaged)
            QCOMPARE(read(outcome.damagedLibrary), QByteArray(20000, 'x'));
        if (restored && !damaged) {
            QCOMPARE(readManifest(outcome.previousCopy)->works, 30);
            QVERIFY(checkCopy(outcome.previousCopy));
        }
        QVERIFY(!QFileInfo::exists(data_ + u"/restore"));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
    }

    // Whoever looks while it is replaced sees a library there, and never a piece of one.
    void thereIsAlwaysAWholeLibrary() {
        const auto copy = copyOf(u"Copia"_s, 400, 60);
        fill(data_, u"Actual"_s, 400, 60);
        const auto whole = std::min(QFileInfo(libraryPath(data_)).size(),
                                    QFileInfo(libraryPath(path(u"source-Copia"_s))).size()) /
                           2; // a packed copy takes up less
        QVERIFY(whole > 1000000);
        for (int round = 0; round < 5; ++round) {
            QVERIFY(stageRestore(data_, copy));
            std::atomic_bool stop = false;
            std::atomic_int looks = 0;
            std::atomic_int wrong = 0;
            std::thread observer([&, file = libraryPath(data_)] {
                while (!stop) {
                    // Without a handle on it, which would hold it on Windows.
                    if (QFileInfo(file).size() < whole)
                        ++wrong;
                    ++looks;
                }
            });
            const auto outcome = applyPendingRestore(data_);
            stop = true;
            observer.join();
            QCOMPARE(outcome.state, RestoreOutcome::State::Restored);
            QVERIFY(looks > 0);
            QCOMPARE(wrong, 0);
        }
    }

    // At any instant, not only between steps.
    void killedAtAnyMoment() {
        const auto first = copyOf(u"Uno"_s, 40, 12);
        const auto second = copyOf(u"Otro"_s, 40, 12);
        const auto first_titles = titles(path(u"source-Uno"_s));
        const auto second_titles = titles(path(u"source-Otro"_s));
        QVERIFY(QFile::copy(libraryPath(path(u"source-Uno"_s)), libraryPath(data_)));
        int changed = 0;
        auto now = first_titles;
        // How long a half takes on this machine, starting the process included.
        QElapsedTimer whole;
        whole.start();
        QCOMPARE(run({u"--stage"_s, data_, second, u""_s}), 0);
        const auto longest = static_cast<int>(whole.elapsed()) + 20;
        for (int round = 0; round < 20; ++round) {
            const auto& wanted = now == first_titles ? second : first;
            const auto& wanted_titles = now == first_titles ? second_titles : first_titles;
            for (const auto& arguments : {QStringList{u"--stage"_s, data_, wanted, u""_s},
                                          QStringList{u"--apply"_s, data_, u""_s}}) {
                QProcess process;
                process.start(QCoreApplication::applicationFilePath(), arguments);
                QVERIFY(process.waitForStarted());
                if (!process.waitForFinished(
                        QRandomGenerator::global()->bounded(longest / 4, longest))) {
                    process.kill();
                    QVERIFY(process.waitForFinished());
                }
            }
            const auto outcome = applyPendingRestore(data_);
            QVERIFY(outcome.state != RestoreOutcome::State::Failed);
            const auto after = titles(data_);
            QVERIFY2(after == now || after == wanted_titles, qPrintable(after.join(u',')));
            QVERIFY(outcome.state != RestoreOutcome::State::Restored || after == wanted_titles);
            changed += after != now ? 1 : 0;
            now = after;
            pruneCopies(data_, {});
        }
        qInfo("killed 40 times: %d restores done, the others left the library as it was", changed);
    }

    void automaticCopies() {
        QDateTime now(QDate(2026, 3, 2), QTime(9, 0));
        fill(data_, u"Obra"_s, 0, 0);
        BackupService service(data_, {.automaticDelay = std::chrono::milliseconds(0),
                                      .automaticInterval = std::chrono::milliseconds(0),
                                      .now = [&now] { return now; }});
        QSignalSpy finished(&service, &BackupService::automaticFinished);
        QSignalSpy failures(&service, &BackupService::automaticFailed);
        // It looks again and again; `turn` waits for a look that started after the change.
        const auto turn = [&] {
            finished.clear();
            if (!QTest::qWaitFor([&] { return finished.size() >= 3; }, 60000))
                return false;
            return true;
        };
        service.startAutomatic();
        QVERIFY(turn());
        QCOMPARE(copiesIn(data_).size(), 0); // nothing in the library yet
        fill(data_, u"Obra"_s, 2, 2);
        QTRY_COMPARE_WITH_TIMEOUT(copiesIn(data_).size(), 1, 60000);
        QCOMPARE(copiesIn(data_).first().manifest.kind, BackupKind::Automatic);
        QCOMPARE(QFileInfo(copiesIn(data_).first().path).fileName(), u"auto-2026-03-02.ahbackup"_s);
        // The same day, changed or not.
        fill(data_, u"Tarde"_s, 1, 1);
        QVERIFY(turn());
        QCOMPARE(copiesIn(data_).size(), 1);
        QCOMPARE(copiesIn(data_).first().manifest.works, 2);
        // The next one, with what changed.
        now = now.addDays(1);
        QTRY_COMPARE_WITH_TIMEOUT(copiesIn(data_).size(), 2, 60000);
        QCOMPARE(copiesIn(data_).first().manifest.works, 3);
        // Another day on which AnimeHub only looked its works up at the API.
        now = now.addDays(1);
        {
            const auto database = Database::open(libraryPath(data_));
            QVERIFY(
                (*database)->run(u"UPDATE anime SET refreshed_at = 5, episodes_synced_at = 6"_s));
        }
        QVERIFY(turn());
        QCOMPARE(copiesIn(data_).size(), 2);
        {
            const auto database = Database::open(libraryPath(data_));
            QVERIFY((*database)->run(u"UPDATE episode SET state = 2"_s));
        }
        QTRY_COMPARE_WITH_TIMEOUT(copiesIn(data_).size(), 3, 60000);
        // A library that was lost and began empty pushes nothing out.
        now = now.addDays(1);
        {
            const auto database = Database::open(libraryPath(data_));
            QVERIFY((*database)->run(u"DELETE FROM anime"_s));
        }
        QVERIFY(turn());
        QCOMPARE(copiesIn(data_).size(), 3);
        QCOMPARE(failures.size(), 0);
    }

    void keepsTheRightCopies() {
        fill(data_, u"Obra"_s, 1, 1);
        const auto folder = copiesFolder(data_);
        const auto add = [&](const QDate& day, BackupKind kind) {
            const auto source = path(u"one.sqlite3"_s);
            QFile::remove(source);
            const auto database = Database::open(libraryPath(data_));
            auto manifest = copyLibrary(**database, source);
            QVERIFY(manifest);
            manifest->kind = kind;
            manifest->createdAt = QDateTime(day, QTime(12, 0)).toUTC();
            QVERIFY(QDir().mkpath(folder));
            const auto name = (kind == BackupKind::Automatic ? u"auto-"_s : u"before-restore-"_s) +
                              day.toString(Qt::ISODate);
            QVERIFY(writeArchive(folder + u'/' + name + u".ahbackup"_s, *manifest, source));
        };
        const auto days = [&](BackupKind kind) {
            QStringList list;
            for (const auto& copy : copiesIn(data_)) {
                if (copy.manifest.kind == kind)
                    list << copy.manifest.createdAt.toLocalTime().date().toString(u"MM-dd"_s);
            }
            return list;
        };
        // One each day of ten weeks, pruned each day as the service does.
        const QDate monday(2026, 3, 2);
        for (int day = 0; day < 70; ++day) {
            add(monday.addDays(day), BackupKind::Automatic);
            pruneCopies(data_, {});
        }
        QCOMPARE(
            days(BackupKind::Automatic),
            (QStringList{u"05-10"_s, u"05-09"_s, u"05-08"_s, u"05-07"_s, u"05-06"_s, u"05-05"_s,
                         u"05-04"_s, u"05-03"_s, u"04-26"_s, u"04-19"_s, u"04-12"_s}));
        for (int day = 0; day < 5; ++day)
            add(monday.addDays(day), BackupKind::BeforeRestore);
        write(folder + u"/auto-2026-05-11.ahbackup"_s, "AHBACKUP cut");
        write(folder + u"/mine.ahbackup"_s, "not one, and not ours to delete");
        pruneCopies(data_, {});
        QCOMPARE(days(BackupKind::BeforeRestore),
                 (QStringList{u"03-06"_s, u"03-05"_s, u"03-04"_s}));
        QCOMPARE(days(BackupKind::Automatic).size(), 11);
        QVERIFY(!QFileInfo::exists(folder + u"/auto-2026-05-11.ahbackup"_s));
        QVERIFY(QFileInfo::exists(folder + u"/mine.ahbackup"_s));
        // Little room: the two newest stay.
        pruneCopies(data_, {.bytes = 1});
        QCOMPARE(days(BackupKind::Automatic), (QStringList{u"05-10"_s, u"05-09"_s}));
        QCOMPARE(days(BackupKind::BeforeRestore).size(), 3);
    }

    void findsEpisodesInAnotherFolder() {
        const auto old = path(u"old"_s);
        {
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            const auto add = [&](const QString& slug, const QString& title, int year,
                                 const QList<double>& numbers) {
                auto anime = work(slug, title);
                anime.startYear = year;
                QVERIFY(library.saveSnapshot(anime));
                QVERIFY(library.setInLibrary(slug, true));
                for (const auto number : numbers)
                    QVERIFY((*database)->run(
                        u"INSERT INTO episode (slug, number, known_at) VALUES (?, ?, 1)"_s,
                        {slug, number}));
            };
            add(u"frieren"_s, u"Frieren: Más allá"_s, 2023, {1, 2, 3, 12.5, 100});
            add(u"kanon-2002"_s, u"Kanon"_s, 2002, {1, 2});
            add(u"kanon-2006"_s, u"Kanon"_s, 2006, {1, 2});
            add(u"ova"_s, u"Especiales"_s, 2020, {1, 2});
            add(u"kanon-especial"_s, u"Kanon (Especial?)"_s, 2007, {1});
            add(u"retirada"_s, u"Retirada"_s, 2020, {1});
            QVERIFY(library.setInLibrary(u"retirada"_s, false));
            // What the library had: known sizes, one file for two episodes, one with a name of
            // its own, and one from before the work was called as it is now.
            const auto had = [&](const QString& slug, double number, const QString& file,
                                 qint64 size) {
                QVERIFY(library.setEpisodeFile(slug, number, old + u'/' + file, size));
            };
            had(u"frieren"_s, 1, u"Frieren Más allá/Frieren Más allá - 01.mp4"_s, 11);
            had(u"frieren"_s, 2, u"Frieren Más allá/Frieren Más allá - 02.mp4"_s, 22);
            had(u"frieren"_s, 3, u"Frieren Más allá/Old Name - 03.mkv"_s, 33);
            had(u"ova"_s, 1, u"varios/ova doble.mkv"_s, 44);
            had(u"ova"_s, 2, u"varios/ova doble.mkv"_s, 44);
            had(u"kanon-2002"_s, 2, u"Kanon/Kanon - 02.mp4"_s, 55);
        }
        // Its start on the new PC: nothing is where it was, and the library forgets it.
        const auto links = linkedFiles(data_);
        QVERIFY(links);
        QCOMPARE(links->size(), 6);
        {
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            for (const auto& file : *links)
                QVERIFY(library.removeEpisodeFile(file.slug, file.number, file.path));
        }
        const auto missing = rememberMissing(data_, *links);
        QVERIFY(missing);
        QCOMPARE(*missing, 6);
        QCOMPARE(*rememberMissing(data_, {}), 6); // and it is still known at the start after

        const auto folder = path(u"new disk"_s);
        const auto video = [&](const QString& name, qint64 size) {
            write(folder + u'/' + name, QByteArray(size, 'v'));
        };
        video(u"Anime/Frieren Más allá/Frieren Más allá - 01.mp4"_s, 11);
        // Cut short while it was copied to the new disk.
        video(u"Anime/Frieren Más allá/Frieren Más allá - 02.mp4"_s, 9);
        video(u"Anime/otra/Old Name - 03.mkv"_s, 33);
        // As a Mac writes it, downloaded after the copy was made.
        video(u"Anime/Frieren Más allá/"_s +
                  u"Frieren Más allá - 12.5.mp4"_s.normalized(QString::NormalizationForm_D),
              77);
        video(u"Anime/Frieren Más allá/Frieren Más allá - 100 (2).mp4"_s, 78);
        video(u"ova doble.mkv"_s, 44);
        video(u"Kanon/Kanon - 01.mp4"_s, 5);        // which of the two?
        video(u"Kanon (2006)/Kanon - 01.mp4"_s, 6); // this one is told by its folder
        video(u"Retirada/Retirada - 01.mp4"_s, 7);  // no longer in the library
        video(u"vacaciones.mp4"_s, 8);
        video(u"Kanon/Kanon (Especial ) - 01.mp4"_s, 9); // as earlier versions wrote it
        video(u"Anime/Frieren Más allá/Frieren Más allá - 02.mp4.part"_s, 3);
        video(u"notas.txt"_s, 3);
        const auto before = listing(folder);

        const auto result = searchFolder(data_, folder);
        QVERIFY(result);
        const auto text = [](const QList<FoundEpisode>& list) {
            QStringList lines;
            for (const auto& item : list)
                lines << item.slug + u' ' + QString::number(item.number);
            return lines;
        };
        QCOMPARE(
            text(result->found),
            (QStringList{u"ova 1"_s, u"ova 2"_s, u"frieren 1"_s, u"frieren 3"_s, u"frieren 12.5"_s,
                         u"frieren 100"_s, u"kanon-2006 1"_s, u"kanon-especial 1"_s}));
        QCOMPARE(text(result->missing), (QStringList{u"frieren 2"_s, u"kanon-2002 2"_s}));
        QCOMPARE(result->alreadyLinked, 0);
        QHash<QString, NotRecognised> unknown;
        for (const auto& item : result->unknown)
            unknown.insert(QDir(folder).relativeFilePath(item.path), item.reason);
        QCOMPARE(unknown.size(), 4);
        QCOMPARE(unknown.value(u"Anime/Frieren Más allá/Frieren Más allá - 02.mp4"_s),
                 NotRecognised::OtherSize);
        QCOMPARE(unknown.value(u"Kanon/Kanon - 01.mp4"_s), NotRecognised::SeveralWorks);
        QCOMPARE(unknown.value(u"Retirada/Retirada - 01.mp4"_s, NotRecognised::OtherSize),
                 NotRecognised::UnknownName);
        QCOMPARE(unknown.value(u"vacaciones.mp4"_s, NotRecognised::OtherSize),
                 NotRecognised::UnknownName);

        // Nothing is linked until it is asked for.
        QCOMPARE(linkedFiles(data_)->size(), 0);
        auto found = result->found;
        found.removeLast();
        found.last().size = 999; // changed since
        const auto linked = linkFound(data_, found);
        QVERIFY(linked);
        QCOMPARE(QSet<QString>(linked->begin(), linked->end()),
                 (QSet<QString>{u"ova"_s, u"frieren"_s}));
        QCOMPARE(linkedFiles(data_)->size(), 6);
        QCOMPARE(*rememberMissing(data_, *linkedFiles(data_)), 2);
        QCOMPARE(listing(folder), before);

        const auto again = searchFolder(data_, folder);
        QCOMPARE(text(again->found), (QStringList{u"kanon-2006 1"_s, u"kanon-especial 1"_s}));
        QCOMPARE(again->alreadyLinked, 5); // files: one of them holds two episodes
        QCOMPARE(searchFolder(data_, path(u"unplugged"_s)).error().issue,
                 BackupIssue::FolderMissing);
    }

    // Alone, without restoring: the folder moved and the library still names the old one.
    void followsAFolderThatMoved() {
        const auto old = path(u"old/Obra 1/Obra 1 - 01.mp4"_s);
        fill(data_, u"Obra"_s, 1, 2);
        write(old, "video");
        {
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            QVERIFY(library.setEpisodeFile(u"obra-1"_s, 1, old, 5));
        }
        QVERIFY(QDir().rename(path(u"old"_s), path(u"moved"_s)));
        const auto result = searchFolder(data_, path(u"moved"_s));
        QCOMPARE(result->found.size(), 1);
        QVERIFY(linkFound(data_, result->found));
        const auto links = linkedFiles(data_);
        QCOMPARE(links->size(), 1); // the old one is gone
        QCOMPARE(links->first().path, path(u"moved/Obra 1/Obra 1 - 01.mp4"_s));
    }

    void portableFolder() {
        const auto app = path(u"USB E/AnimeHub"_s);
        write(app + u"/AnimeHub.exe"_s, "app");
        QVERIFY(!findPortable(app + u"/AnimeHub.exe"_s));
        write(app + u"/portable.txt"_s, "");
        auto portable = findPortable(app + u"/AnimeHub.exe"_s);
        QVERIFY(portable);
        QCOMPARE(portable->data, app + u"/data"_s);
        QVERIFY(portable->writable);
        QCOMPARE(QDir(portable->data).entryList(QDir::Files), QStringList()); // no trace of asking
        QVERIFY(QFile::rename(app + u"/portable.txt"_s, app + u"/portable"_s));
        QVERIFY(findPortable(app + u"/AnimeHub.exe"_s));

        QCOMPARE(*followPortable(*portable), false);
        fill(portable->data, u"Obra"_s, 1, 2);
        const auto inside = portable->data + u"/downloads/Obra 1/Obra 1 - 01.mp4"_s;
        const auto outside = path(u"fuera/Obra 1 - 02.mp4"_s);
        write(inside, "video");
        write(outside, "video");
        {
            const auto database = Database::open(libraryPath(portable->data));
            library::LibraryRepository library(**database);
            QVERIFY(library.setEpisodeFile(u"obra-1"_s, 1, inside, 5));
            QVERIFY(library.setEpisodeFile(u"obra-1"_s, 2, outside, 5));
            QVERIFY((*database)->run(
                u"INSERT INTO download (slug, number, anime_title, state, target_path, "
                "queue_order, created_at, updated_at) VALUES ('obra-1', 2, 'Obra', 'paused', ?, "
                "1, 1, 1)"_s,
                {app + u"/videos/x"_s}));
            QSettings settings(settingsPath(portable->data), QSettings::IniFormat);
            settings.setValue(u"downloads/directory"_s, app + u"/videos"_s);
        }
        QCOMPARE(*followPortable(*portable), false);

        // The same stick with another letter.
        QVERIFY(QDir().rename(path(u"USB E"_s), path(u"USB F"_s)));
        const auto moved = path(u"USB F/AnimeHub"_s);
        portable = findPortable(moved + u"/AnimeHub.exe"_s);
        QCOMPARE(*followPortable(*portable), true);
        QStringList paths;
        const auto links = linkedFiles(portable->data);
        for (const auto& file : *links)
            paths << file.path;
        paths.sort();
        QStringList wanted{moved + u"/data/downloads/Obra 1/Obra 1 - 01.mp4"_s, outside};
        wanted.sort();
        QCOMPARE(paths, wanted);
        QVERIFY(QFileInfo::exists(wanted.first()) && QFileInfo::exists(wanted.last()));
        const QSettings settings(settingsPath(portable->data), QSettings::IniFormat);
        QCOMPARE(settings.value(u"downloads/directory"_s).toString(), moved + u"/videos"_s);
        const auto database = Database::open(libraryPath(portable->data));
        auto task = (*database)->run(u"SELECT target_path FROM download"_s);
        QVERIFY(task && task->next());
        QCOMPARE(task->value(0).toString(), moved + u"/videos/x"_s);
        QCOMPARE(*followPortable(*portable), false);

        // Where nothing can be written.
        const auto locked = path(u"locked"_s);
        write(locked + u"/portable"_s, "");
        write(locked + u"/data"_s, "a file in the way");
        QVERIFY(!findPortable(locked + u"/AnimeHub.exe"_s)->writable);
    }

    // The window's thread goes on turning while a big library is copied, checked and searched.
    void bigLibraryDoesNotHoldTheWindow() {
        fill(data_, u"Obra"_s, 1000, 20);
        const auto folder = path(u"videos"_s);
        for (int index = 1; index <= 1000; ++index) {
            const auto title = u"Obra %1"_s.arg(index);
            for (const auto* number : {"01", "02"})
                write(folder + u'/' + title + u'/' + title + u" - "_s +
                          QString::fromLatin1(number) + u".mp4"_s,
                      "v");
        }
        BackupService service(data_);
        QElapsedTimer beat;
        QTimer pulse;
        qint64 longest = 0;
        int beats = 0;
        connect(&pulse, &QTimer::timeout, this, [&] {
            longest = std::max(longest, beat.restart());
            ++beats;
        });
        const auto measure = [&](const char* what, const auto& start) {
            bool done = false;
            longest = 0;
            beats = 0;
            QElapsedTimer total;
            total.start();
            beat.start();
            pulse.start(0);
            start([&done](bool good) { done = good; });
            const bool finished = QTest::qWaitFor([&done] { return done; }, 120000);
            pulse.stop();
            qInfo("%s: %lld ms; longest pause of the window %lld ms", what, total.elapsed(),
                  longest);
            return finished && beats > 1;
        };
        const auto copy = path(u"big.ahbackup"_s);
        QVERIFY(measure("create", [&](const auto& done) {
            service.create(copy, [done](const Backed<BackupManifest>& made) {
                done(made && made->works == 1000 && made->episodesSeen == 19000);
            });
        }));
        qInfo("library %lld KB, copy %lld KB", QFileInfo(libraryPath(data_)).size() / 1000,
              QFileInfo(copy).size() / 1000);
        QVERIFY(measure("check", [&](const auto& done) {
            service.check(copy, [done](const Backed<BackupManifest>& made) { done(bool(made)); });
        }));
        QVERIFY(measure("stage", [&](const auto& done) {
            service.stage(copy, [done](const Backed<BackupManifest>& made) { done(bool(made)); });
        }));
        QList<FoundEpisode> found;
        int looked = 0;
        QVERIFY(measure("search", [&](const auto& done) {
            service.search(
                folder, [&looked](int videos) { looked = videos; },
                [done, &found](const Backed<SearchResult>& result) {
                    found = result ? result->found : QList<FoundEpisode>();
                    done(found.size() == 2000);
                });
        }));
        QCOMPARE(looked, 2000);
        int linked = 0;
        QVERIFY(measure("link", [&](const auto& done) {
            service.link(
                found, [&linked](int episodes) { linked = episodes; },
                [done](const Backed<QStringList>& works) { done(works->size() == 1000); });
        }));
        QCOMPARE(linked, 2000);
        QElapsedTimer apply;
        apply.start();
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        qInfo("restore at the start: %lld ms", apply.elapsed());
    }

    void cancelsWhatThePersonStops() {
        fill(data_, u"Obra"_s, 1, 1);
        BackupService service(data_);
        std::optional<BackupIssue> issue;
        service.create(path(u"x.ahbackup"_s), [&issue](const Backed<BackupManifest>& made) {
            if (!made)
                issue = made.error().issue;
        });
        service.cancel();
        // Either it was done already or it left nothing behind.
        bool listed = false;
        service.list([&listed](const Backed<QList<BackupCopy>>&) { listed = true; });
        QTRY_VERIFY(listed);
        QCOMPARE(QFileInfo::exists(path(u"x.ahbackup"_s)), !issue.has_value());
        QVERIFY(!issue || *issue == BackupIssue::Cancelled);
        bool made_again = false;
        service.create(path(u"y.ahbackup"_s), [&made_again](const Backed<BackupManifest>& made) {
            made_again = made.has_value();
        });
        QTRY_VERIFY(made_again);
    }
};

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    const auto arguments = QCoreApplication::arguments();
    if (arguments.size() > 2 && (arguments.at(1) == u"--stage" || arguments.at(1) == u"--apply"))
        return runHalf(arguments);
    BackupTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "backup_test.moc"
