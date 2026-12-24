#include "download_test_support.h"
#include "downloads/keep_ahead.h"

#include <QSignalSpy>
#include <QTest>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;
using library::WatchState;

// "Descargar los próximos episodios" of Frieren, twelve episodes, with a queue that is paused
// (what is queued stays there) unless a test lets it run. The bin is a folder of the test.
class KeepAheadTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;
    std::unique_ptr<library::LibraryService> library_;
    std::unique_ptr<KeepAhead> keep_;
    QStringList open_; // the files another program has open
    qint64 room_ = 0;

private slots:
    void init() {
        f_.init();
        open_.clear();
        room_ = 1LL << 40;
        QDir().mkpath(f_.root->filePath(u"bin"_s));
        library_ = std::make_unique<library::LibraryService>(
            *f_.library, *f_.api, nullptr,
            [this](const QString& path) -> std::optional<QString> {
                const auto bin = f_.root->filePath(u"bin/"_s + QFileInfo(path).fileName());
                return QFile::rename(path, bin) ? std::optional(bin) : std::nullopt;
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
        QCOMPARE(queued(), (QList<double>{1})); // starting queues nothing
        watch(1);
        QCOMPARE(queued(), (QList<double>{1, 3, 4}));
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

    void theSeriesOwnAudioIsAskedFor() {
        QVERIFY(f_.database->run(u"UPDATE anime SET audio = 'DUB' WHERE slug = ?"_s, {kFrieren}));
        QVERIFY(keep_->setRule(kFrieren, {.episodes = 1}));
        settle();
        QCOMPARE(f_.manager->task(taskId(1))->audio, api::Audio::Dub);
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
    void makeKeepAhead(bool acts = true) {
        keep_ = std::make_unique<KeepAhead>(KeepAhead::Services{
            .database = *f_.database,
            .library = *library_,
            .downloads = *f_.manager,
            .settings =
                [this] {
                    return DownloadSettings{.directory = f_.downloadsDir,
                                            .providers = f_.providers,
                                            .maxConcurrent = f_.maxConcurrent};
                },
            .inUse = [this](const QString& path) { return open_.contains(path); },
            .freeSpace = [this](const QString&) { return room_; }});
        keep_->start(acts);
    }

    void list(int count) {
        QList<api::Episode> episodes;
        for (int number = 1; number <= count; ++number) {
            episodes.append({.id = QString::number(number), .number = double(number)});
        }
        QVERIFY(f_.library->syncEpisodes(kFrieren, episodes, false));
    }

    // What changed is looked at from the event loop, and may change something else.
    static void settle() {
        for (int turn = 0; turn < 4; ++turn) {
            bool done = false;
            QTimer::singleShot(0, [&done] { done = true; });
            QTRY_VERIFY(done);
        }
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
            if (!rows->value(0).toString().startsWith(u"keep_ahead.bin/")) {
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
