#include "download_test_support.h"
#include "downloads/keep_ahead.h"
#include "folder_link.h"

#include <QDirIterator>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <atomic>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;
using library::WatchState;

// "Descargar los próximos episodios" of Frieren, twelve episodes, with a queue that is paused
// (what is queued stays there) unless a test lets it run. The bin is a folder of the test.
//
// Its library takes a file that is not there for a deleted one: it is how it was up to 0.7.1, whose
// libraries come without the links of a disk that was away. disk_away_test has the application's.
class KeepAheadTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;
    std::unique_ptr<library::LibraryService> library_;
    std::unique_ptr<KeepAhead> keep_;
    QStringList open_;          // the files another program has open
    QHash<QString, int> asked_; // how many times it was asked of each file
    qint64 room_ = 0;
    QHash<QString, qint64> rooms_;   // of the folders on another disk
    std::optional<QDateTime> clock_; // the time it is, if it does not go on by itself
    std::chrono::milliseconds look_again_{0};
    std::chrono::milliseconds turn_{8};
    QList<qint64> beside_; // what each trip to the bin said the same action had moved

private slots:
    void init() {
        f_.init();
        open_.clear();
        asked_.clear();
        room_ = 1LL << 40;
        rooms_.clear();
        clock_.reset();
        look_again_ = 0ms;
        turn_ = 8ms;
        beside_.clear();
        QDir().mkpath(f_.root->filePath(u"bin"_s));
        library_ = std::make_unique<library::LibraryService>(
            *f_.library, *f_.api, nullptr,
            [this](const QString& path,
                   qint64 beside) -> std::expected<QString, platform::TrashProblem> {
                beside_.append(beside);
                const auto bin = f_.root->filePath(u"bin/"_s + QFileInfo(path).fileName());
                if (!QFile::rename(path, bin)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return bin;
            },
            [](const QString& bin, const QString& path) { return QFile::rename(bin, path); });
        QVERIFY(f_.library->setInLibrary(kFrieren, true));
        list(12);
        f_.manager->setQueueRunning(false);
        makeKeepAhead();
    }

    void cleanup() {
        keep_.reset();
        library_.reset();
        f_.cleanup();
    }

    void queuesTheNextOnesFromWhereThePersonIs() {
        QCOMPARE(keep_->rule(kFrieren), KeepAheadRule{});
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2, 3}));
        for (const auto& task : f_.manager->tasks()) {
            QCOMPARE(task.origin, TaskOrigin::Automatic);
        }
        QVERIFY(!f_.manager->queueRunning()); // paused stays paused

        // Finishing one brings exactly one more, and none twice.
        watch(1);
        QCOMPARE(queued(), (QList<double>{1, 2, 3, 4}));
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2, 3, 4}));

        // On to the middle of the series: the ones before are not wanted.
        QVERIFY(library_->markWatching(kFrieren, 8, 60'000));
        watch(7);
        QCOMPARE(queued(), (QList<double>{1, 2, 3, 4, 8, 9, 10}));
    }

    // The switch that holds what the person adds says nothing of what the rule brings, nor does it
    // stop the queue; one the person left for later stays there, in the place of none.
    void theSwitchForWhatIsAddedDoesNotHoldTheRule() {
        f_.enqueueStartsQueue = false;
        f_.manager->setQueueRunning(true);
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2, 3, 4}));
        QVERIFY(f_.manager->queueRunning());
        QCOMPARE(f_.manager->heldCount(), 1);
        QVERIFY(f_.taskFor(kFrieren, 2)->held);
    }

    void countsWhatIsAlreadyOnDisk() {
        store(1);
        store(3);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        settle();
        QCOMPARE(queued(), (QList<double>{2}));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 5}));
        settle();
        QCOMPARE(queued(), (QList<double>{2, 4, 5}));
        // Fewer queues nothing, and takes nothing away.
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        QCOMPARE(queued(), (QList<double>{2, 4, 5}));
    }

    void isOffUntilAskedForAndRefusesAnAnimeOutOfTheLibrary() {
        watch(1);
        QVERIFY(queued().isEmpty());
        QVERIFY(!keep_->setRule(kBebop, {.episodes = 2}));
        QCOMPARE(keep_->rule(kBebop), KeepAheadRule{});
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 99}));
        QCOMPARE(keep_->rule(kFrieren).episodes, KeepAhead::kMostEpisodes);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 0, .binWatched = true}));
        QCOMPARE(keep_->rule(kFrieren), KeepAheadRule{}); // nothing to bin on its own
    }

    void remembersTheRuleAndWhatWasRefusedAcrossRestarts() {
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        settle();
        QVERIFY(f_.manager->task(taskId(2)));
        f_.manager->removeAll({taskId(2)});
        makeKeepAhead();
        settle();
        QCOMPARE(keep_->rule(kFrieren), (KeepAheadRule{.episodes = 2, .binWatched = true}));
        // The start makes up for what is missing, but for what was refused.
        QCOMPARE(queued(), (QList<double>{1, 3}));
        makeKeepAhead();
        settle();
        QCOMPARE(queued(), (QList<double>{1, 3}));
        watch(1);
        QCOMPARE(queued(), (QList<double>{1, 3, 4}));
    }

    // Red zone: closed before the window moved, it moves at the next start.
    void anEpisodeFinishedRightBeforeClosingStillBringsTheNext() {
        store(1);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        QVERIFY(queued().isEmpty());
        QVERIFY(library_->markWatched(kFrieren, 1));
        restart(); // no turn of the event loop in between
        QCOMPARE(queued(), (QList<double>{2}));
        restart();
        QCOMPARE(queued(), (QList<double>{2}));
    }

    // Red zone: nor does closing right then forget what the person deleted.
    void anEpisodeDeletedRightBeforeClosingStaysDeleted() {
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(library_->trashFiles(kFrieren, {2}));
        restart();
        QVERIFY(!queued().contains(2));
        watch(1);
        QCOMPARE(queued(), (QList<double>{3, 4}));
    }

    // Deleted with AnimeHub closed, the next one takes its place, whoever sees it first at the
    // start: the rule or the library.
    void whatWasDeletedWhileClosedLeavesItsPlaceToTheNext_data() {
        QTest::addColumn<bool>("ruleFirst");
        QTest::newRow("the rule sees it first") << true;
        QTest::newRow("the library sees it first") << false;
    }
    void whatWasDeletedWhileClosedLeavesItsPlaceToTheNext() {
        QFETCH(const bool, ruleFirst);
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        keep_.reset();
        QVERIFY(QFile::remove(pathOf(1)));
        f_.restart();
        f_.manager->setQueueRunning(false);
        if (!ruleFirst) {
            connect(&f_.manager->disks(), &KnownDisks::changed, library_.get(),
                    &library::LibraryService::verifyFiles);
        }
        makeKeepAhead();
        settle();
        library_->verifyFiles();
        settle();
        QCOMPARE(refused(), (QStringList{u"keep_ahead.skip/%1/1"_s.arg(kFrieren)}));
        QCOMPARE(queued(), (QList<double>{3}));
    }

    // After a copy was restored, a rule raised before the disks have answered for the first time:
    // what turns out to be lost is asked for all the same.
    void aRuleRaisedBeforeTheFirstDiskAnswerStillFillsLostOnes() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        keep_.reset();
        QVERIFY(QFile::remove(pathOf(1)));
        disk.hang();
        const auto answer = qScopeGuard([&disk] { disk.answer(); });
        f_.restart();
        f_.manager->setQueueRunning(false);
        makeKeepAhead(true, true);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        for (int turn = 0; turn < 8; ++turn) {
            QCoreApplication::processEvents();
        }
        QVERIFY(!f_.manager->disks().ready());
        disk.answer();
        settle();
        QCOMPARE(queued(), (QList<double>{1}));
    }

    // Red zone: what the person took away does not come back by itself.
    void neverBringsBackWhatThePersonCancelledOrDeleted_data() {
        QTest::addColumn<QString>("how");
        for (const auto* how : {"cancelled", "cancelled with its series", "removed from the list",
                                "failed and removed", "deleted", "deleted outside AnimeHub"}) {
            QTest::newRow(how) << QString::fromLatin1(how);
        }
    }
    void neverBringsBackWhatThePersonCancelledOrDeleted() {
        QFETCH(QString, how);
        const bool on_disk = how.startsWith(u"deleted");
        if (on_disk) {
            store(2);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QCOMPARE(queued(), on_disk ? (QList<double>{1}) : (QList<double>{1, 2}));
        if (how == u"cancelled") {
            f_.manager->cancel(taskId(2));
        } else if (how == u"cancelled with its series") {
            f_.manager->cancelSeries(kFrieren);
        } else if (how == u"removed from the list") {
            QCOMPARE(f_.manager->removeAll({taskId(2)}).size(), 1);
        } else if (how == u"failed and removed") {
            auto task = *f_.manager->task(taskId(2));
            task.state = TaskState::Failed;
            task.issue = TaskIssue::NoSource;
            QVERIFY(f_.repository->save(task));
            keep_.reset();
            f_.restart();
            f_.manager->setQueueRunning(false);
            makeKeepAhead();
            f_.manager->removeAll({taskId(2)});
        } else if (how == u"deleted") {
            QVERIFY(library_->trashFiles(kFrieren, {2}));
        } else {
            QVERIFY(QFile::remove(pathOf(2)));
            library_->verifyFiles();
        }
        settle();
        const auto before = queued();
        QVERIFY(!before.contains(2));
        QVERIFY(!on_disk || !before.contains(3)); // no other comes for the room it made
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), before);
        watch(1);
        QVERIFY(!queued().contains(2));
        QVERIFY(queued().contains(3));
        QVERIFY(queued().contains(4));
        // Asked for by hand, it counts again.
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        settle();
        QVERIFY(queued().contains(2));
        f_.manager->removeAll({taskId(3)});
        settle();
        QVERIFY(!queued().contains(3));
    }

    void anUndoneRemovalCountsAgain() {
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        const auto removed = f_.manager->removeAll({taskId(1), taskId(2)});
        QCOMPARE(removed.size(), 2);
        QCOMPARE(f_.manager->putBack(removed), 2);
        settle();
        QCOMPARE(refused(), QStringList{});
        QCOMPARE(queued(), (QList<double>{1, 2}));
    }

    void leavesPausedAndFailedDownloadsAsTheyAre() {
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        f_.manager->pause(taskId(1));
        QCOMPARE(f_.manager->task(taskId(1))->state, TaskState::Paused);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2, 3}));
        QCOMPARE(f_.manager->task(taskId(1))->state, TaskState::Paused);
    }

    void aFullDiskQueuesNothingUntilThereIsRoom() {
        store(1, 1000);
        room_ = 256LL * 1024 * 1024 + 500;
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        settle();
        QVERIFY(queued().isEmpty());
        room_ = 1LL << 40;
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{2, 3}));
    }

    void roomMadeWhileClosedIsUsedAtTheNextStart() {
        store(1, 1000);
        room_ = 0;
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        restart();
        QVERIFY(queued().isEmpty());
        room_ = 1LL << 40;
        restart();
        QCOMPARE(queued(), (QList<double>{2, 3}));
    }

    // The part that fits comes, the rest when there is room, and none twice.
    void whatDoesNotFitWaitsForItsRoom() {
        constexpr qint64 margin = 256LL * 1024 * 1024;
        store(1, 1000);
        room_ = margin + 2500; // for one and its decrypted copy
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 4}));
        settle();
        QCOMPARE(queued(), (QList<double>{2}));
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{2})); // the one in the queue still needs its room
        room_ = margin + 3500;
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{2, 3}));
        room_ = 1LL << 40;
        restart();
        QCOMPARE(queued(), (QList<double>{2, 3, 4}));
    }

    // What was left for later is nobody's queue: it takes neither the room of the ones that come
    // nor their place, and it stays there.
    void whatIsForLaterIsNotInTheWay() {
        constexpr qint64 margin = 256LL * 1024 * 1024;
        store(1, 1000);
        QVERIFY(f_.manager->enqueueMany(kFrieren, {2, 5}, titleOf(kFrieren), TaskOrigin::Manual, {},
                                        std::nullopt, downloads::EnqueuePolicy::EnqueueOnly));
        for (const double number : {2, 5}) {
            f_.manager->noteSize(taskId(number), 1LL << 39);
        }
        room_ = margin + 2500; // for one and its decrypted copy
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QCOMPARE(queued(), (QList<double>{2, 3, 5}));
        QVERIFY(!f_.taskFor(kFrieren, 3)->held);
        QCOMPARE(f_.manager->heldCount(), 2);
        room_ = 1LL << 40;
        restart();
        QCOMPARE(queued(), (QList<double>{2, 3, 5})); // the stored one and the next
    }

    // The room is that of the disk of the work: what waits for another one takes none of it.
    void theRoomIsThatOfTheDiskOfTheWork() {
        const auto series = QFileInfo(pathOf(1)).absolutePath();
        keep_.reset();
        f_.volumeOf = [series](const QString& path) -> platform::Volume {
            return {.id = util::isInside(path, series) ? u"its"_s : u"rest"_s};
        };
        QVERIFY(f_.library->setInLibrary(kBebop, true));
        const auto other = f_.downloadsDir + u"/Bebop/01.mp4"_s;
        FakeTransferEngine::writeBytes(other, "video");
        QVERIFY(f_.library->setEpisodeFile(kBebop, 1, other, 5));
        QVERIFY(f_.enqueueMany(kBebop, {2}));
        auto task = *f_.taskFor(kBebop, 2);
        task.state = TaskState::Failed;
        task.issue = TaskIssue::NoSpace;
        task.issueDetail = u"5000000000"_s;
        QVERIFY(f_.repository->save(task));
        store(1, 1000);
        restart();
        // Full, though there is room on the other one.
        rooms_.insert(series, 0);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QCOMPARE(queued(), QList<double>{});
        // And with room, though the other one is full.
        rooms_.insert(series, 1'000'000'000);
        room_ = 0;
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{2}));
    }

    // A half with holes in it says it has more than what it takes: the rest is still to come.
    void whatIsHalfDownloadedCountsForWhatItTakes() {
        constexpr qint64 margin = 256LL * 1024 * 1024;
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        auto task = *f_.taskFor(kFrieren, 1);
        task.state = TaskState::Paused;
        task.bytesTotal = 50'000'000;
        task.bytesDone = 50'000'000;
        QVERIFY(f_.repository->save(task));
        room_ = margin + 40'000'000;
        restart();
        store(5, 1000);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QCOMPARE(queued(), (QList<double>{1}));
        FakeTransferEngine::writeBytes(task.targetPath + u".part"_s, QByteArray(50'000'000, 'v'));
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2}));
    }

    // Sixty videos that come back with their disk are a few writes, and not two for each.
    void aDiskThatComesBackIsWrittenAtOnce() {
        turn_ = 1h; // whatever the computer takes
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        const auto works = worksNamed(20);
        putOnDisk(works);
        lose(disk, works);
        const auto before = f_.database->transactionCount();
        QSignalSpy told(library_.get(), &library::LibraryService::animeChanged);
        disk.plug();
        QTRY_COMPARE_WITH_TIMEOUT(refused(), QStringList{}, kDownloadTestTimeout);
        settle();
        QCOMPARE(f_.library->episodeFiles()->size(), 60);
        QStringList changed; // each work once, to whoever shows it
        for (const auto& signal : told) {
            changed.append(signal.first().toString());
        }
        QCOMPARE(QSet<QString>(changed.cbegin(), changed.cend()),
                 QSet<QString>(works.cbegin(), works.cend()));
        QCOMPARE(changed.size(), works.size());
        const auto writes = f_.database->transactionCount() - before;
        QVERIFY2(writes < 10, qPrintable(QString::number(writes)));
        QVERIFY(f_.manager->tasks().isEmpty());
    }

    // Red zone: telling that a work is back may change another one that came back in the same turn.
    // It keeps its rule, and what came back is not something the person brought.
    void aWorkThatChangesAsItComesBackIsReadAgain() {
        turn_ = 1h; // whatever the computer takes
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        const auto works = worksNamed(2);
        putOnDisk(works);
        for (const auto& slug : works) {
            QVERIFY(library_->markWatched(slug, 1));
        }
        lose(disk, works);
        QString other;
        bool together = false; // both were back before the first was told
        connect(library_.get(), &library::LibraryService::animeChanged, keep_.get(),
                [&](const QString& slug) {
                    if (other.isEmpty()) {
                        other = works.at(slug == works.first() ? 1 : 0);
                        together = !f_.library->episodeLocations(other, 1)->isEmpty();
                        library_->announce(other);
                    }
                });
        disk.plug();
        QTRY_VERIFY_WITH_TIMEOUT(!other.isEmpty(), kDownloadTestTimeout);
        QVERIFY(together);
        QTRY_COMPARE_WITH_TIMEOUT(refused(), QStringList{}, kDownloadTestTimeout);
        settle();
        QCOMPARE(refused(), QStringList{});
        QCOMPARE(f_.library->episodeFiles()->size(), 6);
        for (const auto& slug : works) {
            QCOMPARE(keep_->rule(slug).episodes, 1);
        }
    }

    // What a video that is back takes says what the next one needs.
    void whatComesBackSaysTheRoomOfTheNext() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1, 1000);
        room_ = 0;
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        disk.unplug(u"another disk"_s);
        QVERIFY(f_.library->clearEpisodeFile(kFrieren, 1));
        library_->announce(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(refused().size(), 1, kDownloadTestTimeout);
        room_ = 256LL * 1024 * 1024 + 1500; // less than it and its decrypted copy
        disk.plug();
        QTRY_COMPARE_WITH_TIMEOUT(refused(), QStringList{}, kDownloadTestTimeout);
        settle();
        QCOMPARE(queued(), QList<double>{});
        room_ = 1LL << 40;
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), QList<double>{2});
    }

    // There are more works than one turn of the event loop has time for: what was learnt of one is
    // not asked of the disk again while it waits.
    void aWorkThatWaitsForItsTurnIsLearntOnce() {
        look_again_ = 1h;
        turn_ = 100ms;
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        const auto works = worksNamed(12);
        putOnDisk(works);
        lose(disk, works);
        clock_ = QDateTime::currentDateTime().addDays(1); // whole, but for those somebody writes
        for (const auto& slug : works) {
            for (const int number : {2, 3}) {
                open_.append(videoOf(slug, number));
            }
        }
        connect(library_.get(), &library::LibraryService::animeChanged, keep_.get(),
                [] { QThread::msleep(30); });
        QSignalSpy looked(&f_.manager->disks(), &KnownDisks::changed);
        asked_.clear();
        disk.plug();
        QTRY_COMPARE_WITH_TIMEOUT(refused().size(), 24, kDownloadTestTimeout);
        settle();
        QCOMPARE(f_.library->episodeFiles()->size(), 12);
        for (const auto& path : std::as_const(open_)) {
            // For the disk that is back, and for the work that has changed with it.
            QVERIFY2(asked_.value(path) <= looked.size() + 1,
                     qPrintable(QString::number(asked_.value(path))));
        }
    }

    void aDownloadThatDidNotFitHoldsBackTheRestUntilItWould() {
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        auto task = *f_.manager->task(taskId(1));
        task.state = TaskState::Failed;
        task.issue = TaskIssue::NoSpace;
        task.issueDetail = u"5000000000"_s;
        QVERIFY(f_.repository->save(task));
        room_ = 4'000'000'000;
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        restart();
        QCOMPARE(queued(), (QList<double>{1}));
        room_ = 6'000'000'000;
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2}));
    }

    void aWorkSavedForLaterWaitsUntilItIsFollowed() {
        QVERIFY(f_.library->setWatchLater(kFrieren, true));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(queued().isEmpty());
        restart();
        QVERIFY(queued().isEmpty());
        QVERIFY(library_->follow(kFrieren));
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2}));
    }

    // Red zone: AnimeHub starts without the disk of its downloads. That deletes nothing and
    // refuses nothing; back, the files are the library's and the watched ones may go.
    void aDiskThatIsNotThereChangesNothing_data() {
        QTest::addColumn<QString>("link"); // what leads to another disk
        QTest::addColumn<bool>("restarted");
        QTest::newRow("the download folder") << QString() << true;
        QTest::newRow("a download folder on another disk") << u"downloads"_s << true;
        QTest::newRow("a series on another disk") << u"series"_s << true;
        QTest::newRow("while AnimeHub runs") << QString() << false;
    }
    void aDiskThatIsNotThereChangesNothing() {
        QFETCH(QString, link);
        QFETCH(bool, restarted);
        auto disk = f_.downloadsDir;
        if (!link.isEmpty()) {
            disk = f_.root->filePath(u"Other disk"_s);
            const auto from =
                link == u"series" ? QFileInfo(pathOf(1)).absolutePath() : f_.downloadsDir;
            QVERIFY(QDir().mkpath(disk));
            QVERIFY(QDir().mkpath(QFileInfo(from).absolutePath()));
            QDir().rmdir(from);
            QVERIFY(linkFolder(disk, from));
        }
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        settle();
        watch(1);
        FakeDisk::move(disk, disk + u" away"_s);
        if (restarted) {
            restart();
        }
        library_->verifyFiles();
        settle();
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        QCOMPARE(refused().size(), 3); // where they were
        QVERIFY(queued().isEmpty());
        if (restarted) {
            restart();
        }
        QVERIFY(queued().isEmpty());

        FakeDisk::move(disk + u" away"_s, disk);
        if (restarted) {
            restart();
        } else {
            library_->announce(kFrieren);
            settle();
        }
        QCOMPARE(refused(), QStringList{});
        QCOMPARE(f_.library->episodeLocations(kFrieren, 3)->size(), 1);
        QVERIFY(queued().isEmpty());
        watch(2);
        QVERIFY(!QFile::exists(pathOf(1)));
        QVERIFY(QFile::exists(pathOf(2)) && QFile::exists(pathOf(3)));
    }

    void whatWasDeletedWhileItsDiskWasAwayIsNotWanted() {
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        const auto away = f_.downloadsDir + u" away"_s;
        FakeDisk::move(f_.downloadsDir, away);
        library_->verifyFiles();
        settle();
        FakeDisk::move(away, f_.downloadsDir);
        QVERIFY(QFile::remove(pathOf(1)));
        restart();
        QCOMPARE(refused(), (QStringList{u"keep_ahead.skip/%1/1"_s.arg(kFrieren)}));
        QVERIFY(queued().isEmpty()); // 2 is the next one
    }

    // Red zone: with its disk away and an episode to queue, nothing makes the folder again: its
    // files would look deleted, and stay out of the library once the disk is back.
    void nothingIsQueuedInThePlaceOfADisk_data() {
        QTest::addColumn<QString>("series"); // its folder, when only that is on it
        QTest::newRow("the download folder") << QString();
        QTest::newRow("a series on another disk") << titleOf(kFrieren);
        QTest::newRow("a series on another disk, in a folder of the person's")
            << u"Frieren, la buena"_s;
    }
    void nothingIsQueuedInThePlaceOfADisk() {
        QFETCH(const QString, series);
        auto disk = f_.downloadsDir;
        auto folder = QFileInfo(pathOf(1)).absolutePath();
        if (!series.isEmpty()) {
            disk = f_.root->filePath(u"Other disk"_s);
            folder = f_.downloadsDir + u'/' + series;
            QVERIFY(QDir().mkpath(disk));
            QVERIFY(QDir().mkpath(f_.downloadsDir));
            QVERIFY(linkFolder(disk, folder));
        }
        for (const double number : {1, 2}) {
            store(number, 100, folder + u'/' + QFileInfo(pathOf(number)).fileName());
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(library_->markWatched(kFrieren, 1)); // 3 is missing now
        FakeDisk::move(disk, disk + u" away"_s);
        restart();
        QVERIFY(queued().isEmpty());
        QCOMPARE(QFileInfo::exists(f_.downloadsDir), !series.isEmpty());
        library_->verifyFiles();
        settle();
        QVERIFY(queued().isEmpty());

        FakeDisk::move(disk + u" away"_s, disk);
        restart();
        QCOMPARE(f_.library->episodeLocations(kFrieren, 2)->size(), 1);
        QCOMPARE(refused(), QStringList{});
        QCOMPARE(queued(), (QList<double>{3}));
    }

    // Nor for a work without files, if another one has them there.
    void nothingIsQueuedInThePlaceOfAnotherWorksDisk() {
        QVERIFY(f_.library->syncEpisodes(kBebop, {{.id = u"1"_s, .number = 1}}, false));
        const auto other = f_.episodePath(kBebop, 1) + u".mp4"_s;
        FakeTransferEngine::writeBytes(other, "video");
        QVERIFY(f_.library->setEpisodeFile(kBebop, 1, other, 5));
        f_.manager->disks().learn({other}); // as its download does
        FakeDisk::move(f_.downloadsDir, f_.downloadsDir + u" away"_s);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        QVERIFY(queued().isEmpty());
        QVERIFY(!QFileInfo::exists(f_.downloadsDir));
        FakeDisk::move(f_.downloadsDir + u" away"_s, f_.downloadsDir);
        library_->announce(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{1}));
    }

    // Red zone: a download by hand makes the folder again with the disk still away.
    void aFolderMadeAgainIsNotItsDisk() {
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        const auto away = f_.downloadsDir + u" away"_s;
        FakeDisk::move(f_.downloadsDir, away);
        library_->verifyFiles();
        settle();
        const auto noted = refused();
        QCOMPARE(noted.size(), 2);
        QVERIFY(f_.enqueueMany(kFrieren, {5}));
        QVERIFY(QDir().mkpath(QFileInfo(pathOf(5)).absolutePath()));
        library_->announce(kFrieren);
        settle();
        QCOMPARE(refused(), noted);

        QVERIFY(QDir(f_.downloadsDir).removeRecursively());
        FakeDisk::move(away, f_.downloadsDir);
        library_->announce(kFrieren);
        settle();
        QCOMPARE(refused(), QStringList{});
        QCOMPARE(f_.library->episodeLocations(kFrieren, 1)->size(), 1);
        QCOMPARE(f_.library->episodeLocations(kFrieren, 2)->size(), 1);
    }

    void theOnlyFileDeletedWhileItsDiskWasAwayIsNotWanted() {
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        auto task = *f_.manager->task(taskId(1)); // the download it came from is still listed
        task.state = TaskState::Completed;
        task.targetPath = pathOf(1);
        QVERIFY(f_.repository->save(task));
        store(1);
        restart();
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        const auto away = f_.downloadsDir + u" away"_s;
        FakeDisk::move(f_.downloadsDir, away);
        library_->verifyFiles();
        settle();
        FakeDisk::move(away, f_.downloadsDir);
        QVERIFY(QFile::remove(pathOf(1)));
        restart();
        QCOMPARE(refused(), (QStringList{u"keep_ahead.skip/%1/1"_s.arg(kFrieren)}));
        QCOMPARE(queued(), (QList<double>{2}));
    }

    // The disk is back without the folder of the series: with the rest of it there, that is deleted
    // too.
    void aSeriesDeletedWithItsDiskAwayIsNotWanted_data() {
        FakeDisk::rows();
    }
    void aSeriesDeletedWithItsDiskAwayIsNotWanted() {
        QFETCH(const QString, instead);
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        disk.unplug(instead);
        library_->verifyFiles();
        settle();
        QCOMPARE(refused().size(), 2);
        disk.plug();
        QVERIFY(QDir(QFileInfo(pathOf(1)).absolutePath()).removeRecursively());
        QTRY_COMPARE_WITH_TIMEOUT(refused(),
                                  (QStringList{u"keep_ahead.skip/%1/1"_s.arg(kFrieren),
                                               u"keep_ahead.skip/%1/2"_s.arg(kFrieren)}),
                                  kDownloadTestTimeout);
        restart();
        QCOMPARE(queued(), QList<double>{3});
    }

    // A mark undone while the disk was away sends nothing to the bin when it is back.
    void aMarkUndoneWithItsDiskAwaySendsNothingToTheBin() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        watch(1);
        watch(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        settle();
        const auto first = pathOf(1);
        QVERIFY(QFile::exists(first)); // it was watched before the rule
        disk.unplug(u"nothing"_s);
        const auto marked =
            library_->change(kFrieren, [this] { return library_->markWatched(kFrieren, 3); });
        QVERIFY(marked);
        settle();
        QVERIFY(library_->undo(*marked));
        settle();
        disk.plug();
        library_->announce(kFrieren);
        settle();
        QVERIFY(QFile::exists(first));
        QVERIFY(keep_->takeUntold().isEmpty());
    }

    // The same path is not the same disk: another one, or the empty folder where it is mounted,
    // changes nothing and gets nothing, and once the disk is back all goes on by itself.
    void anotherDiskInItsPlaceIsNotItsDisk_data() {
        FakeDisk::rows();
    }
    void anotherDiskInItsPlaceIsNotItsDisk() {
        QFETCH(const QString, instead);
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3, .binWatched = true}));
        watch(1);
        QCOMPARE(queued(), (QList<double>{4}));

        disk.unplug(instead);
        const auto before = everythingIn(disk.place());
        library_->verifyFiles();
        settle();
        const auto away = refused();
        QCOMPARE(away.size(), 3);
        QVERIFY(away.contains(u"keep_ahead.away/%1/3/%2"_s.arg(kFrieren, pathOf(3))));
        QVERIFY(!away.contains(u"keep_ahead.skip/%1/2"_s.arg(kFrieren)));
        restart();
        watch(2);
        library_->announce(kFrieren);
        settle();
        QCOMPARE(refused(), away);
        QCOMPARE(queued(), (QList<double>{4}));
        QCOMPARE(everythingIn(disk.place()), before); // nothing was made there
        QVERIFY(f_.library->episodeLocations(kFrieren, 1)->isEmpty());

        disk.plug();
        QTRY_COMPARE_WITH_TIMEOUT(refused(), QStringList{}, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(queued(), (QList<double>{4, 5}), kDownloadTestTimeout);
        for (const double number : {2, 3}) {
            QCOMPARE(f_.library->episodeLocations(kFrieren, number)->size(), 1);
        }
        QVERIFY(QFile::exists(pathOf(3)));
    }

    // A file deleted from the disk it was on is the person's doing, and the only one that is: with
    // the disk back, it is still told from those that came back with it.
    void onlyWhatIsMissingFromItsOwnDiskWasDeleted_data() {
        FakeDisk::rows();
    }
    void onlyWhatIsMissingFromItsOwnDiskWasDeleted() {
        QFETCH(const QString, instead);
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        QVERIFY(QFile::remove(pathOf(1)));
        library_->verifyFiles();
        settle();
        const QStringList deleted{u"keep_ahead.skip/%1/1"_s.arg(kFrieren)};
        QCOMPARE(refused(), deleted);
        disk.unplug(instead);
        library_->verifyFiles();
        settle();
        QCOMPARE(refused().size(), 3);
        disk.plug();
        QVERIFY(QFile::remove(pathOf(2))); // before AnimeHub looks
        QTRY_COMPARE_WITH_TIMEOUT(refused(),
                                  (deleted + QStringList{u"keep_ahead.skip/%1/2"_s.arg(kFrieren)}),
                                  kDownloadTestTimeout);
        QCOMPARE(f_.library->episodeLocations(kFrieren, 3)->size(), 1);
    }

    // Another disk with a copy of some of them is not their disk: the rest was not deleted.
    void aDiskWithSomeOfTheVideosIsNotTheDisk() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        settle();
        const auto path = pathOf(1);
        disk.unplug(u"another disk"_s);
        FakeTransferEngine::writeBytes(path, "video");
        library_->verifyFiles();
        settle();
        const auto away = refused();
        QCOMPARE(away.size(), 2);
        restart();
        QCOMPARE(volumes(), (QStringList{u"disk/"_s + f_.downloadsDir}));
        QCOMPARE(refused(), away);
        QVERIFY(queued().isEmpty());
        disk.plug();
        QTRY_COMPARE_WITH_TIMEOUT(refused(), QStringList{}, kDownloadTestTimeout);
        QCOMPARE(f_.library->episodeLocations(kFrieren, 3)->size(), 1);
    }

    // Another disk with a file of the same name: it is not the person's to throw away.
    void aFileOfAnotherDiskNeverGoesToTheBin() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        settle();
        const auto same = pathOf(1);
        disk.unplug(u"another disk"_s);
        FakeTransferEngine::writeBytes(same, "another video");
        watch(1);
        watch(2);
        QVERIFY(QFile::exists(same));
        QVERIFY(keep_->takeUntold().isEmpty());
    }

    // The library was never seen with its disk, and there is one with some of its names now.
    void aFileOfADiskNobodyKnowsStays_data() {
        QTest::addColumn<QString>("volume");
        QTest::addColumn<QByteArray>("video"); // each of the library's takes 100 bytes
        QTest::newRow("another video") << u"other"_s << QByteArray("another video");
        QTest::newRow("one as large, on a disk that does not say which one it is")
            << QString() << QByteArray(100, 'x');
    }
    void aFileOfADiskNobodyKnowsStays() {
        QFETCH(const QString, volume);
        QFETCH(const QByteArray, video);
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        QVERIFY(f_.database->run(u"DELETE FROM maintenance WHERE name LIKE 'volume/%'"_s));
        const QStringList names{pathOf(1), pathOf(2)};
        disk.unplug(u"another disk"_s);
        disk.set(volume);
        restart();
        QCOMPARE(volumes(), QStringList{});
        f_.manager->cancelSeries(kFrieren); // what is on its way stays anyway
        settle();
        for (const auto& name : names) {
            FakeTransferEngine::writeBytes(name, video);
        }
        watch(1);
        watch(2);
        QVERIFY(QFile::exists(names.first()) && QFile::exists(names.last()));
        QVERIFY(keep_->takeUntold().isEmpty());
    }

    // The person put another video under the name of one: it is not the one that was watched.
    void aFileThatIsNotTheOneOfTheLibraryNeverGoesToTheBin() {
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        settle();
        const auto first = pathOf(1);
        FakeTransferEngine::writeBytes(first, "another video");
        watch(1);
        watch(2);
        QVERIFY(QFile::exists(first));
        QVERIFY(keep_->takeUntold().isEmpty());
    }

    // Every video copied by the person to a new disk with the letter of the old one: that is one of
    // its disks once the person says so.
    void aDiskWithEveryVideoIsTheDiskWhenThePersonSaysSo() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        disk.set(u"new"_s);
        restart();
        QCOMPARE(volumes(), (QStringList{u"disk/"_s + f_.downloadsDir}));
        QVERIFY(f_.manager->useDisk(f_.downloadsDir));
        QTRY_VERIFY_WITH_TIMEOUT(!f_.manager->disks().isLost(pathOf(1)), kDownloadTestTimeout);
        QCOMPARE(volumes(),
                 (QStringList{u"disk/"_s + f_.downloadsDir, u"new/"_s + f_.downloadsDir}));
        QVERIFY(QFile::remove(pathOf(1)));
        library_->verifyFiles();
        settle();
        QCOMPARE(refused(), (QStringList{u"keep_ahead.skip/%1/1"_s.arg(kFrieren)}));
    }

    // A library from before AnimeHub knew disks: learnt with its files in sight. Those that are
    // missing may be anywhere, each by itself: neither refused nor counted as downloaded, and the
    // library's again if they turn up.
    void aLibraryWithoutDisksLearnsThemFromItsFiles_data() {
        QTest::addColumn<QString>("start");
        QTest::addColumn<QStringList>("known");
        QTest::addColumn<QList<double>>("next");
        QTest::newRow("with its files") << u"files"_s << QStringList{u"disk"_s} << QList<double>{};
        QTest::newRow("with one missing") << u"one"_s << QStringList{u"disk"_s} << QList<double>{2};
        QTest::newRow("with another disk") << u"none"_s << QStringList{} << QList<double>{1, 2, 3};
    }
    void aLibraryWithoutDisksLearnsThemFromItsFiles() {
        QFETCH(const QString, start);
        QFETCH(const QStringList, known);
        QFETCH(const QList<double>, next);
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(f_.database->run(u"UPDATE anime SET keep_ahead = 3 WHERE slug = ?"_s, {kFrieren}));
        keep_.reset();
        QVERIFY(f_.database->run(u"DELETE FROM maintenance WHERE name LIKE 'volume/%'"_s));
        if (start == u"none") {
            disk.unplug(u"another disk"_s);
        } else if (start == u"one") {
            QVERIFY(QFile::remove(pathOf(2)));
        }
        restart();
        library_->verifyFiles();
        settle();
        QStringList expected;
        for (const auto& volume : known) {
            expected.append(volume + u'/' + f_.downloadsDir);
        }
        QCOMPARE(volumes(), expected);
        QCOMPARE(queued(), next);
        for (const auto& name : refused()) {
            QVERIFY2(name.startsWith(u"keep_ahead.away/"), qPrintable(name));
        }
        QCOMPARE(refused().size(), start == u"none" ? 3 : start == u"one" ? 1 : 0);
        if (start == u"none") {
            disk.plug();
            QTRY_COMPARE_WITH_TIMEOUT(refused(), QStringList{}, kDownloadTestTimeout);
            QCOMPARE(f_.library->episodeLocations(kFrieren, 2)->size(), 1);
            QTRY_COMPARE(volumes(), (QStringList{u"disk/"_s + f_.downloadsDir}));
            QCOMPARE(queued(), QList<double>{});
        } else if (start == u"one") {
            // Written since it was asked for, it is what the download itself leaves.
            FakeTransferEngine::writeBytes(pathOf(2), QByteArray(100, 'v'));
            library_->announce(kFrieren);
            settle();
            QCOMPARE(queued(), next);
            QFile file(pathOf(2));
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addDays(-1),
                                     QFileDevice::FileModificationTime));
            file.close();
            library_->announce(kFrieren);
            settle();
            QCOMPARE(queued(), QList<double>{});
        }
    }

    // The person moved the folder to another disk with AnimeHub, which says so to the library and
    // the queue: what is known follows them, and the new disk is one of its own once they say so.
    void aFolderMovedToAnotherDiskIsTakenWhenThePersonSaysSo() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        QCOMPARE(volumes(), (QStringList{u"disk/"_s + f_.downloadsDir}));
        keep_.reset();
        const auto before = f_.downloadsDir;
        const auto now = f_.root->filePath(u"Moved"_s);
        FakeDisk::move(before, now);
        QVERIFY(f_.library->relocateFiles(before, now));
        QVERIFY(f_.repository->relocate(before, now));
        QCOMPARE(volumes(), (QStringList{u"disk/"_s + now}));
        f_.downloadsDir = now;
        restart();
        QCOMPARE(volumes(), (QStringList{u"disk/"_s + now}));
        QCOMPARE(f_.manager->disks().folder(now), FileState::Replaced);
        QVERIFY(f_.manager->useDisk(now));
        QTRY_VERIFY_WITH_TIMEOUT(!f_.manager->disks().isLost(pathOf(1)), kDownloadTestTimeout);
        QCOMPARE(volumes(), (QStringList{u"disk/"_s + now, u"system/"_s + now}));
        QCOMPARE(refused(), QStringList{});
        QVERIFY(QFile::remove(pathOf(1)));
        library_->verifyFiles();
        settle();
        QCOMPARE(refused(), (QStringList{u"keep_ahead.skip/%1/1"_s.arg(kFrieren)}));
    }

    // A copy made on another computer brings its disks: they say nothing of this one.
    void aRestoredCopyForgetsTheDisksOfItsComputer() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        disk.set(u"this computer's"_s);
        QVERIFY(QFile::remove(pathOf(2)));
        restart(true);
        QCOMPARE(volumes(), (QStringList{u"this%20computer%27s/"_s + f_.downloadsDir}));
        library_->verifyFiles();
        settle();
        QCOMPARE(refused(), QStringList{});
        QVERIFY(queued().isEmpty());
    }

    // Red zone: a video that is still being copied is nobody's yet, and nothing else is
    // downloaded in its place. Whole, it is the library's; given up, the episode is downloaded.
    void aVideoBeingCopiedIsNotTakenYet_data() {
        QTest::addColumn<bool>("open"); // else the copy paused, and let the file go
        QTest::addColumn<bool>("whole");
        QTest::newRow("open, then whole") << true << true;
        QTest::newRow("open, then gone") << true << false;
        QTest::newRow("paused, then whole") << false << true;
        QTest::newRow("paused, then gone") << false << false;
    }
    void aVideoBeingCopiedIsNotTakenYet() {
        QFETCH(const bool, open);
        QFETCH(const bool, whole);
        look_again_ = 20ms;
        clock_ = QDateTime::currentDateTime().addDays(-1);
        makeKeepAhead();
        store(1);
        FakeTransferEngine::writeBytes(pathOf(2), "the first half");
        if (open) {
            open_.append(pathOf(2));
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        QVERIFY(queued().isEmpty());
        // It goes on: between two looks it is not the same.
        FakeTransferEngine::writeBytes(pathOf(2), "the first half, and some more");
        library_->announce(kFrieren);
        settle();
        // However many times it is looked at in the meantime.
        QTest::qWait(100);
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        QVERIFY(queued().isEmpty());

        if (whole) {
            FakeTransferEngine::writeBytes(pathOf(2), "the first half and the second half");
        } else {
            QVERIFY(QFile::remove(pathOf(2)));
        }
        open_.clear();
        clock_ = QDateTime::currentDateTime().addDays(1);
        QTRY_COMPARE_WITH_TIMEOUT(f_.library->episodeLocations(kFrieren, 2)->size(), whole ? 1 : 0,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(queued(), whole ? QList<double>{} : QList<double>{2},
                                  kDownloadTestTimeout);
        if (whole) {
            QCOMPARE(f_.library->episodeLocations(kFrieren, 2)->first().size, 34);
        }
    }

    // Later than the clock, which may have been set back: it is whole once it stays the same.
    void aVideoFromTomorrowIsTaken() {
        look_again_ = 20ms;
        clock_ = QDateTime::currentDateTime().addDays(-1);
        makeKeepAhead();
        store(1);
        FakeTransferEngine::writeBytes(pathOf(2), "a whole video");
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        clock_ = clock_->addSecs(3600);
        QTRY_COMPARE_WITH_TIMEOUT(f_.library->episodeLocations(kFrieren, 2)->size(), 1,
                                  kDownloadTestTimeout);
        QVERIFY(queued().isEmpty());
    }

    // Asked for by hand while its video is being copied, it is downloaded, beside the copy: what
    // another program writes is not touched.
    void aDownloadByHandLeavesTheVideoBeingCopied() {
        const QByteArray half("the first half");
        FakeTransferEngine::writeBytes(pathOf(2), half);
        QFile copy(pathOf(2)); // the program that copies it
        QVERIFY(copy.open(QIODevice::Append));
        open_.append(pathOf(2));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QCOMPARE(queued(), (QList<double>{1}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        f_.manager->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        const auto path = f_.taskFor(kFrieren, 2)->targetPath;
        QVERIFY2(QFileInfo(path) != QFileInfo(pathOf(2)), qPrintable(path));
        QCOMPARE(sha256File(path), megaVectors().value(u"plainSha256").toString());
        QCOMPARE(copy.write(" and the second"), 15);
        copy.close();
        QCOMPARE(QFileInfo(pathOf(2)).size(), half.size() + 15);
    }

    // A restored copy, and a folder that was moved, find a video that is still being copied: not
    // the library's until it is whole, nor downloaded meanwhile.
    void aVideoBeingCopiedAtAStartIsWaitedFor_data() {
        QTest::addColumn<bool>("moved"); // else restored
        QTest::newRow("a restored copy") << false;
        QTest::newRow("a folder that was moved") << true;
    }
    void aVideoBeingCopiedAtAStartIsWaitedFor() {
        QFETCH(const bool, moved);
        store(1);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        f_.manager->cancelSeries(kFrieren);
        QVERIFY(f_.database->run(u"DELETE FROM maintenance WHERE name LIKE 'keep_ahead.%'"_s));
        if (moved) {
            moveTo(f_.root->filePath(u"Moved"_s));
        }
        FakeTransferEngine::writeBytes(pathOf(2), "the first half");
        open_.append(pathOf(2));
        look_again_ = 20ms;
        restart(!moved);
        QCOMPARE(f_.library->episodeLocations(kFrieren, 1)->size(), 1);
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        QVERIFY(queued().isEmpty());
        FakeTransferEngine::writeBytes(pathOf(2), "the first half and the second");
        open_.clear();
        QTRY_COMPARE_WITH_TIMEOUT(f_.library->episodeLocations(kFrieren, 2)->size(), 1,
                                  kDownloadTestTimeout);
        QVERIFY(queued().isEmpty());
    }

    // Moved, and its disk goes, whether AnimeHub saw it there or not: it is away. Nothing is
    // deleted, downloaded nor thrown away, and it comes back whole.
    void aFolderThatWasMovedWaitsForItsDisk_data() {
        QTest::addColumn<QString>("instead");
        QTest::addColumn<bool>("seen");
        for (const auto* instead : {"another disk", "an empty mount point", "nothing"}) {
            for (const bool seen : {false, true}) {
                QTest::addRow("%s, %s", instead, seen ? "seen there" : "never seen there")
                    << QString::fromLatin1(instead) << seen;
            }
        }
    }
    void aFolderThatWasMovedWaitsForItsDisk() {
        QFETCH(const QString, instead);
        QFETCH(const bool, seen);
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        settle();
        moveTo(disk.place() + u"/Moved"_s);
        if (seen) {
            restart();
        }
        disk.unplug(instead);
        restart();
        library_->verifyFiles();
        settle();
        watch(1);
        watch(2);
        QVERIFY(queued().isEmpty());
        for (const auto& name : refused()) {
            QVERIFY2(name.startsWith(u"keep_ahead.away/"), qPrintable(name));
        }
        QVERIFY(keep_->takeUntold().isEmpty());

        disk.plug();
        restart();
        QTRY_COMPARE_WITH_TIMEOUT(refused(), QStringList{}, kDownloadTestTimeout);
        QCOMPARE(f_.library->episodeLocations(kFrieren, 3)->size(), 1);
        QVERIFY(QFile::exists(pathOf(3)));
    }

    // A file put back on its disk by a copy is the library's when it is whole.
    void aFileThatComesBackIsWaitedFor() {
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        const auto away = f_.downloadsDir + u" away"_s;
        FakeDisk::move(f_.downloadsDir, away);
        library_->verifyFiles();
        settle();
        const auto noted = refused();
        QCOMPARE(noted.size(), 2);
        look_again_ = 20ms;
        makeKeepAhead();
        open_.append(pathOf(2));
        FakeDisk::move(away, f_.downloadsDir);
        library_->announce(kFrieren);
        settle();
        QTRY_COMPARE_WITH_TIMEOUT(f_.library->episodeLocations(kFrieren, 1)->size(), 1,
                                  kDownloadTestTimeout);
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        open_.clear();
        QTRY_COMPARE_WITH_TIMEOUT(f_.library->episodeLocations(kFrieren, 2)->size(), 1,
                                  kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});
    }

    // Restored without any of the files that are there, the library takes them: the folder with
    // the work's name is the work's.
    void aRestoredCopyThatKnowsNoFileTakesTheOnesThereAre() {
        for (const double number : {1, 2, 3}) {
            FakeTransferEngine::writeBytes(pathOf(number), "video");
        }
        QVERIFY(f_.database->run(u"UPDATE anime SET keep_ahead = 4 WHERE slug = ?"_s, {kFrieren}));
        restart(true);
        QCOMPARE(queued(), (QList<double>{4}));
        for (const double number : {1, 2, 3}) {
            QCOMPARE(f_.library->episodeLocations(kFrieren, number)->size(), 1);
        }
        QCOMPARE(QFileInfo(f_.taskFor(kFrieren, 4)->targetPath).absolutePath(),
                 QFileInfo(pathOf(1)).absolutePath());
    }

    // Two works of the same title share a folder the person made: a new video in it may be
    // either's.
    void aFolderSharedWithAnotherWorkGivesNothing_data() {
        QTest::addColumn<QString>("what");
        QTest::newRow("a video of the other") << u"video"_s;
        QTest::newRow("a download of the other") << u"download"_s;
        QTest::newRow("a file of the other that is away") << u"away"_s;
    }
    void aFolderSharedWithAnotherWorkGivesNothing() {
        QFETCH(const QString, what);
        library::AnimeRecord other;
        other.slug = u"frieren-2"_s;
        other.title = titleOf(kFrieren);
        QVERIFY(f_.library->saveSnapshot(other));
        QVERIFY(f_.library->setInLibrary(other.slug, true));
        QVERIFY(f_.library->syncEpisodes(other.slug, {{.id = u"5"_s, .number = 5}}, false));
        store(1);
        if (what == u"video") {
            FakeTransferEngine::writeBytes(pathOf(5), "video");
            QVERIFY(f_.library->setEpisodeFile(other.slug, 5, pathOf(5), 5));
        } else if (what == u"download") {
            QVERIFY(f_.repository->create(other.slug, 5, other.title, api::Audio::Sub,
                                          TaskOrigin::Manual, pathOf(5)));
        } else {
            QVERIFY(f_.database->run(u"UPDATE anime SET keep_ahead = 1 WHERE slug = ?"_s,
                                     {other.slug}));
            QVERIFY(f_.database->run(u"INSERT INTO maintenance(name, done_at) VALUES (?, 1)"_s,
                                     {u"keep_ahead.away/%1/5/%2"_s.arg(other.slug, pathOf(5))}));
            // Not all of the library's files are there either: nobody knows whose disk this is.
            store(3);
            QVERIFY(QFile::remove(pathOf(3)));
            QVERIFY(f_.database->run(u"DELETE FROM maintenance WHERE name LIKE 'volume/%'"_s));
            restart();
        }
        FakeTransferEngine::writeBytes(pathOf(2), "whose?");
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        QVERIFY(queued().contains(2));
    }

    // Undone with its disk away, what went to the bin stays there: it would come back to whatever
    // has the place of the disk.
    void nothingComesBackFromTheBinToAnotherDisk_data() {
        FakeDisk::rows();
    }
    void nothingComesBackFromTheBinToAnotherDisk() {
        QFETCH(const QString, instead);
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        watch(1);
        watch(2);
        QVERIFY(!QFile::exists(pathOf(1)));
        const auto told = keep_->takeUntold();
        QCOMPARE(told.size(), 1);
        disk.unplug(instead);
        const auto before = everythingIn(disk.place());
        QVERIFY(!keep_->bringBack(told.first()));
        // Nor by itself, when it is no longer watched.
        QVERIFY(library_->markEpisodes(kFrieren, {1}, false));
        settle();
        QCOMPARE(everythingIn(disk.place()), before);
        QVERIFY(QFile::exists(told.first().files.first().trashPath));
        disk.plug();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(pathOf(1)), kDownloadTestTimeout);
    }

    // A restored copy does not know what was downloaded after it: the video on disk is the
    // library's again, not downloaded once more as "02 (2).mp4".
    void aVideoAlreadyOnDiskIsNotDownloadedAgain() {
        store(1);
        FakeTransferEngine::writeBytes(pathOf(2), "whole video");
        QSignalSpy announced(library_.get(), &library::LibraryService::animeChanged);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        settle();
        QCOMPARE(queued(), (QList<double>{3}));
        QVERIFY(!announced.isEmpty());
        const auto files = f_.library->episodeLocations(kFrieren, 2);
        QCOMPARE(files->size(), 1);
        QCOMPARE(QFileInfo(files->first().path), QFileInfo(pathOf(2)));
        QCOMPARE(files->first().size, 11);
        QCOMPARE(refused(), QStringList{}); // the person did not bring it back
        QVERIFY(QFile::exists(pathOf(2)));
    }

    // Red zone: what is not certainly that episode is left as it is.
    void aFileThatMayBeSomethingElseIsNotTaken_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("a second copy") << u"Sousou no Frieren - 02 (2).mp4"_s << QByteArray("v");
        QTest::newRow("another title") << u"Frieren - 02.mp4"_s << QByteArray("v");
        QTest::newRow("not a video") << u"Sousou no Frieren - 02.srt"_s << QByteArray("v");
        QTest::newRow("empty") << u"Sousou no Frieren - 02.mkv"_s << QByteArray();
        QTest::newRow("another episode's") << u"Sousou no Frieren - 02.mkv"_s << QByteArray("v");
    }
    void aFileThatMayBeSomethingElseIsNotTaken() {
        QFETCH(QString, name);
        QFETCH(QByteArray, bytes);
        store(1);
        const auto path = QFileInfo(pathOf(1)).dir().filePath(name);
        FakeTransferEngine::writeBytes(path, bytes);
        if (QLatin1StringView(QTest::currentDataTag()) == "another episode's"_L1) {
            QVERIFY(f_.library->setEpisodeFile(kFrieren, 7, path, 1));
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QCOMPARE(queued(), (QList<double>{2}));
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        QVERIFY(QFile::exists(path));
    }

    // Red zone: refused while the database takes no writes, it stays refused.
    void aRefusalOutlivesALockedDatabase_data() {
        QTest::addColumn<bool>("closing");
        QTest::newRow("written later") << false;
        QTest::newRow("written on closing") << true;
    }
    void aRefusalOutlivesALockedDatabase() {
        QFETCH(bool, closing);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QCOMPARE(queued(), (QList<double>{1, 2}));
        QVERIFY(f_.database->run(u"PRAGMA busy_timeout = 60"_s));
        auto other = storage::Database::open(f_.dbPath);
        QVERIFY(other);
        QVERIFY((*other)->run(u"BEGIN IMMEDIATE"_s));
        f_.manager->cancel(taskId(2));
        QCOMPARE(refused(), QStringList{});
        QVERIFY((*other)->run(u"ROLLBACK"_s));
        const QStringList said{u"keep_ahead.skip/%1/2"_s.arg(kFrieren)};
        if (!closing) {
            QTRY_COMPARE_WITH_TIMEOUT(refused(), said, kDownloadTestTimeout);
        }
        restart();
        QCOMPARE(refused(), said);
        QVERIFY(!queued().contains(2));
    }

    // Asked for again before it could be written, nothing is refused.
    void whatIsSaidLastWhileTheDatabaseIsLockedCounts() {
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(f_.database->run(u"PRAGMA busy_timeout = 60"_s));
        auto other = storage::Database::open(f_.dbPath);
        QVERIFY(other);
        QVERIFY((*other)->run(u"BEGIN IMMEDIATE"_s));
        emit f_.manager->dismissed(kFrieren, {1, 2});
        emit f_.manager->taskAdded(taskId(1));
        QVERIFY((*other)->run(u"ROLLBACK"_s));
        const QStringList said{u"keep_ahead.skip/%1/2"_s.arg(kFrieren)};
        QTRY_COMPARE_WITH_TIMEOUT(refused(), said, kDownloadTestTimeout);
        restart();
        QCOMPARE(refused(), said);
    }

    // A copy names files that are not where it says: they were not deleted by the person.
    void aRestoredCopyRefusesNothing() {
        for (const double number : {1, 2, 3, 4}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        settle();
        watch(1);
        for (const double number : {1, 2, 3, 4}) {
            QVERIFY(QFile::remove(pathOf(number)));
        }
        restart(true);
        library_->verifyFiles();
        settle();
        QVERIFY(f_.library->episodeLocations(kFrieren, 2)->isEmpty());
        QCOMPARE(refused(), QStringList{});
        QVERIFY(queued().isEmpty()); // the person may say where they are

        store(1); // found again
        store(2);
        QCOMPARE(refused(), QStringList{});
        watch(2);
        QVERIFY(!QFile::exists(pathOf(1)));
        QCOMPARE(queued(), (QList<double>{3, 4})); // the next ones, though the copy had them
    }

    void aRestoredCopyWithItsFilesGoesOnAtOnce() {
        store(1);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        restart(true);
        QCOMPARE(queued(), (QList<double>{2}));
    }

    // A portable copy whose folder moved takes along where a file was.
    void aFileThatIsAwayFollowsAPortableFolder() {
        const auto names = [this] {
            QStringList all;
            auto rows = f_.database->run(
                u"SELECT name FROM maintenance WHERE instr(name, '/D') OR instr(name, '/E') "
                u"ORDER BY name"_s);
            while (rows && rows->next()) {
                all.append(rows->value(0).toString());
            }
            return all;
        };
        for (const auto& name :
             {u"download.partial/frieren/D:/Old/Anime/Frieren - 02.mp4"_s,
              u"keep_ahead.away/frieren/1/D:/Old/Anime/Frieren - 01.mp4"_s,
              u"keep_ahead.away/frieren/3/D:/Older/Frieren - 03.mp4"_s,
              u"video/%3F/D:/Old/Anime/Frieren - 04.mp4"_s, u"volume/serial%3A1/D:/Old/Anime"_s,
              u"volume/serial%3A2/E:/New/Anime"_s, u"mount/serial%3A3/D:/Old/Anime/Bebop"_s,
              u"mount/serial%3A4/E:/New/Anime/Bebop"_s}) {
            QVERIFY(f_.database->run(u"INSERT INTO maintenance(name, done_at) VALUES (?, 1)"_s,
                                     {name}));
        }
        QVERIFY(f_.repository->relocate(u"D:/Old"_s, u"E:/New"_s));
        QCOMPARE(names(), (QStringList{u"download.partial/frieren/E:/New/Anime/Frieren - 02.mp4"_s,
                                       u"keep_ahead.away/frieren/1/E:/New/Anime/Frieren - 01.mp4"_s,
                                       u"keep_ahead.away/frieren/3/D:/Older/Frieren - 03.mp4"_s,
                                       u"mount/serial%3A3/E:/New/Anime/Bebop"_s,
                                       u"video/%3F/E:/New/Anime/Frieren - 04.mp4"_s,
                                       u"volume/serial%3A1/E:/New/Anime"_s}));
    }

    // Red zone: undone after the portable folder moved, the video goes back to where it is now.
    void whatWentToTheBinComesBackToAPortableFolder() {
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        watch(1);
        watch(2);
        const auto before = pathOf(1);
        QVERIFY(!QFile::exists(before));
        keep_.reset();
        const auto now = f_.root->filePath(u"Moved/Anime"_s);
        QVERIFY(QDir().mkpath(QFileInfo(now).absolutePath()));
        FakeDisk::move(f_.downloadsDir, now);
        QVERIFY(f_.library->relocateFiles(f_.downloadsDir, now));
        QVERIFY(f_.repository->relocate(f_.downloadsDir, now));
        f_.downloadsDir = now;
        restart();
        const auto told = keep_->takeUntold();
        QCOMPARE(told.size(), 1);
        QCOMPARE(told.first().title, titleOf(kFrieren));
        QCOMPARE(told.first().bytes, 100);
        QCOMPARE(*keep_->bringBack(told.first()), 1);
        QVERIFY(QFile::exists(pathOf(1)));
        QVERIFY(!QFile::exists(before));
        QCOMPARE(QFileInfo(f_.library->episodeLocations(kFrieren, 1)->first().path),
                 QFileInfo(pathOf(1)));
    }

    // However many works have the rule, a start asks the library the same number of things.
    void aStartCostsTheSameForAnyNumberOfWorks() {
        turn_ = 1h; // whatever the computer takes
        const auto few = start(10, 2);
        const auto many = start(185, 2);
        qInfo("10 works: %lld queries, longest turn %.1f ms", few.queries, few.longest);
        qInfo("185 works: %lld queries, longest turn %.1f ms", many.queries, many.longest);
        QCOMPARE(many.queries, few.queries);
        QVERIFY(f_.manager->tasks().isEmpty());

        const auto gaps = start(185, 3);
        qInfo("185 works, one episode to queue each: %lld queries, longest turn %.1f ms",
              gaps.queries, gaps.longest);
        QCOMPARE(f_.manager->tasks().size(), 185);
    }

    // Nor does the interface's thread ask more of the disk for each video of a restored copy that
    // is nowhere.
    void aCopyWithoutItsVideosAsksTheDiskTheSameForAnyNumberOfWorks() {
        turn_ = 1h; // whatever the computer takes
        const auto asked = std::make_shared<std::atomic<int>>(0);
        f_.volumeOf = [asked](const QString& path) {
            *asked += QThread::isMainThread() ? 1 : 0;
            return platform::volumeOf(path);
        };
        int cost = 0;
        const auto ask = [&](int works) {
            start(works, 2);
            keep_.reset();
            f_.restart();
            f_.manager->setQueueRunning(false);
            for (int work = 1; work < works; ++work) { // the first one is there
                QVERIFY(QDir(f_.downloadsDir + u"/Work %1"_s.arg(work)).removeRecursively());
            }
            room_ = 0; // nothing is queued, so the same is asked again
            *asked = 0;
            makeKeepAhead(true, true);
            settle();
            library_->verifyFiles();
            settle();
            cost = *asked;
        };
        ask(5);
        const auto few = cost;
        ask(60);
        const auto many = cost;
        qInfo("5 works: %d, 60 works: %d", few, many);
        QCOMPARE(many, few);
    }

    void theSeriesOwnAudioIsAskedFor() {
        QVERIFY(f_.database->run(u"UPDATE anime SET audio = 'DUB' WHERE slug = ?"_s, {kFrieren}));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        QCOMPARE(f_.manager->task(taskId(1))->audio, api::Audio::Dub);
        QVERIFY(f_.library->setAudio(kFrieren, std::nullopt)); // as Ajustes says
        watch(1);
        QCOMPARE(f_.manager->task(taskId(2))->audio, api::Audio::Sub);
    }

    void newEpisodesCountOnceWithAutomaticDownloads() {
        list(2);
        QVERIFY(f_.database->run(u"DELETE FROM episode WHERE number > 2"_s));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        watch(1);
        watch(2);
        const auto before = queued();
        list(3);
        library_->announce(kFrieren);
        // What the watcher does with the series' automatic downloads.
        QVERIFY(f_.manager->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Automatic));
        settle();
        QCOMPARE(queued(), before + QList<double>{3});
    }

    void aWorkOutOfTheLibraryStartsOver() {
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        settle();
        f_.manager->removeAll({taskId(2)});
        QVERIFY(!refused().isEmpty());
        QSignalSpy changed(keep_.get(), &KeepAhead::ruleChanged);
        QVERIFY(library_->remove(kFrieren));
        settle();
        QCOMPARE(changed.size(), 1);
        QCOMPARE(keep_->rule(kFrieren), KeepAheadRule{});
        QCOMPARE(refused(), QStringList{});
    }

    void aProfileWithoutTransfersOnlyShowsTheRule() {
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        makeKeepAhead(false);
        QCOMPARE(keep_->rule(kFrieren).episodes, 2);
        watch(1);
        QCOMPARE(queued(), (QList<double>{1, 2}));
    }

    void watchedOnesGoToTheBinWithTheirUndo() {
        for (const double number : {1, 2, 3, 4}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        settle();
        QSignalSpy binned(keep_.get(), &KeepAhead::binned);
        watch(1);
        QCOMPARE(binned.size(), 0); // the last one watched stays
        QVERIFY(QFile::exists(pathOf(1)));
        watch(2);
        QCOMPARE(binned.size(), 1);
        const auto told = binned.first().first().value<BinnedEpisodes>();
        QCOMPARE(told.slug, kFrieren);
        QCOMPARE(told.title, titleOf(kFrieren));
        QCOMPARE(told.count, 1);
        QCOMPARE(told.files.size(), 1);
        QVERIFY(!QFile::exists(pathOf(1)));
        QVERIFY(QFile::exists(pathOf(2)));

        // Brought back, it stays from then on.
        const auto back = keep_->bringBack(told);
        QVERIFY(back);
        QCOMPARE(*back, 1);
        QVERIFY(QFile::exists(pathOf(1)));
        watch(3);
        QCOMPARE(binned.size(), 2);
        QVERIFY(QFile::exists(pathOf(1)));
        QVERIFY(!QFile::exists(pathOf(2)));
        QVERIFY(QFile::exists(pathOf(3)));
        QVERIFY(QFile::exists(pathOf(4)));
        QVERIFY(!queued().contains(1));
        QVERIFY(!queued().contains(2));
        QCOMPARE(refused(), (QStringList{u"keep_ahead.keep/%1/1"_s.arg(kFrieren)}));
    }

    // Left for later, another copy of a watched one is not on its way: the one there is goes.
    void whatWaitsForLaterDoesNotKeepTheWatchedOne() {
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        settle();
        for (const double number : {1, 2}) {
            QVERIFY(f_.manager->enqueue(kFrieren, number, titleOf(kFrieren), TaskOrigin::Manual));
        }
        f_.manager->moveToLater({taskId(1)});
        watch(1);
        watch(2);
        QVERIFY(!QFile::exists(pathOf(1)));
        watch(3);
        QVERIFY(QFile::exists(pathOf(2))); // in the queue
    }

    // Closed before anyone saw the notice, it is given at the next start, with its undo.
    void whatWentToTheBinIsRememberedUntilTold() {
        for (const double number : {1, 2, 3}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        watch(1);
        watch(2);
        watch(3);
        restart();
        auto told = keep_->takeUntold();
        QCOMPARE(told.size(), 2);
        QCOMPARE(told.first().title, titleOf(kFrieren));
        QCOMPARE(told.first().count, 1);
        QCOMPARE(told.first().bytes, 100);
        QCOMPARE(told.first().files.first().number, 1);
        QCOMPARE(*keep_->bringBack(told.first()), 1);
        QVERIFY(QFile::exists(pathOf(1)));
        restart();
        QVERIFY(keep_->takeUntold().isEmpty()); // told
    }

    void whatCameBackByItselfIsNotTold() {
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        watch(1);
        watch(2);
        restart();
        QVERIFY(library_->markUnwatched(kFrieren, 1));
        settle();
        QVERIFY(QFile::exists(pathOf(1)));
        QVERIFY(keep_->takeUntold().isEmpty());
    }

    // A mark by hand: its notice says what went, and its undo leaves everything as it was.
    void aMarkByHandKnowsWhatItSentToTheBin() {
        for (const double number : {1, 2, 3, 4}) {
            store(number, 100 * qint64(number));
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        watch(1);
        QSignalSpy signalled(keep_.get(), &KeepAhead::binned);
        const auto marked = library_->change(
            kFrieren, [this] { return library_->markWatchedThrough(kFrieren, 3); });
        QVERIFY(marked);
        beside_.clear();
        const auto binned = lookNow(kFrieren);
        QVERIFY(binned);
        QCOMPARE(binned->count, 2);
        QCOMPARE(binned->bytes, 300);
        QCOMPARE(beside_, (QList<qint64>{0, 100})); // the bin knows what the first one took
        settle();
        QCOMPARE(signalled.size(), 0);
        QVERIFY(keep_->takeUntold().isEmpty());

        QVERIFY(library_->undo(*marked));
        QCOMPARE(*keep_->bringBack(*binned, false), 2);
        settle();
        QVERIFY(QFile::exists(pathOf(1)) && QFile::exists(pathOf(2)));
        QCOMPARE(refused(), QStringList{});
        watch(2);
        QVERIFY(!QFile::exists(pathOf(1))); // as it would have the first time
        QVERIFY(!lookNow(kBebop));
    }

    // Red zone: a mark by hand looks at the disk there is now, not at the last one it saw.
    void aMarkByHandBinsNothingOfACopy() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        settle();
        const auto path = pathOf(1);
        QCOMPARE(f_.manager->disks().file(path), library::FileState::Here);
        disk.unplug(u"another disk"_s);
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile copy(path);
        QVERIFY(copy.open(QIODevice::WriteOnly) && copy.write("another") > 0);
        copy.close();
        QVERIFY(f_.library->setWatchState(kFrieren, 1, WatchState::Watched));
        QCOMPARE(lookNow(kFrieren).has_value(), false);
        QVERIFY(QFile::exists(path));
        disk.plug();
        settle();
    }

    // However much changes while a disk sleeps, it is asked once.
    void aDiskThatSleepsIsAskedOnce() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        disk.hang();
        const auto answer = qScopeGuard([&disk] { disk.answer(); });
        for (int change = 0; change < 3; ++change) {
            library_->announce(kFrieren);
            QCoreApplication::processEvents();
            QTRY_VERIFY(disk.waiting() > 0);
        }
        QCOMPARE(disk.waiting(), 1);
        disk.answer();
        settle();
        disk.hang();
        QStringList told;
        for (const auto& mark : {u"first"_s, u"last"_s}) {
            keep_->lookNow(kFrieren, [&told, mark](const auto&) { told.append(mark); });
        }
        QTRY_VERIFY(disk.waiting() > 0);
        QCOMPARE(disk.waiting(), 1);
        disk.answer();
        QTRY_COMPARE(told, QStringList{u"last"_s});
    }

    // Its disks may answer before those of the rest of the library: nobody knows yet what was
    // deleted, and the next one still takes its place.
    void theRuleLooksAgainOnceTheDisksAreKnown() {
        FakeDisk disk(f_.root->path());
        onDisk(disk);
        store(1);
        store(2);
        const auto other = disk.place() + u"/Other"_s;
        QVERIFY(QDir().mkpath(other));
        QFile video(other + u"/1.mp4"_s);
        QVERIFY(video.open(QIODevice::WriteOnly) && video.write("video") > 0);
        video.close();
        QVERIFY(f_.library->setEpisodeFile(kBebop, 1, video.fileName(), 5));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        keep_.reset();
        QVERIFY(QFile::remove(pathOf(1)));
        disk.hang(other);
        const auto answer = qScopeGuard([&disk] { disk.answer(); });
        f_.restart();
        f_.manager->setQueueRunning(false);
        makeKeepAhead();
        QTRY_VERIFY(disk.waiting() > 0);
        for (int turn = 0; turn < 8; ++turn) {
            QTRY_COMPARE(util::pool().activeThreadCount(), disk.waiting());
            QCoreApplication::processEvents();
        }
        QVERIFY(!f_.manager->disks().ready());
        disk.answer();
        settle();
        library_->verifyFiles();
        settle();
        QCOMPARE(queued(), (QList<double>{3}));
    }

    // Undone, a mark takes out of the queue what it put there, whatever became of it since, and
    // nobody has refused those episodes. A finished one is the person's already.
    void aMarkTakenBackLeavesTheQueue() {
        for (const double number : {1, 2, 3, 4}) {
            store(number);
        }
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        int transfers = 0;
        QString partial;
        f_.engine->setAddHandler([&](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            const bool first = ++transfers == 1; // 5; then 6, and 9 in its place
            const auto bytes = first ? megaEncrypted() : megaEncrypted().first(3);
            FakeTransferEngine::writeBytes(entry.partialPath, bytes);
            if (transfers == 2) {
                partial = entry.partialPath;
            }
            entry.status =
                first ? decltype(entry.status)::Complete : decltype(entry.status)::Active;
            entry.completedBytes = bytes.size();
            entry.totalBytes = megaEncrypted().size();
            return std::nullopt;
        });
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        watch(1);
        QCOMPARE(queued(), QList<double>{});
        const auto marked = library_->change(
            kFrieren, [this] { return library_->markWatchedThrough(kFrieren, 4); });
        QVERIFY(marked);
        QVERIFY(!lookNow(kFrieren));
        QCOMPARE(queued(), (QList<double>{5, 6, 7}));
        QVERIFY(f_.enqueueMany(kFrieren, {9}));
        f_.manager->pause(taskId(7));
        f_.manager->setQueueRunning(true);
        QTRY_VERIFY_WITH_TIMEOUT(!partial.isEmpty(), kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kFrieren, 5)->state, TaskState::Completed);
        library_->announce(kFrieren);
        settle();

        QVERIFY(library_->undo(*marked));
        keep_->takeBack(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{9})); // the person asked for it
        QCOMPARE(refused(), QStringList{});
        QCOMPARE(f_.library->episodeLocations(kFrieren, 5)->size(), 1);
        QVERIFY(QFile::exists(pathOf(5)));
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(partial), kDownloadTestTimeout);

        // Watched again, they are wanted again.
        watch(2);
        watch(3);
        QCOMPARE(queued(), (QList<double>{6, 9}));
    }

    // What the person asks for after the mark is the person's: undoing the mark leaves it, and what
    // it has downloaded.
    void whatIsAskedForAfterAMarkStays_data() {
        QTest::addColumn<QString>("how");
        for (const auto* how : {"asked for", "asked for with others", "forced"}) {
            QTest::newRow(how) << QString::fromLatin1(how);
        }
    }
    void whatIsAskedForAfterAMarkStays() {
        QFETCH(const QString, how);
        for (const double number : {1, 2, 3, 4}) {
            store(number);
        }
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 3}));
        watch(1);
        const auto marked = library_->change(
            kFrieren, [this] { return library_->markWatchedThrough(kFrieren, 4); });
        QVERIFY(marked);
        QVERIFY(!lookNow(kFrieren));
        QCOMPARE(queued(), (QList<double>{5, 6, 7}));
        const auto sixth = taskId(6);
        if (how == u"forced") {
            f_.manager->forceTask(sixth);
        } else if (how == u"asked for") {
            QCOMPARE(f_.manager->enqueue(kFrieren, 6, titleOf(kFrieren), TaskOrigin::Manual),
                     sixth);
        } else {
            QVERIFY(f_.enqueueMany(kFrieren, {6, 9}));
            f_.manager->setQueueRunning(false);
        }
        QVERIFY(library_->undo(*marked));
        keep_->takeBack(kFrieren);
        settle();
        QCOMPARE(queued(),
                 how == u"asked for with others" ? (QList<double>{6, 9}) : (QList<double>{6}));
        QCOMPARE(taskId(6), sixth);
        QCOMPARE(refused(), QStringList{});
    }

    // Undone, a mark also leaves the finished downloads as they were: the row of an episode it had
    // queued again is back, and nothing is left of the other, not even with JDownloader.
    void aMarkTakenBackLeavesTheHistoryAsItWas_data() {
        QTest::addColumn<bool>("jdownloader");
        QTest::newRow("AnimeHub") << false;
        QTest::newRow("JDownloader") << true;
    }
    void aMarkTakenBackLeavesTheHistoryAsItWas() {
        QFETCH(const bool, jdownloader);
        QVERIFY(f_.enqueueMany(kFrieren, {5}));
        auto finished = *f_.taskFor(kFrieren, 5);
        finished.state = TaskState::Completed;
        finished.targetPath = pathOf(5); // which is no longer there
        QVERIFY(f_.repository->save(finished));
        for (const double number : {1, 2, 3, 4}) {
            store(number);
        }
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        if (jdownloader) {
            f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        }
        restart();
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        watch(1);
        QCOMPARE(queued(), QList<double>{});
        const auto marked = library_->change(
            kFrieren, [this] { return library_->markWatchedThrough(kFrieren, 3); });
        QVERIFY(marked);
        QVERIFY(!lookNow(kFrieren));
        QCOMPARE(queued(), QList<double>{5});
        const auto again = taskId(5);
        QVERIFY(again != finished.id);
        if (jdownloader) {
            f_.manager->setQueueRunning(true);
            QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        }
        QVERIFY(library_->undo(*marked));
        keep_->takeBack(kFrieren);
        settle();
        const auto rows = [this] {
            QStringList all;
            auto found = f_.database->run(u"SELECT id || ' ' || state FROM download ORDER BY id"_s);
            while (found && found->next()) {
                all.append(found->value(0).toString());
            }
            return all;
        };
        QTRY_COMPARE_WITH_TIMEOUT(rows(), QStringList{u"%1 completed"_s.arg(finished.id)},
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->tasks().size(), 1);
        QCOMPARE(f_.manager->tasks().first().id, finished.id);
        QCOMPARE(jd.removed, jdownloader ? 1 : 0);
        QCOMPARE(refused(), QStringList{});
    }

    // Only the last mark is undone: what an earlier one brought stays, wanted or not.
    void onlyTheLastMarkIsTakenBack() {
        store(1);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        QVERIFY(library_->markWatched(kFrieren, 1));
        QVERIFY(!lookNow(kFrieren));
        QCOMPARE(queued(), (QList<double>{2, 3}));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        const auto marked = library_->change(
            kFrieren, [this] { return library_->markWatchedThrough(kFrieren, 5); });
        QVERIFY(marked);
        QVERIFY(!lookNow(kFrieren));
        QCOMPARE(queued(), (QList<double>{2, 3, 6}));
        QVERIFY(library_->undo(*marked));
        keep_->takeBack(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{2, 3}));
    }

    // What the rule still wants without the mark stays: it would only start over.
    void aMarkTakenBackKeepsWhatIsWantedAnyway() {
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        room_ = 0;
        watch(1);
        QCOMPARE(queued(), QList<double>{});
        room_ = 1LL << 40;
        const auto marked =
            library_->change(kFrieren, [this] { return library_->markWatched(kFrieren, 2); });
        QVERIFY(marked);
        QVERIFY(!lookNow(kFrieren));
        QCOMPARE(queued(), (QList<double>{3, 4}));
        const auto third = taskId(3);
        QVERIFY(library_->undo(*marked));
        keep_->takeBack(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{3}));
        QCOMPARE(taskId(3), third);
        QCOMPARE(refused(), QStringList{});
    }

    // What the mark queued and the person left for later is theirs.
    void aMarkTakenBackKeepsWhatWasLeftForLater() {
        store(1);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2}));
        settle();
        const auto marked =
            library_->change(kFrieren, [this] { return library_->markWatched(kFrieren, 1); });
        QVERIFY(marked);
        QVERIFY(!lookNow(kFrieren));
        QCOMPARE(queued(), (QList<double>{2, 3}));
        f_.manager->moveToLater({taskId(3)});
        QVERIFY(library_->undo(*marked));
        keep_->takeBack(kFrieren);
        settle();
        QCOMPARE(queued(), (QList<double>{2, 3}));
        QVERIFY(f_.taskFor(kFrieren, 3)->held);
    }

    // Red zone: with 1 and 5 on disk, finishing 5 would send 1 to the bin, but for each of these.
    void neverMovesToTheBin_data() {
        QTest::addColumn<QString>("what");
        for (const auto* what :
             {"without being asked", "the last watched and the last by number", "open",
              "in up next", "unwatched", "in progress", "with another episode in it",
              "outside the folder", "being downloaded again", "brought back by hand",
              "when turned on", "on another change", "what the bin refuses"}) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }
    void neverMovesToTheBin() {
        QFETCH(QString, what);
        const auto is = [&what](const char* name) { return what == QLatin1StringView(name); };
        const auto first =
            is("outside the folder") ? f_.root->filePath(u"Mine/Frieren 01.mkv"_s) : pathOf(1);
        store(1, 100, first);
        store(5);
        const KeepAheadRule bins{.episodes = 1, .binWatched = true};
        QVERIFY(keep_->setRule(kFrieren, is("without being asked") || is("when turned on") ||
                                                 is("on another change")
                                             ? KeepAheadRule{.episodes = 1}
                                             : bins));
        settle();
        QSignalSpy binned(keep_.get(), &KeepAhead::binned);
        if (is("in progress")) {
            QVERIFY(library_->markWatching(kFrieren, 1, 60'000));
        } else if (!is("unwatched") && !is("the last watched and the last by number")) {
            QVERIFY(library_->markWatched(kFrieren, 1));
        }
        settle();
        if (is("open")) {
            open_ = {first};
        } else if (is("in up next")) {
            QVERIFY(f_.database->run(
                u"INSERT INTO up_next(position, slug, number, added_at) VALUES (1, ?, 1, 0)"_s,
                {kFrieren}));
        } else if (is("with another episode in it")) {
            QVERIFY(f_.library->setEpisodeFile(kFrieren, 2, first, 100));
        } else if (is("being downloaded again")) {
            QVERIFY(f_.enqueueMany(kFrieren, {1}));
        } else if (is("brought back by hand")) {
            const auto trashed = library_->trashFiles(kFrieren, {1});
            QVERIFY(trashed);
            settle();
            QVERIFY(library_->restore(kFrieren, trashed->files));
            settle();
        } else if (is("what the bin refuses")) {
            QVERIFY(QDir(f_.root->filePath(u"bin"_s)).removeRecursively());
        }
        watch(5);
        if (is("the last watched and the last by number")) {
            watch(1); // gone back to
        } else if (is("when turned on")) {
            QVERIFY(keep_->setRule(kFrieren, bins));
            settle();
        } else if (is("on another change")) {
            QVERIFY(keep_->setRule(kFrieren, bins));
            library_->announce(kFrieren);
            settle();
            QVERIFY(library_->markWatching(kFrieren, 7, 60'000));
            settle();
            makeKeepAhead();
            library_->announce(kFrieren);
            settle();
        }
        QVERIFY(QFile::exists(first));
        QVERIFY(QFile::exists(pathOf(5)));
        QCOMPARE(binned.size(), 0);
    }
    void withoutAnyOfThoseItGoes() {
        store(1);
        store(5);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        watch(1);
        watch(5);
        QVERIFY(!QFile::exists(pathOf(1)));
        QVERIFY(QFile::exists(pathOf(5)));
    }

    void oneThatStaysDoesNotHoldBackTheRest() {
        store(1);
        store(3);
        store(5);
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 2, pathOf(1), 100)); // a double episode
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        QVERIFY(library_->markWatched(kFrieren, 1));
        QVERIFY(library_->markWatched(kFrieren, 3));
        watch(5);
        QVERIFY(QFile::exists(pathOf(1)));
        QVERIFY(!QFile::exists(pathOf(3)));
    }

    void aMarkUndoneBringsBackWhatItSentToTheBin() {
        store(1);
        store(2);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        watch(1);
        watch(2);
        QVERIFY(!QFile::exists(pathOf(1)));
        QVERIFY(library_->markUnwatched(kFrieren, 1));
        settle();
        QVERIFY(QFile::exists(pathOf(1)));
        QVERIFY(!queued().contains(1));
    }

    // From the finished transfer on disk to the bin, with the queue running.
    void theWindowMovesWithARunningQueue() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        connect(f_.manager.get(), &DownloadManager::taskCompleted, library_.get(),
                [this](qint64 id) { library_->announce(f_.manager->task(id)->slug); });
        f_.manager->setQueueRunning(true);
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        for (int finished = 0; finished < 3; ++finished) {
            QTRY_COMPARE_WITH_TIMEOUT(videos().size(), finished == 0 ? 2 : 3, kDownloadTestTimeout);
            QTRY_VERIFY_WITH_TIMEOUT(!f_.manager->activeTaskFor(kFrieren, finished + 2),
                                     kDownloadTestTimeout);
            settle();
            watch(finished + 1);
        }
        // 3 is the last watched; 4 and 5 are next.
        QTRY_COMPARE_WITH_TIMEOUT(
            videos(),
            (QStringList{QFileInfo(pathOf(3)).fileName(), QFileInfo(pathOf(4)).fileName(),
                         QFileInfo(pathOf(5)).fileName()}),
            kDownloadTestTimeout);
    }

private:
    struct Cost {
        qint64 queries = 0;
        double longest = 0; // ms
    };

    // A start with `works` series of 24 episodes, two of them on disk, that keep `ahead`.
    Cost start(int works, int ahead) {
        keep_.reset();
        QList<api::Episode> episodes;
        for (int number = 1; number <= 24; ++number) {
            episodes.append(
                {.id = QString::number(number),
                 .number = double(number),
                 .title = u"Episode %1"_s.arg(number),
                 .imageUrl = QUrl(u"https://media.example/episodes/work/%1.webp"_s.arg(number))});
        }
        for (int work = 0; work < works; ++work) {
            library::AnimeRecord anime;
            anime.slug = u"work-%1"_s.arg(work);
            anime.title = u"Work %1"_s.arg(work);
            if (!f_.library->saveSnapshot(anime) || !f_.library->setInLibrary(anime.slug, true) ||
                !f_.library->syncEpisodes(anime.slug, episodes, false)) {
                qFatal("the library was not made");
            }
            for (const double number : {1, 2}) {
                const auto path = util::downloadBasePath(f_.downloadsDir + u'/' + anime.title,
                                                         anime.title, number) +
                                  u".mp4"_s;
                FakeTransferEngine::writeBytes(path, "video");
                if (!f_.library->setEpisodeFile(anime.slug, number, path, 5)) {
                    qFatal("the library was not made");
                }
            }
        }
        if (!f_.database->run(u"UPDATE anime SET keep_ahead = ? WHERE slug LIKE 'work-%'"_s,
                              {ahead})) {
            qFatal("the library was not made");
        }
        Cost cost;
        const auto before = f_.database->statementCount();
        f_.restart();
        f_.manager->setQueueRunning(false);
        if (!QTest::qWaitFor([this] { return f_.manager->disks().ready(); },
                             kDownloadTestTimeout)) {
            qFatal("the disks were not ready");
        }
        const auto timed = [&cost](const std::function<void()>& turn) {
            QElapsedTimer timer;
            timer.start();
            turn();
            cost.longest = std::max(cost.longest, double(timer.nsecsElapsed()) / 1e6);
        };
        timed([this] { makeKeepAhead(); });
        // Until the disks are known, and ten turns in a row ask for nothing.
        for (int idle = 0; idle < 10; ++idle) {
            const auto asked = f_.database->statementCount();
            timed([] { QCoreApplication::processEvents(); });
            if (f_.database->statementCount() != asked || !f_.manager->disks().ready()) {
                idle = -1;
            }
        }
        cost.queries = qint64(f_.database->statementCount() - before);
        return cost;
    }

    // AnimeHub closes and starts again.
    void restart(bool restored = false) {
        keep_.reset();
        f_.restart();
        f_.manager->setQueueRunning(false);
        makeKeepAhead(true, restored);
        settle();
    }

    void makeKeepAhead(bool acts = true, bool restored = false) {
        keep_ = std::make_unique<KeepAhead>(KeepAhead::Services{
            .database = *f_.database,
            .library = *library_,
            .downloads = *f_.manager,
            .settings =
                [this] {
                    return DownloadSettings{.directory = f_.downloadsDir,
                                            .providers = f_.providers,
                                            .maxConcurrent = f_.maxConcurrent,
                                            .engine = f_.downloadEngine,
                                            .jdEndpoint = f_.jdEndpoint,
                                            .enqueueStartsQueue = f_.enqueueStartsQueue};
                },
            .inUse =
                [this](const QString& path) {
                    ++asked_[path];
                    return open_.contains(path);
                },
            .freeSpace = [this](const QString& folder) { return rooms_.value(folder, room_); },
            .now = [this] { return clock_.value_or(QDateTime::currentDateTime()); },
            .saveRetryInterval = f_.saveRetryInterval,
            .lookAgainInterval = look_again_,
            .turn = turn_});
        keep_->start(acts, restored);
    }

    void list(int count) {
        QList<api::Episode> episodes;
        for (int number = 1; number <= count; ++number) {
            episodes.append({.id = QString::number(number), .number = double(number)});
        }
        QVERIFY(f_.library->syncEpisodes(kFrieren, episodes, false));
    }

    // What changed is looked at from the event loop, and may change something else.
    void settle() {
        QTRY_VERIFY(f_.manager->disks().ready());
        for (int turn = 0; turn < 4; ++turn) {
            util::pool().waitForDone();
            bool done = false;
            QTimer::singleShot(0, [&done] { done = true; });
            QTRY_VERIFY(done);
        }
    }

    // The person moves the download folder with AnimeHub closed: restart() is its next start.
    void moveTo(const QString& now) {
        keep_.reset();
        const auto before = f_.downloadsDir;
        FakeDisk::move(before, now);
        QVERIFY(f_.library->relocateFiles(before, now));
        QVERIFY(f_.repository->relocate(before, now));
        f_.downloadsDir = now;
    }

    // The downloads go to `disk`, from now on.
    void onDisk(const FakeDisk& disk) {
        keep_.reset();
        f_.volumeOf = disk.volumeOf();
        f_.diskPatience = disk.patience();
        f_.downloadsDir = disk.downloads();
        restart();
    }

    [[nodiscard]] QString videoOf(const QString& slug, int number) const {
        return f_.downloadsDir + u"/%1/%2.mp4"_s.arg(slug).arg(number);
    }

    [[nodiscard]] static QStringList worksNamed(int count) {
        QStringList works;
        for (int work = 0; work < count; ++work) {
            works.append(u"work-%1"_s.arg(work));
        }
        return works;
    }

    // Each with three episodes on disk, and a rule for the next one.
    void putOnDisk(const QStringList& works) {
        for (const auto& slug : works) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = slug;
            QVERIFY(f_.library->saveSnapshot(anime) && f_.library->setInLibrary(slug, true) &&
                    f_.library->syncEpisodes(slug,
                                             {{.id = u"1"_s, .number = 1},
                                              {.id = u"2"_s, .number = 2},
                                              {.id = u"3"_s, .number = 3}},
                                             false));
            for (const int number : {1, 2, 3}) {
                const auto path = videoOf(slug, number);
                FakeTransferEngine::writeBytes(path, "video");
                QVERIFY(f_.library->setEpisodeFile(slug, number, path, 5));
            }
        }
        QVERIFY(f_.database->run(u"UPDATE anime SET keep_ahead = 1 WHERE slug LIKE 'work-%'"_s));
        restart();
    }

    // Their disk goes, and the library loses their files, as before AnimeHub knew the disks.
    void lose(FakeDisk& disk, const QStringList& works) {
        disk.unplug(u"another disk"_s);
        for (const auto& slug : works) {
            for (const double number : {1, 2, 3}) {
                QVERIFY(f_.library->clearEpisodeFile(slug, number));
            }
            library_->announce(slug);
        }
        QTRY_COMPARE_WITH_TIMEOUT(refused().size(), 3 * works.size(), kDownloadTestTimeout);
        settle();
    }

    // The disks AnimeHub knows, each with its folder.
    [[nodiscard]] QStringList volumes() const {
        QStringList names;
        auto rows = f_.database->run(
            u"SELECT substr(name, 8) FROM maintenance WHERE name LIKE 'volume/%' ORDER BY name"_s);
        while (rows && rows->next()) {
            names.append(rows->value(0).toString());
        }
        return names;
    }

    [[nodiscard]] static QStringList everythingIn(const QString& folder) {
        QStringList names;
        QDirIterator it(folder, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            names.append(it.next());
        }
        names.sort();
        return names;
    }

    [[nodiscard]] QString pathOf(double number) const {
        return f_.episodePath(kFrieren, number) + u".mp4"_s;
    }

    void store(double number, qint64 size = 100, QString path = {}) {
        path = path.isEmpty() ? pathOf(number) : path;
        FakeTransferEngine::writeBytes(path, QByteArray(size, 'v'));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, number, path, size));
        library_->announce(kFrieren);
        settle();
    }

    void watch(double number) {
        QVERIFY(library_->markWatched(kFrieren, number));
        settle();
    }

    // What the look after a mark by hand sent to the bin, once its disks have answered.
    std::optional<BinnedEpisodes> lookNow(const QString& slug) {
        std::optional<std::optional<BinnedEpisodes>> told;
        keep_->lookNow(slug, [&told](const auto& gone) { told = gone; });
        [&] { QTRY_VERIFY(told); }();
        return told.value_or(std::nullopt);
    }

    [[nodiscard]] QList<double> queued() const {
        QList<double> numbers;
        for (const auto& task : f_.manager->tasks()) {
            if (task.slug == kFrieren && task.state != TaskState::Cancelled &&
                task.state != TaskState::Completed) {
                numbers.append(task.number);
            }
        }
        std::ranges::sort(numbers);
        return numbers;
    }

    [[nodiscard]] qint64 taskId(double number) const {
        const auto task = f_.taskFor(kFrieren, number);
        return task ? task->id : 0;
    }

    [[nodiscard]] QStringList refused() const {
        QStringList names;
        auto rows = f_.database->run(
            u"SELECT name FROM maintenance WHERE name LIKE 'keep%' ORDER BY name"_s);
        while (rows && rows->next()) {
            // Not the switch, nor the notices to give.
            if (!rows->value(0).toString().startsWith(u"keep_ahead.bin")) {
                names.append(rows->value(0).toString());
            }
        }
        return names;
    }

    [[nodiscard]] QStringList videos() const {
        const auto folder = QFileInfo(pathOf(1)).absolutePath();
        return QDir(folder).entryList({u"*.mp4"_s}, QDir::Files, QDir::Name);
    }
};

QTEST_GUILESS_MAIN(KeepAheadTest)
#include "keep_ahead_test.moc"
