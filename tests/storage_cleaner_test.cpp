#include "library/storage_cleaner.h"

#include "backup/file_search.h"
#include "folder_link.h"
#include "library_test_support.h"
#include "platform/file_use.h"
#include "util/in_pool.h"

#include <QCoreApplication>
#include <QProcess>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <chrono>
#include <thread>

using namespace animehub;
using library::Cleanup;
using library::Kept;
using library::StorageCleaner;
using testing::LibraryFixture;

namespace {

const auto kA = QStringLiteral("a");
using Answer = std::expected<QString, platform::TrashProblem>;

library::CleanupRules rulesOf(const LibraryFixture& fixture) {
    return {.downloadDirectory = fixture.downloads,
            .queued = [&fixture](const QString& slug, double number) {
                return fixture.manager->activeTaskFor(slug, number).has_value();
            }};
}

// What cleaning `paths` did.
Cleanup clean(StorageCleaner& cleaner, const QStringList& paths, library::CleanupRules rules) {
    QSignalSpy cleaned(&cleaner, &StorageCleaner::cleaned);
    cleaner.clean(paths, std::move(rules));
    if (cleaned.isEmpty() && !cleaned.wait()) {
        qFatal("the cleanup did not end");
    }
    return cleaned.first().first().value<Cleanup>();
}

int keptFor(const Cleanup& result, Kept reason) {
    const auto it = result.kept.find(reason);
    return it == result.kept.end() ? 0 : it->second;
}

// `--clean <data> <file>`: AnimeHub as it cleans, stuck once the file is in the bin.
int cleanAndHang(const QStringList& arguments) {
    const QDir data(arguments.at(2));
    const auto database = storage::Database::open(data.filePath(QStringLiteral("library.sqlite3")));
    if (!database) {
        return 1;
    }
    library::LibraryRepository repository(**database);
    QNetworkAccessManager network;
    api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                 .cacheDirectory = data.path()});
    library::LibraryService service(
        repository, api, nullptr,
        [&data](const QString& path, qint64 /*beside*/) -> Answer {
            const auto kept = data.filePath(QStringLiteral("bin/") + QFileInfo(path).fileName());
            if (!QFile::rename(path, kept)) {
                return std::unexpected(platform::TrashProblem::Refused);
            }
            QThread::sleep(std::chrono::minutes(1));
            return kept;
        },
        {}, [](const QString&) { return false; });
    StorageCleaner cleaner(service);
    cleaner.clean({arguments.at(3)}, {.downloadDirectory = data.filePath(QStringLiteral("Anime")),
                                      .queued = [](const QString&, double) { return false; }});
    return QCoreApplication::exec();
}

} // namespace

// Each file the cleanup must not touch, on its own, and what it moves coming back.
class StorageCleanerTest : public QObject {
    Q_OBJECT
private slots:
    void movesWatchedFilesAndBringsThemBack() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 3, 2));
        const auto first = fixture.keep(kA, 1);
        const auto second = fixture.keep(kA, 2);
        StorageCleaner cleaner(*fixture.service);
        QSignalSpy progress(&cleaner, &StorageCleaner::progress);
        QSignalSpy changed(fixture.service.get(), &library::LibraryService::animeChanged);

        const auto result = clean(cleaner, {first, second}, rulesOf(fixture));
        QCOMPARE(result.count, 2);
        QCOMPARE(result.bytes, 2000);
        QVERIFY(result.kept.empty());
        QCOMPARE(progress.size(), 2);
        QCOMPARE(changed.size(), 1); // the anime, once
        QVERIFY(!QFile::exists(first) && !QFile::exists(second));
        QCOMPARE(QDir(fixture.bin).entryList(QDir::Files).size(), 2);
        QVERIFY(!QDir(QFileInfo(first).absolutePath()).exists()); // its folder, empty, goes too
        QVERIFY(QDir(fixture.downloads).exists());
        QVERIFY((*fixture.repo->episode(kA, 1))->filePath.isEmpty());
        QCOMPARE((*fixture.repo->episode(kA, 1))->state, library::WatchState::Watched);

        QSignalSpy restored(&cleaner, &StorageCleaner::restored);
        cleaner.restore(result.files);
        QVERIFY(restored.wait());
        QCOMPARE(restored.first().at(0).toInt(), 2);
        QCOMPARE(restored.first().at(1).toInt(), 0);
        QVERIFY(QFile::exists(first) && QFile::exists(second));
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, first);
        QCOMPARE((*fixture.repo->episode(kA, 2))->fileSize, 1000);
    }

    void undoBringsBackWhatTheBinStillHas() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 3, 3));
        const QStringList paths{fixture.keep(kA, 1), fixture.keep(kA, 2), fixture.keep(kA, 3)};
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, paths, rulesOf(fixture));
        QCOMPARE(result.count, 3);
        // One was deleted from the bin, and another has been downloaded again meanwhile.
        QVERIFY(QFile::remove(result.files[0].file.trashPath));
        QCOMPARE(fixture.keep(kA, 2, {}, 5), paths[1]);

        QSignalSpy restored(&cleaner, &StorageCleaner::restored);
        cleaner.restore(result.files);
        QVERIFY(restored.wait());
        QCOMPARE(restored.first().at(0).toInt(), 1);
        // Only the file removed from the bin is missing; the re-downloaded one is already back in
        // the library (Design #4, matching LibraryService::restore()).
        QCOMPARE(restored.first().at(1).toInt(), 1);
        QCOMPARE(QFileInfo(paths[1]).size(), 5); // the new one stays
        QVERIFY(QFile::exists(paths[2]));
        QVERIFY((*fixture.repo->episode(kA, 1))->filePath.isEmpty());
    }

    // By episodes, as they are read; the files are apart.
    void countsAnEpisodeOfTwoCopiesOnce() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        const QStringList paths{
            fixture.keep(kA, 1),
            fixture.keep(kA, 1, QDir(fixture.downloads).filePath(QStringLiteral("again"))),
            fixture.keep(kA, 2),
            fixture.keep(kA, 2, QDir(fixture.downloads).filePath(QStringLiteral("again")))};
        fixture.open_files = {paths[2], paths[3]};
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, paths, rulesOf(fixture));
        QCOMPARE(result.count, 1);
        QCOMPARE(result.files.size(), 2);
        QCOMPARE(result.bytes, 2000);
        QCOMPARE(keptFor(result, Kept::InUse), 1);

        QSignalSpy restored(&cleaner, &StorageCleaner::restored);
        cleaner.restore(result.files);
        QVERIFY(restored.wait());
        QCOMPARE(restored.first().first().toInt(), 1);
        QVERIFY(QFile::exists(paths[0]) && QFile::exists(paths[1]));
    }

    // AnimeHub closed halfway, going or coming back: the file under way and its row agree.
    void closedHalfwayItsRowIsRight() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        const QStringList paths{fixture.keep(kA, 1), fixture.keep(kA, 2)};
        QSignalSpy changed(fixture.service.get(), &library::LibraryService::animeChanged);
        auto cleaner = std::make_unique<StorageCleaner>(*fixture.service);
        cleaner->clean(paths, rulesOf(fixture));
        cleaner.reset();
        QTRY_VERIFY(!QFile::exists(paths[0]));
        QVERIFY((*fixture.repo->episode(kA, 1))->filePath.isEmpty());
        // The next one was not touched.
        QVERIFY(QFile::exists(paths[1]));
        QCOMPARE((*fixture.repo->episode(kA, 2))->filePath, paths[1]);
        QVERIFY(changed.isEmpty()); // nobody is told in the middle of closing

        const auto binned = QDir(fixture.bin).entryInfoList(QDir::Files);
        QCOMPARE(binned.size(), 1);
        cleaner = std::make_unique<StorageCleaner>(*fixture.service);
        cleaner->restore({{.slug = kA,
                           .file = {.number = 1,
                                    .path = paths[0],
                                    .trashPath = binned.first().filePath(),
                                    .size = 1000}}});
        cleaner.reset();
        QTRY_VERIFY(QFile::exists(paths[0]));
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, paths[0]);
    }

    // A disk that does not answer does not keep AnimeHub open: the row stays as it was, and the
    // next start settles what became of the file.
    void closedWithADiskThatDoesNotAnswer_data() {
        QTest::addColumn<bool>("back");
        QTest::newRow("to the bin") << false;
        QTest::newRow("from the bin") << true;
    }
    void closedWithADiskThatDoesNotAnswer() {
        QFETCH(const bool, back);
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        const auto bin = QDir(fixture.bin);
        StorageCleaner first(*fixture.service);
        QList<library::CleanedFile> files;
        if (back) {
            files = clean(first, {path}, rulesOf(fixture)).files;
            QCOMPARE(files.size(), 1);
        }
        QSemaphore hangs;
        QSemaphore closed;
        bool waited = false;
        std::jthread disk([&] {
            const QMutexLocker locked(&fixture.lock);
            hangs.release();
            waited = !closed.tryAcquire(1, std::chrono::seconds(10));
        });
        hangs.acquire();
        auto cleaner = std::make_unique<StorageCleaner>(*fixture.service);
        if (back) {
            cleaner->restore(files);
        } else {
            cleaner->clean({path}, rulesOf(fixture));
        }
        cleaner.reset();
        closed.release();
        disk.join();
        QVERIFY(!waited);
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, back ? QString() : path);
        QVERIFY(util::pool().waitForDone(30000));
        QCOMPARE(QFile::exists(path), back);
        QCOMPARE(bin.isEmpty(), back);
        fixture.service->verifyFiles();
        QVERIFY((*fixture.repo->episode(kA, 1))->filePath.isEmpty());
    }

    // Killed there: the next start puts the row right, and has the episode back if its file is
    // taken out of the bin.
    void killedHalfwayTheNextStartSettlesIt() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        const auto kept = QDir(fixture.bin).filePath(QFileInfo(path).fileName());
        const auto data = fixture.root.path();
        QProcess process;
        process.start(QCoreApplication::applicationFilePath(),
                      {QStringLiteral("--clean"), data, path});
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(kept), 30000);
        process.kill();
        QVERIFY(process.waitForFinished());
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, path);

        // As AnimeHub starts: what is missing is remembered, and then forgotten by the library.
        const auto linked = backup::linkedFiles(data);
        QVERIFY(linked && backup::rememberMissing(data, *linked));
        fixture.service->verifyFiles();
        QVERIFY((*fixture.repo->episode(kA, 1))->filePath.isEmpty());
        QVERIFY(!QFile::exists(path) && QFile::exists(kept));

        QVERIFY(QFile::rename(kept, path));
        QCOMPARE(backup::relinkReturned(data).value_or(QStringList()), QStringList{kA});
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, path);
    }

    void leavesAnUnwatchedOne() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 1));
        const auto path = fixture.keep(kA, 2);
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept::Unwatched), 1);
        QVERIFY(QFile::exists(path));
        QCOMPARE((*fixture.repo->episode(kA, 2))->filePath, path);
    }

    // Marked as not watched after the question was answered: judged as it is when its turn comes.
    void judgesEachFileWhenItsTurnComes() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        const QStringList paths{fixture.keep(kA, 1), fixture.keep(kA, 2)};
        StorageCleaner cleaner(*fixture.service);
        connect(&cleaner, &StorageCleaner::progress, this, [&fixture](int done) {
            if (done == 1) {
                QVERIFY(fixture.repo->setWatchState(kA, 2, library::WatchState::Unwatched));
            }
        });
        const auto result = clean(cleaner, paths, rulesOf(fixture));
        QCOMPARE(result.count, 1);
        QCOMPARE(keptFor(result, Kept::Unwatched), 1);
        QVERIFY(QFile::exists(paths[1]));
    }

    void leavesOneInUse() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        const auto playing = fixture.keep(kA, 1);
        const auto other = fixture.keep(kA, 2);
        fixture.open_files.insert(playing);
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {playing, other}, rulesOf(fixture));
        QCOMPARE(result.count, 1);
        QCOMPARE(keptFor(result, Kept::InUse), 1);
        QVERIFY(QFile::exists(playing));
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, playing);
    }

    // The system's own answer: a file open here is in use; closed, it is not.
    void seesAFileAnotherHandleHasOpen() {
        const QTemporaryDir root;
        const auto path = root.filePath(QStringLiteral("video.mp4"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
        file.close();
        QVERIFY(!platform::isFileInUse(path));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(platform::isFileInUse(path));
        file.close();
        QVERIFY(!platform::isFileInUse(path));
        QVERIFY(!platform::isFileInUse(root.filePath(QStringLiteral("missing.mp4"))));
    }

    // A program that lets nobody move it (Windows), or a bin that does not take it.
    void leavesOneTheBinDoesNotTake() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        QVERIFY(QDir(fixture.bin).removeRecursively());
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept::InUse), 1);
        QVERIFY(QFile::exists(path));
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, path);
    }

    // Watched, and being downloaded again: in the queue, whatever its state there.
    void leavesOneInTheQueue_data() {
        QTest::addColumn<int>("state");
        QTest::newRow("waiting its turn") << int(downloads::TaskState::Queued);
        QTest::newRow("paused") << int(downloads::TaskState::Paused);
        QTest::newRow("failed") << int(downloads::TaskState::Failed);
    }
    void leavesOneInTheQueue() {
        QFETCH(int, state);
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        auto task = fixture.queue->create(kA, 1, QStringLiteral("Anime"), api::Audio::Sub,
                                          downloads::TaskOrigin::Manual, path);
        QVERIFY(task);
        task->state = downloads::TaskState(state);
        QVERIFY(fixture.queue->save(*task));
        fixture.manager->start(false);
        QTRY_VERIFY(fixture.manager->activeTaskFor(kA, 1));
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept::Queued), 1);
        QVERIFY(QFile::exists(path));
    }

    // Two episodes in one file: seen both or only one, it stays.
    void leavesOneOfTwoEpisodes_data() {
        QTest::addColumn<int>("watched");
        QTest::addColumn<int>("reason");
        QTest::newRow("both seen") << 2 << int(Kept::Shared);
        QTest::newRow("one seen") << 1 << int(Kept::Unwatched);
    }
    void leavesOneOfTwoEpisodes() {
        QFETCH(int, watched);
        QFETCH(int, reason);
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, watched));
        const auto path = fixture.keep(kA, 1);
        QVERIFY(fixture.repo->setEpisodeFile(kA, 2, path, 1000));
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept(reason)), 1);
        QVERIFY(QFile::exists(path));
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, path);
        QCOMPARE((*fixture.repo->episode(kA, 2))->filePath, path);
    }

    // The same video is the film's and the series' special.
    void leavesOneOfTwoAnime() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        QVERIFY(fixture.add(QStringLiteral("b"), QStringLiteral("Bnime"), 1, 0));
        const auto path = fixture.keep(kA, 1);
        QVERIFY(fixture.repo->setEpisodeFile(QStringLiteral("b"), 1, path, 1000));
        StorageCleaner cleaner(*fixture.service);
        QCOMPARE(clean(cleaner, {path}, rulesOf(fixture)).count, 0);
        QVERIFY(QFile::exists(path));
    }

    void leavesOneOutsideTheDownloads_data() {
        QTest::addColumn<QString>("folder");
        QTest::newRow("another folder") << QStringLiteral("Videos");
        QTest::newRow("a folder that begins like it") << QStringLiteral("Anime 2");
        QTest::newRow("out of it through ..") << QStringLiteral("Anime/../Videos");
#ifndef Q_OS_WIN
        QTest::newRow("its name in other letters") << QStringLiteral("anime");
#endif
    }
    void leavesOneOutsideTheDownloads() {
        QFETCH(QString, folder);
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1, fixture.root.filePath(folder));
        QVERIFY(!path.isEmpty());
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept::Outside), 1);
        QVERIFY(QFile::exists(path));
    }

    // Under the downloads by name, elsewhere through a link.
    void leavesOneBehindALink() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto real = fixture.root.filePath(QStringLiteral("Videos"));
        QVERIFY(QDir().mkpath(real));
        const auto link = QDir(fixture.downloads).filePath(QStringLiteral("linked"));
        QVERIFY(testing::linkFolder(real, link));
        const auto path = fixture.keep(kA, 1, link);
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept::Outside), 1);
        QVERIFY(QFile::exists(path));
    }

    // Its other episode, by a linked folder within the downloads, is not watched.
    void leavesOneAnotherEpisodeReachesByALink() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 1));
        const auto path = fixture.keep(kA, 1);
        const auto link = QDir(fixture.downloads).filePath(QStringLiteral("linked"));
        QVERIFY(testing::linkFolder(QFileInfo(path).absolutePath(), link));
        const auto other = QDir(link).filePath(QFileInfo(path).fileName());
        QVERIFY(fixture.repo->setEpisodeFile(kA, 2, other, 1000));
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept::Shared), 1);
        const auto page = fixture.service->trashWatched(kA);
        QVERIFY(page);
        QCOMPARE(page->count, 0);
        QVERIFY(!fixture.service->trashFiles(kA, {1})); // it says so
        QVERIFY(QFile::exists(path));
    }

    // Why the bin did not take it, and one that does not say where it went: it did not go.
    void saysWhyTheBinDidNotTakeIt_data() {
        using platform::TrashProblem;
        QTest::addColumn<Answer>("answer");
        QTest::addColumn<int>("reason");
        QTest::newRow("too big") << Answer(std::unexpected(TrashProblem::TooBig))
                                 << int(Kept::TooBig);
        QTest::newRow("no bin") << Answer(std::unexpected(TrashProblem::NoBin)) << int(Kept::NoBin);
        QTest::newRow("refused") << Answer(std::unexpected(TrashProblem::Refused))
                                 << int(Kept::InUse);
        QTest::newRow("nowhere") << Answer(QString()) << int(Kept::InUse);
    }
    void saysWhyTheBinDidNotTakeIt() {
        QFETCH(const Answer, answer);
        QFETCH(int, reason);
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        fixture.bin_answer = answer;
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept(reason)), 1);
        const auto page = fixture.service->trashWatched(kA);
        QVERIFY(page);
        QCOMPARE(page->count, 0);
        QVERIFY(page->kept == (std::map<Kept, int>{{Kept(reason), 1}}));
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, path);
    }

    // A whole disk as downloads folder: "E:\".
    void cleansWithTheRootOfADisk() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        auto rules = rulesOf(fixture);
        rules.downloadDirectory = QDir::rootPath();
        StorageCleaner cleaner(*fixture.service);
        QCOMPARE(clean(cleaner, {path}, rules).count, 1);
    }

    // The downloads folder stays when its last file goes, and so does a link the person made.
    void leavesTheFoldersOfThePerson() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        fixture.keep(kA, 1, fixture.downloads);
        auto trashed = fixture.service->trashWatched(kA);
        QVERIFY(trashed);
        QCOMPARE(trashed->count, 1);
        QVERIFY(QDir(fixture.downloads).exists());
        const auto real = fixture.root.filePath(QStringLiteral("Videos"));
        QVERIFY(QDir().mkpath(real));
        const auto link = QDir(fixture.downloads).filePath(QStringLiteral("linked"));
        QVERIFY(testing::linkFolder(real, link));
        fixture.keep(kA, 2, link);
        trashed = fixture.service->trashWatched(kA);
        QVERIFY(trashed);
        QCOMPARE(trashed->count, 1);
        QVERIFY(QDir(link).exists());
    }

    // Gone from the disk (one unplugged, or moved by hand): what the library knows of it stays.
    void leavesAMissingOneAsItIs() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        QVERIFY(QFile::remove(path));
        StorageCleaner cleaner(*fixture.service);
        const auto result = clean(cleaner, {path}, rulesOf(fixture));
        QCOMPARE(result.count, 0);
        QCOMPARE(keptFor(result, Kept::Missing), 1);
        QCOMPARE((*fixture.repo->episode(kA, 1))->filePath, path);
        QVERIFY(QDir(QFileInfo(path).absolutePath()).exists());
    }

    // Without a downloads folder, or without the queue to ask, nothing is safe to move.
    void movesNothingWithoutItsRules() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        StorageCleaner cleaner(*fixture.service);
        QCOMPARE(clean(cleaner, {path}, {}).count, 0);
        auto rules = rulesOf(fixture);
        rules.downloadDirectory.clear();
        QCOMPARE(clean(cleaner, {path}, rules).count, 0);
        QCOMPARE(
            clean(cleaner, {fixture.root.filePath(QStringLiteral("unknown.mp4"))}, rulesOf(fixture))
                .count,
            0);
        QVERIFY(QFile::exists(path));
    }

    // The menu of an anime's page follows the same rules for what is in use or in the queue.
    void anAnimesOwnCleanupLeavesThemToo() {
        LibraryFixture fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 3, 3));
        const auto playing = fixture.keep(kA, 1);
        const auto queued = fixture.keep(kA, 2);
        const auto idle = fixture.keep(kA, 3);
        fixture.open_files.insert(playing);
        const auto trashed = fixture.service->trashWatched(kA, {2});
        QVERIFY(trashed);
        QCOMPARE(trashed->count, 1);
        QCOMPARE(trashed->failed, 1);
        QVERIFY(QFile::exists(playing) && QFile::exists(queued) && !QFile::exists(idle));
        const auto one = fixture.service->trashFiles(kA, {1});
        QVERIFY(one);
        QCOMPARE(one->failed, 1);
        QVERIFY(QFile::exists(playing));
    }
};

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    if (const auto arguments = QCoreApplication::arguments();
        arguments.value(1) == QStringLiteral("--clean")) {
        return cleanAndHang(arguments);
    }
    StorageCleanerTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "storage_cleaner_test.moc"
