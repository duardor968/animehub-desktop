#include "closed_folder.h"
#include "download_test_support.h"
#include "downloads/keep_ahead.h"
#include "downloads/known_disks.h"
#include "folder_link.h"
#include "platform/volume.h"
#include "real_disks.h"
#include "util/in_pool.h"

#include <QMutex>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <array>
#include <filesystem>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

// The disk that is there now, asked from any thread.
class OneAtATime {
public:
    explicit OneAtATime(const QString& volume) : volume_(volume) {}
    void set(const QString& volume) {
        const QMutexLocker lock(&mutex_);
        volume_ = volume;
    }
    [[nodiscard]] QString get() const {
        const QMutexLocker lock(&mutex_);
        return volume_;
    }

private:
    mutable QMutex mutex_;
    QString volume_;
};

// Which disk a folder is on, by the system's own answers.
class KnownDisksTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;

private slots:
    void init() {
        f_.init();
    }
    void cleanup() {
        f_.cleanup();
    }

    // The same for all that is on one disk, whatever the name it is reached by, and nothing for
    // what is not there.
    void aDiskIsToldByWhatItIs() {
        const auto root = f_.root->path();
        const auto id = platform::volumeOf(root).id;
        QVERIFY(!id.isEmpty());
        QCOMPARE(platform::volumeOf(root).id, id);
        const auto folder = f_.root->filePath(u"Ánime ñ 日本"_s);
        QVERIFY(QDir().mkpath(folder));
        FakeTransferEngine::writeBytes(folder + u"/a.mp4"_s, "video");
        QCOMPARE(platform::volumeOf(folder).id, id);
        QCOMPARE(platform::volumeOf(folder + u"/a.mp4"_s).id, id);
        const auto link = f_.root->filePath(u"link"_s);
        QVERIFY(linkFolder(folder, link));
        QCOMPARE(platform::volumeOf(link).id, id);
        QVERIFY(platform::volumeOf(folder + u"/none"_s).id.isEmpty());
#ifdef Q_OS_WIN
        QCOMPARE(platform::volumeOf(QDir::toNativeSeparators(root).toLower()).id, id);
#else
        QVERIFY(platform::volumeOf(u"/proc"_s).id != id);
#endif
    }

    void aFileTakesWhatItHasOnDisk() {
        const auto path = f_.root->filePath(u"a.part"_s);
        QCOMPARE(platform::bytesTaken(path), 0);
        FakeTransferEngine::writeBytes(path, QByteArray(1'000'000, 'v'));
        QCOMPARE(platform::bytesTaken(path), 1'000'000);
#ifdef Q_OS_LINUX
        QVERIFY(QFile::resize(path, 50'000'000));
        QVERIFY(platform::bytesTaken(path) < 2'000'000);
#endif
    }

    // What stands where a video was, or keeps AnimeHub from seeing it, is not that it was deleted.
    void whatIsNotTheFileSaysNothingOfIt() {
        const auto series = f_.downloadsDir + u"/Frieren"_s;
        const auto path = series + u"/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        FakeTransferEngine::writeBytes(series + u"/02.mp4"_s, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        const auto volumes = std::make_shared<std::array<std::atomic<int>, 2>>();
        KnownDisks disks(
            *f_.database,
            [volumes, series](const QString& at) -> platform::Volume {
                return {.id = QString::number((*volumes)[util::isInside(at, series) ? 1 : 0])};
            },
            std::chrono::hours(1));
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        const auto now = [&] {
            disks.lookAgain();
            return disks.file(path);
        };
        QCOMPARE(now(), FileState::Here);

        // Its disk goes while a round of questions is under way.
        const auto aside = f_.root->filePath(u"aside.mp4"_s);
        QVERIFY(QFile::rename(path, aside));
        (*volumes)[0] = (*volumes)[1] = 2;
        QCOMPARE(disks.file(path), FileState::Replaced);
        (*volumes)[0] = (*volumes)[1] = 0;
        QVERIFY(QFile::rename(aside, path));

        // The same name on another disk is another file.
        (*volumes)[0] = (*volumes)[1] = 2;
        QCOMPARE(now(), FileState::Replaced);
        (*volumes)[0] = (*volumes)[1] = 0;
        {
            // Windows says what is in a folder it does not list.
            const ClosedFolder closed(series);
            if (closed.isClosed()) {
                QCOMPARE(now(), QFile::exists(path) ? FileState::Here : FileState::Unknown);
            }
        }
        QVERIFY(QFile::remove(path));
        QCOMPARE(now(), FileState::Deleted);
        // Only the series' folder is on another one: it was mounted there a moment ago.
        (*volumes)[1] = 2;
        QCOMPARE(now(), FileState::Replaced);
        (*volumes)[1] = 0;

        // A link to a video that is not there.
        std::error_code refused;
        std::filesystem::create_symlink(f_.root->filePath(u"none.mp4"_s).toStdU16String(),
                                        path.toStdU16String(), refused);
#ifdef Q_OS_LINUX
        QVERIFY(!refused);
#endif
        if (!refused) {
            QCOMPARE(now(), FileState::Away);
        }
#ifdef Q_OS_LINUX
        // A folder that answers with an error: a link to itself, for one.
        QVERIFY(QDir(series).removeRecursively());
        std::filesystem::create_directory_symlink(series.toStdString(), series.toStdString());
        QCOMPARE(now(), FileState::Unknown);
        QCOMPARE(disks.folder(series), FileState::Unknown);
#endif
    }

    // The download folder is where the disk is mounted: without it, an empty folder of the system's
    // disk, which nobody made there. With something in it, or of another disk, somebody did.
    void anEmptyMountPointIsNotAnotherDisk() {
        const auto volume = std::make_shared<std::atomic<int>>(1); // 0: the system's
        const auto place = f_.downloadsDir;
        KnownDisks disks(
            *f_.database,
            [volume, place](const QString& path) -> platform::Volume {
                const int now = util::isInside(path, place) ? volume->load() : 0;
                return {.id = QString::number(now), .root = now == 0 ? QDir::rootPath() : place};
            },
            std::chrono::hours(1));
        const auto path = place + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        disks.start(place);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.file(path), FileState::Here);
        QVERIFY(QDir(place + u"/Frieren"_s).removeRecursively());
        const auto now = [&](int which) {
            *volume = which;
            disks.lookAgain();
            return disks.folder(place);
        };
        QCOMPARE(now(0), FileState::Away);
        QVERIFY(!disks.accept(place));
        QCOMPARE(now(2), FileState::Replaced);
        FakeTransferEngine::writeBytes(place + u"/something"_s, "x");
        QCOMPARE(now(0), FileState::Replaced);
        QVERIFY(disks.accept(place));
        QCOMPARE(now(0), FileState::Here);
    }

    // The same for an empty folder somebody made at the mount point: it is on the system's disk,
    // that of the programs or that of the person's files.
    void anEmptyFolderOfTheSystemsDiskIsNotAnotherDisk_data() {
        QTest::addColumn<QString>("system");
        QTest::newRow("the programs'") << u"programs"_s;
        QTest::newRow("the person's") << u"home"_s;
    }
    void anEmptyFolderOfTheSystemsDiskIsNotAnotherDisk() {
        QFETCH(const QString, system);
        const auto mount = f_.root->filePath(u"mount"_s);
        const auto place = mount + u"/Anime"_s;
        const auto now = std::make_shared<OneAtATime>(u"mine"_s);
        KnownDisks disks(
            *f_.database,
            [now, mount](const QString& path) -> platform::Volume {
                if (util::isInside(path, mount)) {
                    const auto volume = now->get();
                    return {.id = volume, .root = volume == u"mine" ? mount : QDir::rootPath()};
                }
                return {.id = path == QDir::homePath() ? u"home"_s : u"programs"_s,
                        .root = QDir::rootPath()};
            },
            std::chrono::hours(1));
        const auto path = place + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        disks.start(place);
        QTRY_VERIFY(disks.ready());
        QVERIFY(QDir(place + u"/Frieren"_s).removeRecursively());
        now->set(system);
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Away);
        QVERIFY(!disks.accept(place));
        now->set(u"another"_s);
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Replaced);
    }

    // The mount point a disk leaves on another one that is not the system's: the empty folder is
    // not a new disk, also for an AnimeHub that starts then.
    void theMountPointADiskLeavesOnAnotherIsNotADisk() {
        const auto outside = f_.root->filePath(u"outside"_s);
        const auto place = outside + u"/Anime"_s;
        const auto now = std::make_shared<OneAtATime>(u"mine"_s);
        const auto volume_of = [now, outside, place](const QString& path) -> platform::Volume {
            const auto volume = now->get();
            if (util::isInside(path, place) && volume != u"outside") {
                return {.id = volume, .root = place};
            }
            return util::isInside(path, outside)
                       ? platform::Volume{.id = u"outside"_s, .root = outside}
                       : platform::Volume{.id = u"system"_s, .root = QDir::rootPath()};
        };
        const auto path = place + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        {
            KnownDisks disks(*f_.database, volume_of, std::chrono::hours(1));
            disks.start(place);
            QTRY_VERIFY(disks.ready());
            QCOMPARE(disks.file(path), FileState::Here);
            QVERIFY(QDir(place + u"/Frieren"_s).removeRecursively());
            now->set(u"outside"_s);
            disks.lookAgain();
            QCOMPARE(disks.folder(place), FileState::Away);
            QCOMPARE(disks.file(path), FileState::Away);
            QVERIFY(!disks.accept(place));
        }
        KnownDisks disks(*f_.database, volume_of, std::chrono::hours(1));
        disks.start(place);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.file(path), FileState::Away);
        now->set(u"other"_s);
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Replaced); // mounted there
        now->set(u"outside"_s);
        FakeTransferEngine::writeBytes(place + u"/something"_s, "x");
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Replaced); // somebody uses it
        QVERIFY(disks.accept(place));
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Here);
    }

    // Nor is the one left by a disk the person said to use, though the first one was not mounted
    // on the folder itself.
    void theMountPointOfADiskJustTakenIsNotADisk() {
        const auto outside = f_.root->filePath(u"outside"_s);
        const auto place = outside + u"/Anime"_s;
        const auto around = std::make_shared<OneAtATime>(u"first"_s);
        const auto mounted = std::make_shared<OneAtATime>(QString());
        const auto volume_of = [=](const QString& path) -> platform::Volume {
            if (const auto volume = mounted->get();
                !volume.isEmpty() && util::isInside(path, place)) {
                return {.id = volume, .root = place};
            }
            return util::isInside(path, outside)
                       ? platform::Volume{.id = around->get(), .root = outside}
                       : platform::Volume{.id = u"system"_s, .root = QDir::rootPath()};
        };
        const auto path = place + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        {
            KnownDisks disks(*f_.database, volume_of, std::chrono::hours(1));
            disks.start(place);
            QTRY_VERIFY(disks.ready());
            QCOMPARE(disks.file(path), FileState::Here);
            QVERIFY(QDir(place + u"/Frieren"_s).removeRecursively());
            mounted->set(u"mine"_s);
            disks.lookAgain();
            QCOMPARE(disks.folder(place), FileState::Replaced);
            QVERIFY(disks.accept(place));
            disks.lookAgain();
            QCOMPARE(disks.folder(place), FileState::Here);
            QTRY_VERIFY(disks.ready());
        }
        mounted->set({});
        around->set(u"another"_s);
        KnownDisks disks(*f_.database, volume_of, std::chrono::hours(1));
        disks.start(place);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.folder(place), FileState::Away);
        QVERIFY(!disks.accept(place));
        mounted->set(u"mine"_s);
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Here);
    }

    // What was found for whoever asked is what it reads: the thread of the window does not ask the
    // disk again, but for what is about to change it, or when something else is known by then.
    void whatWasFoundIsNotAskedForAgain() {
        const auto series = f_.downloadsDir + u"/Frieren"_s;
        const auto path = series + u"/01.mp4"_s;
        const auto gone = series + u"/02.mp4"_s;
        const auto elsewhere = f_.downloadsDir + u"/Bebop"_s;
        QVERIFY(QDir().mkpath(elsewhere));
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        const auto window = std::make_shared<std::atomic<int>>(0);
        const auto volume = std::make_shared<OneAtATime>(u"mine"_s);
        KnownDisks disks(
            *f_.database,
            [window, volume, here = QThread::currentThread()](const QString&) -> platform::Volume {
                *window += QThread::currentThread() == here ? 1 : 0;
                return {.id = volume->get()};
            },
            std::chrono::hours(1), nullptr, untilAnswered());
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        disks.lookAgain();
        *window = 0;
        const auto ask = [&](const std::function<void()>& act) {
            return disks.requests().ask({.who = this,
                                         .paths = {.files = {path, gone}, .folders = {elsewhere}},
                                         .act = act});
        };
        const auto asked = [&] { return window->exchange(0); };

        int done = 0;
        QVERIFY(ask([&] {
            disks.lookAgain();
            QCOMPARE(disks.file(path), FileState::Here);
            QCOMPARE(disks.file(gone), FileState::Lost);
            QCOMPARE(disks.folder(series), FileState::Here);
            QCOMPARE(disks.folder(elsewhere), FileState::Here);
            QCOMPARE(asked(), 0);
            QVERIFY(QFile::rename(path, path + u"~"_s));
            QCOMPARE(disks.file(path), FileState::Here);
            QVERIFY(QFile::rename(path + u"~"_s, path));
            // Another one asked by it leaves it as it was.
            QVERIFY(ask([&] {
                volume->set(u"other"_s);
                QCOMPARE(disks.file(path), FileState::Here);
                ++done;
            }));
            disks.lookAgain();
            QCOMPARE(disks.file(path), FileState::Here);
            QCOMPARE(asked(), 0);
            // About to change a file inside a nested look: clears the outer look too.
            const auto other_dir = f_.root->filePath(u"other_dir"_s);
            QVERIFY(QDir().mkpath(other_dir));
            QVERIFY(
                disks.requests().ask({.who = this, .paths = {.folders = {other_dir}}, .act = [&] {
                                          disks.lookNow();
                                          QCOMPARE(disks.file(path), FileState::Replaced);
                                          volume->set(u"mine"_s);
                                          disks.lookAgain();
                                          QCOMPARE(disks.file(path), FileState::Here);
                                          QCOMPARE_GT(asked(), 0);
                                          ++done;
                                      }}));
            QCOMPARE(disks.file(path), FileState::Here);
            QCOMPARE_GT(asked(), 0);
            disks.lookAgain();
            QCOMPARE(disks.file(path), FileState::Here);
            QCOMPARE_GT(asked(), 0);
            ++done;
        }));
        QCOMPARE(done, 3);
        // Let DiskRequests reset its per-tick patience budget before the next sequential ask().
        QCoreApplication::processEvents();
        // A folder look also populates its place so isLost() does not re-ask the window thread.
        QVERIFY(disks.requests().ask({.who = this, .paths = {.folders = {series}}, .act = [&] {
                                          QCOMPARE(asked(), 0);
                                          QVERIFY(!disks.isLost(path));
                                          QCOMPARE(asked(), 0);
                                      }}));
        QCOMPARE(disks.file(path), FileState::Here);
        QCOMPARE_GT(asked(), 0); // it was only for them
    }

    // placeOf() maps unseen subfolders of the download directory to it, and leaves others as-is.
    void placeOfFallsBackToDownloadDirectory() {
        KnownDisks disks(
            *f_.database, [](const QString&) -> platform::Volume { return {.id = u"mine"_s}; },
            std::chrono::hours(1), nullptr, untilAnswered());
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.placeOf(f_.downloadsDir + u"/Sub"_s), QDir::cleanPath(f_.downloadsDir));
        const auto outside = f_.root->filePath(u"outside"_s);
        QCOMPARE(disks.placeOf(outside), outside);
    }

    // noteFile() promotes Deleted and Lost folders and their ancestors inside the transient pool
    // snapshot with zero UI-thread disk calls, while leaving Away, Replaced, Unknown and persistent
    // disk memory untouched.
    void noteFilePromotesDeletedAndLostFoldersInTransientSnapshot() {
        const auto series = f_.downloadsDir + u"/Frieren"_s;
        const auto deep = series + u"/Sub"_s;
        const auto ep1 = series + u"/01.mp4"_s;
        const auto ep3 = deep + u"/03.mp4"_s;
        const auto unknown_dir = f_.root->filePath(u"unknown-disk"_s);
        const auto unknown_file = unknown_dir + u"/01.mp4"_s;
        FakeTransferEngine::writeBytes(ep1, "video");
        FakeTransferEngine::writeBytes(ep3, "video");
        QVERIFY(QDir().mkpath(unknown_dir));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, ep1, 5));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 3, ep3, 5));

        const auto window = std::make_shared<std::atomic<int>>(0);
        const auto volume = std::make_shared<OneAtATime>(u"mine"_s);
        const auto root = f_.root->path();
        const auto place = f_.downloadsDir;
        KnownDisks disks(
            *f_.database,
            [window, volume, root, place, unknown_dir,
             here = QThread::currentThread()](const QString& path) -> platform::Volume {
                *window += QThread::currentThread() == here ? 1 : 0;
                if (util::isInside(path, unknown_dir)) {
                    return {};
                }
                if (util::isInside(path, place)) {
                    const auto id = volume->get();
                    return {.id = id, .root = id == u"system" ? QDir::rootPath() : place};
                }
                if (util::isInside(path, root) && volume->get() == u"mine") {
                    return {.id = u"mine"_s, .root = QDir::rootPath()};
                }
                return {.id = u"system"_s, .root = QDir::rootPath()};
            },
            std::chrono::hours(1), nullptr, untilAnswered());
        disks.start(place);
        QTRY_VERIFY(disks.ready());

        const auto persisted = [&] {
            QStringList rows;
            auto q = f_.database->run(
                u"SELECT name FROM maintenance WHERE name LIKE 'volume/%' OR name LIKE 'mount/%' "
                u"OR name LIKE 'video/%' ORDER BY name"_s);
            while (q && q->next()) {
                rows.append(q->value(0).toString());
            }
            return rows;
        };
        const auto before_memory = persisted();
        QVERIFY(!before_memory.isEmpty());
        const auto asked = [&] { return window->exchange(0); };

        // 1. FileState::Lost on the folder and its ancestors (entire download directory missing).
        QVERIFY(QDir(place).removeRecursively());
        QCoreApplication::processEvents();
        *window = 0;
        bool ran = false;
        QVERIFY(disks.requests().ask(
            {.who = this, .paths = {.files = {ep3}, .folders = {deep, series, place}}, .act = [&] {
                 ran = true;
                 QCOMPARE(disks.file(ep3), FileState::Lost);
                 QCOMPARE(disks.folder(deep), FileState::Lost);
                 QCOMPARE(disks.folder(series), FileState::Lost);
                 QCOMPARE(disks.folder(place), FileState::Lost);
                 QCOMPARE(asked(), 0);
                 disks.noteFile(ep3, FileState::Here);
                 QCOMPARE(disks.file(ep3), FileState::Here);
                 QCOMPARE(disks.folder(deep), FileState::Here);
                 QCOMPARE(disks.folder(series), FileState::Here);
                 QCOMPARE(disks.folder(place), FileState::Here);
                 QCOMPARE(asked(), 0);
                 disks.noteFile(ep3, FileState::Deleted);
                 QCOMPARE(disks.file(ep3), FileState::Deleted);
                 QCOMPARE(asked(), 0);
             }}));
        QVERIFY(ran);
        QCOMPARE(persisted(), before_memory);
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Lost); // transient only

        // 2. FileState::Deleted on missing subfolders while the download directory itself exists.
        QVERIFY(QDir().mkpath(place));
        QCoreApplication::processEvents();
        *window = 0;
        ran = false;
        QVERIFY(disks.requests().ask(
            {.who = this, .paths = {.files = {ep3}, .folders = {deep, series, place}}, .act = [&] {
                 ran = true;
                 QCOMPARE(disks.file(ep3), FileState::Deleted);
                 QCOMPARE(disks.folder(deep), FileState::Deleted);
                 QCOMPARE(disks.folder(series), FileState::Deleted);
                 QCOMPARE(disks.folder(place), FileState::Here);
                 QCOMPARE(asked(), 0);
                 disks.noteFile(ep3, FileState::Here);
                 QCOMPARE(disks.file(ep3), FileState::Here);
                 QCOMPARE(disks.folder(deep), FileState::Here);
                 QCOMPARE(disks.folder(series), FileState::Here);
                 QCOMPARE(asked(), 0);
             }}));
        QVERIFY(ran);
        QCOMPARE(persisted(), before_memory);

        // 3. FileState::Replaced folders and ancestors stay Replaced.
        volume->set(u"other"_s);
        QCoreApplication::processEvents();
        *window = 0;
        ran = false;
        QVERIFY(disks.requests().ask(
            {.who = this, .paths = {.files = {ep1}, .folders = {series, place}}, .act = [&] {
                 ran = true;
                 QCOMPARE(disks.folder(series), FileState::Replaced);
                 QCOMPARE(disks.folder(place), FileState::Replaced);
                 QCOMPARE(asked(), 0);
                 disks.noteFile(ep1, FileState::Here);
                 QCOMPARE(disks.folder(series), FileState::Replaced);
                 QCOMPARE(disks.folder(place), FileState::Replaced);
                 QCOMPARE(asked(), 0);
             }}));
        QVERIFY(ran);
        QCOMPARE(persisted(), before_memory);

        // 4. FileState::Away folders and ancestors stay Away (empty mount point -> system disk).
        volume->set(u"system"_s);
        QCoreApplication::processEvents();
        *window = 0;
        ran = false;
        QVERIFY(disks.requests().ask(
            {.who = this, .paths = {.files = {ep1}, .folders = {series, place}}, .act = [&] {
                 ran = true;
                 QCOMPARE(disks.folder(series), FileState::Away);
                 QCOMPARE(disks.folder(place), FileState::Away);
                 QCOMPARE(asked(), 0);
                 disks.noteFile(ep1, FileState::Here);
                 QCOMPARE(disks.folder(series), FileState::Away);
                 QCOMPARE(disks.folder(place), FileState::Away);
                 QCOMPARE(asked(), 0);
             }}));
        QVERIFY(ran);
        QCOMPARE(persisted(), before_memory);

        // 5. FileState::Unknown folders stay Unknown.
        QCoreApplication::processEvents();
        *window = 0;
        ran = false;
        QVERIFY(disks.requests().ask(
            {.who = this, .paths = {.files = {unknown_file}, .folders = {unknown_dir}}, .act = [&] {
                 ran = true;
                 QCOMPARE(disks.folder(unknown_dir), FileState::Unknown);
                 QCOMPARE(asked(), 0);
                 disks.noteFile(unknown_file, FileState::Here);
                 QCOMPARE(disks.folder(unknown_dir), FileState::Unknown);
                 QCOMPARE(asked(), 0);
             }}));
        QVERIFY(ran);
        QCOMPARE(persisted(), before_memory);

        // 6. Outside DiskRequests (no active pool snapshot), noteFile() is a no-op.
        volume->set(u"mine"_s);
        disks.lookAgain();
        QCOMPARE(disks.folder(series), FileState::Deleted);
        *window = 0;
        disks.noteFile(ep1, FileState::Here);
        QCOMPARE(asked(), 0);
        QCOMPARE(disks.folder(series), FileState::Deleted);
        QCOMPARE(persisted(), before_memory);
    }

    // The person says that another disk is the folder's too between a look and its answer.
    void whatWasFoundWithLessIsAskedForAgain() {
        const auto path = f_.downloadsDir + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        const auto window = std::make_shared<std::atomic<int>>(0);
        const auto volume = std::make_shared<OneAtATime>(u"mine"_s);
        KnownDisks disks(
            *f_.database,
            [window, volume, here = QThread::currentThread()](const QString&) -> platform::Volume {
                *window += QThread::currentThread() == here ? 1 : 0;
                return {.id = volume->get()};
            },
            std::chrono::hours(1), nullptr, [](auto&, auto) { return false; });
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        volume->set(u"other"_s);
        std::optional<FileState> state;
        QVERIFY(!disks.requests().ask(
            {.who = this, .paths = {.files = {path}}, .act = [&] { state = disks.file(path); }}));
        util::pool().waitForDone(); // found, and not told yet
        QVERIFY(disks.accept(f_.downloadsDir));
        *window = 0;
        QTRY_VERIFY(state);
        QCOMPARE(*state, FileState::Here);
        QCOMPARE(window->load(), 0);
    }

    // A series on a disk of its own, mounted inside the rest: put in place of the one outside, it
    // is not where the series was, and nothing in it was deleted. The person's word is for the
    // folder outside.
    void theDiskInsideTakesThePlaceOfTheOneOutside() {
        const auto outside = f_.root->filePath(u"outside"_s);
        const auto place = outside + u"/Anime"_s;
        const auto series = place + u"/Frieren"_s;
        const auto now = std::make_shared<OneAtATime>(u"outside"_s);
        KnownDisks disks(
            *f_.database,
            [now, outside, series](const QString& path) -> platform::Volume {
                if (util::isInside(path, series)) {
                    return {.id = u"inside"_s, .root = now->get() == u"outside" ? series : outside};
                }
                return util::isInside(path, outside)
                           ? platform::Volume{.id = now->get(), .root = outside}
                           : platform::Volume{.id = u"system"_s, .root = QDir::rootPath()};
            },
            std::chrono::hours(1));
        const auto path = series + u"/01.mp4"_s;
        const auto other = place + u"/Bebop/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        FakeTransferEngine::writeBytes(other, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        QVERIFY(f_.library->setEpisodeFile(kBebop, 1, other, 5));
        disks.start(place);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.file(path), FileState::Here);
        QCOMPARE(disks.file(other), FileState::Here);

        now->set(u"inside"_s);
        for (const auto& file : {path, other}) {
            QVERIFY(QFile::remove(file));
            disks.lookAgain();
            QCOMPARE(disks.file(file), FileState::Replaced);
        }
        QVERIFY(QDir(series).removeRecursively());
        disks.lookAgain();
        QCOMPARE(disks.file(path), FileState::Replaced);
        QVERIFY(disks.accept(series));
        disks.lookAgain();
        QCOMPARE(disks.folder(place), FileState::Here);
        QCOMPARE(disks.folder(series), FileState::Lost); // with what it had
    }

    // A link to a video goes by the disk of the video.
    void aLinkGoesByTheDiskOfItsVideo() {
        const auto shelf = f_.root->filePath(u"shelf"_s);
        const auto kept = shelf + u"/Videos/one.mp4"_s;
        const auto path = f_.downloadsDir + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(kept, "video");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        std::error_code refused;
        std::filesystem::create_symlink(kept.toStdU16String(), path.toStdU16String(), refused);
        if (refused) {
            QSKIP("the system does not let it make a link");
        }
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        const auto now = std::make_shared<OneAtATime>(u"mine"_s);
        KnownDisks disks(
            *f_.database,
            [now, shelf](const QString& at) -> platform::Volume {
                return util::isInside(at, shelf)
                           ? platform::Volume{.id = now->get(), .root = shelf}
                           : platform::Volume{.id = u"system"_s, .root = QDir::rootPath()};
            },
            std::chrono::milliseconds(20));
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        const auto state = [&] {
            disks.lookAgain();
            return disks.file(path);
        };
        QCOMPARE(state(), FileState::Here);
        now->set(u"other"_s);
        QCOMPARE(state(), FileState::Replaced);
        QCOMPARE(disks.folder(f_.downloadsDir), FileState::Here);
        // Whoever waits for it is told, also when it is not there at all.
        QSignalSpy changed(&disks, &KnownDisks::changed);
        now->set(u"mine"_s);
        QTRY_VERIFY(!changed.isEmpty());
        QCOMPARE(state(), FileState::Here);
        QVERIFY(QDir().rename(shelf, shelf + u" away"_s));
        QCOMPARE(state(), FileState::Away);
        changed.clear();
        QVERIFY(QDir().rename(shelf + u" away"_s, shelf));
        QTRY_VERIFY(!changed.isEmpty());
        QCOMPARE(state(), FileState::Here);
        // The person's word is for the disk of the video.
        now->set(u"other"_s);
        QCOMPARE(state(), FileState::Replaced);
        QCOMPARE(KnownDisks::homeOf(path), shelf + u"/Videos"_s);
        QVERIFY(disks.accept(KnownDisks::homeOf(path)));
        QCOMPARE(state(), FileState::Here);
    }

    // The video a link leads to, deleted by hand on a disk that is there, is missing, and not on a
    // disk to wait for; nor is it forgotten: the link is still there.
    void aLinkWhoseVideoWasDeletedIsMissing_data() {
        QTest::addColumn<int>("links"); // one to another, until the video
        QTest::addColumn<bool>("named");
        QTest::newRow("a disk") << 1 << true;
        QTest::newRow("a disk, through another link") << 2 << true;
        QTest::newRow("a disk without a name") << 1 << false;
    }
    void aLinkWhoseVideoWasDeletedIsMissing() {
        QFETCH(const int, links);
        QFETCH(const bool, named);
        const auto shelf = f_.root->filePath(u"shelf"_s);
        const auto kept = shelf + u"/Videos/one.mp4"_s;
        const auto path = f_.downloadsDir + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(kept, "video");
        auto to = kept;
        for (int left = links; left > 0; --left) {
            const auto link = left == 1 ? path : f_.downloadsDir + u"/Links/%1.mp4"_s.arg(left);
            QVERIFY(QDir().mkpath(QFileInfo(link).absolutePath()));
            std::error_code refused;
            std::filesystem::create_symlink(to.toStdU16String(), link.toStdU16String(), refused);
            if (refused) {
                QSKIP("the system does not let it make a link");
            }
            to = link;
        }
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        KnownDisks disks(
            *f_.database,
            [shelf, named](const QString& at) -> platform::Volume {
                return util::isInside(at, shelf)
                           ? platform::Volume{.id = named ? u"mine"_s : QString(), .root = shelf}
                           : platform::Volume{.id = u"system"_s, .root = QDir::rootPath()};
            },
            std::chrono::hours(1));
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        const auto state = [&] {
            disks.lookAgain();
            return disks.file(path);
        };
        QCOMPARE(state(), FileState::Here);
        QVERIFY(QFile::remove(kept));
        QCOMPARE(state(), FileState::Lost);
        QVERIFY(QDir().rename(shelf, shelf + u" away"_s));
        QCOMPARE(state(), FileState::Away);
        QVERIFY(QDir().rename(shelf + u" away"_s, shelf));
        QCOMPARE(state(), FileState::Lost);
        // Nor is it told of the link itself while its own disk is not there.
        QVERIFY(QDir().rename(f_.downloadsDir, f_.downloadsDir + u" away"_s));
        QVERIFY(state() != FileState::Lost || !QFileInfo(path).isSymLink());
    }

    // A disk without a name where a known one was is another disk, until the person says that it
    // is also of that folder: from then on both are, also for the next start.
    void aDiskWithoutANameIsTakenWhenThePersonSaysSo() {
        const auto now = std::make_shared<OneAtATime>(QString());
        const auto volume_of = [now, place = f_.downloadsDir](const QString& path) {
            return util::isInside(path, place)
                       ? platform::Volume{.id = now->get(), .root = place}
                       : platform::Volume{.id = u"system"_s, .root = QDir::rootPath()};
        };
        const auto path = f_.downloadsDir + u"/Frieren/01.mp4"_s;
        const auto gone = f_.downloadsDir + u"/Frieren/02.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 2, gone, 5));
        {
            KnownDisks disks(*f_.database, volume_of, std::chrono::milliseconds(20));
            disks.start(f_.downloadsDir);
            QTRY_VERIFY(disks.ready());
            QCOMPARE(disks.file(path), FileState::Here);
            now->set(u"another"_s); // the first one the folder has
            disks.start(f_.downloadsDir + u'/');
            QTRY_VERIFY(disks.ready());
            QTRY_VERIFY(!disks.isLost(path));
            QCOMPARE(disks.file(path), FileState::Here);
            now->set({});
            disks.lookAgain();
            QCOMPARE(disks.file(path), FileState::Replaced);
            QCOMPARE(disks.file(gone), FileState::Lost);
            QCOMPARE(disks.folder(f_.downloadsDir), FileState::Unknown); // it takes downloads
            QSignalSpy changed(&disks, &KnownDisks::changed);
            QVERIFY(disks.accept(QFileInfo(path).absolutePath()));
            QTRY_VERIFY(!changed.isEmpty()); // whoever waits for it is told
            QCOMPARE(disks.file(path), FileState::Here);
            QCOMPARE(disks.file(gone), FileState::Lost);
            QVERIFY(disks.isLost(path)); // nothing by itself
        }
        KnownDisks disks(*f_.database, volume_of, std::chrono::hours(1));
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.file(path), FileState::Here);
        now->set(u"another"_s);
        disks.lookAgain();
        QCOMPARE(disks.file(path), FileState::Here);
        now->set(u"a third"_s);
        disks.lookAgain();
        QCOMPARE(disks.file(path), FileState::Replaced);
    }

    // A disk may take minutes to answer: what is looked for does not wait for it on the thread of
    // the window.
    void whatIsLookedForWaitsElsewhere() {
        const auto series = f_.downloadsDir + u"/Frieren"_s;
        const auto window = std::make_shared<std::atomic<int>>(0);
        KnownDisks disks(
            *f_.database,
            [window, series, own = QThread::currentThread()](const QString& path) {
                *window += QThread::currentThread() == own ? 1 : 0;
                return platform::Volume{.id = util::isInside(path, series) ? u"its"_s : u"rest"_s};
            },
            std::chrono::milliseconds(20));
        const auto rest = f_.downloadsDir + u"/Bebop/01.mp4"_s;
        FakeTransferEngine::writeBytes(rest, "video");
        QVERIFY(f_.library->setEpisodeFile(kBebop, 1, rest, 5));
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        // On a disk of its own, first seen while the files of the library are looked for.
        const auto path = series + u"/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        std::optional<library::FileStates> found;
        QVERIFY(disks.find({path, rest}, [&](const auto& states) { found = states; }));
        QTRY_VERIFY(found);
        QCOMPARE(*found, library::FileStates{});
        std::optional<FileState> state;
        disks.ask(series, [&](FileState now) { state = now; });
        QTRY_COMPARE(state, FileState::Here);
        QCOMPARE(window->load(), 0);
        QVERIFY(QFile::remove(path));
        QCOMPARE(disks.file(path), FileState::Deleted); // it was learnt
    }

    // Nothing there and nothing known is a place to download to; a file nobody has seen is not a
    // file that was deleted.
    void whatWasNeverSeenIsUnknown() {
        KnownDisks disks(*f_.database, platform::volumeOf, std::chrono::milliseconds(20));
        const auto folder = f_.downloadsDir + u"/Frieren"_s;
        QVERIFY(QDir().mkpath(f_.downloadsDir));
        QCOMPARE(disks.folder(folder), FileState::Unknown); // it has not looked yet
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.folder(folder), FileState::Deleted);
        QCOMPARE(disks.folder(f_.downloadsDir), FileState::Here);
        QCOMPARE(disks.file(folder + u"/01.mp4"_s), FileState::Lost);
        FakeTransferEngine::writeBytes(folder + u"/01.mp4"_s, "video");
        QCOMPARE(disks.file(folder + u"/01.mp4"_s), FileState::Here);
        disks.learn({folder + u"/01.mp4"_s});
        QVERIFY(QFile::remove(folder + u"/01.mp4"_s));
        QCOMPARE(disks.file(folder + u"/01.mp4"_s), FileState::Deleted);
        // With all it had, it may have been renamed.
        QVERIFY(QDir(f_.downloadsDir).removeRecursively());
        disks.lookAgain();
        QCOMPARE(disks.file(folder + u"/01.mp4"_s), FileState::Lost);
        QCOMPARE(disks.folder(f_.downloadsDir), FileState::Lost);
        // Made again only once that is written down: the next start would take it for deleted.
        QVERIFY(f_.database->run(u"ALTER TABLE maintenance RENAME TO elsewhere"_s));
        QVERIFY(!disks.make(f_.downloadsDir));
        QVERIFY(!QFileInfo::exists(f_.downloadsDir));
        QVERIFY(f_.database->run(u"ALTER TABLE elsewhere RENAME TO maintenance"_s));
        // What is no longer the library's is nothing to miss.
        KnownDisks later(*f_.database, platform::volumeOf, std::chrono::hours(1));
        later.start(f_.downloadsDir);
        QTRY_VERIFY(later.ready());
        QCOMPARE(later.folder(f_.downloadsDir), FileState::Deleted);
    }

    // Everything may change while it is asked: what is answered is of the end.
    void theAnswerIsOfTheEnd() {
        const auto path = f_.downloadsDir + u"/Frieren/01.mp4"_s;
        const auto aside = f_.root->filePath(u"aside.mp4"_s);
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        QString volume = u"mine"_s;
        bool back = false; // the file, as soon as the disk is asked for
        KnownDisks disks(
            *f_.database,
            [&](const QString&) -> platform::Volume {
                if (std::exchange(back, false)) {
                    QFile::rename(aside, path);
                }
                return {.id = volume};
            },
            std::chrono::hours(1));
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        QVERIFY(QFile::rename(path, aside));
        disks.lookAgain();
        QCOMPARE(disks.folder(f_.downloadsDir + u"/Frieren"_s), FileState::Here);
        back = true;
        QCOMPARE(disks.file(path), FileState::Here);

        volume = u"other"_s;
        std::optional<library::FileStates> found;
        QVERIFY(disks.find({path}, [&](const library::FileStates& states) { found = states; }));
        util::pool().waitForDone(); // it was another disk
        QSignalSpy changed(&disks, &KnownDisks::changed);
        QVERIFY(disks.accept(f_.downloadsDir));
        QTRY_VERIFY(found);
        QCOMPARE(*found, library::FileStates{});
        QTRY_COMPARE(changed.size(), 1); // told then, and not when it is next looked at
    }

    // A disk that does not say which one it is teaches nothing, and nothing on it was deleted.
    void aDiskThatDoesNotSayWhichOneItIs() {
        KnownDisks disks(
            *f_.database, [](const QString&) { return platform::Volume(); },
            std::chrono::milliseconds(20));
        const auto path = f_.downloadsDir + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.folder(f_.downloadsDir), FileState::Unknown);
        QCOMPARE(disks.file(path), FileState::Here); // the person may delete it
        QVERIFY(disks.isLost(path));                 // nothing by itself
        QVERIFY(QFile::remove(path));
        disks.lookAgain();
        QCOMPARE(disks.file(path), FileState::Lost);
    }

    // What is known of the disks cannot be read: it is not that nothing is known.
    void disksThatCannotBeReadSayNothing() {
        const auto path = f_.downloadsDir + u"/Frieren/01.mp4"_s;
        QVERIFY(QDir().mkpath(f_.downloadsDir));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        QVERIFY(f_.database->run(u"ALTER TABLE maintenance RENAME TO elsewhere"_s));
        KnownDisks disks(*f_.database, platform::volumeOf, std::chrono::hours(1));
        disks.start(f_.downloadsDir);
        QVERIFY(!disks.ready());
        QCOMPARE(disks.file(path), FileState::Lost);
        QVERIFY(f_.database->run(u"ALTER TABLE elsewhere RENAME TO maintenance"_s));
        disks.start(f_.root->filePath(u"Elsewhere"_s)); // asked again
        QTRY_VERIFY(disks.ready());
        QCOMPARE(disks.file(path), FileState::Lost);
    }

    // A series on another disk than the rest has its own: neither says anything of the other.
    void aSeriesOnAnotherDiskHasItsOwn() {
        const auto shelf = f_.root->filePath(u"shelf"_s);
        const auto series = f_.downloadsDir + u"/Frieren"_s;
        QVERIFY(QDir().mkpath(shelf));
        QVERIFY(QDir().mkpath(f_.downloadsDir));
        QVERIFY(linkFolder(shelf, series));
        const auto volume = std::make_shared<std::atomic<int>>(1);
        KnownDisks disks(
            *f_.database,
            [volume, series](const QString& path) -> platform::Volume {
                return {.id =
                            util::isInside(path, series) ? QString::number(*volume) : u"system"_s};
            },
            std::chrono::milliseconds(20));
        for (const auto& path : {series + u"/01.mp4"_s, f_.downloadsDir + u"/Bebop/01.mp4"_s}) {
            FakeTransferEngine::writeBytes(path, "video");
            QVERIFY(f_.library->setEpisodeFile(path.contains(u"Bebop") ? kBebop : kFrieren, 1, path,
                                               5));
        }
        disks.start(f_.downloadsDir);
        QTRY_VERIFY(disks.ready());
        QVERIFY(QFile::remove(series + u"/01.mp4"_s));
        QCOMPARE(disks.file(series + u"/01.mp4"_s), FileState::Deleted);
        *volume = 2;
        disks.lookAgain();
        QCOMPARE(disks.file(series + u"/01.mp4"_s), FileState::Replaced);
        QCOMPARE(disks.folder(series), FileState::Replaced);
        QCOMPARE(disks.folder(f_.downloadsDir + u"/Bebop"_s), FileState::Here);
        *volume = 1;
        QVERIFY(QDir().rename(shelf, shelf + u" away"_s)); // the link leads nowhere
        disks.lookAgain();
        QCOMPARE(disks.folder(series), FileState::Away);
    }

#ifdef Q_OS_LINUX
    // Two of a format that gives them no name AnimeHub can read, where the system does not give
    // it either: one in the place of the other is not that what the first had was deleted.
    void realDisksWithoutANameTellNothing() {
        if (!mayMount()) {
            QSKIP("it makes disks and mounts them: only on a machine for tests");
        }
        RealDisks disks(f_.root->path());
        if (!disks.make(u"mine"_s, u"mkfs.vfat"_s) || !disks.make(u"other"_s, u"mkfs.vfat"_s)) {
            QSKIP("there is no mkfs.vfat");
        }
        QVERIFY(disks.put(u"mine"_s));
        QCOMPARE(platform::volumeOf(disks.place()).id, QString());
        const auto directory = disks.place() + u"Anime"_s;
        const auto path = directory + u"/Frieren/01.mp4"_s;
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, path, 5));
        KnownDisks known(*f_.database, platform::volumeOf, std::chrono::hours(1));
        known.start(directory);
        QTRY_VERIFY(known.ready());
        QCOMPARE(known.file(path), FileState::Here);
        QVERIFY(disks.put(u"other"_s));
        for (const bool made : {false, true}) {
            QVERIFY(!made || QDir().mkpath(QFileInfo(path).absolutePath()));
            known.lookAgain();
            QCOMPARE(known.file(path), FileState::Lost);
        }
    }
#endif

    // Real disks, taken away and put back: by hand and by itself, a download waits, nothing is
    // made in their place, and what was on them stays in the library, neither refused nor thrown
    // away. Another one is taken once the person says so, and the old one still counts.
    void realDisksTakeTurnsAtOnePlace() {
        if (!mayMount()) {
            QSKIP("it makes disks and mounts them: only on a machine for tests");
        }
        RealDisks disks(f_.root->path());
        QVERIFY(disks.make(u"mine"_s));
        QVERIFY(disks.make(u"other"_s));
        QVERIFY(disks.put(u"mine"_s));
        const auto mine = platform::volumeOf(disks.place()).id;
        QVERIFY(disks.put(u"other"_s));
        QVERIFY(platform::volumeOf(disks.place()).id != mine);
        QVERIFY(disks.put(u"mine"_s));
        QCOMPARE(platform::volumeOf(disks.place()).id, mine);

        f_.downloadsDir = disks.place() + u"Anime"_s;
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        library::LibraryService library(*f_.library, *f_.api);
        library.setWhereabouts(
            whereabouts([this]() -> KnownDisks& { return f_.manager->disks(); }));
        connect(&f_.manager->disks(), &KnownDisks::changed, &library,
                &library::LibraryService::verifyFilesAsync);
        connect(&f_.manager->disks(), &KnownDisks::left, &library,
                &library::LibraryService::verifyFilesAsync);
        connect(f_.manager.get(), &DownloadManager::taskCompleted, &library, [&](qint64 id) {
            library.arrived(f_.manager->task(id)->slug, f_.manager->task(id)->targetPath);
        });
        QVERIFY(f_.library->setInLibrary(kFrieren, true));
        QVERIFY(f_.library->syncEpisodes(kFrieren,
                                         {{.id = u"1"_s, .number = 1},
                                          {.id = u"2"_s, .number = 2},
                                          {.id = u"3"_s, .number = 3},
                                          {.id = u"4"_s, .number = 4}},
                                         false));
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto state = [this](double number) { return f_.taskFor(kFrieren, number)->state; };
        QTRY_COMPARE_WITH_TIMEOUT(state(1), TaskState::Completed, kDownloadTestTimeout);
        KeepAhead keep({.database = *f_.database,
                        .library = library,
                        .downloads = *f_.manager,
                        .settings =
                            [this] {
                                return DownloadSettings{.directory = f_.downloadsDir,
                                                        .providers = f_.providers};
                            },
                        .lookAgainInterval = std::chrono::milliseconds(100)});
        keep.start();
        QVERIFY(keep.setRule(kFrieren, {.episodes = 1, .binWatched = true}));

        const auto inside = [&] {
            auto names = QDir(disks.place()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
            names.removeAll(u"lost+found"_s);
            names.removeAll(u"System Volume Information"_s);
            names.removeAll(u"$RECYCLE.BIN"_s);
            return names;
        };
        const auto absence = [&](double number) {
            const auto files = f_.library->episodeLocations(kFrieren, number);
            return files->isEmpty() ? library::FileState::Deleted
                                    : library.absence(files->first().path);
        };
        for (const bool another : {false, true}) {
            disks.take();
            if (another) {
                QVERIFY(disks.put(u"other"_s));
            }
            library.verifyFiles();
            QCOMPARE(absence(1), another ? FileState::Replaced : FileState::Away);
            QCOMPARE(f_.library->episodeLocations(kFrieren, 1)->size(), 1);
            QVERIFY(f_.enqueueMany(kFrieren, {another ? 3.0 : 2.0}));
            const auto number = another ? 3 : 2;
            QTRY_COMPARE_WITH_TIMEOUT(state(number), TaskState::Waiting, kDownloadTestTimeout);
            QCOMPARE(f_.taskFor(kFrieren, number)->issue, TaskIssue::DiskAway);
            QCOMPARE(f_.taskFor(kFrieren, number)->issueDetail, another ? kAnotherDisk : QString());
            QCOMPARE(inside(), QStringList{});
            QVERIFY(keep.memory(kFrieren).skipped.isEmpty());
            QCOMPARE(f_.library->episodeLocations(kFrieren, 1)->size(), 1);

            QVERIFY(disks.put(u"mine"_s));
            QTRY_COMPARE_WITH_TIMEOUT(state(number), TaskState::Completed, kDownloadTestTimeout);
            QTRY_COMPARE_WITH_TIMEOUT(absence(1), library::FileState::Here, kDownloadTestTimeout);
            QVERIFY(keep.memory(kFrieren).away.isEmpty());
        }
        // On its own disk, what is not there was deleted.
        QVERIFY(QFile::remove(f_.library->episodeLocations(kFrieren, 2)->first().path));
        library.verifyFiles();
        QTRY_COMPARE(keep.memory(kFrieren).skipped, QSet<double>{2});
        // Another one that is there to stay.
        disks.take();
        QVERIFY(disks.put(u"other"_s));
        QVERIFY(f_.enqueueMany(kFrieren, {4}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 4)->issueDetail, kAnotherDisk,
                                  kDownloadTestTimeout);
        QCOMPARE(inside(), QStringList{});
        QVERIFY(f_.manager->useDisk(f_.downloadsDir));
        QTRY_COMPARE_WITH_TIMEOUT(state(4), TaskState::Completed, kDownloadTestTimeout);
        // What the rule wants is not on this one, and is downloaded to it.
        QTRY_COMPARE_WITH_TIMEOUT(state(1), TaskState::Completed, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(absence(1), library::FileState::Here, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(absence(3), library::FileState::Lost, kDownloadTestTimeout);
        QCOMPARE(keep.memory(kFrieren).skipped, QSet<double>{2});
        QVERIFY(disks.put(u"mine"_s));
        for (const double number : {1, 3}) {
            QTRY_COMPARE_WITH_TIMEOUT(absence(number), library::FileState::Here,
                                      kDownloadTestTimeout);
        }
        QTRY_COMPARE_WITH_TIMEOUT(absence(4), library::FileState::Lost, kDownloadTestTimeout);
        QCOMPARE(keep.memory(kFrieren).skipped, QSet<double>{2});
        // Each video is known to be on the one it was seen on, whichever is there.
        QVERIFY(QFile::remove(f_.library->episodeLocations(kFrieren, 1)->first().path));
        library.verifyFiles();
        QTRY_COMPARE_WITH_TIMEOUT(keep.memory(kFrieren).skipped, (QSet<double>{1, 2}),
                                  kDownloadTestTimeout);
        QCOMPARE(f_.library->episodeLocations(kFrieren, 4)->size(), 1);
        disks.take();
    }
};

QTEST_GUILESS_MAIN(KnownDisksTest)
#include "known_disks_test.moc"
