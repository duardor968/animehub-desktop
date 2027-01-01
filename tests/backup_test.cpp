#include "backup/backup_service.h"
#include "backup/library_copy.h"
#include "backup/portable.h"
#include "backup/recover.h"
#include "backup/restore.h"
#include "backup/settings_copy.h"
#include "closed_folder.h"
#include "downloads/download_repository.h"
#include "library/library_repository.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSemaphore>
#include <QSettings>
#include <QSignalSpy>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#ifdef Q_OS_WIN
#define NOMINMAX
#include <Windows.h>
#else
#include <csignal>

#include <sys/resource.h>
#endif

using namespace animehub;
using namespace animehub::backup;
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;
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
// `--limited <bytes>` before them: no file can grow past that, as on a full disk. `--copy <data>
// <file>` makes a copy and answers 10 more than what went wrong.
int runHalf(QStringList arguments) {
#ifndef Q_OS_WIN
    if (arguments.at(1) == u"--limited") {
        std::signal(SIGXFSZ, SIG_IGN);
        const auto bytes = static_cast<rlim_t>(arguments.at(2).toLongLong());
        const rlimit limit{bytes, bytes};
        setrlimit(RLIMIT_FSIZE, &limit);
        arguments.remove(1, 2);
    }
#endif
    if (arguments.at(1) == u"--copy") {
        const auto made = createCopy(arguments.at(2), arguments.at(3), BackupKind::Automatic);
        return made ? 0 : 10 + static_cast<int>(made.error().issue);
    }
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

    static QVariant ask(const QString& data, const QString& sql) {
        const auto database = Database::open(libraryPath(data));
        if (!database)
            return u"<unreadable>"_s;
        auto rows = (*database)->run(sql);
        return rows && rows->next() ? rows->value(0) : QVariant(u"<none>"_s);
    }
    // A download of the first work of `fill`, half done.
    static void queueOne(const QString& data, const QString& slug) {
        const auto database = Database::open(libraryPath(data));
        QVERIFY((*database)->run(
            u"INSERT INTO download (slug, number, anime_title, state, target_path, bytes_done, "
            u"queue_order, created_at, updated_at) VALUES (?, 1, 'x', 'paused', 'x', 500, 1, 1, "
            u"1)"_s,
            {slug}));
    }
    // Garbage in the middle of a library that still opens.
    static void spoil(const QString& library) {
        auto bytes = read(library);
        QVERIFY(bytes.size() > 100000);
        for (qsizetype at = 40960; at < 49152; ++at)
            bytes[at] = 'x';
        write(library, bytes);
    }

    // One of everything a person puts in a library, and enough of it to fill pages.
    static void furnish(const QString& data) {
        fill(data, u"Actual"_s, 60, 20);
        const auto database = Database::open(libraryPath(data));
        QVERIFY(database);
        const auto upTo300 = u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n "
                             u"WHERE i < 300) "_s;
        for (const auto& sql : {
                 upTo300 + u"INSERT INTO franchise (title) SELECT 'Franquicia ' || i || "
                           u"' de la biblioteca de siempre' FROM n"_s,
                 u"INSERT INTO franchise_member (franchise_id, slug) SELECT (SELECT COUNT(*) FROM "
                 u"anime AS before WHERE before.slug < anime.slug) / 3 + 1, slug FROM anime"_s,
                 u"INSERT INTO media_file (path, path_key) SELECT 'D:/Anime/' || slug || '/' || "
                 u"number || '.mkv', slug || '/' || number FROM episode"_s,
                 u"INSERT INTO episode_file (slug, number, file_id) SELECT slug, number, id FROM "
                 u"episode JOIN media_file ON path_key = slug || '/' || number"_s,
                 u"INSERT INTO viewing (slug, number, source, started_at, ended_at) SELECT slug, "
                 u"number, 'player', 1, 2 FROM episode WHERE state = 2"_s,
                 u"INSERT INTO up_next (slug, number, added_at) SELECT slug, number, 1 FROM "
                 u"episode WHERE state = 0"_s,
                 u"INSERT INTO personal_exclusion (slug) SELECT slug FROM anime LIMIT 5"_s,
                 u"INSERT INTO anilist_match (slug, state, manual, checked_at) SELECT slug, "
                 u"'linked', 1, 1 FROM anime"_s,
                 u"INSERT INTO anime_relation (source_slug, target_slug) SELECT a.slug, b.slug "
                 u"FROM anime AS a, anime AS b LIMIT 900"_s,
             }) {
            const auto done = (*database)->run(sql);
            QVERIFY2(done, done ? "" : qPrintable(done.error().message));
        }
    }
    // Garbage over a page of rows of `table`.
    static void breakPageOf(const QString& data, const QString& table) {
        const auto root =
            ask(data, u"SELECT rootpage FROM sqlite_master WHERE name = '%1'"_s.arg(table))
                .toLongLong();
        const auto size = ask(data, u"PRAGMA page_size"_s).toLongLong();
        QVERIFY(root > 1 && size > 0);
        auto bytes = read(libraryPath(data));
        const auto number = [&bytes](qsizetype at, int length) {
            qint64 value = 0;
            for (int i = 0; i < length; ++i)
                value = value << 8 | static_cast<uchar>(bytes.at(at + i));
            return value;
        };
        auto page = (root - 1) * size;
        while (bytes.at(page) == 5) { // https://sqlite.org/fileformat.html: it points at others
            const auto middle = number(page + 3, 2) / 2;
            page = (number(page + number(page + 12 + 2 * middle, 2), 4) - 1) * size;
        }
        QCOMPARE(bytes.at(page), '\x0d');
        for (qsizetype at = page; at < page + size; ++at)
            bytes[at] = '\xff';
        write(libraryPath(data), bytes);
    }

    // `library.sqlite3` in the hands of another program: nobody else can open it, or, where the
    // system does not go that far, use it.
    class Held {
    public:
        explicit Held(const QString& file) {
#ifdef Q_OS_WIN
            handle_ = CreateFileW(QDir::toNativeSeparators(file).toStdWString().c_str(),
                                  GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
#else
            database_ = std::move(*Database::open(file));
            (void)database_->run(u"PRAGMA locking_mode = EXCLUSIVE"_s);
            (void)database_->run(u"BEGIN EXCLUSIVE"_s);
#endif
        }
        ~Held() {
#ifdef Q_OS_WIN
            CloseHandle(handle_);
#endif
        }
        Held(const Held&) = delete;
        Held& operator=(const Held&) = delete;

    private:
#ifdef Q_OS_WIN
        HANDLE handle_ = nullptr;
#else
        std::unique_ptr<Database> database_;
#endif
    };

    // `library.sqlite3` opens, and another program takes the rest of it and lets it go, again and
    // again: first for longer than SQLite insists, in all for less than AnimeHub does. SQLite says
    // "disk I/O error". On Linux, where a file is nobody's, it is what is written that fails.
    class TakenAndLetGo {
    public:
        explicit TakenAndLetGo(const QString& file) {
            QVERIFY(QFileInfo(file).size() > 2 * kOpened);
#ifdef Q_OS_WIN
            file_ = QDir::toNativeSeparators(file).toStdWString();
            take();
            QVERIFY(handle_ != INVALID_HANDLE_VALUE);
#else
            std::signal(SIGXFSZ, SIG_IGN);
            take();
#endif
            thread_ = std::jthread([this](const std::stop_token& stop) {
                for (const auto held : {2000ms, 700ms, 500ms}) {
                    for (const QDeadlineTimer end(held);
                         !end.hasExpired() && !stop.stop_requested();)
                        QThread::sleep(10ms);
                    letGo();
                    QThread::sleep(5ms);
                    take();
                }
                letGo();
            });
        }
        TakenAndLetGo(const TakenAndLetGo&) = delete;
        TakenAndLetGo& operator=(const TakenAndLetGo&) = delete;

    private:
        static constexpr int kOpened = 65536; // what opening it reads or writes, and more
#ifdef Q_OS_WIN
        // It may be gone for a moment, as another takes its place. SQLite's own locks are at the
        // first gigabyte.
        void take() {
            handle_ = CreateFileW(file_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
            if (handle_ == INVALID_HANDLE_VALUE)
                return;
            OVERLAPPED from{};
            from.Offset = kOpened;
            QVERIFY(
                LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, 0x40000000 - kOpened, 0, &from));
        }
        void letGo() {
            if (handle_ != INVALID_HANDLE_VALUE)
                CloseHandle(handle_);
        }
        std::wstring file_;
        HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
        static void limit(rlim_t bytes) {
            rlimit limits{};
            getrlimit(RLIMIT_FSIZE, &limits);
            limits.rlim_cur = std::min(bytes, limits.rlim_max);
            setrlimit(RLIMIT_FSIZE, &limits);
        }
        static void take() {
            limit(kOpened);
        }
        static void letGo() {
            limit(RLIM_INFINITY);
        }
#endif
        std::jthread thread_; // the last: it ends before the rest goes
    };

    // A disk with little room, mounted in `folder` until the test ends. Only where that bothers
    // nobody: the one ANIMEHUB_SMALL_DISK says, or a new one on GitHub's Windows.
    class SmallDisk {
    public:
        explicit SmallDisk(const QTemporaryDir& temp)
            : script_(temp.filePath(u"diskpart.txt"_s)),
              disk_(QDir::toNativeSeparators(temp.filePath(u"small.vhdx"_s))),
              folder_(qEnvironmentVariable("ANIMEHUB_SMALL_DISK")) {
#ifdef Q_OS_WIN
            if (folder_.isEmpty() && qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
                folder_ = temp.filePath(u"small"_s);
                QDir().mkpath(folder_);
                made_ = true;
                diskpart({u"create vdisk file=\"%1\" maximum=48 type=expandable"_s.arg(disk_),
                          u"select vdisk file=\"%1\""_s.arg(disk_), u"attach vdisk"_s,
                          u"convert mbr"_s, u"create partition primary"_s});
                // diskpart cannot format there.
                answer(u"powershell"_s,
                       {u"-NoProfile"_s, u"-Command"_s,
                        u"$ErrorActionPreference = 'Stop'; $p = Get-DiskImage '%1' | Get-Disk | "
                        u"Get-Partition; $null = $p | Format-Volume -FileSystem NTFS -Force; $p | "
                        u"Add-PartitionAccessPath -AccessPath '%2'"_s.arg(
                            disk_, QDir::toNativeSeparators(folder_))});
            }
#endif
            // Never the disk of the machine: it would be filled up.
            const auto size = folder_.isEmpty() ? 0 : QStorageInfo(folder_).bytesTotal();
            if (size <= 0 || size > 64LL * 1024 * 1024)
                folder_.clear();
        }
        ~SmallDisk() {
            if (made_)
                diskpart({u"select vdisk file=\"%1\""_s.arg(disk_), u"detach vdisk"_s});
        }
        SmallDisk(const SmallDisk&) = delete;
        SmallDisk& operator=(const SmallDisk&) = delete;

        // Empty when there is none.
        [[nodiscard]] QString folder() const {
            return folder_;
        }
        // Fills it up to `left` free bytes.
        void leave(qint64 left) const {
            QFile filler(folder_ + u"/filler"_s);
            QVERIFY(filler.open(QIODevice::WriteOnly));
            QStorageInfo disk(folder_);
            while (disk.bytesAvailable() > left) {
                const auto size = std::clamp<qint64>(disk.bytesAvailable() - left, 1024, 65536);
                if (filler.write(QByteArray(size, 'f')) != size || !filler.flush())
                    break;
                disk.refresh();
            }
        }
        void empty() const {
            QFile::remove(folder_ + u"/filler"_s);
        }

    private:
        static void answer(const QString& program, const QStringList& arguments) {
            QProcess process;
            process.start(program, arguments);
            if (!process.waitForFinished(120000) || process.exitCode() != 0)
                qWarning("%s: %s %s", qPrintable(program),
                         process.readAllStandardOutput().simplified().constData(),
                         process.readAllStandardError().simplified().constData());
        }
        // From a file it stops at the first thing that fails.
        void diskpart(const QStringList& lines) const {
            write(script_, lines.join(u"\r\n"_s).toUtf8());
            answer(u"diskpart"_s, {u"/s"_s, QDir::toNativeSeparators(script_)});
        }

        QString script_;
        QString disk_;
        QString folder_;
        bool made_ = false;
    };

    // After a restore that found no room or a library in other hands: done whole, or nothing.
    static void wholeOrNothing(const QString& data, bool restored) {
        QCOMPARE(titles(data).first(), restored ? u"Copia 1"_s : u"Actual 1"_s);
        QCOMPARE(ask(data, u"SELECT bytes_done FROM download"_s).toInt(), 500);
        QCOMPARE(librariesAside(data).size(), 0);
        QVERIFY(!QFileInfo::exists(data + u"/restore/restore.json"_s));
        const auto copies = copiesIn(data);
        QCOMPARE(copies.size(), restored ? 1 : 0); // to undo it, or nothing
        if (restored)
            QVERIFY(checkCopy(copies.first().path));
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

    // The playlist goes in the copy, in its order.
    void keepsThePlaylist() {
        const auto source = path(u"source"_s);
        fill(source, u"Copia"_s, 2, 3);
        {
            const auto database = Database::open(libraryPath(source));
            library::UpNext list(**database);
            QVERIFY(list.put({.slug = u"copia-1"_s, .number = 3}, library::UpNext::Place::Last));
            QVERIFY(list.put({.slug = u"copia-2"_s, .number = 3}, library::UpNext::Place::First));
            QVERIFY(list.put({.slug = u"copia-1"_s, .number = 2}, library::UpNext::Place::First));
        }
        const auto copy = path(u"Copia.ahbackup"_s);
        QVERIFY(createCopy(source, copy, BackupKind::Manual));
        fill(data_, u"Actual"_s, 1, 3);
        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        const auto database = Database::open(libraryPath(data_));
        const auto episodes = library::UpNext(**database).episodes();
        QVERIFY(episodes);
        QStringList order;
        for (const auto& episode : *episodes)
            order << episode.key.slug + u' ' + QString::number(episode.key.number);
        QCOMPARE(order, (QStringList{u"copia-1 2"_s, u"copia-2 3"_s, u"copia-1 3"_s}));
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
                                             u"slug IN ('obra-1', 'obra-200')"_s);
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
                u"queue_order, created_at, updated_at, engine_device) VALUES ('obra-1', 1, 'Obra', "
                u"'queued', 'D:/SECRETQUEUE/x', 1, 1, 1, 'SECRETDEVICE')"_s));
            QVERIFY((*database)->run(u"INSERT INTO download_request_receipt VALUES "
                                     u"('SECRETREQUEST', 1, 'SUB', 'obra-1', 1)"_s));
            QVERIFY((*database)->run(
                u"INSERT INTO jd_pending_cancel (engine, engine_endpoint, engine_device, "
                u"engine_job_id, engine_link_ids, engine_destination, created_at) VALUES "
                u"('jd_local', 'http://127.0.0.1:3128', 'SECRETJDDEV', 77, '[88]', "
                u"'D:/SECRETSTAGE/.jd-1', 1)"_s));
        }
        {
            QSettings settings(settingsPath(data_), QSettings::IniFormat);
            settings.setValue(u"downloads/directory"_s, u"D:/SECRETFOLDER"_s);
            settings.setValue(u"proxy/username"_s, u"SECRETUSER"_s);
            settings.setValue(u"jdownloader/device"_s, u"SECRETJD"_s);
            settings.setValue(u"jdownloader/executable"_s, u"C:/SECRETEXE"_s);
            settings.setValue(u"playback/playerPaths/vlc"_s, u"C:/SECRETPLAYER/vlc.exe"_s);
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
            settings.setValue(u"playback/playerPaths/vlc"_s, u"E:/Portable/VLC/vlc.exe"_s);
        }
        QVERIFY(writeSettings(other, made->settings));
        const QSettings restored(other, QSettings::IniFormat);
        QCOMPARE(restored.value(u"downloads/directory"_s).toString(), u"E:/Anime"_s);
        QCOMPARE(restored.value(u"playback/playerPaths/vlc"_s).toString(),
                 u"E:/Portable/VLC/vlc.exe"_s);
        QVERIFY(!restored.contains(u"downloads/concurrent"_s));
        QCOMPARE(restored.value(u"downloads/dubbed"_s).toBool(), true);
        QVERIFY(restored.contains(u"downloads/disabledProviders"_s));
        QCOMPARE(restored.value(u"downloads/disabledProviders"_s).toStringList(), QStringList());
        QCOMPARE(restored.value(u"downloads/providers"_s).toStringList(),
                 (QStringList{u"PIXELDRAIN"_s, u"MEGA"_s}));
    }

    // Of a feature that is gone, a copy may still say something: the rest of it comes all the same.
    void restoresAroundASettingThatIsGone() {
        const auto settings = settingsPath(data_);
        QVERIFY(writeSettings(settings, {{u"downloads/dubbed"_s, u"true"_s},
                                         {u"integrations/aniListSync"_s, u"true"_s},
                                         {u"integrations/gone"_s, u"true"_s}}));
        const auto after = QSettings(settings, QSettings::IniFormat).allKeys();
        QCOMPARE(after, (QStringList{u"downloads/dubbed"_s, u"integrations/aniListSync"_s}));
        // Left in settings.ini, it goes into no copy.
        QSettings(settings, QSettings::IniFormat).setValue(u"integrations/gone"_s, true);
        const auto copied = readSettings(settings);
        QVERIFY(copied);
        QCOMPARE(QStringList(copied->keys()), after);
    }

    // A new setting has to be placed: in copiedSettings(), or here when it belongs to this PC.
    void everySettingIsPlaced() {
        const QStringList this_pc{
            u"downloads/directory"_s,         u"downloads/queueRunning"_s,
            u"downloads/scheduleStartAtMs"_s, u"downloads/laterStartMs"_s,
            u"downloads/jdownloader"_s,       u"ui/downloads/laterFolded"_s,
            u"window/trayNoticeShown"_s,      u"ui/library/listWidth"_s,
            u"ui/library/filter"_s,           u"ui/library/onDiskOnly"_s,
            u"ui/downloads/queueFolded"_s,    u"ui/downloads/completedFolded"_s,
            u"ui/downloads/activeFolded"_s,   u"playback/playerSuggestionAnswered"_s};
        const QStringList this_pc_groups{u"proxy/"_s, u"jdownloader/"_s, u"remote/"_s,
                                         u"ui/window/"_s, u"playback/playerPaths/"_s};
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
        QTest::newRow("schema 12") << QStringList{u"library-schema-9.sql"_s, u"schema-10.sql"_s,
                                                  u"schema-11.sql"_s, u"schema-12.sql"_s}
                                   << 12;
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
            u"bytes_done, queue_order, created_at, updated_at) VALUES (41, 'actual-2', 4, "
            u"'Actual 2', 'paused', 'D:/x/Actual 2 - 04', 500, 1, 1, 1), (57, 'copia-1', 3, "
            u"'Copia 1', 'queued', 'D:/x/Copia 1 - 03', 0, 2, 1, 1)"_s);
        run(u"DELETE FROM download WHERE id = 57"_s);
        run(u"INSERT INTO download_request_receipt VALUES ('req', 4, 'SUB', 'actual-2', 41)"_s);
        run(u"INSERT INTO jd_pending_cancel (engine, engine_endpoint, engine_device, "
            u"engine_job_id, engine_link_ids, engine_destination, created_at) VALUES "
            u"('jd_local', 'http://127.0.0.1:3128', '', 91, '[92]', 'D:/x/.jd-91', 1)"_s);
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
        QCOMPARE(run(u"SELECT engine_job_id FROM jd_pending_cancel"_s).toInt(), 91);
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
        QCOMPARE(run(u"SELECT engine_job_id FROM jd_pending_cancel"_s).toInt(), 91);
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

    // Its AniList session cannot be read in it, and its token is not there: nobody's account is
    // left for its service to settle it. Of a library that is gone, the same.
    void damagedLibraryLeavesItsSessionInDoubt() {
        const auto copy = copyOf(u"Copia"_s);
        const auto account = u"SELECT COUNT(*) || ' ' || user_id || name || expired FROM "
                             u"anilist_account"_s;
        for (const bool gone : {false, true}) {
            if (gone)
                QVERIFY(QFile::remove(libraryPath(data_)));
            else
                write(libraryPath(data_), QByteArray(20000, 'x'));
            QVERIFY(stageRestore(data_, copy));
            QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
            QCOMPARE(ask(data_, account).toString(), u"1 00"_s);
        }
        // A whole library knows: nothing is in doubt.
        {
            const auto database = Database::open(libraryPath(data_));
            QVERIFY((*database)->run(u"DELETE FROM anilist_account"_s));
        }
        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QCOMPARE(ask(data_, u"SELECT COUNT(*) FROM anilist_account"_s).toInt(), 0);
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

    // The disk is nearly full when AnimeHub starts to restore: nothing it cannot do is damage.
    void fullDiskIsNoDamage() {
        const auto copy = copyOf(u"Copia"_s, 30, 12);
        const auto healthy = path(u"healthy"_s);
        fill(healthy, u"Actual"_s, 60, 12);
        queueOne(healthy, u"actual-1"_s);
        const auto size = QFileInfo(libraryPath(healthy)).size();
        const SmallDisk disk(*temp_);
        const auto start = [&](const QString& data) {
            QDir(data).removeRecursively();
            QVERIFY(QDir().mkpath(copiesFolder(data)));
            QVERIFY(QFile::copy(libraryPath(healthy), libraryPath(data)));
        };
        const auto harmless = [](int issue) {
            return issue == int(BackupIssue::CannotWrite) ||
                   issue == int(BackupIssue::LibraryUnavailable);
        };
        int restored = 0;
        int refused = 0;
#ifndef Q_OS_WIN
        for (const qint64 most :
             {qint64(0), qint64(16384), qint64(65536), size / 2, size, size + 65536, size * 2}) {
            start(data_);
            QVERIFY(stageRestore(data_, copy));
            const auto limited = QStringList{u"--limited"_s, QString::number(most)};
            const int code = run(limited + QStringList{u"--apply"_s, data_, u""_s});
            QVERIFY(code == 0 || code == 1);
            wholeOrNothing(data_, code == 0);
            if (QTest::currentTestFailed())
                return;
            ++(code == 0 ? restored : refused);
            start(data_);
            const int made =
                run(limited +
                    QStringList{u"--copy"_s, data_, copiesFolder(data_) + u"/auto-x.ahbackup"_s});
            QVERIFY2(made == 0 || harmless(made - 10), qPrintable(QString::number(made)));
        }
        QVERIFY(restored > 0 && refused > 0);
#endif
        if (disk.folder().isEmpty()) {
#ifdef Q_OS_WIN
            QVERIFY2(!qEnvironmentVariableIsSet("GITHUB_ACTIONS"), "no small disk");
            QSKIP("Needs a small disk");
#endif
            return;
        }
        restored = refused = 0;
        const auto data = disk.folder() + u"/data"_s;
        for (const int left : {0, 16, 64, 256, 272, 1024, 4096}) {
            QElapsedTimer round;
            round.start();
            start(data);
            QVERIFY(stageRestore(data, copy));
            disk.leave(left * 1024LL);
            const auto outcome = applyPendingRestore(data);
            disk.empty();
            const bool done = outcome.state == RestoreOutcome::State::Restored;
            QVERIFY(done || harmless(int(outcome.error.issue)));
            wholeOrNothing(data, done);
            if (QTest::currentTestFailed())
                return;
            ++(done ? restored : refused);
            start(data);
            {
                const auto window = Database::open(libraryPath(data)); // AnimeHub is running
                disk.leave(left * 1024LL);
                const auto made = createCopy(data, copiesFolder(data) + u"/auto-x.ahbackup"_s,
                                             BackupKind::Automatic);
                disk.empty();
                QVERIFY2(made || harmless(int(made.error().issue)),
                         qPrintable(QString::number(left)));
            }
            qInfo("%d KiB free: %s, %lld ms", left, done ? "restored" : "refused", round.elapsed());
        }
        QVERIFY(restored > 0 && refused > 0);
        QDir(data).removeRecursively();
    }

    // Another program has the library while AnimeHub starts.
    void heldLibraryIsNoDamage() {
        const auto copy = copyOf(u"Copia"_s);
        fill(data_, u"Actual"_s, 3, 4);
        queueOne(data_, u"actual-1"_s);
        QVERIFY(stageRestore(data_, copy));
        {
            const Held held(libraryPath(data_));
            const auto outcome = applyPendingRestore(data_);
            QCOMPARE(outcome.state, RestoreOutcome::State::Failed);
            QVERIFY(outcome.error.issue == BackupIssue::LibraryBusy ||
                    outcome.error.issue == BackupIssue::LibraryUnavailable);
            const auto made = createCopy(data_, path(u"x.ahbackup"_s), BackupKind::Automatic);
            QVERIFY(!made && made.error().issue != BackupIssue::LibraryDamaged);
        }
        wholeOrNothing(data_, false);
        // It lets go in a moment, as an antivirus or a sync program does: the restore waits for it.
        QVERIFY(stageRestore(data_, copy));
        auto held = std::make_unique<Held>(libraryPath(data_));
        RestoreOutcome outcome;
        std::thread start([&] { outcome = applyPendingRestore(data_); });
        QTest::qWait(1500);
        held.reset();
        start.join();
        QVERIFY2(outcome.state == RestoreOutcome::State::Restored,
                 qPrintable(outcome.error.detail));
        QVERIFY(outcome.damagedLibrary.isEmpty());
        wholeOrNothing(data_, true);
    }

    // It takes it and lets it go while it is being read: the restore starts again, and nothing is
    // damaged.
    void takenAndLetGoIsNoDamage() {
        const auto copy = copyOf(u"Copia"_s);
        fill(data_, u"Actual"_s, 60, 12);
        queueOne(data_, u"actual-1"_s);
        QVERIFY(stageRestore(data_, copy));
        {
            const TakenAndLetGo taken(libraryPath(data_));
            const auto outcome = applyPendingRestore(data_);
            QVERIFY2(outcome.state == RestoreOutcome::State::Restored,
                     qPrintable(outcome.error.detail));
            QVERIFY(outcome.damagedLibrary.isEmpty());
        }
        wholeOrNothing(data_, true);
    }

    // Without room even for the lock, and nothing to restore: no failure to tell.
    void nothingPendingIsNoFailure() {
#ifdef Q_OS_WIN
        QSKIP("Needs a limit on the size of files");
#else
        fill(data_, u"Actual"_s, 1, 1);
        write(data_ + u"/restore/rubbish"_s, "x");
        QCOMPARE(run({u"--limited"_s, u"0"_s, u"--apply"_s, data_, u""_s}), 0);
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        QCOMPARE(run({u"--limited"_s, u"0"_s, u"--apply"_s, data_, u""_s}), 1);
        QVERIFY(!QFileInfo::exists(data_ + u"/restore/restore.json"_s));
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
#endif
    }

    // A start that died as it made its lock left it empty: it stops nobody after it.
    void emptyLockIsNobodys() {
        fill(data_, u"Actual"_s, 1, 1);
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        write(data_ + u"/restore.lock"_s, "");
        QElapsedTimer waited;
        waited.start();
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QVERIFY(waited.elapsed() < 30000);
    }

    // Tried again and again, it does not push out the copies made before.
    void failedRestoreLeavesNoCopy() {
        fill(data_, u"Actual"_s, 1, 1);
        QVERIFY(QDir().mkpath(copiesFolder(data_)));
        const auto good = copiesFolder(data_) + u"/before-restore-1.ahbackup"_s;
        QVERIFY(createCopy(data_, good, BackupKind::BeforeRestore));
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        // Its place is taken by what cannot be replaced.
        QFile::remove(data_ + u"/restore/library.sqlite3"_s);
        QVERIFY(QDir().mkpath(data_ + u"/restore/library.sqlite3/x"_s));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Failed);
        QCOMPARE(copiesIn(data_).size(), 1);
        QCOMPARE(copiesIn(data_).first().path, good);
    }

    // What a restore put aside is in the list, stays there, and gives back what can be read.
    void damagedLibraryCanBeRecovered() {
        fill(data_, u"Actual"_s, 60, 20);
        {
            QSettings settings(settingsPath(data_), QSettings::IniFormat);
            settings.setValue(u"downloads/concurrent"_s, 5);
        }
        spoil(libraryPath(data_));
        const auto copy = copyOf(u"Copia"_s);
        QVERIFY(stageRestore(data_, copy));
        const auto first = applyPendingRestore(data_);
        QVERIFY(!first.damagedLibrary.isEmpty());
        // Another one, wrecked whole, and a while of copies after it.
        write(libraryPath(data_), QByteArray(20000, 'x'));
        QVERIFY(stageRestore(data_, copy));
        const auto second = applyPendingRestore(data_);
        QVERIFY(!second.damagedLibrary.isEmpty());
        pruneCopies(data_, {.daily = 0, .weekly = 0, .beforeRestore = 0, .bytes = 0});
        QStringList damaged;
        for (const auto& item : copiesIn(data_)) {
            QCOMPARE(item.manifest.kind, BackupKind::Damaged);
            QVERIFY(item.size > 0 && item.manifest.createdAt.isValid());
            damaged << item.path;
        }
        QCOMPARE(damaged, (QStringList{second.damagedLibrary, first.damagedLibrary}));

        // It is that file that is damaged: the library in use opens.
        QCOMPARE(checkCopy(second.damagedLibrary).error().issue, BackupIssue::Damaged);
        QCOMPARE(stageRestore(data_, second.damagedLibrary).error().issue, BackupIssue::Damaged);
        const auto before = read(first.damagedLibrary);
        const auto readable = checkCopy(first.damagedLibrary);
        QVERIFY2(readable, readable ? "" : qPrintable(readable.error().detail));
        QVERIFY(readable->works > 20);
        QVERIFY(readable->episodesSeen > 300);
        QVERIFY(stageRestore(data_, first.damagedLibrary));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        const auto now = titles(data_);
        QCOMPARE(now.size(), readable->works);
        QVERIFY(now.first().startsWith(u"Actual"));
        QCOMPARE(ask(data_, u"SELECT COUNT(*) FROM pragma_foreign_key_check"_s).toInt(), 0);
        QCOMPARE(QSettings(settingsPath(data_), QSettings::IniFormat)
                     .value(u"downloads/concurrent"_s)
                     .toInt(),
                 5);
        QCOMPARE(read(first.damagedLibrary), before);
        QCOMPARE(QDir(copiesFolder(data_))
                     .entryList({u"check-*"_s, u"recover-*"_s}, QDir::Dirs | QDir::Files),
                 QStringList());
    }

    // The library does not open and no copy is whole: what it can be replaced with.
    void findsWhatToOfferWithoutCopies() {
        const auto library = libraryPath(data_);
        QVERIFY(!findRescue(data_));
        write(library, QByteArray(20000, 'x'));
        QVERIFY(!findRescue(data_));
        // Of the one in use it is said that it is the library, and of one kept, that it is a copy.
        QCOMPARE(checkCopy(library).error().issue, BackupIssue::LibraryDamaged);
        const auto wrecked = library + u".wrecked.bak"_s;
        write(wrecked, QByteArray(20000, 'x'));
        QCOMPARE(checkCopy(wrecked).error().issue, BackupIssue::Damaged);
        QVERIFY(QFile::remove(wrecked));
        // One of another place is a copy too, even with its name.
        const auto elsewhere = path(u"usb"_s);
        QVERIFY(QDir().mkpath(elsewhere));
        write(libraryPath(elsewhere), QByteArray(20000, 'x'));
        BackupService service(data_, {});
        std::optional<BackupIssue> said;
        for (const auto& [file, issue] : {std::pair(libraryPath(elsewhere), BackupIssue::Damaged),
                                          std::pair(library, BackupIssue::LibraryDamaged)}) {
            said.reset();
            service.check(file, [&said](const auto& read) { said = read.error().issue; });
            QTRY_VERIFY(said);
            QCOMPARE(*said, issue);
            QCOMPARE(stageRestore(data_, file).error().issue, issue);
        }
        QVERIFY(!QDir(data_).entryList().filter(u"check-"_s).size());

        // The one kept when AnimeHub was updated, as an older version left it.
        const auto older = library + u".schema-3.bak"_s;
        const auto old = path(u"vieja"_s);
        fill(old, u"Vieja"_s, 5, 3);
        QVERIFY(QFile::copy(libraryPath(old), older));
        const auto kept = read(older);
        auto rescue = findRescue(data_);
        QVERIFY(rescue);
        QCOMPARE(rescue->from, Rescue::From::BeforeUpdate);
        QCOMPARE(rescue->manifest.works, 5);
        QVERIFY(rescue->manifest.createdAt.isValid() && !rescue->manifest.hasSettings);
        QVERIFY(stageRestore(data_, rescue->path));
        auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Restored);
        QCOMPARE(read(outcome.damagedLibrary), QByteArray(20000, 'x'));
        QCOMPARE(titles(data_).size(), 5);
        QCOMPARE(read(older), kept);

        // More of the damaged one can be read than the older one had.
        for (const auto* suffix : {"", "-wal", "-shm"})
            QFile::remove(library + QLatin1StringView(suffix));
        fill(data_, u"Actual"_s, 60, 20);
        // As many works in both: the one with more episodes seen.
        const auto newer = library + u".schema-9.bak"_s;
        QVERIFY(QFile::copy(library, newer));
        QVERIFY(
            (*Database::open(library))->run(u"UPDATE episode SET state = 0 WHERE number = 1"_s));
        rescue = findRescue(data_);
        QVERIFY(rescue);
        QCOMPARE(rescue->from, Rescue::From::BeforeUpdate);
        QCOMPARE(rescue->manifest.works, 60);
        QVERIFY(QFile::remove(newer));
        spoil(library);
        rescue = findRescue(data_);
        QVERIFY(rescue);
        QCOMPARE(rescue->from, Rescue::From::Damaged);
        QVERIFY(rescue->manifest.works > 20);
        QVERIFY(stageRestore(data_, rescue->path));
        outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Restored);
        QVERIFY(!outcome.damagedLibrary.isEmpty());
        QCOMPARE(titles(data_).size(), rescue->manifest.works);

        // A whole copy goes before all of it, and a damaged one is passed over.
        QVERIFY(QFile::copy(copyOf(u"Copia"_s), copiesFolder(data_) + u"/auto-1.ahbackup"_s));
        write(copiesFolder(data_) + u"/auto-2.ahbackup"_s, "x");
        rescue = findRescue(data_);
        QCOMPARE(rescue->from, Rescue::From::Copy);
        QCOMPARE(rescue->manifest.works, 2);
    }

    // One work, just added, is something to give back.
    void aLibraryWithOneWorkIsOffered() {
        fill(data_, u"Uno"_s, 1, 0);
        const auto library = libraryPath(data_);
        QVERIFY(QFile::copy(library, path(u"before"_s)));
        QVERIFY((*Database::open(library))->run(u"UPDATE anime SET note = 'x'"_s));
        auto rescue = findRescue(data_);
        QVERIFY(rescue);
        QCOMPARE(rescue->from, Rescue::From::Damaged);
        QCOMPARE(rescue->manifest.works, 1);
        for (const auto* suffix : {"", "-wal", "-shm"})
            QFile::remove(library + QLatin1StringView(suffix));
        QVERIFY(QFile::copy(path(u"before"_s), library));
        QVERIFY(QFile::copy(library, library + u".pre-update-0.7.1.bak"_s));
        rescue = findRescue(data_);
        QVERIFY(rescue);
        QCOMPARE(rescue->from, Rescue::From::BeforeUpdate);
        QCOMPARE(rescue->manifest.works, 1);
    }

    // The library of right after an update with one page of it lost: the one kept before the
    // update still has what was there.
    void theOneBeforeTheUpdateGivesBackWhatAPageHad_data() {
        QTest::addColumn<QString>("table");
        for (const auto* table :
             {"anime", "episode", "franchise", "franchise_member", "media_file", "episode_file",
              "viewing", "up_next", "personal_exclusion", "anilist_match", "anime_relation"})
            QTest::newRow(table) << QString::fromLatin1(table);
    }
    void theOneBeforeTheUpdateGivesBackWhatAPageHad() {
        QFETCH(QString, table);
        furnish(data_);
        const auto rows = u"SELECT COUNT(*) FROM "_s + table;
        const auto had = ask(data_, rows).toInt();
        QVERIFY(had > 0);
        QVERIFY(QFile::copy(libraryPath(data_), libraryPath(data_) + u".pre-update-0.7.1.bak"_s));
        {
            // What was only looked at in the catalogue since, and what AniList's was told by
            // itself.
            const auto database = Database::open(libraryPath(data_));
            QVERIFY((*database)->run(
                u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 400) "
                u"INSERT INTO anime (slug, title) SELECT 'visto-' || i, 'Visto' FROM n"_s));
            QVERIFY((*database)->run(u"INSERT INTO anilist_match (slug, state, checked_at) SELECT "
                                     u"slug, 'missing', 1 FROM anime WHERE in_library = 0"_s));
        }
        breakPageOf(data_, table);
        const auto rescue = findRescue(data_);
        QVERIFY(rescue);
        QCOMPARE(rescue->from, Rescue::From::BeforeUpdate);
        QCOMPARE(QDir(data_).entryList({u"check-*"_s}, QDir::Dirs), QStringList());
        QVERIFY(stageRestore(data_, rescue->path));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QCOMPARE(ask(data_, rows).toInt(), had);
        QCOMPARE(titles(data_).size(), 60);
    }

    // What a person did since the update counts, whatever it was: the damaged one still has it.
    void theDamagedOneGivesBackWhatIsSinceTheUpdate_data() {
        QTest::addColumn<QString>("since");
        QTest::newRow("a score") << u"UPDATE anime SET score = 9 WHERE slug = 'actual-1'"_s;
        QTest::newRow("a note") << u"UPDATE anime SET note = 'x' WHERE slug = 'actual-1'"_s;
        QTest::newRow("a favourite") << u"UPDATE anime SET favorite = 1 WHERE slug = 'actual-1'"_s;
        QTest::newRow("for later") << u"UPDATE anime SET watch_later = 1 WHERE slug = 'actual-1'"_s;
        QTest::newRow("archived") << u"UPDATE anime SET archived = 1 WHERE slug = 'actual-1'"_s;
        QTest::newRow("its audio") << u"UPDATE anime SET audio = 'DUB' WHERE slug = 'actual-1'"_s;
        QTest::newRow("downloaded by itself")
            << u"UPDATE anime SET auto_download = 1 WHERE slug = 'actual-1'"_s;
        QTest::newRow("kept ahead") << u"UPDATE anime SET keep_ahead = 2 WHERE slug = 'actual-1'"_s;
        QTest::newRow("without notices")
            << u"UPDATE anime SET notify = 0 WHERE slug = 'actual-1'"_s;
        QTest::newRow("an episode begun")
            << u"UPDATE episode SET state = 1 WHERE slug = 'actual-1' AND number = 20"_s;
        QTest::newRow("an episode seen")
            << u"UPDATE episode SET state = 2 WHERE slug = 'actual-2' AND number = 20"_s;
        QTest::newRow("a work")
            << u"INSERT INTO anime (slug, title, in_library) VALUES ('nueva', 'Nueva', 1)"_s;
        QTest::newRow("an episode seen again")
            << u"INSERT INTO viewing (slug, number, source, started_at, ended_at) VALUES "
               u"('actual-1', 1, 'player', 3, 4)"_s;
        QTest::newRow("up next")
            << u"INSERT INTO up_next (slug, number, added_at) SELECT slug, number, 1 FROM episode "
               u"WHERE state = 2 LIMIT 1"_s;
        QTest::newRow("a franchise") << u"INSERT INTO franchise (title) VALUES ('Nueva')"_s;
        QTest::newRow("out of a franchise")
            << u"INSERT INTO franchise_member (franchise_id, slug, included) VALUES (300, "
               u"'actual-1', 0)"_s;
        QTest::newRow("left out") << u"INSERT INTO personal_exclusion (slug) SELECT slug FROM "
                                     u"anime ORDER BY rowid DESC LIMIT 1"_s;
        QTest::newRow("a file")
            << u"INSERT INTO media_file (path, path_key) VALUES ('D:/x.mkv', 'x')"_s;
        QTest::newRow("a file linked")
            << u"INSERT INTO episode_file (slug, number, file_id) VALUES ('actual-1', 1, 1000)"_s;
        QTest::newRow("matched by hand")
            << u"UPDATE anilist_match SET manual = 1 WHERE slug = 'actual-1'"_s;
    }
    void theDamagedOneGivesBackWhatIsSinceTheUpdate() {
        QFETCH(QString, since);
        furnish(data_);
        {
            const auto database = Database::open(libraryPath(data_));
            QVERIFY((*database)->run(u"UPDATE episode SET state = 1 WHERE slug = 'actual-2' AND "
                                     u"number = 20"_s));
            QVERIFY(
                (*database)->run(u"UPDATE anilist_match SET manual = 0 WHERE slug = 'actual-1'"_s));
        }
        QVERIFY(QFile::copy(libraryPath(data_), libraryPath(data_) + u".pre-update-0.7.1.bak"_s));
        {
            const auto database = Database::open(libraryPath(data_));
            const auto done = (*database)->run(since);
            QVERIFY2(done, done ? "" : qPrintable(done.error().message));
        }
        breakPageOf(data_, u"anime_relation"_s); // nothing of the person's
        const auto rescue = findRescue(data_);
        QVERIFY(rescue);
        QCOMPARE(rescue->from, Rescue::From::Damaged);
    }

    // A whole copy whose library is not one AnimeHub made.
    void foreignTablesAreRefused_data() {
        QTest::addColumn<QStringList>("sql");
        QTest::addColumn<bool>("own");
        QTest::newRow("a trigger")
            << QStringList{u"CREATE TRIGGER t AFTER INSERT ON download BEGIN DELETE FROM anime; "
                           u"END"_s}
            << true;
        QTest::newRow("a view for a table")
            << QStringList{u"DROP TABLE viewing"_s,
                           u"CREATE VIEW viewing AS SELECT 1 AS id, slug, number FROM episode"_s}
            << true;
        QTest::newRow("no episodes")
            << QStringList{u"PRAGMA foreign_keys = OFF"_s, u"DROP TABLE episode"_s} << true;
        QTest::newRow("a column less")
            << QStringList{u"ALTER TABLE anime DROP COLUMN note"_s} << true;
        QTest::newRow("a table more") << QStringList{u"CREATE TABLE cats (name TEXT)"_s} << true;
        QTest::newRow("another program's")
            << QStringList{u"CREATE TABLE cats (name TEXT)"_s, u"PRAGMA user_version = 11"_s}
            << false;
    }
    void foreignTablesAreRefused() {
        QFETCH(QStringList, sql);
        QFETCH(bool, own);
        const auto library = path(u"hostile.sqlite3"_s);
        if (own) {
            fill(path(u"base"_s), u"Hostil"_s, 3, 3);
            const auto base = Database::open(libraryPath(path(u"base"_s)));
            QVERIFY(copyLibrary(**base, library));
        }
        const auto name = QUuid::createUuid().toString();
        {
            auto database = QSqlDatabase::addDatabase(u"QSQLITE"_s, name);
            database.setDatabaseName(library);
            QVERIFY(database.open());
            for (const auto& statement : std::as_const(sql)) {
                QSqlQuery query(database);
                QVERIFY2(query.exec(statement), qPrintable(statement));
            }
        }
        QSqlDatabase::removeDatabase(name);
        BackupManifest manifest;
        manifest.schema = currentSchema();
        manifest.createdAt = QDateTime::currentDateTimeUtc();
        const auto copy = path(u"hostile.ahbackup"_s);
        QVERIFY(writeArchive(copy, manifest, library));
        for (const auto& data : {data_, path(u"nothing here yet"_s)}) {
            if (data == data_)
                fill(data, u"Actual"_s, 1, 1);
            else
                QVERIFY(QDir().mkpath(data));
            QCOMPARE(stageRestore(data, copy).error().issue, BackupIssue::Damaged);
            QCOMPARE(applyPendingRestore(data).state, RestoreOutcome::State::None);
        }
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
        QVERIFY(!QFileInfo::exists(libraryPath(path(u"nothing here yet"_s))));
    }

    // What was told to AniList stays out of every copy.
    void leavesOutWhatOtherServicesWereTold() {
        fill(data_, u"Obra"_s, 2, 2);
        {
            const auto database = Database::open(libraryPath(data_));
            for (const auto& sql :
                 {u"INSERT INTO anilist_match (slug, state, sent_progress, sent_score, checked_at) "
                  u"VALUES ('obra-1', 'linked', 7, 9, 0)"_s,
                  u"INSERT INTO anilist_pending (slug, wanted, queued_at) VALUES ('obra-1', "
                  u"'SECRETWANTED', 0)"_s,
                  u"INSERT INTO anilist_account (id, user_id, name) VALUES (1, 7, 'SECRETNAME')"_s})
                QVERIFY((*database)->run(sql));
        }
        const auto copy = path(u"a.ahbackup"_s);
        const auto library = path(u"a.sqlite3"_s);
        QVERIFY(createCopy(data_, copy, BackupKind::Manual));
        QVERIFY(readArchive(copy, library));
        const auto bytes = read(library);
        QVERIFY(!bytes.contains("SECRETWANTED") && !bytes.contains("SECRETNAME"));
        // And out of a file that has them.
        const auto database = Database::open(libraryPath(data_));
        QVERIFY(leaveOutWhatStays(**database));
        for (const auto* sql :
             {"SELECT COUNT(*) FROM anilist_pending", "SELECT COUNT(*) FROM anilist_account",
              "SELECT COUNT(sent_progress) + COUNT(sent_score) FROM "
              "anilist_match"}) {
            auto rows = (*database)->run(QString::fromLatin1(sql));
            QVERIFY(rows && rows->next());
            QCOMPARE(rows->value(0).toInt(), 0);
        }
        auto match = (*database)->run(u"SELECT state FROM anilist_match"_s);
        QVERIFY(match && match->next());
        QCOMPARE(match->value(0).toString(), u"linked"_s); // what the person confirmed travels
    }

    // A folder in the way stands for a file that another program holds.
    void unreadableSettingsAreNoDefaults() {
        fill(data_, u"Actual"_s, 1, 1);
        QVERIFY(QDir().mkpath(settingsPath(data_)));
        const auto made = createCopy(data_, path(u"x.ahbackup"_s), BackupKind::Manual);
        QCOMPARE(made.error().issue, BackupIssue::LibraryUnavailable);
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Failed);
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
    }

    // Something keeps the marker of a restore already done: the next start leaves it at that.
    void markerThatStaysDoesNothing() {
        fill(data_, u"Actual"_s, 1, 1);
        QVERIFY(stageRestore(data_, copyOf(u"Copia"_s)));
        const auto marker = data_ + u"/restore/restore.json"_s;
        const auto bytes = read(marker);
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        {
            QSettings settings(settingsPath(data_), QSettings::IniFormat);
            settings.setValue(u"downloads/concurrent"_s, 7);
        }
        write(marker, bytes);
        {
#ifdef Q_OS_WIN
            const Held held(marker);
            QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
#endif
        }
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
        QVERIFY(!QFileInfo::exists(marker));
        QCOMPARE(QSettings(settingsPath(data_), QSettings::IniFormat)
                     .value(u"downloads/concurrent"_s)
                     .toInt(),
                 7);
    }

    // Whatever kept the marker of a restore that failed lets go later: the person was told that it
    // failed, so no other start does it by surprise. Asked for again, it is done.
    void failedRestoreIsNotDoneLater() {
        fill(data_, u"Actual"_s, 1, 1);
        const auto copy = copyOf(u"Copia"_s);
        const auto marker = data_ + u"/restore/restore.json"_s;
        QVERIFY(stageRestore(data_, copy));
        const auto bytes = read(marker);
        // A folder in its place can be neither read nor removed, as a file in other hands.
        QVERIFY(QFile::remove(marker) && QDir().mkpath(marker + u"/x"_s));
        const auto failed = applyPendingRestore(data_);
        QCOMPARE(failed.state, RestoreOutcome::State::Failed);
        QVERIFY(!failed.again);
        QVERIFY(QDir(marker).removeRecursively());
        write(marker, bytes);
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
        QVERIFY(!QFileInfo::exists(marker));
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
#ifdef Q_OS_WIN
        QVERIFY(stageRestore(data_, copy));
        {
            const Held held(marker);
            QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Failed);
        }
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::None);
        QCOMPARE(titles(data_), QStringList{u"Actual 1"_s});
#endif
        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QCOMPARE(titles(data_), (QStringList{u"Copia 1"_s, u"Copia 2"_s}));

        // Nowhere to note it: it says that it stays pending, and it does.
        QVERIFY(stageRestore(data_, copyOf(u"Otra"_s)));
        const auto next = read(marker);
        QVERIFY(QFile::remove(marker) && QDir().mkpath(marker + u"/x"_s));
        QFile::remove(settingsPath(data_));
        QVERIFY(QDir().mkpath(settingsPath(data_)));
        const auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Failed);
        QVERIFY(outcome.again);
        QVERIFY(QDir(marker).removeRecursively() && QDir(settingsPath(data_)).removeRecursively());
        write(marker, next);
        QCOMPARE(run({u"--apply"_s, data_, u""_s}), 0); // another start: nothing in its memory
        QCOMPARE(titles(data_), (QStringList{u"Otra 1"_s, u"Otra 2"_s}));
    }

    // Restoring on the same PC: the AniList session goes on, with what was agreed and not sent yet.
    void keepsTheAniListSession() {
        fill(data_, u"Obra"_s, 5, 3);
        const auto run = [this](const QString& sql) {
            const auto database = Database::open(libraryPath(data_));
            const auto done = (*database)->run(sql);
            QVERIFY2(done, done ? "" : qPrintable(done.error().message));
        };
        const auto link = [&run](int work, int media) {
            run(u"INSERT OR REPLACE INTO anilist_match (slug, state, sent_progress, sent_score, "
                u"checked_at) VALUES ('obra-%1', 'linked', 1, 0, 0)"_s.arg(work));
            run(u"INSERT INTO anilist_part (slug, part, media_id) VALUES ('obra-%1', 1, %2)"_s
                    .arg(work)
                    .arg(media));
        };
        run(u"UPDATE anime SET in_library = 0 WHERE slug = 'obra-5'"_s);
        link(1, 10);
        link(2, 20);
        const auto copy = path(u"antes.ahbackup"_s);
        QVERIFY(createCopy(data_, copy, BackupKind::Manual));
        run(u"UPDATE anime SET in_library = 1 WHERE slug = 'obra-5'"_s);
        link(2, 21); // corrected since
        link(3, 30);
        link(5, 50);
        run(u"INSERT INTO anilist_pending (slug, wanted, queued_at, refused) VALUES ('obra-1', "
            u"'2/0', 1, 0), ('obra-2', '2/0', 2, 0), ('obra-3', '2/0', 3, 1), ('obra-5', '2/0', "
            u"4, 0)"_s);
        run(u"INSERT INTO anilist_account (id, user_id, name) VALUES (1, 7, 'Persona')"_s);

        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QCOMPARE(ask(data_, u"SELECT user_id || name FROM anilist_account"_s).toString(),
                 u"7Persona"_s);
        // Not the one agreed for another work of AniList, nor the one this library does not have.
        QCOMPARE(ask(data_, u"SELECT group_concat(slug || refused) FROM (SELECT * FROM "
                            u"anilist_pending ORDER BY queued_at)"_s)
                     .toString(),
                 u"obra-10,obra-31"_s);
        QCOMPARE(ask(data_, u"SELECT group_concat(media_id) FROM (SELECT * FROM anilist_part "
                            u"ORDER BY slug)"_s)
                     .toString(),
                 u"10,20,30"_s);
        // How far AniList was told is of the library that was there: the rest is looked at again.
        QCOMPARE(ask(data_, u"SELECT COUNT(sent_progress) FROM anilist_match"_s).toInt(), 0);
    }

    // Its library is gone and its journal is not: SQLite would put it over the restored one.
    void journalWithoutItsLibrary() {
        fill(data_, u"Perdida"_s, 40, 10);
        QByteArray journal;
        {
            const auto open = Database::open(libraryPath(data_));
            QVERIFY((*open)->run(u"VACUUM"_s)); // every page of it
            journal = read(libraryPath(data_) + u"-wal"_s);
        }
        QVERIFY(journal.size() > 4096);
        QVERIFY(QFile::remove(libraryPath(data_)));
        write(libraryPath(data_) + u"-wal"_s, journal);
        const auto copy = copyOf(u"Copia"_s);
        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QCOMPARE(titles(data_), (QStringList{u"Copia 1"_s, u"Copia 2"_s}));
        QCOMPARE(ask(data_, u"PRAGMA integrity_check"_s).toString(), u"ok"_s);
        // One that cannot be removed stops it.
        QVERIFY(QFile::remove(libraryPath(data_)));
        QVERIFY(QDir().mkpath(libraryPath(data_) + u"-wal/x"_s));
        QVERIFY(stageRestore(data_, copy));
        const auto outcome = applyPendingRestore(data_);
        QCOMPARE(outcome.state, RestoreOutcome::State::Failed);
        QCOMPARE(outcome.error.issue, BackupIssue::CannotWrite);
        QVERIFY(!QFileInfo::exists(libraryPath(data_)));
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
            QVERIFY((*database)->run(u"INSERT INTO maintenance (name, done_at) VALUES "
                                     "('changes.until/2026-12-24T14:30:00.000Z', 7), "
                                     u"('changes.work/obra', 8)"_s));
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

    // It was years ahead for a day and is right again: a day still makes one copy.
    void clockThatWasAhead() {
        fill(data_, u"Obra"_s, 2, 2);
        QDateTime now(QDate(2031, 1, 1), QTime(9, 0));
        BackupService service(data_, {.automaticDelay = std::chrono::milliseconds(0),
                                      .automaticInterval = std::chrono::milliseconds(0),
                                      .now = [&now] { return now; }});
        QSignalSpy finished(&service, &BackupService::automaticFinished);
        int made = 0;
        connect(&service, &BackupService::automaticFinished, this,
                [&made](bool copied) { made += copied ? 1 : 0; });
        const auto change = [&](int position) {
            const auto database = Database::open(libraryPath(data_));
            QVERIFY((*database)->run(u"UPDATE episode SET position_ms = ?"_s, {position}));
            finished.clear();
            QVERIFY(QTest::qWaitFor([&] { return finished.size() >= 3; }, 60000));
        };
        service.startAutomatic();
        change(1);
        QCOMPARE(made, 1);
        now = QDateTime(QDate(2026, 12, 23), QTime(9, 0));
        for (int position = 2; position < 6; ++position)
            change(position);
        QCOMPARE(made, 2);
        now = now.addDays(1);
        change(6);
        QCOMPARE(made, 3);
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

    // What is found goes by title, and by what the number in it is worth.
    void showsWhatItFindsByTitle() {
        fill(data_, u"Obra"_s, 10, 1);
        const auto folder = path(u"disk"_s);
        for (const auto* name : {"Obra 10/Obra 10 - 01.mp4", "Obra 9/Obra 9 - 01.mp4"})
            write(folder + u'/' + QString::fromLatin1(name), "video");
        const auto found = searchFolder(data_, folder)->found;
        QCOMPARE(found.size(), 2);
        QCOMPARE(found.first().slug, u"obra-9"_s);
    }

    // What cannot be looked into is said, and nothing is said of what it holds.
    void saysWhatItCouldNotRead() {
        fill(data_, u"Obra"_s, 2, 1);
        const auto folder = path(u"disk"_s);
        for (const auto* name : {"Obra 1/Obra 1 - 01.mp4", "Obra 2/Obra 2 - 01.mp4"})
            write(folder + u'/' + QString::fromLatin1(name), "video");
        QVERIFY(QDir().mkpath(folder + u"/empty"_s));
        QCOMPARE(searchFolder(data_, folder)->found.size(), 2);
        QCOMPARE(searchFolder(data_, folder)->unreadable, QStringList());
        QCOMPARE(searchFolder(data_, folder + u"/empty"_s)->found.size(), 0);
        {
            const testing::ClosedFolder closed(folder + u"/Obra 2"_s);
            if (!closed.isClosed())
                QSKIP("the administrator can read every folder");
            const auto result = searchFolder(data_, folder);
            QVERIFY(result);
            QCOMPARE(result->found.size(), 1);
            QCOMPARE(result->unreadable, QStringList{folder + u"/Obra 2"_s});
            QCOMPARE(searchFolder(data_, folder + u"/Obra 2"_s).error().issue,
                     BackupIssue::FolderUnreadable);
        }
        {
            const testing::ClosedFolder closed(folder);
            QCOMPARE(searchFolder(data_, folder).error().issue, BackupIssue::FolderUnreadable);
        }
        QCOMPARE(searchFolder(data_, folder)->found.size(), 2);
#ifndef Q_OS_WIN
        // Its names can be read, and nothing of its files.
        QVERIFY(QFile::setPermissions(folder + u"/Obra 2"_s, QFile::ReadOwner));
        const auto names = searchFolder(data_, folder);
        QVERIFY(QFile::setPermissions(folder + u"/Obra 2"_s,
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QCOMPARE(names->unreadable, QStringList{folder + u"/Obra 2"_s});
        QCOMPARE(names->unknown.size(), 0);
#endif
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

    // Linking is taken back whole: by the person, or by itself when it is stopped half way.
    void linkingCanBeUndone() {
        const auto old = path(u"old"_s);
        const auto folder = path(u"new"_s);
        fill(data_, u"Obra"_s, 30, 2);
        {
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            for (int index = 1; index <= 30; ++index) {
                const auto name = u"/Obra %1/Obra %1 - 01.mp4"_s.arg(index);
                QVERIFY(library.setEpisodeFile(u"obra-%1"_s.arg(index), 1, old + name, 5));
                write(folder + name, "video");
            }
        }
        QCOMPARE(*rememberMissing(data_, *linkedFiles(data_)), 30);
        const auto state = [this] {
            QStringList lines;
            const auto links = linkedFiles(data_);
            for (const auto& file : *links)
                lines << file.slug + u' ' + file.path;
            lines.sort();
            return lines;
        };
        const auto before = state();
        const auto found = searchFolder(data_, folder)->found;
        QCOMPARE(found.size(), 30);
        std::stop_source stop;
        const auto stopped =
            linkFound(data_, found, stop.get_token(), [&stop](int) { stop.request_stop(); });
        QCOMPARE(stopped.error().issue, BackupIssue::Cancelled);
        QCOMPARE(state(), before);
        QCOMPARE(lastLink(data_)->episodes, 0);
        QCOMPARE(*rememberMissing(data_, *linkedFiles(data_)), 30);

        QCOMPARE(
            linkFound(data_, found, {}, {}, {.folder = folder, .downloads = u"D:/x"_s})->size(),
            30);
        QCOMPARE(*rememberMissing(data_, *linkedFiles(data_)), 0);
        QCOMPARE(lastLink(data_)->episodes, 30);
        QCOMPARE(lastLink(data_)->folder, folder);
        const auto undone = undoLink(data_);
        QCOMPARE(undone->works.size(), 30);
        QCOMPARE(undone->origin.downloads, u"D:/x"_s);
        QCOMPARE(state(), before);
        QCOMPARE(*rememberMissing(data_, *linkedFiles(data_)), 30);
        QCOMPARE(searchFolder(data_, folder)->found.size(), 30);
        QCOMPARE(lastLink(data_)->episodes, 0);
        QVERIFY(undoLink(data_)->works.isEmpty());

        // Once anything else is different, though nobody has looked yet, and from then on.
        const auto change = [this](const std::function<void(library::LibraryRepository&)>& act) {
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            act(library);
        };
        QCOMPARE(linkFound(data_, found)->size(), 30);
        change([](auto& library) { QVERIFY(library.clearEpisodeFile(u"obra-7"_s, 1)); });
        QVERIFY(undoLink(data_)->works.isEmpty());
        change([&](auto& library) {
            QVERIFY(library.setEpisodeFile(u"obra-7"_s, 1, found[6].path, 5));
        });
        QCOMPARE(state().size(), 30);
        QCOMPARE(lastLink(data_)->episodes, 0);
        QVERIFY(undoLink(data_)->works.isEmpty());
        QCOMPARE(state().size(), 30);
    }

    // Without what there was, all of it would seem to have joined since, and would go.
    void linkingIsNotUndoneBlindly() {
        {
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            library::AnimeRecord anime;
            anime.slug = anime.title = u"one"_s;
            QList<api::Episode> episodes(1);
            episodes.first().id = u"1"_s;
            episodes.first().number = 1;
            QVERIFY(library.saveSnapshot(anime));
            QVERIFY(library.join(anime.slug, library::LibraryRepository::By::App));
            QVERIFY(library.syncEpisodes(anime.slug, episodes, false));
        }
        const auto video = path(u"one - 01.mp4"_s);
        write(video, "video");
        QCOMPARE(
            linkFound(data_, {{.slug = u"one"_s, .number = 1, .path = video, .size = 5}})->size(),
            1);
        QCOMPARE(lastLink(data_)->episodes, 1);
        const auto name = QDir(data_).filePath(u"last-link.json"_s);
        QFile file(name);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto whole = file.readAll();
        file.close();
        const auto with = [&whole](const QString& part, const QJsonValue& value) {
            auto record = QJsonDocument::fromJson(whole).object();
            auto before = record[u"before"_s].toObject();
            (before.contains(part) ? before[part] : record[part]) = value;
            if (before.contains(part))
                record[u"before"_s] = before;
            return QJsonDocument(record).toJson();
        };
        for (const auto& damaged :
             {QByteArray(), QByteArray("{"), QByteArray("[1]"), whole.first(whole.size() / 2),
              with(u"before"_s, QJsonObject()), with(u"before"_s, 1),
              with(u"library"_s, QJsonArray()), with(u"library"_s, QJsonValue()),
              with(u"members"_s, u"none"_s), with(u"outside"_s, QJsonValue()),
              with(u"personal"_s, QString()), with(u"files"_s, QString())}) {
            for (const bool asked : {false, true}) {
                write(name, damaged);
                if (asked)
                    QCOMPARE(lastLink(data_)->episodes, 0);
                else
                    QVERIFY(!undoLink(data_)->origin.before);
                QVERIFY2(!QFileInfo::exists(name), damaged.constData());
                QCOMPARE(linkedFiles(data_)->size(), 1);
            }
        }
        write(name, whole);
        QCOMPARE(undoLink(data_)->works.size(), 1);
        QVERIFY(linkedFiles(data_)->isEmpty());
    }

    // What was linked last was so in the library there was, though the copy has those links too.
    void aRestoredLibraryHasNothingToUndo() {
        fill(data_, u"Obra"_s, 1, 1);
        const auto video = path(u"Obra 1 - 01.mp4"_s);
        write(video, "video");
        QCOMPARE(linkFound(data_, {{.slug = u"obra-1"_s, .number = 1, .path = video, .size = 5}})
                     ->size(),
                 1);
        QCOMPARE(lastLink(data_)->episodes, 1);
        const auto copy = path(u"copy.ahbackup"_s);
        QVERIFY(createCopy(data_, copy, BackupKind::Manual));
        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QCOMPARE(linkedFiles(data_)->size(), 1);
        QCOMPARE(lastLink(data_)->episodes, 0);
    }

    // The disk with the videos was not connected, and then it was.
    void filesThatReturnAreLinkedAgain() {
        fill(data_, u"Obra"_s, 3, 2);
        const auto disk = path(u"disk"_s);
        {
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            for (const auto* slug : {"obra-1", "obra-2", "obra-3"}) {
                const auto file = disk + u'/' + QString::fromLatin1(slug) + u".mp4"_s;
                write(file, "video");
                QVERIFY(library.setEpisodeFile(QString::fromLatin1(slug), 1, file, 5));
            }
        }
        const auto start = [this] {
            const auto links = *linkedFiles(data_);
            const auto returned = relinkReturned(data_);
            const auto missing = rememberMissing(data_, links);
            const auto database = Database::open(libraryPath(data_));
            library::LibraryRepository library(**database);
            for (const auto& file : links) {
                if (!QFileInfo::exists(file.path))
                    (void)library.removeEpisodeFile(file.slug, file.number, file.path);
            }
            return std::pair(returned->size(), *missing);
        };
        QVERIFY(QDir().rename(disk, path(u"unplugged"_s)));
        const auto links = linkedFiles(data_);
        QCOMPARE(start(), std::pair(qsizetype(0), 3));
        QVERIFY(dismissMissing(data_));
        QCOMPARE(*rememberMissing(data_, *links), 0); // not forgotten by the library yet
        QCOMPARE(start(), std::pair(qsizetype(0), 0));
        QVERIFY(QDir().rename(path(u"unplugged"_s), disk));
        write(disk + u"/obra-2.mp4"_s, "another one");
        QVERIFY(QFile::remove(disk + u"/obra-3.mp4"_s));
        QCOMPARE(*rememberMissing(data_, *linkedFiles(data_)), 0);
        QCOMPARE(start(), std::pair(qsizetype(1), 0));
        QCOMPARE(linkedFiles(data_)->size(), 1);
        QCOMPARE(linkedFiles(data_)->first().path, disk + u"/obra-1.mp4"_s);
        // Lost again, it is news.
        QVERIFY(QFile::remove(disk + u"/obra-1.mp4"_s));
        QCOMPARE(start(), std::pair(qsizetype(0), 1));
    }

    // A copy made while the stick was E:, restored now that it is F:.
    void portableCopyFollowsTheFolder() {
        const auto app = path(u"E/AnimeHub"_s);
        write(app + u"/portable"_s, "");
        auto portable = findPortable(app + u"/AnimeHub.exe"_s);
        QCOMPARE(*followPortable(*portable), false);
        const auto id = portableId(portable->data);
        QVERIFY(!id.isEmpty());
        fill(portable->data, u"Obra"_s, 1, 2);
        const auto video = u"/downloads/Obra 1/Obra 1 - 01.mp4"_s;
        write(portable->data + video, "video");
        {
            const auto database = Database::open(libraryPath(portable->data));
            library::LibraryRepository library(**database);
            QVERIFY(library.setEpisodeFile(u"obra-1"_s, 1, portable->data + video, 5));
            QVERIFY(library.setEpisodeFile(u"obra-1"_s, 2, app + u"/lost.mp4"_s, 5));
        }
        QCOMPARE(*rememberMissing(portable->data, *linkedFiles(portable->data)), 1);
        const auto copy = path(u"e.ahbackup"_s);
        QVERIFY(createCopy(portable->data, copy, BackupKind::Manual));
        QVERIFY(QDir().rename(path(u"E"_s), path(u"F"_s)));
        portable = findPortable(path(u"F/AnimeHub/AnimeHub.exe"_s));
        QCOMPARE(*followPortable(*portable), true);
        QCOMPARE(portableId(portable->data), id);
        QVERIFY(read(portable->data + u"/missing-files.json"_s)
                    .contains(path(u"F/AnimeHub/lost.mp4"_s).toUtf8()));
        QVERIFY(stageRestore(portable->data, copy));
        QCOMPARE(applyPendingRestore(portable->data).state, RestoreOutcome::State::Restored);
        QCOMPARE(*followPortable(*portable), false);
        QStringList links;
        const auto linked = linkedFiles(portable->data);
        for (const auto& file : *linked)
            links << file.path;
        QVERIFY(links.contains(portable->data + video));
        QVERIFY(QFileInfo::exists(portable->data + video));
        // In a normal install its files stay where the copy says.
        fill(data_, u"Actual"_s, 1, 1);
        QVERIFY(stageRestore(data_, copy));
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        QVERIFY(
            ask(data_, u"SELECT path FROM media_file ORDER BY id"_s).toString().startsWith(app));
    }

    // The same of the library that follows its folder.
    void portableWaitsForItsLibrary() {
        const auto app = path(u"USB E/AnimeHub"_s);
        write(app + u"/portable"_s, "");
        auto portable = findPortable(app + u"/AnimeHub.exe"_s);
        QCOMPARE(*followPortable(*portable), false);
        fill(portable->data, u"Obra"_s, 60, 12);
        {
            const auto database = Database::open(libraryPath(portable->data));
            library::LibraryRepository library(**database);
            for (int index = 1; index <= 60; ++index) {
                for (int number = 1; number <= 12; ++number)
                    QVERIFY(library.setEpisodeFile(
                        u"obra-%1"_s.arg(index), number,
                        app + u"/videos/Obra %1 - %2.mp4"_s.arg(index).arg(number), 5));
            }
        }
        QVERIFY(QDir().rename(path(u"USB E"_s), path(u"USB F"_s)));
        const auto moved = path(u"USB F/AnimeHub"_s);
        portable = findPortable(moved + u"/AnimeHub.exe"_s);
        {
            const TakenAndLetGo taken(libraryPath(portable->data));
            const auto followed = followPortable(*portable);
            QVERIFY2(followed, followed ? "" : qPrintable(followed.error().detail));
        }
        const auto links = linkedFiles(portable->data);
        QCOMPARE(links->size(), 720);
        QVERIFY(std::ranges::all_of(
            *links, [&moved](const auto& file) { return file.path.startsWith(moved + u'/'); }));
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
                u"queue_order, created_at, updated_at) VALUES ('obra-1', 2, 'Obra', 'paused', ?, "
                u"1, 1, 1)"_s,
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
            // A quarter of a second is noticed. On a busy machine a pause can be its own; the work
            // on the window's thread would be one as long as all of it.
            const bool smooth =
                longest <= 250 || (longest <= 1000 && longest * 3 < total.elapsed());
            return finished && beats > 1 && smooth;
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
        QVERIFY(measure("what there was", [&](const auto& done) {
            service.askLibrary([done](const Backed<LibraryBefore>& now) { done(bool(now)); });
        }));
        QVERIFY(measure("whether it can be undone", [&](const auto& done) {
            service.askLastLink(
                [done](const Backed<LastLink>& last) { done(last && last->episodes == 2000); });
        }));
        QVERIFY(measure("undo", [&](const auto& done) {
            service.undoLink(
                [done](const Backed<UndoneLink>& undone) { done(undone->works.size() == 1000); });
        }));
        QElapsedTimer apply;
        apply.start();
        QCOMPARE(applyPendingRestore(data_).state, RestoreOutcome::State::Restored);
        qInfo("restore at the start: %lld ms", apply.elapsed());
    }

    // What it still answers later is nobody's: the service is gone.
    void aDiskThatDoesNotAnswerKeepsNothingOpen() {
        fill(data_, u"Obra"_s, 1, 1);
        QSemaphore asked;
        auto answers = std::make_shared<QSemaphore>();
        auto service = std::make_unique<BackupService>(
            data_,
            BackupOptions{.automaticDelay = std::chrono::milliseconds(0), .now = [&asked, answers] {
                              asked.release();
                              answers->acquire();
                              return QDateTime::currentDateTime();
                          }});
        QSignalSpy made(service.get(), &BackupService::automaticFinished);
        service->startAutomatic();
        QTRY_COMPARE(asked.available(), 1);
        QSemaphore closed;
        bool waited = false;
        std::jthread disk([&] {
            waited = !closed.tryAcquire(1, std::chrono::seconds(10));
            answers->release();
        });
        service.reset();
        closed.release();
        disk.join();
        QVERIFY(!waited);
        QTRY_COMPARE(answers.use_count(), 1);
        QCoreApplication::processEvents();
        QVERIFY(made.isEmpty());
        QCOMPARE(copiesIn(data_).size(), 0);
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
    if (arguments.size() > 2 &&
        QStringList{u"--stage"_s, u"--apply"_s, u"--limited"_s}.contains(arguments.at(1)))
        return runHalf(arguments);
    BackupTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "backup_test.moc"
