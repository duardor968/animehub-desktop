#include "platform/trash.h"

#include "folder_link.h"
#include "library/storage_cleaner.h"
#include "library_test_support.h"

#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QStorageInfo>
#include <QTest>

#include <array>

#include <qt_windows.h>
#include <shellapi.h>

using namespace animehub;
using library::Kept;
using library::StorageCleaner;
using platform::TrashProblem;
using testing::LibraryFixture;

namespace {

const auto kA = QStringLiteral("a");
constexpr qint64 kMega = 1024 * 1024;
// The file this same program only moves to the bin, instead of testing.
constexpr auto kFirst = "ANIMEHUB_TEST_FIRST_IN_BIN";

// The bin's settings for the disk of `path`.
std::unique_ptr<QSettings> binOf(const QString& path) {
    std::array<wchar_t, 64> name{};
    GetVolumeNameForVolumeMountPointW(
        reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path.first(3)).utf16()), name.data(),
        static_cast<DWORD>(name.size()));
    const auto volume = QString::fromWCharArray(name.data());
    return std::make_unique<QSettings>(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\"
                       "BitBucket\\Volume\\") +
            volume.mid(volume.indexOf(u'{')).chopped(1),
        QSettings::NativeFormat);
}

// The real bin is emptied, filled and resized: only on a CI machine, never on anybody's.
bool isCi() {
    return qEnvironmentVariable("GITHUB_ACTIONS") == u"true";
}

bool emptied() {
    // An error when there is nothing in it.
    SHEmptyRecycleBinW(nullptr, nullptr, SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
    SHQUERYRBINFO bin{.cbSize = sizeof(SHQUERYRBINFO)};
    return SUCCEEDED(SHQueryRecycleBinW(nullptr, &bin)) && bin.i64NumItems == 0;
}

// A file that takes `megas` of the disk.
QString made(const QString& path, qint64 megas) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.resize(megas * kMega) ? path : QString();
}

// The library with the system's own bin, as the app builds it.
struct Real {
    LibraryFixture fixture;
    library::LibraryService service{*fixture.repo, *fixture.api};
    StorageCleaner cleaner{service};

    library::Cleanup clean(const QStringList& paths) {
        QSignalSpy cleaned(&cleaner, &StorageCleaner::cleaned);
        cleaner.clean(paths, {.downloadDirectory = fixture.downloads,
                              .queued = [](const QString&, double) { return false; }});
        if (cleaned.isEmpty() && !cleaned.wait(60'000)) {
            qFatal("the cleanup did not end");
        }
        return cleaned.first().first().value<library::Cleanup>();
    }
};

} // namespace

// The system's bin in each state a person's can be. It uses the real one and changes its size: only
// on a CI machine, never on anybody's.
class TrashTest : public QObject {
    Q_OBJECT

    std::unique_ptr<QSettings> bin_;
    QVariant capacity_;
    bool full_ = false;

private slots:
    void initTestCase() {
        if (!isCi()) {
            QSKIP("it fills and resizes the real bin: only on a CI machine");
        }
        const QTemporaryDir root;
        // Windows sets a disk's bin up as something goes to it, and each program reads its size
        // once: another one does it, so that this one meets the size below.
        qputenv(kFirst, made(root.filePath(QStringLiteral("first.mp4")), 1).toUtf8());
        const int moved = QProcess::execute(QCoreApplication::applicationFilePath(), {});
        qunsetenv(kFirst);
        QCOMPARE(moved, 0);
        bin_ = binOf(root.path());
        capacity_ = bin_->value(QStringLiteral("MaxCapacity"));
        QVERIFY(capacity_.toInt() > 0);
        bin_->setValue(QStringLiteral("MaxCapacity"), 20);
        bin_->sync();
    }

    // Emptied while Windows still makes room in it, the bin can hang for ever, and nothing says
    // when Windows is done: once it has been full, what is in it stays, the oldest to go first.
    void init() {
        QVERIFY(full_ || emptied());
    }

    void cleanupTestCase() {
        if (bin_) {
            bin_->setValue(QStringLiteral("MaxCapacity"), capacity_);
        }
    }

    void movesOneAndBringsItBack() {
        const QTemporaryDir root;
        const auto path = made(root.filePath(QStringLiteral("a.mp4")), 20);
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner)); // as a copy from a disc
        const auto place = platform::moveToTrash(path);
        QVERIFY(place);
        QVERIFY(!QFile::exists(path));
        QCOMPARE(QFileInfo(*place).size(), 20 * kMega);
        QVERIFY(QDir(root.path()).isEmpty()); // nothing of ours is left
        QVERIFY(platform::restoreFromTrash(*place, path));
        QCOMPARE(QFileInfo(path).size(), 20 * kMega);
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner));
    }

    // Windows would delete it and say that all went well.
    void neverDeletesOneLargerThanTheBin() {
        const QTemporaryDir root;
        const auto path = made(root.filePath(QStringLiteral("a.mp4")), 21);
        const auto moved = platform::moveToTrash(path);
        QVERIFY(!moved);
        QCOMPARE(moved.error(), TrashProblem::TooBig);
        QCOMPARE(QFileInfo(path).size(), 21 * kMega);
        QCOMPARE(QDir(root.path()).entryList(QDir::Files), QStringList{QStringLiteral("a.mp4")});
    }

    // A full bin takes one more, as from the Explorer: Windows deletes the oldest, a while later.
    void aFullBinTakesOneMore() {
        full_ = true;
        const QTemporaryDir root;
        QStringList places;
        for (int number = 1; number <= 6; ++number) {
            const auto place =
                platform::moveToTrash(made(root.filePath(QStringLiteral("%1.mp4").arg(number)), 8));
            QVERIFY(place);
            places.append(*place);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(places.first()), 60'000);
        QVERIFY(QFile::exists(places.last()));
        // One that does not fit beside what the same action moved stays, whatever else there is.
        const auto path = made(root.filePath(QStringLiteral("a.mp4")), 8);
        const auto refused = platform::moveToTrash(path, 13 * kMega);
        QVERIFY(!refused);
        QCOMPARE(refused.error(), TrashProblem::TooBig);
        QCOMPARE(QFileInfo(path).size(), 8 * kMega);
        const auto last = platform::moveToTrash(path, 12 * kMega);
        QVERIFY(last);
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(places.at(places.size() - 2)), 60'000);
        QVERIFY(QFile::exists(*last));
    }

    // Not even without knowing how much it takes: Windows deletes it and it comes back.
    void bringsBackOneWindowsDeleted() {
        const QTemporaryDir root;
        // Larger than what Windows gives the bin by itself, which is what it does with a limit
        // that is not a number.
        const qint64 megas = capacity_.toInt() + 1000;
        const auto path = made(root.filePath(QStringLiteral("a.mp4")), megas);
        bin_->setValue(QStringLiteral("MaxCapacity"), QStringLiteral("none"));
        bin_->sync();
        const auto moved = platform::moveToTrash(path);
        bin_->setValue(QStringLiteral("MaxCapacity"), 20);
        bin_->sync();
        QVERIFY(!moved);
        QCOMPARE(moved.error(), TrashProblem::TooBig);
        QCOMPARE(QFileInfo(path).size(), megas * kMega);
        QCOMPARE(QDir(root.path()).entryList(QDir::Files), QStringList{QStringLiteral("a.mp4")});
    }

    // A disk that cannot give a file a second name, and that Windows has just met.
    void neverDeletesOnADiskWithoutLinks() {
        const QTemporaryDir root;
        QFile script(root.filePath(QStringLiteral("disk.txt")));
        QVERIFY(script.open(QIODevice::WriteOnly));
        const auto disk = QDir::toNativeSeparators(root.filePath(QStringLiteral("disk.vhdx")));
        script.write(QStringLiteral("create vdisk file=\"%1\" maximum=2000 type=expandable\r\n"
                                    "select vdisk file=\"%1\"\r\nattach vdisk\r\n"
                                    "create partition primary\r\nassign letter=X\r\n")
                         .arg(disk)
                         .toUtf8());
        script.close();
        // It says it failed with a disk that comes up by itself: what counts is that it is there.
        QProcess::execute(QStringLiteral("diskpart.exe"),
                          {QStringLiteral("/s"), script.fileName()});
        QCOMPARE(QProcess::execute(QStringLiteral("format.com"),
                                   {QStringLiteral("X:"), QStringLiteral("/FS:exFAT"),
                                    QStringLiteral("/Q"), QStringLiteral("/Y"),
                                    QStringLiteral("/V:test")}),
                 0);
        QCOMPARE(QStorageInfo(QStringLiteral("X:/")).fileSystemType().toLower(), "exfat");
        const auto large = made(QStringLiteral("X:/large.mp4"), 400);
        const auto refused = platform::moveToTrash(large);
        const bool safe = QFileInfo(large).size() == 400 * kMega;
        const auto place = platform::moveToTrash(made(QStringLiteral("X:/small.mp4"), 1));
        const bool in_bin = place && QFile::exists(*place);
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(
            QStringLiteral("select vdisk file=\"%1\"\r\ndetach vdisk\r\n").arg(disk).toUtf8());
        script.close();
        QProcess::execute(QStringLiteral("diskpart.exe"),
                          {QStringLiteral("/s"), script.fileName()});
        QVERIFY(safe);
        QVERIFY(!refused);
        QCOMPARE(refused.error(), TrashProblem::TooBig);
        QVERIFY(in_bin);
    }

    void saysWhenADiskHasNoBin() {
        const QTemporaryDir root;
        const auto path = made(root.filePath(QStringLiteral("a.mp4")), 1);
        const auto shared = QStringLiteral("//localhost/%1$%2").arg(path.at(0)).arg(path.sliced(2));
        QVERIFY(QFile::exists(shared));
        const auto moved = platform::moveToTrash(shared);
        QVERIFY(!moved);
        QCOMPARE(moved.error(), TrashProblem::NoBin);
        QCOMPARE(QDir(root.path()).entryList(QDir::Files), QStringList{QStringLiteral("a.mp4")});
    }

    // Through the cleanup and the page of an anime: what they say is in the bin is there, and comes
    // back.
    void theCleanupLosesNothing_data() {
        QTest::addColumn<bool>("page");
        QTest::addColumn<int>("files");
        QTest::addColumn<int>("megas");
        QTest::addColumn<int>("moved");
        for (const bool page : {false, true}) {
            const auto* where = page ? "page" : "cleanup";
            QTest::addRow("%s, one larger than the bin", where) << page << 1 << 60 << 0;
            // Windows would delete the first ones to make room for the last.
            QTest::addRow("%s, six that do not fit together", where) << page << 6 << 8 << 2;
        }
    }
    void theCleanupLosesNothing() {
        QFETCH(bool, page);
        QFETCH(int, files);
        QFETCH(int, megas);
        QFETCH(int, moved);
        Real real;
        auto& fixture = real.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), files, files));
        QStringList paths;
        for (int number = 1; number <= files; ++number) {
            paths.append(fixture.keep(kA, number, {}, megas * kMega));
        }
        library::Trashed trashed;
        if (page) {
            const auto result = real.service.trashWatched(kA);
            QVERIFY(result);
            trashed = *result;
        } else {
            const auto result = real.clean(paths);
            trashed = {.count = result.count, .bytes = result.bytes, .kept = result.kept};
            for (const auto& file : result.files) {
                trashed.files.append(file.file);
            }
        }
        QCOMPARE(trashed.count, moved);
        // Together they fit: Windows, which makes room only later, has none to make.
        QVERIFY(trashed.bytes <= 20 * kMega);
        for (const auto& file : std::as_const(trashed.files)) {
            QVERIFY(QFile::exists(file.trashPath));
        }
        QCOMPARE(trashed.kept.at(Kept::TooBig), files - moved);
        const auto restored = real.service.restore(kA, trashed.files);
        QVERIFY(restored);
        QCOMPARE(*restored, moved);
        for (const auto& path : std::as_const(paths)) {
            QCOMPARE(QFileInfo(path).size(), megas * kMega);
        }
    }
};

int main(int argc, char* argv[]) {
    const QCoreApplication app(argc, argv);
    if (const auto first = qEnvironmentVariable(kFirst); !first.isEmpty()) {
        return isCi() && emptied() && platform::moveToTrash(first) ? 0 : 1;
    }
    TrashTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "trash_win_test.moc"
