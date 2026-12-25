#include "closed_folder.h"
#include "download_test_support.h"
#include "downloads/keep_ahead.h"
#include "downloads/known_disks.h"
#include "folder_link.h"
#include "platform/volume.h"

#include <QProcess>
#include <QTest>

#include <array>
#include <filesystem>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

namespace {

// Only on a machine for tests: it makes disks and mounts them.
bool mayMount() {
#ifdef Q_OS_WIN
    return qEnvironmentVariable("GITHUB_ACTIONS") == u"true";
#else
    return qEnvironmentVariableIsSet("ANIMEHUB_TEST_DISKS"); // and as root
#endif
}

// Two disks of the system itself that take turns at one place.
class RealDisks {
public:
    explicit RealDisks(const QString& root) : root_(root) {
#ifdef Q_OS_WIN
        place_ = u"Y:"_s;
#else
        place_ = root + u"/disk"_s;
        QDir().mkpath(place_);
#endif
    }
    ~RealDisks() {
        take();
#ifdef Q_OS_WIN
        for (auto it = volumes_.cbegin(); it != volumes_.cend(); ++it) {
            diskpart(u"select vdisk file=\"%1\"\r\ndetach vdisk\r\n"_s.arg(image(it.key())));
        }
#endif
    }

    [[nodiscard]] QString place() const {
        return place_ + u'/';
    }

    [[nodiscard]] bool make(const QString& name) {
#ifdef Q_OS_WIN
        // Both stay attached, and only their letter goes from one to the other: what is attached a
        // second time may come up without a volume.
        volumes_.insert(name, {});
        diskpart(u"create vdisk file=\"%1\" maximum=600 type=expandable\r\nselect vdisk "
                 "file=\"%1\"\r\nattach vdisk\r\ncreate partition primary\r\nassign "
                 "letter=Y\r\n"_s.arg(image(name)));
        std::array<wchar_t, 64> volume{};
        if (!run(u"format.com"_s, {u"Y:"_s, u"/FS:NTFS"_s, u"/Q"_s, u"/Y"_s, u"/V:same"_s}) ||
            GetVolumeNameForVolumeMountPointW(L"Y:\\", volume.data(), volume.size()) == 0) {
            return false;
        }
        volumes_.insert(name, QString::fromWCharArray(volume.data()));
        return DeleteVolumeMountPointW(L"Y:\\") != 0;
#else
        QFile file(image(name));
        return file.open(QIODevice::WriteOnly) && file.resize(600LL * 1024 * 1024) &&
               run(u"mkfs.ext4"_s, {u"-q"_s, u"-F"_s, u"-L"_s, u"same"_s, image(name)});
#endif
    }

    [[nodiscard]] bool put(const QString& name) {
        take();
        put_ = name;
        const auto there = [this] { return !platform::volumeOf(place()).id.isEmpty(); };
#ifdef Q_OS_WIN
        return SetVolumeMountPointW(L"Y:\\", volumes_.value(name).toStdWString().c_str()) != 0 &&
               there();
#else
        return run(u"mount"_s, {u"-o"_s, u"loop"_s, image(name), place_}) && there();
#endif
    }

    void take() {
        if (put_.isEmpty()) {
            return;
        }
#ifdef Q_OS_WIN
        QVERIFY(DeleteVolumeMountPointW(L"Y:\\") != 0);
#else
        // Whoever looks for it may have it open for a moment.
        QVERIFY(QTest::qWaitFor([this] { return run(u"umount"_s, {place_}); }));
#endif
        put_.clear();
    }

private:
    [[nodiscard]] QString image(const QString& name) const {
        return QDir::toNativeSeparators(root_ + u'/' + name +
#ifdef Q_OS_WIN
                                        u".vhdx"_s);
#else
                                        u".img"_s);
#endif
    }
    static bool run(const QString& program, const QStringList& arguments) {
        return QProcess::execute(program, arguments) == 0;
    }
#ifdef Q_OS_WIN
    void diskpart(const QString& script) const {
        QFile file(root_ + u"/disk.txt"_s);
        if (file.open(QIODevice::WriteOnly)) {
            file.write(script.toUtf8());
            file.close();
            run(u"diskpart.exe"_s, {u"/s"_s, file.fileName()});
        }
    }

    QHash<QString, QString> volumes_; // the path of each one, whatever its letter
#endif

    QString root_;
    QString place_;
    QString put_;
};

} // namespace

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
        QCOMPARE(disks.file(path), FileState::Unknown);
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
