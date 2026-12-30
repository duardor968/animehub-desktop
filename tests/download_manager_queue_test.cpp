#include "download_test_support.h"
#include "library_dump.h"

#include <QSignalSpy>
#include <QTest>
#include <QTimeZone>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

// Fast in-memory DownloadManager suite covering queue order, concurrency, forced mode, schedule,
// batched transactions, restart/recovery, and unified queue pause semantics.
class DownloadManagerQueueTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;
    std::function<qint64()> room_;

    // Every episode of every work is one file of `size` bytes in Pixeldrain.
    void servePixeldrain(qsizetype size) {
        f_.server->json("/api/file/pd1/info",
                        "{\"name\":\"ep.mp4\",\"size\":" + QByteArray::number(size) + '}');
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            f_.resolveTo(
                resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/pd1")}}), slug);
        }
    }

private slots:
    void init() {
        f_.init();
    }

    void cleanup() {
        f_.cleanup();
    }

    void defaultPathsKeepWorkIdentityAndReadableEpisodeNames() {
        const auto root = QStringLiteral("D:/Multimedia/Anime");
        const auto title = QStringLiteral("Kaguya-sama wa Kokurasetai: Ultra Romantic");
        const auto folder = root + u'/' + util::workFolderName(title, 2022, u"kaguya"_s, 0);
        QCOMPARE(folder, root + QStringLiteral("/Kaguya-sama wa Kokurasetai Ultra Romantic"));
        const auto first = util::downloadBasePath(folder, title, 1);
        QCOMPARE(first, folder + QStringLiteral("/Kaguya-sama wa Kokurasetai Ultra Romantic - 01"));
        QVERIFY(util::downloadBasePath(folder, title, 1.5).endsWith(QStringLiteral(" - 01.5")));
        QCOMPARE(util::workFolderName(title, 2022, u"kaguya"_s, 1),
                 QStringLiteral("Kaguya-sama wa Kokurasetai Ultra Romantic (2022)"));
        const auto suffixed = util::workFolderName(title, 2022, u"kaguya"_s, 2);
        QVERIFY(suffixed.startsWith(QStringLiteral("Kaguya-sama wa Kokurasetai Ultra Romantic "
                                                   "(2022) [")));
        QVERIFY(suffixed != util::workFolderName(title, 2022, u"kaguya-2"_s, 2));
        QCOMPARE(suffixed, util::workFolderName(title, 2022, u"kaguya"_s, 2)); // stable
        QVERIFY(util::workFolderName(title, std::nullopt, u"kaguya"_s, 1).endsWith(u']'));
        const auto long_title = QString(240, u'B');
        for (int attempt = 0; attempt < 3; ++attempt)
            QVERIFY(util::workFolderName(long_title, 2024, u"b"_s, attempt).size() <= 80);
        const auto long_path = util::downloadBasePath(
            root + u'/' + util::workFolderName(long_title, 2024, u"b"_s, 2), long_title, 123.5);
        QVERIFY(long_path.size() + QStringLiteral(".webm.mega.aria2").size() < 260);
        QVERIFY(QFileInfo(long_path).fileName().size() <= 120);
        QCOMPARE(util::workFolderName(QStringLiteral("con"), std::nullopt, u"con"_s, 0),
                 QStringLiteral("_con"));
        QCOMPARE(util::workFolderName(QStringLiteral(" ?. "), std::nullopt, u"x"_s, 0),
                 QStringLiteral("Anime"));
        QCOMPARE(util::workFolderName(QStringLiteral("Muri Muri! (※Muri ja Nakatta!?)"),
                                      std::nullopt, u"m"_s, 0),
                 QStringLiteral("Muri Muri! (※Muri ja Nakatta!)"));
        QCOMPARE(util::workFolderName(QStringLiteral("Kyouran Reijou Nia Liston Byoujaku Reijou "
                                                     "ni Tensei shita Kamigoroshi no Bujin no "
                                                     "Karei naru Musouroku"),
                                      std::nullopt, u"k"_s, 0),
                 QStringLiteral("Kyouran Reijou Nia Liston Byoujaku Reijou ni Tensei shita "
                                "Kamigoroshi no Bujin"));
        QCOMPARE(util::legacyWorkFolderName(u"kaguya-sama"_s), u"kaguya-sama"_s);
        QVERIFY(util::legacyWorkFolderName(u"con"_s).startsWith(QStringLiteral("_con~")));
        QVERIFY(util::legacyWorkFolderName(u"a:b"_s) != util::legacyWorkFolderName(u"a?b"_s));
    }

    void readOnlyStartupLoadsQueueWithoutWorkersOrFileMutations() {
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        f_.manager.reset();
        f_.engine.reset();
        auto seed =
            f_.repository->create(kFrieren, 1, titleOf(kFrieren), api::Audio::Sub,
                                  TaskOrigin::Manual, f_.root->filePath(QStringLiteral("keep")));
        QVERIFY(seed);
        seed->state = TaskState::Failed;
        QVERIFY(f_.repository->save(*seed));
        QFile partial(seed->targetPath + QStringLiteral(".part"));
        QVERIFY(partial.open(QIODevice::WriteOnly));
        partial.write("keep");
        partial.close();
        f_.makeManager(false);
        QCOMPARE(f_.taskOf(seed->id)->state, TaskState::Failed);
        f_.manager->retry(seed->id);
        f_.manager->removeAll({seed->id});
        f_.manager->cancel(seed->id);
        f_.manager->reorder({kFrieren});
        QVERIFY(!f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual));
        QCoreApplication::processEvents();
        QVERIFY(!f_.engine->isReady());
        QCOMPARE(f_.engine->startCount(), 0);
        QVERIFY(QFileInfo::exists(partial.fileName()));
        QCOMPARE(f_.taskOf(seed->id)->state, TaskState::Failed);
        QCOMPARE(f_.server->requests().size(), 0);
        QCOMPARE((**f_.repository->task(seed->id)).state, TaskState::Failed);
    }

    void remoteReplaySurvivesCancellationAndQueueCleanup() {
        const auto request = QStringLiteral("remote-fixture-request");
        DownloadSettings pinned{.directory = f_.root->filePath(QStringLiteral("Pinned")),
                                .jdEndpoint = f_.server->url()};
        const auto first = f_.manager->enqueueMany(kFrieren, {1, 2}, titleOf(kFrieren),
                                                   TaskOrigin::Manual, request, pinned);
        QVERIFY(first);
        QCOMPARE(first->added, 2);
        QCOMPARE(first->taskIds.size(), 2);
        for (const auto id : first->taskIds)
            f_.manager->cancel(id);
        f_.manager->removeAll(f_.finishedIds());
        QVERIFY(f_.manager->tasks().isEmpty());
        pinned.directory = f_.root->filePath(QStringLiteral("Changed"));
        pinned.engine = DownloadEngine::JDownloaderLocal;
        pinned.audio = api::Audio::Dub; // replay after restart must retain the accepted SUB job
        const auto replay = f_.manager->enqueueMany(kFrieren, {1, 2}, titleOf(kFrieren),
                                                    TaskOrigin::Manual, request, pinned);
        QVERIFY(replay);
        QCOMPARE(replay->added, 0);
        QCOMPARE(replay->restarted, 0);
        QCOMPARE(replay->taskIds, first->taskIds);
        QVERIFY(f_.manager->tasks().isEmpty());
    }

    void remoteCompletionReplayKeepsPinnedNativeDestination() {
        f_.serveMegaApi();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        const auto request = QStringLiteral("remote-completed-fixture");
        DownloadSettings pinned{.directory = f_.root->filePath(QStringLiteral("RemotePinned")),
                                .jdEndpoint = f_.server->url()};
        const auto first = f_.manager->enqueueMany(kFrieren, {1}, titleOf(kFrieren),
                                                   TaskOrigin::Manual, request, pinned);
        QVERIFY(first);
        QCOMPARE(first->taskIds.size(), 1);
        const auto id = first->taskIds.first();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        const auto original = f_.taskOf(id)->targetPath;
        QVERIFY(original.startsWith(pinned.directory));
        QCOMPARE(f_.taskOf(id)->remoteRequestId, request);
        pinned.engine = DownloadEngine::JDownloaderLocal;
        pinned.directory = f_.root->filePath(QStringLiteral("Changed"));
        const auto replay = f_.manager->enqueueMany(kFrieren, {1}, titleOf(kFrieren),
                                                    TaskOrigin::Manual, request, pinned);
        QVERIFY(replay);
        QCOMPARE(replay->added, 0);
        QCOMPARE(replay->taskIds, first->taskIds);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Completed);
        QCOMPARE(f_.taskOf(id)->targetPath, original);
        QCOMPARE(f_.taskOf(id)->engine, DownloadEngine::Native);
        QCOMPARE(f_.megaCalls, 1);
    }

    void finishesATransferThatCompletedWhileClosed() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        const auto folder = f_.downloadsDir + QStringLiteral("/Sousou no Frieren");
        QVERIFY(QDir().mkpath(folder));
        auto created = f_.repository->create(
            kFrieren, 1, titleOf(kFrieren), api::Audio::Sub, TaskOrigin::Manual,
            folder + QStringLiteral("/Sousou no Frieren - 01.mp4"));
        QVERIFY(created);
        created->provider = api::Provider::Mega;
        created->sourceId = QStringLiteral("STRBjZya");
        QVERIFY(f_.repository->save(*created));
        FakeTransferEngine::writeBytes(created->targetPath + QStringLiteral(".mega"),
                                       megaEncrypted());

        f_.restart();
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kDownloadTestTimeout);
        QCOMPARE(f_.engine->addCount(), 0);
        QCOMPARE(sha256File(created->targetPath), megaVectors().value(u"plainSha256").toString());
    }

    // The same of one added for later: it is no longer held.
    void whatIsHeldAndTurnsOutWholeIsFinished() {
        servePixeldrain(64);
        f_.enqueueStartsQueue = false;
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        auto task = *f_.taskFor(kFrieren, 1);
        QVERIFY(task.held);
        task.targetPath += QStringLiteral(".mp4");
        task.bytesTotal = 64;
        QVERIFY(f_.repository->save(task));
        FakeTransferEngine::writeBytes(task.targetPath, QByteArray(64, 'v'));
        QFile video(task.targetPath);
        QVERIFY(video.open(QIODevice::ReadWrite));
        QVERIFY(video.setFileTime(task.createdAt.addSecs(1), QFile::FileModificationTime));
        video.close();
        f_.restart();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(task.id)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->heldCount(), 0);
    }

    void downloadsAgainWhenTheFileIsCorrupt() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        auto broken = megaEncrypted();
        broken[1000] = static_cast<char>(broken[1000] ^ 0x5a);
        f_.engine->setAutoComplete(broken);
        QSignalSpy failed(f_.manager.get(), &DownloadManager::taskFailed);
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::Integrity);
        QCOMPARE(f_.megaCalls, 3);
        QVERIFY(!QFileInfo::exists(f_.taskOf(id)->targetPath));
    }

    void refusesADuplicateAndKeepsTheQueueAcrossRestarts() {
        f_.resolveTo(resolution({}));
        const auto first = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto second = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QCOMPARE(*first, *second);
        QCOMPARE(f_.repository->all()->size(), 1);
    }

    void runsTheQueueSeriesBySeriesInEpisodeOrder() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.serveMegaApi();
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        const auto frieren = f_.enqueueMany(kFrieren, {3, 1, 2, 1});
        QVERIFY(frieren);
        QCOMPARE(frieren->added, 3);
        QCOMPARE(frieren->restarted, 0);
        QVERIFY(f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual));
        QCOMPARE(f_.enqueueMany(kFrieren, {4})->added, 1);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 5, kDownloadTestTimeout);
        QCOMPARE(f_.resolved(),
                 (QList<Episode>{
                     {kFrieren, 1}, {kFrieren, 2}, {kFrieren, 3}, {kFrieren, 4}, {kBebop, 1}}));
        for (const auto& task : f_.manager->tasks()) {
            QCOMPARE(sha256File(task.targetPath), megaVectors().value(u"plainSha256").toString());
        }
    }

    void queueingNeverStopsARunningTransfer() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        const auto running =
            *f_.manager->enqueue(kFrieren, 5, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(running)->state == TaskState::Downloading &&
                                     f_.taskOf(running)->bytesDone > 0,
                                 kDownloadTestTimeout);
        QCOMPARE(f_.enqueueMany(kFrieren, {1, 2})->added, 2);
        QCOMPARE(f_.enqueueMany(kBebop, {1})->added, 1);
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskOf(running)->state, TaskState::Downloading);
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Queued);
        QCOMPARE(f_.listed(),
                 (QList<Episode>{{kFrieren, 1}, {kFrieren, 2}, {kFrieren, 5}, {kBebop, 1}}));
        QCOMPARE(f_.engine->addCount(), 1);
    }

    void reordersTheSeriesAndKeepsTheOrderAcrossRestarts() {
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QVERIFY(f_.enqueueMany(kDandadan, {2, 1}));
        f_.manager->pauseAll();
        QCOMPARE(f_.listed(),
                 (QList<Episode>{
                     {kFrieren, 1}, {kFrieren, 2}, {kBebop, 1}, {kDandadan, 1}, {kDandadan, 2}}));
        f_.manager->reorder({kDandadan, QStringLiteral("unknown"), kFrieren});
        const QList<Episode> reordered{
            {kDandadan, 1}, {kDandadan, 2}, {kFrieren, 1}, {kFrieren, 2}, {kBebop, 1}};
        QCOMPARE(f_.listed(), reordered);
        f_.restart();
        QCOMPARE(f_.listed(), reordered);
        QVERIFY(f_.manager->enqueueMany(QStringLiteral("another"), {1}, QStringLiteral("Another"),
                                        TaskOrigin::Manual));
        QVERIFY(f_.enqueueMany(kFrieren, {3}));
        f_.manager->pauseAll();
        QCOMPARE(f_.listed(), (QList<Episode>{{kDandadan, 1},
                                              {kDandadan, 2},
                                              {kFrieren, 1},
                                              {kFrieren, 2},
                                              {kFrieren, 3},
                                              {kBebop, 1},
                                              {QStringLiteral("another"), 1}}));
    }

    void keepsTheSeriesTogetherInAQueueFromAnEarlierVersion() {
        qint64 order = 0;
        for (const auto& [slug, number] :
             QList<Episode>{{kFrieren, 1}, {kBebop, 1}, {kFrieren, 5}}) {
            auto task = f_.repository->create(
                slug, number, titleOf(slug), api::Audio::Sub, TaskOrigin::Manual,
                f_.downloadsDir + QStringLiteral("/%1 - %2").arg(slug).arg(number));
            QVERIFY(task);
            task->state = TaskState::Paused;
            task->queueOrder = ++order;
            QVERIFY(f_.repository->save(*task));
        }
        f_.restart();
        f_.manager->cancel(f_.taskFor(kFrieren, 1)->id);
        QCOMPARE(f_.listed(), (QList<Episode>{{kFrieren, 5}, {kBebop, 1}, {kFrieren, 1}}));
    }

    void pausesAndResumesASeries() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        QCOMPARE(f_.enqueueMany(kFrieren, {1, 2, 3})->added, 3);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->bytesDone > 0 &&
                                     f_.taskFor(kFrieren, 2)->bytesDone > 0,
                                 kDownloadTestTimeout);
        f_.manager->pauseSeries(kFrieren);
        for (const auto& task : f_.manager->tasks()) {
            QCOMPARE(task.state, TaskState::Paused);
        }
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskFor(kFrieren, 3)->state, TaskState::Paused);
        QVERIFY(!f_.resolved().contains(Episode{kFrieren, 3}));

        // Complete the two paused transfers once resumed, and auto-complete #3 on add.
        f_.engine->setAutoComplete(megaEncrypted());
        f_.manager->resumeSeries(kFrieren);
        for (const auto& entry : f_.engine->entries()) {
            f_.engine->complete(entry.gid, megaEncrypted());
        }
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, kDownloadTestTimeout);
        for (const auto& task : f_.manager->tasks()) {
            QCOMPARE(sha256File(task.targetPath), megaVectors().value(u"plainSha256").toString());
        }
    }

    void resumingAllLeavesWhatWasPausedOnItsOwn() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        f_.manager->pauseSeries(kBebop);
        f_.manager->pauseAll();
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Paused);

        f_.restart();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        f_.manager->resumeAll();
        QVERIFY(f_.taskFor(kFrieren, 1)->state != TaskState::Paused);
        QCOMPARE(f_.taskFor(kBebop, 1)->state, TaskState::Paused);

        f_.manager->resumeAll();
        QVERIFY(f_.taskFor(kBebop, 1)->state != TaskState::Paused);
    }

    void retriesTheFailedEpisodesOfASeries() {
        f_.resolveTo(resolution({}));
        f_.resolveTo(resolution({}), kBebop);
        QSignalSpy failed(f_.manager.get(), &DownloadManager::taskFailed);
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 3, kDownloadTestTimeout);

        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.serveMegaApi();
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        f_.manager->retryFailed(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 2, kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Completed);
        QCOMPARE(f_.taskFor(kFrieren, 2)->state, TaskState::Completed);
        QCOMPARE(f_.taskFor(kBebop, 1)->state, TaskState::Failed);

        const auto again = f_.enqueueMany(kBebop, {1, 2});
        QCOMPARE(again->added, 1);
        QCOMPARE(again->restarted, 1);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 4, kDownloadTestTimeout);
    }

    void cancellingASeriesRemovesItsPartialFilesOnly() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->bytesDone > 0, kDownloadTestTimeout);
        f_.manager->reorder({kBebop, kFrieren});
        f_.manager->pause(f_.taskFor(kFrieren, 1)->id);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->bytesDone > 0, kDownloadTestTimeout);
        const auto frieren_folder = QDir(f_.downloadsDir).filePath(titleOf(kFrieren));
        QVERIFY(!leftovers(frieren_folder).isEmpty());

        f_.manager->cancelSeries(kFrieren);
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Cancelled);
        QCOMPARE(f_.taskFor(kFrieren, 2)->state, TaskState::Cancelled);
        QTRY_VERIFY_WITH_TIMEOUT(leftovers(frieren_folder).isEmpty(), kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kBebop, 1)->state, TaskState::Downloading);
        QVERIFY(!leftovers(QDir(f_.downloadsDir).filePath(titleOf(kBebop))).isEmpty());
    }

    void forgetsTheFinishedRowsOfASeries() {
        const auto folder = f_.downloadsDir + QStringLiteral("/Sousou no Frieren");
        QVERIFY(QDir().mkpath(folder));
        const auto seed = [&](const QString& slug, double number, TaskState state) {
            auto task = f_.repository->create(
                slug, number, titleOf(slug), api::Audio::Sub, TaskOrigin::Manual,
                folder + QStringLiteral("/%1 - %2.mp4").arg(slug).arg(number));
            task->state = state;
            task->finishedAt = QDateTime::currentDateTimeUtc();
            QVERIFY(f_.repository->save(*task));
        };
        seed(kFrieren, 1, TaskState::Completed);
        seed(kFrieren, 2, TaskState::Cancelled);
        seed(kFrieren, 3, TaskState::Failed);
        seed(kFrieren, 4, TaskState::Paused);
        seed(kBebop, 1, TaskState::Completed);
        const auto completed_file = folder + QStringLiteral("/sousou-no-frieren - 1.mp4");
        const auto failed_partial = folder + QStringLiteral("/sousou-no-frieren - 3.mp4.mega");
        for (const auto& path : {completed_file, failed_partial}) {
            FakeTransferEngine::writeBytes(path, QByteArrayLiteral("x"));
        }
        f_.restart();

        f_.manager->removeAll(f_.finishedIds(kFrieren));
        QCOMPARE(f_.listed(), (QList<Episode>{{kFrieren, 4}, {kBebop, 1}}));
        QCOMPARE(f_.repository->all()->size(), 2);
        QTRY_VERIFY(!QFileInfo::exists(failed_partial));
        QVERIFY(QFileInfo::exists(completed_file));
    }

    void resumingMultiplePausedTasksRespectsMaxConcurrent() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        const auto enqueued = f_.enqueueMany(kFrieren, {1, 2, 3});
        QVERIFY(enqueued);
        QCOMPARE(enqueued->added, 3);

        QHash<double, QString> gids;
        for (const double number : {1.0, 2.0, 3.0}) {
            QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, number)->state ==
                                             TaskState::Downloading &&
                                         f_.taskFor(kFrieren, number)->bytesDone > 0,
                                     kDownloadTestTimeout);
            const auto active = f_.engine->activeGids();
            QCOMPARE(active.size(), 1);
            gids.insert(number, active.first());
            f_.manager->pause(f_.taskFor(kFrieren, number)->id);
            QCOMPARE(f_.taskFor(kFrieren, number)->state, TaskState::Paused);
        }
        QCOMPARE(f_.engine->pausedGids().size(), 3);

        int peak_running = 0;
        const auto count_running = [this] {
            int active = 0;
            for (const auto& task : f_.manager->tasks()) {
                if (task.state == TaskState::Resolving || task.state == TaskState::Downloading ||
                    task.state == TaskState::Verifying) {
                    ++active;
                }
            }
            return active;
        };
        QObject guard;
        connect(f_.manager.get(), &DownloadManager::taskChanged, &guard,
                [&] { peak_running = std::max(peak_running, count_running()); });

        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        f_.manager->resumeSeries(kFrieren);
        peak_running = std::max(peak_running, count_running());
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Downloading);
        QCOMPARE(f_.taskFor(kFrieren, 2)->state, TaskState::Queued);
        QCOMPARE(f_.taskFor(kFrieren, 3)->state, TaskState::Queued);

        // Complete each unpaused gid in turn as DownloadManager promotes the next Queued episode.
        f_.engine->complete(gids[1.0], megaEncrypted());
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state, TaskState::Downloading,
                                  kDownloadTestTimeout);
        f_.engine->complete(gids[2.0], megaEncrypted());
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 3)->state, TaskState::Downloading,
                                  kDownloadTestTimeout);
        f_.engine->complete(gids[3.0], megaEncrypted());
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, kDownloadTestTimeout);

        QCOMPARE(peak_running, 1);
        QCOMPARE(f_.resolved().size(), 3);
        QCOMPARE(f_.engine->addCount(), 3);
        for (const auto& task : f_.manager->tasks()) {
            QCOMPARE(task.state, TaskState::Completed);
            QCOMPARE(sha256File(task.targetPath), megaVectors().value(u"plainSha256").toString());
        }
    }

    void raisingMaxConcurrentStartsWaitingTaskWithoutStoppingRunningOnLower() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        const auto enqueued = f_.enqueueMany(kFrieren, {1, 2});
        QVERIFY(enqueued);
        QCOMPARE(enqueued->added, 2);

        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->state == TaskState::Downloading &&
                                     f_.taskFor(kFrieren, 1)->bytesDone > 0,
                                 kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kFrieren, 2)->state, TaskState::Queued);

        f_.maxConcurrent = 2;
        f_.manager->reconcileConcurrency();
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state == TaskState::Downloading &&
                                     f_.taskFor(kFrieren, 2)->bytesDone > 0,
                                 kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Downloading);

        // Lowering maxConcurrent must never stop already-running transfers.
        f_.maxConcurrent = 1;
        f_.manager->reconcileConcurrency();
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Downloading);
        QCOMPARE(f_.taskFor(kFrieren, 2)->state, TaskState::Downloading);
        QCOMPARE(f_.engine->pauseCount(), 0);
    }

    void reEnqueuingCompletedEpisodeReplacesStaleCompletedRow() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        const auto first = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(first);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*first)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QVERIFY(QFile::remove(f_.taskOf(*first)->targetPath));

        const auto second_batch = f_.enqueueMany(kFrieren, {1});
        QVERIFY(second_batch);
        QCOMPARE(second_batch->added, 1);
        QVERIFY(!f_.taskOf(*first));
        QCOMPARE(f_.manager->tasks().size(), 1);
        QCOMPARE(f_.repository->all()->size(), 1);
        const auto second_id = f_.manager->tasks().first().id;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(second_id)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->tasks().size(), 1);
        QCOMPARE(f_.repository->all()->size(), 1);
        QCOMPARE(sha256File(f_.taskOf(second_id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());

        QVERIFY(QFile::remove(f_.taskOf(second_id)->targetPath));
        const auto third = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(third);
        QVERIFY(*third != second_id);
        QVERIFY(!f_.taskOf(second_id));
        QCOMPARE(f_.manager->tasks().size(), 1);
        QCOMPARE(f_.repository->all()->size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*third)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->tasks().size(), 1);
        QCOMPARE(f_.repository->all()->size(), 1);
    }

    // One left for later goes in as a new one: by its number, after the order given by hand.
    void whatWasHeldEntersInItsPlace() {
        f_.manager->setQueueRunning(false);
        QVERIFY(f_.enqueueMany(kFrieren, {3, 5}));
        f_.manager->reorderEpisodes(kFrieren,
                                    {f_.taskFor(kFrieren, 5)->id, f_.taskFor(kFrieren, 3)->id});
        QVERIFY(f_.manager->enqueueMany(kFrieren, {2}, titleOf(kFrieren), TaskOrigin::Manual, {},
                                        std::nullopt, EnqueuePolicy::EnqueueOnly));
        QVERIFY(f_.taskFor(kFrieren, 2)->held);
        QVERIFY(f_.enqueueMany(kFrieren, {2, 4}));
        QList<double> line;
        for (const auto& task : f_.manager->tasks()) {
            line.append(task.number);
        }
        QCOMPARE(line, (QList<double>{5, 3, 2, 4}));
    }

    void enqueueOnlyAndAutostartOffHoldWhatIsAddedWithTheQueueRunning() {
        const QByteArray payload(16 * 1024, 'A');
        const auto expected_sha = QString::fromLatin1(
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
        servePixeldrain(payload.size());
        f_.engine->setAutoComplete(payload);

        const auto ep1 = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual,
                                             EnqueuePolicy::EnqueueOnly);
        QVERIFY(ep1);
        const auto batch =
            f_.manager->enqueueMany(kFrieren, {2, 3}, titleOf(kFrieren), TaskOrigin::Manual, {},
                                    std::nullopt, EnqueuePolicy::EnqueueOnly);
        QVERIFY(batch);
        QCOMPARE(batch->added, 2);
        QVERIFY(!batch->started);
        QVERIFY(f_.manager->queueRunning());
        QCoreApplication::processEvents();
        for (const double number : {1.0, 2.0, 3.0}) {
            QCOMPARE(f_.taskFor(kFrieren, number)->state, TaskState::Paused);
            QVERIFY(f_.taskFor(kFrieren, number)->held);
            QVERIFY(!f_.taskFor(kFrieren, number)->forced);
        }
        QCOMPARE(f_.manager->heldCount(), 3);
        QCOMPARE(f_.resolved().size(), 0);

        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        f_.manager->resumeAll(); // the queue's: not what waits out of it
        QVERIFY(f_.manager->queueRunning());
        QCOMPARE(f_.manager->heldCount(), 3);
        f_.manager->release(heldIds());
        QCOMPARE(f_.manager->heldCount(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, kDownloadTestTimeout);
        for (const double number : {1.0, 2.0, 3.0}) {
            QCOMPARE(sha256File(f_.taskFor(kFrieren, number)->targetPath), expected_sha);
        }

        f_.enqueueStartsQueue = false;
        const auto b1 = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual,
                                            EnqueuePolicy::FollowSettings);
        const auto b2 = f_.manager->enqueue(kBebop, 2, titleOf(kBebop), TaskOrigin::Manual,
                                            EnqueuePolicy::FollowSettings);
        QVERIFY(b1 && b2);
        QVERIFY(f_.manager->queueRunning());
        QCoreApplication::processEvents();
        QVERIFY(f_.taskOf(*b1)->held);
        QVERIFY(f_.taskOf(*b2)->held);
        QCOMPARE(f_.resolved().size(), 3);

        f_.manager->forceTask(*b1);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*b1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QVERIFY(!f_.taskOf(*b1)->forced);
        QCoreApplication::processEvents();
        QVERIFY(f_.taskOf(*b2)->held);

        f_.manager->resume(*b2);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*b2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
    }

    // Whatever the queue is doing, adding leaves it doing it, and what waited goes on at its time.
    // With the switch off only what is added is held. (With JDownloader: see its suite.)
    void addingNeverTouchesTheQueue_data() {
        QTest::addColumn<QString>("queue");
        QTest::addColumn<bool>("starts");
        for (const auto* queue : {"idle", "one downloading", "only a retry", "only a forced one",
                                  "paused", "out of hours"}) {
            for (const bool starts : {true, false}) {
                QTest::addRow("%s, %s", queue, starts ? "on" : "off")
                    << QString::fromLatin1(queue) << starts;
            }
        }
    }
    void addingNeverTouchesTheQueue() {
        QFETCH(QString, queue);
        QFETCH(bool, starts);
        const auto tz = QTimeZone::fromSecondsAheadOfUtc(2 * 3600);
        auto now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(22, 0), tz);
        f_.nowLocal = [now] { return *now; };
        f_.nowUtc = [now] { return now->toUTC(); };
        if (queue == u"out of hours") {
            f_.schedule = {.mode = ScheduleMode::Window,
                           .startMinute = 23 * 60,
                           .endMinute = 7 * 60,
                           .daysMask = kAllDaysMask};
        }
        f_.restart();
        servePixeldrain(64 * 1024);
        f_.engine->setAutoHold(32 * 1024, 64 * 1024);
        if (queue == u"only a retry") {
            f_.server->route("POST", "/api/v1/anime/" + kBebop.toLatin1() + "/downloads/resolve",
                             [](const auto&) { return HttpTestServer::Response{.status = 503}; });
        } else if (queue == u"paused") {
            f_.manager->setQueueRunning(false);
        }
        const auto stateOf = [this](const QString& slug, double number) {
            return f_.taskFor(slug, number)->state;
        };
        auto was = TaskState::Queued;
        if (queue != u"idle") {
            QVERIFY(f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual,
                                        queue == u"only a forced one"
                                            ? EnqueuePolicy::Force
                                            : EnqueuePolicy::FollowSettings));
            if (queue == u"only a retry") {
                was = TaskState::Waiting;
            } else if (queue != u"paused" && queue != u"out of hours") {
                was = TaskState::Downloading;
            }
            QTRY_COMPARE_WITH_TIMEOUT(stateOf(kBebop, 1), was, kDownloadTestTimeout);
        }

        f_.enqueueStartsQueue = starts;
        const bool running = f_.manager->queueRunning();
        const bool blocked = f_.manager->scheduleBlocked();
        QCOMPARE(running, queue != u"paused");
        QCOMPARE(blocked, queue == u"out of hours");
        QSignalSpy told(f_.manager.get(), &DownloadManager::queueStateChanged);
        const auto batch = f_.enqueueMany(kFrieren, {1, 2});
        QVERIFY(f_.manager->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual));
        QCOMPARE(f_.manager->queueRunning(), running);
        QCOMPARE(f_.manager->scheduleBlocked(), blocked);
        QCOMPARE(told.size(), 0); // what the app saves for the next start
        QCOMPARE(batch->added, 2);
        QCOMPARE(batch->started, starts && running && !blocked);
        QCOMPARE(f_.manager->heldCount(), starts ? 0 : 3);
        for (const double number : {1, 2, 3}) {
            const auto task = f_.taskFor(kFrieren, number);
            QCOMPARE(task->held, !starts);
            QCOMPARE(task->state == TaskState::Paused, !starts);
            QVERIFY(!task->pausedWithAll);
        }
        if (queue != u"idle") {
            QCOMPARE(stateOf(kBebop, 1), was);
        }
        // On, it takes the free places, and none while the queue is stopped.
        const int places = !starts || !running || blocked                                 ? 0
                           : queue == u"one downloading" || queue == u"only a forced one" ? 1
                                                                                          : 2;
        const auto moving = [&] {
            return std::ranges::count_if(std::array{1.0, 2.0, 3.0}, [&](double number) {
                return stateOf(kFrieren, number) == TaskState::Downloading;
            });
        };
        QTRY_COMPARE_WITH_TIMEOUT(moving(), places, kDownloadTestTimeout);

        // What waited goes on when it would have.
        if (queue == u"only a retry") {
            servePixeldrain(64 * 1024);
            *now = now->addDays(1);
            f_.maxConcurrent = 3; // the new ones may have both places
            f_.manager->evaluateSchedule();
        } else if (queue == u"paused") {
            f_.manager->setQueueRunning(true);
        } else if (queue == u"out of hours") {
            now->setTime(QTime(23, 0));
            f_.manager->evaluateSchedule();
            QVERIFY(!f_.manager->scheduleBlocked());
        }
        if (queue != u"idle") {
            QTRY_COMPARE_WITH_TIMEOUT(stateOf(kBebop, 1), TaskState::Downloading,
                                      kDownloadTestTimeout);
        }
        QCOMPARE(f_.manager->heldCount(), starts ? 0 : 3);
        if (!starts) {
            QVERIFY(!f_.resolved().contains(Episode{kFrieren, 1}));
            QCOMPARE(moving(), 0);
        }
    }

    // Neither the queue nor AnimeHub starts what is held: the person does, one or all.
    void whatIsHeldStartsOnlyWhenThePersonSaysSo() {
        servePixeldrain(64 * 1024);
        f_.engine->setAutoHold(32 * 1024, 64 * 1024);
        f_.maxConcurrent = 10;
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        f_.enqueueStartsQueue = false;
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2, 3, 4, 5}));
        QVERIFY(f_.enqueueMany(kDandadan, {1, 2}));
        const auto stateOf = [this](const QString& slug, double number) {
            return f_.taskFor(slug, number)->state;
        };
        const auto goes = [&](const QString& slug, double number) {
            return !f_.taskFor(slug, number)->held &&
                   stateOf(slug, number) == TaskState::Downloading;
        };
        QTRY_VERIFY_WITH_TIMEOUT(goes(kBebop, 1), kDownloadTestTimeout);

        // Pausing and resuming the queue, or everything, brings back what that stopped.
        f_.manager->setQueueRunning(false);
        QCOMPARE(stateOf(kBebop, 1), TaskState::Paused);
        f_.manager->setQueueRunning(true, true);
        QTRY_VERIFY_WITH_TIMEOUT(goes(kBebop, 1), kDownloadTestTimeout);
        f_.manager->pauseAll();
        f_.manager->resumeAll();
        QTRY_VERIFY_WITH_TIMEOUT(goes(kBebop, 1), kDownloadTestTimeout);
        f_.manager->pauseSeries(kFrieren);
        f_.manager->retryWaiting(kFrieren);
        f_.manager->retryFailed(kFrieren);
        QCOMPARE(f_.manager->heldCount(), 7);
        // Nor does AnimeHub by itself, asking for one of them.
        QVERIFY(f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Automatic));
        QVERIFY(
            f_.manager->enqueueMany(kFrieren, {1, 2, 9}, titleOf(kFrieren), TaskOrigin::Automatic));
        QTRY_VERIFY_WITH_TIMEOUT(goes(kFrieren, 9), kDownloadTestTimeout);
        QCOMPARE(f_.manager->heldCount(), 7);

        f_.manager->resume(f_.taskFor(kFrieren, 1)->id);
        QTRY_VERIFY_WITH_TIMEOUT(goes(kFrieren, 1), kDownloadTestTimeout);
        f_.manager->forceTask(f_.taskFor(kFrieren, 2)->id);
        QTRY_VERIFY_WITH_TIMEOUT(goes(kFrieren, 2), kDownloadTestTimeout);
        QVERIFY(f_.taskFor(kFrieren, 2)->forced);
        QCOMPARE(f_.manager->heldCount(), 5);
        // Nor does what is done to the whole series in the queue.
        f_.manager->resumeSeries(kDandadan);
        f_.manager->forceSeries(kDandadan);
        f_.manager->cancelSeries(kDandadan);
        QCOMPARE(f_.manager->heldCount(), 5);
        f_.manager->release({f_.taskFor(kDandadan, 1)->id, f_.taskFor(kDandadan, 2)->id});
        QTRY_VERIFY_WITH_TIMEOUT(goes(kDandadan, 1) && goes(kDandadan, 2), kDownloadTestTimeout);
        // Added again with the switch on.
        f_.enqueueStartsQueue = true;
        const auto again = f_.enqueueMany(kFrieren, {3});
        QCOMPARE(again->restarted, 1);
        QVERIFY(again->started);
        QTRY_VERIFY_WITH_TIMEOUT(goes(kFrieren, 3), kDownloadTestTimeout);
        QCOMPARE(f_.manager->heldCount(), 2);
        f_.manager->resumeAll();
        QCOMPARE(f_.manager->heldCount(), 2);
        f_.manager->release(heldIds(), true);
        QTRY_VERIFY_WITH_TIMEOUT(goes(kFrieren, 4) && goes(kFrieren, 5), kDownloadTestTimeout);
        QVERIFY(f_.taskFor(kFrieren, 4)->forced && f_.taskFor(kFrieren, 5)->forced);
        QCOMPARE(f_.manager->heldCount(), 0);
    }

    // What is held has no place in the queue: it neither moves a series up nor is moved with it,
    // and once released it goes last, or with the episodes of its series already in line.
    void whatIsHeldHasNoPlaceUntilItIsReleased() {
        servePixeldrain(64 * 1024);
        f_.manager->setQueueRunning(false);
        const auto later = [this](const QString& slug, const QList<double>& numbers) {
            QVERIFY(f_.manager->enqueueMany(slug, numbers, titleOf(slug), TaskOrigin::Manual, {},
                                            std::nullopt, EnqueuePolicy::EnqueueOnly));
        };
        const auto queue = [this] {
            QStringList rows;
            for (const auto& task : f_.manager->tasks()) {
                rows.append(task.slug.left(1) + QString::number(task.number) +
                            (task.held ? u"h"_s : QString()));
            }
            return rows.join(u' ');
        };
        later(kFrieren, {1, 2, 3});
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        QVERIFY(f_.enqueueMany(kDandadan, {1}));
        QCOMPARE(queue(), u"c1 c2 d1 s1h s2h s3h"_s);
        // Its series comes after: at the end, not where the held ones would be.
        QVERIFY(f_.enqueueMany(kFrieren, {5}));
        QCOMPARE(queue(), u"c1 c2 d1 s5 s1h s2h s3h"_s);
        later(kBebop, {7});
        f_.manager->reorder({kFrieren, kDandadan, kBebop});
        QCOMPARE(queue(), u"s5 d1 c1 c2 s1h s2h s3h c7h"_s);

        // One goes with the others of its series, by number.
        f_.manager->resume(f_.taskFor(kFrieren, 2)->id);
        QCOMPARE(queue(), u"s2 s5 d1 c1 c2 s1h s3h c7h"_s);
        // In an order of the person's, last of its series.
        f_.manager->reorderEpisodes(kFrieren,
                                    {f_.taskFor(kFrieren, 5)->id, f_.taskFor(kFrieren, 2)->id});
        f_.manager->release({f_.taskFor(kFrieren, 1)->id});
        QCOMPARE(queue(), u"s5 s2 s1 d1 c1 c2 s3h c7h"_s);
        f_.manager->cancelSeries(kFrieren);
        f_.manager->cancelSeries(kBebop);
        f_.manager->removeAll(
            idsWhere([](const Task& task) { return task.state == TaskState::Cancelled; }));
        QCOMPARE(queue(), u"d1 s3h c7h"_s);
        // Of a series with nothing in line, at the end; several at once keep the order they had.
        f_.manager->release(heldIds());
        QCOMPARE(queue(), u"d1 s3 c7"_s);
        f_.restart(false);
        QCOMPARE(queue(), u"d1 s3 c7"_s);
    }

    // Out of the queue to wait for the person, stopped with what it has; the rest goes on, in its
    // order. Taken back, each is what it was in the place it had.
    void movedToLaterItWaitsWithWhatItHas() {
        servePixeldrain(64 * 1024);
        f_.engine->setAutoHold(32 * 1024, 64 * 1024);
        const auto queue = [this] {
            QStringList rows;
            for (const auto& task : f_.manager->tasks()) {
                rows.append(task.slug.left(1) + QString::number(task.number) +
                            (task.held ? u"h"_s : QString()));
            }
            return rows.join(u' ');
        };
        const auto goes = [this](const QString& slug, double number) {
            const auto task = f_.taskFor(slug, number);
            return task->state == TaskState::Downloading && task->bytesDone == 32 * 1024;
        };
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2, 3}));
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QVERIFY(f_.enqueueMany(kDandadan, {1, 2}));
        f_.manager->pause(f_.taskFor(kDandadan, 1)->id);
        QTRY_VERIFY_WITH_TIMEOUT(goes(kFrieren, 1) && goes(kFrieren, 2), kDownloadTestTimeout);
        QCOMPARE(queue(), u"s1 s2 s3 c1 d1 d2"_s);
        QList<qint64> ids;
        QList<Task> before;
        for (const auto& [slug, number] :
             {Episode{kFrieren, 1}, {kFrieren, 3}, {kDandadan, 1}, {kDandadan, 2}}) {
            before.append(*f_.taskFor(slug, number));
            ids.append(before.last().id);
        }

        f_.manager->moveToLater(ids);
        QCOMPARE(queue(), u"s2 c1 s1h s3h d1h d2h"_s);
        QCOMPARE(f_.engine->pausedGids().size(), 1);
        QVERIFY(goes(kFrieren, 2));                                      // nothing else stops
        QTRY_VERIFY_WITH_TIMEOUT(goes(kBebop, 1), kDownloadTestTimeout); // and the next one goes
        QCOMPARE(f_.taskFor(kFrieren, 1)->bytesDone, 32 * 1024);
        f_.manager->setQueueRunning(false);
        f_.manager->setQueueRunning(true);
        QCOMPARE(f_.manager->heldCount(), 4);
        for (const auto id : ids) {
            QCOMPARE(**f_.repository->task(id), *f_.taskOf(id));
        }

        const auto added = f_.engine->addCount();
        f_.manager->moveBack(before);
        QCOMPARE(queue(), u"s1 s2 s3 c1 d1 d2"_s);
        QCOMPARE(f_.manager->heldCount(), 0);
        QCOMPARE(f_.taskFor(kDandadan, 1)->state, TaskState::Paused);
        for (const auto id : ids) {
            QCOMPARE(**f_.repository->task(id), *f_.taskOf(id));
        }
        // It goes on from the bytes it had.
        f_.manager->pause(f_.taskFor(kFrieren, 2)->id);
        QTRY_VERIFY_WITH_TIMEOUT(goes(kFrieren, 1), kDownloadTestTimeout);
        QCOMPARE(f_.engine->addCount(), added);

        // Taken back after it was started, or taken out: it stays as it is.
        f_.manager->moveToLater(ids);
        f_.manager->release({ids.first()});
        f_.manager->removeAll({ids.at(1)});
        const auto now = queue();
        f_.manager->moveBack({before.first(), before.at(1)});
        QCOMPARE(queue(), now);
        // Started, it is new in line: with those of its series, or last.
        QCOMPARE(now, u"s1 s2 c1 d1h d2h"_s);
        f_.manager->release({ids.at(3)});
        QCOMPARE(queue(), u"s1 s2 c1 d2 d1h"_s);
    }

    // One that failed is looked for anew once it is started. What is being checked, what
    // JDownloader has, what waits already and what ended are not moved.
    void onlyWhatIsInTheQueueIsMovedToLater() {
        f_.resolveTo(resolution({}), kBebop);
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state, TaskState::Failed,
                                  kDownloadTestTimeout);
        const auto before = *f_.taskFor(kBebop, 1);
        f_.manager->moveToLater({before.id});
        const auto held = *f_.taskFor(kBebop, 1);
        QVERIFY(held.held);
        QCOMPARE(held.issue, TaskIssue::None);
        f_.manager->moveBack({before});
        QCOMPARE(f_.taskFor(kBebop, 1)->state, TaskState::Failed);
        QCOMPARE(f_.taskFor(kBebop, 1)->issue, before.issue);
        f_.manager->moveToLater({before.id});
        const auto asked = f_.resolved().size();
        f_.manager->release({before.id});
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state, TaskState::Failed,
                                  kDownloadTestTimeout);
        QVERIFY(f_.resolved().size() > asked);

        QVERIFY(DownloadManager::canMoveToLater(before));
        QVERIFY(!DownloadManager::canMoveToLater(held));
        auto other = before;
        for (const auto state :
             {TaskState::Verifying, TaskState::Completed, TaskState::Cancelled}) {
            other.state = state;
            QVERIFY(!DownloadManager::canMoveToLater(other));
        }
        other = before;
        other.state = TaskState::Queued;
        QVERIFY(DownloadManager::canMoveToLater(other));
        other.engine = DownloadEngine::JDownloaderLocal;
        QVERIFY(DownloadManager::canMoveToLater(other));
        other.engineSubmission = u"sent"_s;
        QVERIFY(!DownloadManager::canMoveToLater(other));
    }

    // Held is kept with the queue: closing and opening leaves every row as it was.
    void whatIsHeldOutlivesAClose() {
        const auto tz = QTimeZone::fromSecondsAheadOfUtc(2 * 3600);
        auto now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(22, 0), tz);
        f_.nowLocal = [now] { return *now; };
        f_.schedule = {.mode = ScheduleMode::Window,
                       .startMinute = 23 * 60,
                       .endMinute = 7 * 60,
                       .daysMask = kAllDaysMask};
        f_.restart();
        servePixeldrain(64 * 1024);
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        QVERIFY(f_.enqueueMany(kDandadan, {1}));
        f_.manager->pauseSeries(kDandadan);
        f_.enqueueStartsQueue = false;
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        const auto before = everythingIn(*f_.database);
        for (int time = 0; time < 2; ++time) {
            f_.restart();
            QVERIFY(f_.manager->queueRunning());
            COMPARE_LIBRARY(everythingIn(*f_.database), before);
            QCOMPARE(f_.manager->heldCount(), 2);
            QVERIFY(!f_.taskFor(kDandadan, 1)->held);
        }
        f_.engine->setAutoHold(32 * 1024, 64 * 1024);
        now->setTime(QTime(23, 0));
        f_.manager->evaluateSchedule();
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state == TaskState::Downloading &&
                                     f_.taskFor(kBebop, 2)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        QCOMPARE(f_.manager->heldCount(), 2);
        QCOMPARE(f_.taskFor(kDandadan, 1)->state, TaskState::Paused);

        // Taken out and back, it is held again, row by row.
        const auto held = everythingIn(*f_.database, {u"updated_at"_s});
        const auto out =
            f_.manager->removeAll({f_.taskFor(kFrieren, 1)->id, f_.taskFor(kFrieren, 2)->id});
        QCOMPARE(f_.manager->heldCount(), 0);
        QCOMPARE(f_.manager->putBack(out), 2);
        QCOMPARE(f_.manager->heldCount(), 2);
        COMPARE_LIBRARY(everythingIn(*f_.database, {u"updated_at"_s}), held);
        // Cancelling the series is of the queue.
        f_.manager->cancelSeries(kFrieren);
        COMPARE_LIBRARY(everythingIn(*f_.database, {u"updated_at"_s}), held);
    }

    // One that had failed, or that the person had paused, is held when it is added for later. One
    // paused with the queue has its place in it: it goes on with it.
    void addedAgainForLaterItIsHeldToo() {
        servePixeldrain(64 * 1024);
        f_.engine->setAutoHold(32 * 1024, 64 * 1024);
        f_.resolveTo(resolution({}), kBebop);
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state == TaskState::Failed &&
                                     f_.taskFor(kBebop, 2)->state == TaskState::Failed,
                                 kDownloadTestTimeout);
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->state == TaskState::Downloading &&
                                     f_.taskFor(kFrieren, 2)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        f_.manager->pause(f_.taskFor(kFrieren, 1)->id);
        f_.manager->setQueueRunning(false);
        QVERIFY(f_.taskFor(kFrieren, 2)->pausedWithAll);

        const auto asked = f_.resolved().size();
        f_.enqueueStartsQueue = false;
        const auto again = f_.enqueueMany(kFrieren, {1, 2, 3});
        QCOMPARE(again->added, 1);
        QCOMPARE(again->restarted, 0);
        QVERIFY(!again->started);
        QCOMPARE(again->taskIds, (QList{f_.taskFor(kFrieren, 3)->id, f_.taskFor(kFrieren, 1)->id}));
        const auto failed = f_.enqueueMany(kBebop, {1});
        QVERIFY(!failed->started);
        QCOMPARE(failed->taskIds, QList{f_.taskFor(kBebop, 1)->id});
        QCOMPARE(f_.enqueueMany(kBebop, {1})->taskIds, QList<qint64>()); // it waited already
        QVERIFY(f_.manager->enqueue(kBebop, 2, titleOf(kBebop), TaskOrigin::Manual));
        for (const auto& [slug, number] :
             {Episode{kFrieren, 1}, {kFrieren, 3}, {kBebop, 1}, {kBebop, 2}}) {
            const auto task = f_.taskFor(slug, number);
            QVERIFY(task->held);
            QCOMPARE(task->state, TaskState::Paused);
            QCOMPARE(task->issue, TaskIssue::None);
            QCOMPARE(**f_.repository->task(task->id), *task);
        }
        QVERIFY(!f_.taskFor(kFrieren, 2)->held);
        f_.manager->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state, TaskState::Downloading,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->heldCount(), 4);
        QCOMPARE(f_.resolved().size(), asked);
    }

    // Whether what is asked for goes, or something else has to happen first: the notice says it.
    void whatIsAddedSaysWhetherItGoes() {
        servePixeldrain(64 * 1024);
        f_.engine->setAutoHold(32 * 1024, 64 * 1024);
        f_.maxConcurrent = 10;
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state == TaskState::Downloading &&
                                     f_.taskFor(kBebop, 2)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        f_.enqueueStartsQueue = false;
        const auto going = f_.enqueueMany(kBebop, {1});
        QCOMPARE(going->added + going->restarted, 0);
        QVERIFY(going->started);
        // Paused with all of them, it goes on with them and not before, though the queue runs.
        f_.manager->pauseAll();
        QVERIFY(f_.manager->queueRunning());
        QVERIFY(!f_.enqueueMany(kBebop, {1})->started);
        QVERIFY(!f_.taskFor(kBebop, 1)->held);

        // Forced, it goes whatever the switch and the queue say, and so does a request.
        f_.manager->setQueueRunning(false);
        const DownloadSettings sent{.directory = f_.root->filePath(QStringLiteral("Sent")),
                                    .enqueueStartsQueue = false};
        for (const auto& request : {QString(), QStringLiteral("request")}) {
            const auto& slug = request.isEmpty() ? kFrieren : kDandadan;
            const auto forced = f_.manager->enqueueMany(
                slug, {1}, titleOf(slug), TaskOrigin::Manual, request, sent, EnqueuePolicy::Force);
            QCOMPARE(forced->added, 1);
            QVERIFY(forced->started);
            QVERIFY(!f_.taskFor(slug, 1)->held);
            QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(slug, 1)->state, TaskState::Downloading,
                                      kDownloadTestTimeout);
        }
        QCOMPARE(f_.manager->heldCount(), 0);
        // More than there are places for: the last ones only wait their turn.
        f_.maxConcurrent = 1;
        f_.maxExtraForced = 0;
        const auto many =
            f_.manager->enqueueMany(kFrieren, {2, 3, 4, 5}, titleOf(kFrieren), TaskOrigin::Manual,
                                    {}, sent, EnqueuePolicy::Force);
        QVERIFY(many->started);
        QCOMPARE(f_.taskFor(kFrieren, 5)->state, TaskState::Queued);
    }

    // New episodes, those a rule keeps and what another device asks for come with the switch off
    // too; the queue runs or waits as it did.
    void onlyWhatThePersonAddsHereIsHeld() {
        servePixeldrain(64 * 1024);
        f_.engine->setAutoHold(32 * 1024, 64 * 1024);
        f_.enqueueStartsQueue = false;
        QVERIFY(f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Automatic));
        const auto ruled =
            f_.manager->enqueueMany(kBebop, {2, 3}, titleOf(kBebop), TaskOrigin::Automatic);
        QVERIFY(ruled->started);
        QVERIFY(f_.manager->queueRunning());
        QCOMPARE(f_.manager->heldCount(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state == TaskState::Downloading &&
                                     f_.taskFor(kBebop, 2)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kBebop, 3)->state, TaskState::Queued);

        // Left for later here before it was asked for there: it starts too.
        QVERIFY(f_.enqueueMany(kFrieren, {1, 8}));
        QCOMPARE(f_.manager->heldCount(), 2);
        const DownloadSettings sent{.directory = f_.root->filePath(QStringLiteral("Sent")),
                                    .enqueueStartsQueue = false};
        const auto ask = [&] {
            return f_.manager->enqueueMany(kFrieren, {1, 2}, titleOf(kFrieren), TaskOrigin::Manual,
                                           QStringLiteral("request"), sent);
        };
        const auto first = ask();
        QCOMPARE(first->added, 1);
        QVERIFY(first->started);
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Queued);
        QCOMPARE(f_.taskFor(kFrieren, 2)->state, TaskState::Queued);
        QVERIFY(f_.taskFor(kFrieren, 8)->held);
        QVERIFY(f_.manager->queueRunning());

        // Its answer was lost and it comes again: what the person did since stays.
        f_.manager->removeAll({f_.taskFor(kFrieren, 1)->id});
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        f_.manager->pause(f_.taskFor(kFrieren, 2)->id);
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        QCOMPARE(f_.manager->heldCount(), 3);
        const auto again = ask();
        QCOMPARE(again->added, 0);
        QVERIFY(!again->started);
        QCOMPARE(f_.manager->heldCount(), 3);
    }

    void globalQueuePauseHoldsNormalTasksWhileForcedRunsInForcedOnlyMode() {
        const QByteArray payload(64 * 1024, 'B');
        const auto expected_sha = QString::fromLatin1(
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
        for (const auto* id : {"ep1", "ep2", "ep3", "epf"}) {
            f_.server->json(QByteArrayLiteral("/api/file/") + id + "/info",
                            QByteArrayLiteral("{\"name\":\"") + id +
                                QByteArrayLiteral(".mp4\",\"size\":") +
                                QByteArray::number(payload.size()) + '}');
        }
        f_.server->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request& req) {
                const auto number = QJsonDocument::fromJson(req.body)
                                        .object()
                                        .value(u"episodeNumbers")
                                        .toArray()
                                        .first()
                                        .toInt();
                const QString file_id = number == 1   ? QStringLiteral("ep1")
                                        : number == 2 ? QStringLiteral("ep2")
                                        : number == 3 ? QStringLiteral("ep3")
                                                      : QStringLiteral("epf");
                return HttpTestServer::Response{
                    .body = resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/") + file_id}})};
            });

        f_.engine->setAddHandler(
            [payload](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
                const auto url = entry.request.url.toString();
                if (url.contains(u"/ep1") || url.contains(u"/epf")) {
                    FakeTransferEngine::writeBytes(entry.partialPath, payload.left(32 * 1024));
                    entry.status = ITransferEngine::Transfer::Status::Active;
                    entry.completedBytes = 32 * 1024;
                    entry.totalBytes = payload.size();
                    entry.bytesPerSecond = 64 * 1024;
                } else {
                    FakeTransferEngine::writeBytes(entry.partialPath, payload);
                    entry.status = ITransferEngine::Transfer::Status::Complete;
                    entry.completedBytes = payload.size();
                    entry.totalBytes = payload.size();
                }
                return std::nullopt;
            });

        const auto ep1 = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto epf = f_.manager->enqueue(kFrieren, 4, titleOf(kFrieren), TaskOrigin::Manual,
                                             EnqueuePolicy::Force);
        QVERIFY(ep1 && epf);
        QTRY_VERIFY_WITH_TIMEOUT(
            f_.taskOf(*ep1)->state == TaskState::Downloading && f_.taskOf(*ep1)->bytesDone > 0 &&
                f_.taskOf(*epf)->state == TaskState::Downloading && f_.taskOf(*epf)->bytesDone > 0,
            kDownloadTestTimeout);
        QCOMPARE(f_.manager->forcedActiveCount(), 1);
        const auto ep1_gid = f_.engine->findGidByUrlContains(QStringLiteral("/ep1"));
        const auto epf_gid = f_.engine->findGidByUrlContains(QStringLiteral("/epf"));
        QVERIFY(!ep1_gid.isEmpty() && !epf_gid.isEmpty());

        QSignalSpy queue_spy(f_.manager.get(), &DownloadManager::queueStateChanged);
        f_.manager->setQueueRunning(false);
        QVERIFY(!f_.manager->queueRunning());
        QVERIFY(queue_spy.size() >= 1);
        QCOMPARE(f_.taskOf(*ep1)->state, TaskState::Paused);
        QVERIFY(f_.taskOf(*ep1)->pausedWithAll);
        QCOMPARE(f_.taskOf(*epf)->state, TaskState::Downloading);
        QVERIFY(f_.taskOf(*epf)->forced);

        const auto ep2 = f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual,
                                             EnqueuePolicy::FollowSettings);
        QVERIFY(ep2);
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskOf(*ep2)->state, TaskState::Queued);

        const auto ep3 = f_.manager->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual,
                                             EnqueuePolicy::Force);
        QVERIFY(ep3);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*ep3)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QVERIFY(!f_.taskOf(*ep3)->forced);
        QCOMPARE(f_.taskOf(*ep1)->state, TaskState::Paused);
        QCOMPARE(f_.taskOf(*ep2)->state, TaskState::Queued);

        f_.engine->complete(epf_gid, payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*epf)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->forcedActiveCount(), 0);
        QCOMPARE(f_.taskOf(*ep1)->state, TaskState::Paused);
        QCOMPARE(f_.taskOf(*ep2)->state, TaskState::Queued);

        const auto ep_manual = f_.manager->enqueue(kFrieren, 5, titleOf(kFrieren),
                                                   TaskOrigin::Manual, EnqueuePolicy::Force);
        QVERIFY(ep_manual);
        QVERIFY(f_.taskOf(*ep_manual)->forced);
        f_.manager->pause(*ep_manual);
        QCOMPARE(f_.taskOf(*ep_manual)->state, TaskState::Paused);
        QVERIFY(!f_.taskOf(*ep_manual)->forced);
        QVERIFY(!(**f_.repository->task(*ep_manual)).forced);

        f_.resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/ep2")}}),
                     kBebop);
        const auto bebop_batch = f_.enqueueMany(kBebop, {1, 2});
        QVERIFY(bebop_batch);
        QVERIFY(!bebop_batch->started);
        QCOMPARE(f_.taskFor(kBebop, 1)->state, TaskState::Queued);
        QCOMPARE(f_.taskFor(kBebop, 2)->state, TaskState::Queued);
        f_.manager->forceSeries(kBebop);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QVERIFY(!f_.taskFor(kBebop, 1)->forced);
        QVERIFY(!f_.taskFor(kBebop, 2)->forced);
        QCOMPARE(f_.taskOf(*ep2)->state, TaskState::Queued);

        f_.manager->setQueueRunning(true);
        f_.engine->complete(ep1_gid, payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*ep1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*ep2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(sha256File(f_.taskOf(*ep1)->targetPath), expected_sha);
        QCOMPARE(f_.taskOf(*ep_manual)->state, TaskState::Paused);
    }

    void forcedDownloadsRespectJd2SlotMathAndPersistence() {
        f_.maxConcurrent = 2;
        f_.maxExtraForced = 5;
        const QByteArray payload(64 * 1024, 'C');
        for (const auto* id : {"f1", "f2", "f3", "n4"}) {
            f_.server->json(QByteArrayLiteral("/api/file/") + id + "/info",
                            QByteArrayLiteral("{\"name\":\"") + id +
                                QByteArrayLiteral(".mp4\",\"size\":") +
                                QByteArray::number(payload.size()) + '}');
        }
        f_.server->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request& req) {
                const auto number = QJsonDocument::fromJson(req.body)
                                        .object()
                                        .value(u"episodeNumbers")
                                        .toArray()
                                        .first()
                                        .toInt();
                const QString file_id = number == 1   ? QStringLiteral("f1")
                                        : number == 2 ? QStringLiteral("f2")
                                        : number == 3 ? QStringLiteral("f3")
                                                      : QStringLiteral("n4");
                return HttpTestServer::Response{
                    .body = resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/") + file_id}})};
            });
        f_.engine->setAutoHold(32 * 1024, payload.size());

        const auto f1 = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual,
                                            EnqueuePolicy::Force);
        const auto f2 = f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual,
                                            EnqueuePolicy::Force);
        const auto f3 = f_.manager->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual,
                                            EnqueuePolicy::Force);
        const auto n4 = f_.manager->enqueue(kFrieren, 4, titleOf(kFrieren), TaskOrigin::Manual,
                                            EnqueuePolicy::FollowSettings);
        QVERIFY(f1 && f2 && f3 && n4);

        QVERIFY((**f_.repository->task(*f1)).forced);
        QVERIFY(!(**f_.repository->task(*n4)).forced);

        QTRY_VERIFY_WITH_TIMEOUT(
            f_.taskOf(*f1)->state == TaskState::Downloading && f_.taskOf(*f1)->bytesDone > 0 &&
                f_.taskOf(*f2)->state == TaskState::Downloading && f_.taskOf(*f2)->bytesDone > 0 &&
                f_.taskOf(*f3)->state == TaskState::Downloading && f_.taskOf(*f3)->bytesDone > 0,
            kDownloadTestTimeout);
        QCOMPARE(f_.manager->forcedActiveCount(), 3);
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskOf(*n4)->state, TaskState::Queued);

        // Finish forced #1 -> 2 forced still active (running == 2 >= 2) -> #4 STILL stays Queued.
        f_.engine->complete(f_.engine->findGidByUrlContains(QStringLiteral("/f1")), payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*f1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QVERIFY(!f_.taskOf(*f1)->forced);
        QCOMPARE(f_.manager->forcedActiveCount(), 2);
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskOf(*n4)->state, TaskState::Queued);

        // Finish forced #2 -> 1 forced active (running == 1 < 2) -> #4 starts immediately.
        f_.engine->complete(f_.engine->findGidByUrlContains(QStringLiteral("/f2")), payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*f2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->forcedActiveCount(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(*n4)->state == TaskState::Downloading &&
                                     f_.taskOf(*n4)->bytesDone > 0,
                                 kDownloadTestTimeout);

        f_.engine->complete(f_.engine->findGidByUrlContains(QStringLiteral("/f3")), payload);
        f_.engine->complete(f_.engine->findGidByUrlContains(QStringLiteral("/n4")), payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*f3)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*n4)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.manager->forcedActiveCount(), 0);
    }

    void scheduleWindowClosePausesNormalWhileForcedFinishesAndReopenResumes() {
        const auto tz = QTimeZone::fromSecondsAheadOfUtc(2 * 3600);
        auto mock_now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(6, 58, 0), tz);
        f_.nowLocal = [mock_now] { return *mock_now; };
        f_.schedule.mode = ScheduleMode::Window;
        f_.schedule.startMinute = 23 * 60;
        f_.schedule.endMinute = 7 * 60;
        f_.schedule.daysMask = kAllDaysMask;
        f_.restart();

        QVERIFY(!f_.manager->scheduleBlocked());
        QVERIFY(!f_.manager->nextScheduleStart().isValid());

        const QByteArray payload(64 * 1024, 'D');
        const auto expected_sha = QString::fromLatin1(
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
        for (const auto* id : {"norm1", "forc1", "norm2"}) {
            f_.server->json(QByteArrayLiteral("/api/file/") + id + "/info",
                            QByteArrayLiteral("{\"name\":\"") + id +
                                QByteArrayLiteral(".mp4\",\"size\":") +
                                QByteArray::number(payload.size()) + '}');
        }
        f_.server->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request& req) {
                const auto number = QJsonDocument::fromJson(req.body)
                                        .object()
                                        .value(u"episodeNumbers")
                                        .toArray()
                                        .first()
                                        .toInt();
                const QString file_id = number == 1   ? QStringLiteral("norm1")
                                        : number == 2 ? QStringLiteral("forc1")
                                                      : QStringLiteral("norm2");
                return HttpTestServer::Response{
                    .body = resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/") + file_id}})};
            });
        f_.engine->setAddHandler(
            [payload](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
                if (entry.request.url.toString().contains(u"/norm2")) {
                    FakeTransferEngine::writeBytes(entry.partialPath, payload);
                    entry.status = ITransferEngine::Transfer::Status::Complete;
                    entry.completedBytes = payload.size();
                    entry.totalBytes = payload.size();
                } else {
                    FakeTransferEngine::writeBytes(entry.partialPath, payload.left(32 * 1024));
                    entry.status = ITransferEngine::Transfer::Status::Active;
                    entry.completedBytes = 32 * 1024;
                    entry.totalBytes = payload.size();
                    entry.bytesPerSecond = 64 * 1024;
                }
                return std::nullopt;
            });

        const auto normal1 =
            f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto forced1 = f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual,
                                                 EnqueuePolicy::Force);
        QVERIFY(normal1 && forced1);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(*normal1)->state == TaskState::Downloading &&
                                     f_.taskOf(*normal1)->bytesDone > 0 &&
                                     f_.taskOf(*forced1)->state == TaskState::Downloading &&
                                     f_.taskOf(*forced1)->bytesDone > 0,
                                 kDownloadTestTimeout);
        const auto resolves_before_close = f_.resolved().size();
        const auto norm1_gid = f_.engine->findGidByUrlContains(QStringLiteral("/norm1"));
        const auto forc1_gid = f_.engine->findGidByUrlContains(QStringLiteral("/forc1"));

        QSignalSpy sched_spy(f_.manager.get(), &DownloadManager::scheduleStateChanged);
        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(7, 0, 0), tz);
        f_.manager->evaluateSchedule();
        QVERIFY(f_.manager->scheduleBlocked());
        QCOMPARE(f_.manager->nextScheduleStart(),
                 QDateTime(QDate(2026, 5, 1), QTime(23, 0, 0), tz));
        QVERIFY(sched_spy.size() >= 1);
        QCOMPARE(f_.taskOf(*normal1)->state, TaskState::Queued);
        QCOMPARE(f_.taskOf(*normal1)->bytesPerSecond, 0);
        QCOMPARE(f_.taskOf(*forced1)->state, TaskState::Downloading);
        QCOMPARE(f_.engine->entry(norm1_gid)->status, ITransferEngine::Transfer::Status::Paused);

        f_.engine->complete(forc1_gid, payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*forced1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(sha256File(f_.taskOf(*forced1)->targetPath), expected_sha);

        const auto normal2 =
            f_.manager->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(normal2);
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskOf(*normal1)->state, TaskState::Queued);
        QCOMPARE(f_.taskOf(*normal2)->state, TaskState::Queued);

        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(23, 0, 0), tz);
        f_.manager->evaluateSchedule();
        QVERIFY(!f_.manager->scheduleBlocked());
        QVERIFY(!f_.manager->nextScheduleStart().isValid());
        QCOMPARE(f_.engine->entry(norm1_gid)->status, ITransferEngine::Transfer::Status::Active);
        f_.engine->complete(norm1_gid, payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*normal1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*normal2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(sha256File(f_.taskOf(*normal1)->targetPath), expected_sha);
        QCOMPARE(sha256File(f_.taskOf(*normal2)->targetPath), expected_sha);
        QCOMPARE(f_.resolved().size(), resolves_before_close + 1);
    }

    void scheduleOverridePersistsUntilNextBoundaryAndOneShotExpiresOnce() {
        const auto tz = QTimeZone::fromSecondsAheadOfUtc(2 * 3600);
        auto mock_now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(14, 0, 0), tz);
        f_.nowLocal = [mock_now] { return *mock_now; };
        f_.schedule.mode = ScheduleMode::Window;
        f_.schedule.startMinute = 23 * 60;
        f_.schedule.endMinute = 7 * 60;
        f_.schedule.daysMask = kAllDaysMask;
        f_.restart();

        QVERIFY(f_.manager->scheduleBlocked());
        QVERIFY(!f_.manager->scheduleOverridden());

        const QByteArray payload(64 * 1024, 'E');
        f_.server->json("/api/file/ov1/info", QByteArrayLiteral("{\"name\":\"ov1.mp4\",\"size\":") +
                                                  QByteArray::number(payload.size()) + '}');
        f_.resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/ov1")}}));
        f_.engine->setAutoHold(32 * 1024, payload.size());

        const auto ep1 = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(ep1);
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskOf(*ep1)->state, TaskState::Queued);

        f_.manager->setQueueRunning(true, /*override_schedule=*/true);
        QVERIFY(f_.manager->scheduleOverridden());
        QVERIFY(!f_.manager->scheduleBlocked());
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(*ep1)->state == TaskState::Downloading &&
                                     f_.taskOf(*ep1)->bytesDone > 0,
                                 kDownloadTestTimeout);

        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(14, 5, 0), tz);
        f_.manager->evaluateSchedule();
        QVERIFY(f_.manager->scheduleOverridden());
        QVERIFY(!f_.manager->scheduleBlocked());
        QCOMPARE(f_.taskOf(*ep1)->state, TaskState::Downloading);

        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(23, 0, 0), tz);
        f_.manager->evaluateSchedule();
        QVERIFY(!f_.manager->scheduleOverridden());
        QVERIFY(!f_.manager->scheduleBlocked());
        QCOMPARE(f_.taskOf(*ep1)->state, TaskState::Downloading);

        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(7, 0, 0), tz);
        f_.manager->evaluateSchedule();
        QVERIFY(f_.manager->scheduleBlocked());
        QCOMPARE(f_.taskOf(*ep1)->state, TaskState::Queued);

        f_.schedule.mode = ScheduleMode::StartAt;
        f_.schedule.startAtUtc = QDateTime(QDate(2026, 5, 2), QTime(21, 0, 0), QTimeZone::UTC);
        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(22, 55, 0), tz);
        QSignalSpy expired(f_.manager.get(), &DownloadManager::oneShotScheduleExpired);
        f_.manager->evaluateSchedule();
        QVERIFY(f_.manager->scheduleBlocked());
        QCOMPARE(expired.size(), 0);

        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(23, 0, 0), tz);
        f_.manager->evaluateSchedule();
        QVERIFY(!f_.manager->scheduleBlocked());
        QCOMPARE(expired.size(), 1);

        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(23, 5, 0), tz);
        f_.manager->evaluateSchedule();
        QCOMPARE(expired.size(), 1);
    }

    void batchedOperationsWriteInOneTransactionEach() {
        // Hold engine ready manually so pump() does not emit extra Resolving writes during batch
        // measurements; every method below mutates 3..5 rows and must commit once in SQLite WAL.
        f_.restart(true);
        f_.engine->setAutoReady(false);

        QVERIFY(f_.enqueueMany(kFrieren, {1, 2, 3}));
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        QCOMPARE(f_.manager->tasks().size(), 5);

        // 1. pauseSeries(kFrieren): 3 rows -> 1 transaction.
        int before = walCommitCount(f_.dbPath);
        f_.manager->pauseSeries(kFrieren);
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        for (const double n : {1.0, 2.0, 3.0}) {
            QCOMPARE(f_.taskFor(kFrieren, n)->state, TaskState::Paused);
            QVERIFY(!f_.taskFor(kFrieren, n)->pausedWithAll);
        }
        QCOMPARE(f_.taskFor(kBebop, 1)->state, TaskState::Queued);

        // 2. pauseAll(): 2 remaining Queued rows (Bebop 1, 2) -> 1 transaction.
        before = walCommitCount(f_.dbPath);
        f_.manager->pauseAll();
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        for (const double n : {1.0, 2.0}) {
            QCOMPARE(f_.taskFor(kBebop, n)->state, TaskState::Paused);
            QVERIFY(f_.taskFor(kBebop, n)->pausedWithAll);
        }

        // 3. resumeAll(): resumes Bebop 1, 2 (pausedWithAll) -> 1 transaction.
        before = walCommitCount(f_.dbPath);
        f_.manager->resumeAll();
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        for (const double n : {1.0, 2.0}) {
            QCOMPARE(f_.taskFor(kBebop, n)->state, TaskState::Queued);
            QVERIFY(!f_.taskFor(kBebop, n)->pausedWithAll);
        }
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Paused);

        // 4. cancelSeries(kFrieren): cancels all 3 Frieren rows -> 1 transaction.
        before = walCommitCount(f_.dbPath);
        f_.manager->cancelSeries(kFrieren);
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        for (const double n : {1.0, 2.0, 3.0}) {
            QCOMPARE(f_.taskFor(kFrieren, n)->state, TaskState::Cancelled);
        }

        // 5. removeAll(): deletes all 3 cancelled Frieren rows -> 1 transaction.
        before = walCommitCount(f_.dbPath);
        f_.manager->removeAll(f_.finishedIds());
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        QCOMPARE(f_.manager->tasks().size(), 2);
        QCOMPARE(f_.repository->all()->size(), 2);
    }

    void engineFailureRequeuesDownloadingTasksAndRecoversOnRestart() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());

        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->state == TaskState::Downloading &&
                                     f_.taskOf(id)->bytesDone > 0,
                                 kDownloadTestTimeout);
        const int starts_before = f_.engine->startCount();

        // Simulate an unexpected engine crash.
        f_.engine->crash(QStringLiteral("engine exited unexpectedly"));
        QCOMPARE(f_.taskOf(id)->state, TaskState::Waiting);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::Engine);
        QVERIFY(!f_.engine->isReady());

        // Engine restarts automatically after engineRestartDelay; advancing the fake UTC clock past
        // the retry backoff lets the task recover and complete cleanly.
        f_.engine->setAutoComplete(megaEncrypted());
        QTRY_VERIFY_WITH_TIMEOUT(f_.engine->startCount() > starts_before && f_.engine->isReady(),
                                 kDownloadTestTimeout);
        *mock_utc = f_.taskOf(id)->retryAt.addSecs(1);
        f_.manager->reconcileConcurrency();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(sha256File(f_.taskOf(id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
    }

    void queuePauseMatchesTrayAndPageSemantics() {
        // Both tray "Pausar cola" and Descargas header "Pausar cola" drive setQueueRunning(false):
        // normal active tasks pause with pausedWithAll=true in 1 transaction, forced downloads keep
        // running, new normal enqueues stay Queued, and setQueueRunning(true) restores normal work.
        f_.maxConcurrent = 3;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());

        const auto n1 = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto n2 = f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        const auto forced = f_.manager->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual,
                                                EnqueuePolicy::Force);
        QVERIFY(n1 && n2 && forced);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(*n1)->state == TaskState::Downloading &&
                                     f_.taskOf(*n2)->state == TaskState::Downloading &&
                                     f_.taskOf(*forced)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);

        QSignalSpy queue_spy(f_.manager.get(), &DownloadManager::queueStateChanged);
        const int before_wal = walCommitCount(f_.dbPath);
        f_.manager->setQueueRunning(false);
        QCOMPARE(walCommitCount(f_.dbPath) - before_wal, 1);
        QVERIFY(!f_.manager->queueRunning());
        QVERIFY(queue_spy.size() >= 1);
        QCOMPARE(f_.taskOf(*n1)->state, TaskState::Paused);
        QVERIFY(f_.taskOf(*n1)->pausedWithAll);
        QCOMPARE(f_.taskOf(*n2)->state, TaskState::Paused);
        QVERIFY(f_.taskOf(*n2)->pausedWithAll);
        QCOMPARE(f_.taskOf(*forced)->state, TaskState::Downloading);
        QVERIFY(f_.taskOf(*forced)->forced);

        // New normal enqueue while queue is paused must stay Queued (not auto-started).
        const auto n4 = f_.manager->enqueue(kFrieren, 4, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(n4);
        QCoreApplication::processEvents();
        QCOMPARE(f_.taskOf(*n4)->state, TaskState::Queued);

        // Resuming the queue restores normal downloads and completes all tasks.
        f_.engine->setAutoComplete(megaEncrypted());
        f_.manager->setQueueRunning(true);
        QVERIFY(f_.manager->queueRunning());
        for (const auto& entry : f_.engine->entries()) {
            f_.engine->complete(entry.gid, megaEncrypted());
        }
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*n1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*n2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*forced)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*n4)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
    }

    // A queue change that lowers activity applies even when SQLite refuses it, and is saved once
    // writes work again; one that raises activity happens only once saved. One report per failure.
    void failedSaveStillPausesTheQueueAndNeverResumesIt() {
        const auto [ep1, ep2] = startTwoMegaDownloads();
        const auto partial1 = f_.taskOf(ep1)->targetPath + QStringLiteral(".mega");
        QSignalSpy changed(f_.manager.get(), &DownloadManager::taskChanged);
        QSignalSpy queue_spy(f_.manager.get(), &DownloadManager::queueStateChanged);
        QSignalSpy save_failed(f_.manager.get(), &DownloadManager::saveFailed);
        failQueueWrites(true);

        // 1. Pausing the queue pauses memory and engine although the write fails.
        f_.manager->setQueueRunning(false);
        QVERIFY(!f_.manager->queueRunning());
        QCOMPARE(queue_spy.size(), 1);
        for (const auto id : {ep1, ep2}) {
            QCOMPARE(f_.taskOf(id)->state, TaskState::Paused);
            QVERIFY(f_.taskOf(id)->pausedWithAll);
            QCOMPARE((**f_.repository->task(id)).state, TaskState::Downloading);
        }
        QCOMPARE(f_.engine->pauseCount(), 2);
        QCOMPARE(f_.engine->pausedGids().size(), 2);
        QCOMPARE(changed.size(), 2);
        QCOMPARE(save_failed.size(), 1);
        QVERIFY(QFileInfo::exists(partial1));

        // 2. Resuming does nothing until it can be saved, and the failure is not reported again.
        changed.clear();
        queue_spy.clear();
        f_.manager->resumeAll();
        f_.manager->setQueueRunning(true);
        f_.manager->resume(ep1);
        f_.manager->resumeSeries(kFrieren);
        QVERIFY(!f_.manager->queueRunning());
        for (const auto id : {ep1, ep2}) {
            QCOMPARE(f_.taskOf(id)->state, TaskState::Paused);
        }
        QCOMPARE(f_.engine->resumeCount(), 0);
        QCOMPARE(f_.engine->pausedGids().size(), 2);
        QCOMPARE(changed.size(), 0);
        QCOMPARE(queue_spy.size(), 0);
        QCOMPARE(save_failed.size(), 1);

        // 3. Once writes work, the pause reaches the database by itself.
        failQueueWrites(false);
        for (const auto id : {ep1, ep2}) {
            QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(id)).state, TaskState::Paused,
                                      kDownloadTestTimeout);
            QVERIFY((**f_.repository->task(id)).pausedWithAll);
        }
        QCOMPARE(f_.engine->pauseCount(), 2);
        QCOMPARE(save_failed.size(), 1);

        // 4. Resuming now goes through, and a new failure is reported again.
        f_.manager->setQueueRunning(true);
        QVERIFY(f_.manager->queueRunning());
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(ep1)->state == TaskState::Downloading &&
                                     f_.taskOf(ep2)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        failQueueWrites(true);
        f_.manager->pause(ep1);
        QCOMPARE(f_.taskOf(ep1)->state, TaskState::Paused);
        QCOMPARE(save_failed.size(), 2);
        failQueueWrites(false);
        QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(ep1)).state, TaskState::Paused,
                                  kDownloadTestTimeout);
    }

    void failedSaveStillCancels() {
        const auto [ep1, ep2] = startTwoMegaDownloads();
        const auto partial1 = f_.taskOf(ep1)->targetPath + QStringLiteral(".mega");
        const auto ctrl1 = partial1 + QStringLiteral(".aria2");
        QVERIFY(QFileInfo::exists(partial1));
        QVERIFY(QFileInfo::exists(ctrl1));
        QSignalSpy save_failed(f_.manager.get(), &DownloadManager::saveFailed);
        failQueueWrites(true);

        f_.manager->cancelSeries(kFrieren);
        for (const auto id : {ep1, ep2}) {
            QCOMPARE(f_.taskOf(id)->state, TaskState::Cancelled);
            QCOMPARE((**f_.repository->task(id)).state, TaskState::Downloading);
        }
        QVERIFY(!f_.manager->activeTaskFor(kFrieren, 1));
        QCOMPARE(f_.engine->removeCount(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(partial1) && !QFileInfo::exists(ctrl1),
                                 kDownloadTestTimeout);
        QCOMPARE(save_failed.size(), 1);

        failQueueWrites(false);
        for (const auto id : {ep1, ep2}) {
            QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(id)).state, TaskState::Cancelled,
                                      kDownloadTestTimeout);
        }
        QCOMPARE(save_failed.size(), 1);
    }

    void failedSaveStillHoldsNormalDownloadsWhenTheWindowCloses() {
        const auto tz = QTimeZone::fromSecondsAheadOfUtc(2 * 3600);
        auto mock_now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(6, 58, 0), tz);
        f_.nowLocal = [mock_now] { return *mock_now; };
        f_.schedule.mode = ScheduleMode::Window;
        f_.schedule.startMinute = 23 * 60;
        f_.schedule.endMinute = 7 * 60;
        f_.schedule.daysMask = kAllDaysMask;
        f_.restart();
        const auto [ep1, ep2] = startTwoMegaDownloads();
        QSignalSpy changed(f_.manager.get(), &DownloadManager::taskChanged);
        QSignalSpy save_failed(f_.manager.get(), &DownloadManager::saveFailed);
        failQueueWrites(true);

        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(7, 0, 0), tz);
        f_.manager->evaluateSchedule();
        QVERIFY(f_.manager->scheduleBlocked());
        for (const auto id : {ep1, ep2}) {
            QCOMPARE(f_.taskOf(id)->state, TaskState::Queued);
            QCOMPARE((**f_.repository->task(id)).state, TaskState::Downloading);
        }
        QCOMPARE(f_.engine->pauseCount(), 2);
        QCOMPARE(changed.size(), 2);
        QCOMPARE(save_failed.size(), 1);

        // Later evaluations find nothing left to hold: no new write, pause or report.
        f_.manager->evaluateSchedule();
        f_.manager->reconcileConcurrency();
        QCOMPARE(f_.engine->pauseCount(), 2);
        QCOMPARE(changed.size(), 2);
        QCOMPARE(save_failed.size(), 1);

        failQueueWrites(false);
        for (const auto id : {ep1, ep2}) {
            QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(id)).state, TaskState::Queued,
                                      kDownloadTestTimeout);
        }
        QCOMPARE(f_.taskOf(ep1)->state, TaskState::Queued);
    }

    // The database is locked as an episode ends: it is finished, said once, and saved when the
    // lock goes, or recognised on the next start. It is never downloaded twice.
    void finishingWhileTheDatabaseIsLockedNeverDownloadsAgain_data() {
        QTest::addColumn<QString>("provider");
        QTest::addColumn<bool>("untilQuit");
        for (const auto* provider : {"MEGA", "PIXELDRAIN"}) {
            QTest::addRow("%s, for a while", provider) << QString::fromLatin1(provider) << false;
            QTest::addRow("%s, until quit", provider) << QString::fromLatin1(provider) << true;
        }
    }
    void finishingWhileTheDatabaseIsLockedNeverDownloadsAgain() {
        QFETCH(const QString, provider);
        QFETCH(const bool, untilQuit);
        const bool mega = provider == u"MEGA";
        const auto payload = mega ? megaEncrypted() : megaPlaintext();
        f_.resolveTo(
            resolution({{mega ? "MEGA" : "PIXELDRAIN",
                         mega ? megaUrl() : QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        f_.serveMegaApi();
        f_.server->json("/api/file/abc123/info",
                        "{\"name\":\"a.mp4\",\"size\":" + QByteArray::number(payload.size()) + '}');
        f_.engine->setAutoHold(64 * 1024, payload.size());
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone > 0, kDownloadTestTimeout);
        QTest::qWait(50);
        QSignalSpy save_failed(f_.manager.get(), &DownloadManager::saveFailed);
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);

        lockDatabase();
        f_.engine->complete(f_.engine->activeGids().first(), payload);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QTest::qWait(100); // several retries, all silent
        QCOMPARE(save_failed.size(), 1);
        QCOMPARE((**f_.repository->task(id)).state, TaskState::Downloading);

        if (untilQuit) {
            f_.manager->shutdown([] {}, false);
            unlockDatabase();
            f_.makeManager();
        } else {
            unlockDatabase();
            QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(id)).state, TaskState::Completed,
                                      kDownloadTestTimeout);
            QCOMPARE(completed.size(), 1);
            f_.restart();
        }
        QTest::qWait(200);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Completed);
        QCOMPARE((**f_.repository->task(id)).state, TaskState::Completed);
        QCOMPARE(f_.engine->addCount(), 0);
        QCOMPARE(videos(), QStringList{QStringLiteral("Sousou no Frieren - 01.mp4")});
        const auto episode = f_.library->episode(kFrieren, 1);
        QVERIFY(episode && *episode);
        QCOMPARE((*episode)->filePath, f_.taskOf(id)->targetPath);
    }

    // The row was never saved after the episode was asked for: its source says the size again.
    void aFinishedVideoIsRecognisedOnceItsSourceStatesItsSize() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.manager->setQueueRunning(false);
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTest::qWait(20);
        lockDatabase();
        f_.manager->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        f_.manager->shutdown([] {}, false);
        unlockDatabase();
        QCOMPARE((**f_.repository->task(id)).bytesTotal, 0);
        f_.makeManager();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(f_.engine->addCount(), 0);
        QCOMPARE(videos(), QStringList{QStringLiteral("Sousou no Frieren - 01.mp4")});
    }

    // A video that was there before the episode was asked for is not this download's.
    void anOlderVideoIsNotTakenForTheDownload() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        const auto older = f_.episodePath(kFrieren, 1) + QStringLiteral(".mp4");
        QVERIFY(QDir().mkpath(QFileInfo(older).absolutePath()));
        FakeTransferEngine::writeBytes(older, QByteArray(megaPlaintext().size(), 'x'));
        QTest::qWait(20);
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(f_.engine->addCount(), 1);
        QCOMPARE(sha256File(f_.taskOf(id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
        QCOMPARE(videos().size(), 2);
    }

    // Retrying, reordering and forcing while the database is locked reach it when the lock goes,
    // or when quitting.
    void actionsWhileTheDatabaseIsLockedAreSavedLater_data() {
        QTest::addColumn<bool>("onQuit");
        QTest::newRow("by the retry") << false;
        QTest::newRow("on quit") << true;
    }
    void actionsWhileTheDatabaseIsLockedAreSavedLater() {
        QFETCH(const bool, onQuit);
        if (onQuit) {
            f_.saveRetryInterval = std::chrono::minutes(1);
            f_.restart();
        }
        f_.resolveTo(resolution({}));
        const auto failed =
            *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(failed)->state, TaskState::Failed,
                                  kDownloadTestTimeout);
        f_.manager->setQueueRunning(false);
        f_.engine->setAutoReady(false); // nothing starts from here on
        f_.engine->crash();
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        const auto forced = f_.taskFor(kBebop, 2)->id;
        QSignalSpy save_failed(f_.manager.get(), &DownloadManager::saveFailed);

        lockDatabase();
        f_.manager->retry(failed);
        f_.manager->reorder({kBebop, kFrieren});
        f_.manager->forceTask(forced);
        QCOMPARE(f_.taskOf(failed)->state, TaskState::Queued);
        QCOMPARE(f_.listed().first(), Episode(kBebop, 1));
        QVERIFY(f_.taskOf(forced)->forced);
        QCOMPARE(save_failed.size(), 1);
        QCOMPARE((**f_.repository->task(failed)).state, TaskState::Failed);
        unlockDatabase();

        if (!onQuit) {
            QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(failed)).state, TaskState::Queued,
                                      kDownloadTestTimeout);
        }
        f_.restart(false);
        QCOMPARE(f_.taskOf(failed)->state, TaskState::Queued);
        QCOMPARE(f_.listed().first(), Episode(kBebop, 1));
        QVERIFY(f_.taskOf(forced)->forced);
    }

    // The database is locked as AnimeHub starts: what was downloading goes on all the same.
    void startingWithTheDatabaseLockedLeavesNothingStuck() {
        const auto [ep1, ep2] = startTwoMegaDownloads();
        f_.manager->shutdown([] {}, false);
        for (const auto id : {ep1, ep2}) {
            auto row = **f_.repository->task(id);
            row.state = TaskState::Downloading;
            QVERIFY(f_.repository->save(row));
        }
        lockDatabase();
        f_.makeManager();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(ep1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(ep2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        unlockDatabase();
        for (const auto id : {ep1, ep2}) {
            QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(id)).state, TaskState::Completed,
                                      kDownloadTestTimeout);
        }
    }

    // Forcing a paused episode resumes it: neither happens unless it can be saved.
    void forcingAPausedEpisodeThatCannotBeSavedChangesNothing() {
        f_.engine->setAutoReady(false);
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        const auto paused = f_.taskFor(kFrieren, 1)->id;
        const auto queued = f_.taskFor(kFrieren, 2)->id;
        f_.manager->pause(paused);
        failQueueWrites(true);
        f_.manager->forceTask(paused);
        QVERIFY(!f_.taskOf(paused)->forced);
        QCOMPARE(f_.taskOf(paused)->state, TaskState::Paused);
        // In a series, what was not paused is forced and saved later.
        f_.manager->forceSeries(kFrieren);
        QVERIFY(!f_.taskOf(paused)->forced);
        QCOMPARE(f_.taskOf(paused)->state, TaskState::Paused);
        QVERIFY(f_.taskOf(queued)->forced);
        failQueueWrites(false);
        QTRY_VERIFY_WITH_TIMEOUT((**f_.repository->task(queued)).forced, kDownloadTestTimeout);
        QVERIFY(!(**f_.repository->task(paused)).forced);
        f_.manager->forceTask(paused);
        QVERIFY((**f_.repository->task(paused)).forced);
        QVERIFY(f_.taskOf(paused)->state != TaskState::Paused);
    }

    void anEpisodeWhoseCancellationIsUnsavedCanBeAskedForAgain() {
        f_.saveRetryInterval = std::chrono::minutes(1);
        f_.restart();
        const auto [ep1, ep2] = startTwoMegaDownloads();
        failQueueWrites(true);
        f_.manager->cancel(ep1);
        QCOMPARE(f_.taskOf(ep1)->state, TaskState::Cancelled);
        // The queue still cannot be saved: it says so in words for the person.
        const auto refused =
            f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(!refused);
        QCOMPARE(refused.error(), QStringLiteral("No se pudo guardar la cola de descargas."));
        const auto refused_many = f_.enqueueMany(kFrieren, {1, 3});
        QVERIFY(!refused_many);
        QCOMPARE(refused_many.error(), QStringLiteral("No se pudo guardar la cola de descargas."));

        failQueueWrites(false);
        const auto again = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(again);
        QVERIFY(*again != ep1);
        QCOMPARE((**f_.repository->task(ep1)).state, TaskState::Cancelled);
        QCOMPARE(f_.manager->activeTaskFor(kFrieren, 1)->id, *again);
    }

    // Pausing could not be saved; what is asked before the retry is what stays.
    void theLastActionWinsOverAPendingSave() {
        const auto [ep1, ep2] = startTwoMegaDownloads();
        failQueueWrites(true);
        f_.manager->pause(ep1);
        f_.manager->pause(ep2);
        failQueueWrites(false);
        f_.manager->resume(ep1);
        f_.manager->cancel(ep2);
        QTest::qWait(200);
        QCOMPARE(f_.taskOf(ep1)->state, TaskState::Downloading);
        QCOMPARE((**f_.repository->task(ep1)).state, TaskState::Downloading);
        QCOMPARE((**f_.repository->task(ep2)).state, TaskState::Cancelled);

        // Paused, resumed and paused again with nothing saved in between.
        failQueueWrites(true);
        f_.manager->pause(ep1);
        f_.manager->resume(ep1);
        f_.manager->cancel(ep1);
        failQueueWrites(false);
        QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(ep1)).state, TaskState::Cancelled,
                                  kDownloadTestTimeout);
    }

    // One row the database never takes does not hold back the others.
    void aRowThatCannotBeSavedDoesNotHoldBackTheRest() {
        const auto [ep1, ep2] = startTwoMegaDownloads();
        QVERIFY(f_.database->run(
            QStringLiteral("CREATE TEMP TRIGGER one_row BEFORE UPDATE ON download WHEN NEW.id = %1 "
                           "BEGIN SELECT RAISE(ABORT, 'no'); END")
                .arg(ep1)));
        f_.manager->pauseSeries(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(ep2)).state, TaskState::Paused,
                                  kDownloadTestTimeout);
        QCOMPARE((**f_.repository->task(ep1)).state, TaskState::Downloading);
        QVERIFY(f_.database->run(QStringLiteral("DROP TRIGGER temp.one_row")));
        QTRY_COMPARE_WITH_TIMEOUT((**f_.repository->task(ep1)).state, TaskState::Paused,
                                  kDownloadTestTimeout);
    }

    // A hundred episodes, one action: one transaction and one signal per episode.
    void anActionCostsOneTransactionWhateverItsEpisodes() {
        f_.engine->setAutoReady(false);
        QList<double> numbers;
        for (int i = 1; i <= 100; ++i) {
            numbers.append(i);
        }
        QSignalSpy changed(f_.manager.get(), &DownloadManager::taskChanged);
        QSignalSpy removed(f_.manager.get(), &DownloadManager::taskRemoved);
        const auto cost = [&](const char* name, const std::function<void()>& action) {
            changed.clear();
            removed.clear();
            const int before = walCommitCount(f_.dbPath);
            action();
            const int commits = walCommitCount(f_.dbPath) - before;
            qInfo("%s: %d transactions, %d changed, %d removed", name, commits,
                  static_cast<int>(changed.size()), static_cast<int>(removed.size()));
            return std::tuple(commits, changed.size(), removed.size());
        };
        using Cost = std::tuple<int, qsizetype, qsizetype>;
        const auto failAll = [&] {
            f_.manager->shutdown([] {}, false);
            const auto rows = f_.repository->all();
            for (auto row : *rows) {
                row.state = TaskState::Failed;
                row.issue = TaskIssue::SourceRemoved;
                QVERIFY(f_.repository->save(row));
            }
        };

        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QCOMPARE(cost("enqueue", [&] { QVERIFY(f_.enqueueMany(kFrieren, numbers)); }),
                 Cost(1, 0, 0));
        f_.manager->pauseSeries(kFrieren);
        // The order of the other series changes too.
        QCOMPARE(cost("move first", [&] { f_.manager->reorder({kFrieren, kBebop}); }),
                 Cost(1, 101, 0));
        QCOMPARE(cost("resume", [&] { f_.manager->resumeSeries(kFrieren); }), Cost(1, 100, 0));
        QCOMPARE(f_.taskFor(kFrieren, 100)->state, TaskState::Queued);
        f_.manager->pauseSeries(kFrieren);
        QCOMPARE(cost("ask again for paused",
                      [&] { QCOMPARE(f_.enqueueMany(kFrieren, numbers)->restarted, 100); }),
                 Cost(1, 100, 0));
        f_.manager->pauseSeries(kFrieren);
        QCOMPARE(cost("force", [&] { f_.manager->forceSeries(kFrieren); }), Cost(1, 100, 0));
        QVERIFY(f_.taskFor(kFrieren, 100)->forced);

        failAll();
        f_.makeManager(true);
        f_.engine->setAutoReady(false);
        QSignalSpy retried(f_.manager.get(), &DownloadManager::taskChanged);
        int before = walCommitCount(f_.dbPath);
        f_.manager->retryFailed(kFrieren);
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        QCOMPARE(retried.size(), 100);

        failAll();
        f_.makeManager(true);
        QSignalSpy gone(f_.manager.get(), &DownloadManager::taskRemoved);
        before = walCommitCount(f_.dbPath);
        f_.manager->removeAll(f_.finishedIds(kFrieren));
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        QCOMPARE(gone.size(), 100);
        QCOMPARE(f_.repository->all()->size(), 1);
    }

    // Quitting AnimeHub asks the engine to save its session only while a native transfer has
    // bytes in it (production passes save_session = true; tests elsewhere skip the wait).
    void quittingSavesTheEngineSessionOnlyWithANativeTransfer() {
        // Nothing transferring (only a finished episode): the engine stops at once.
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        const auto done = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(done);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*done)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; });
        QVERIFY(stopped);
        QCOMPARE(f_.engine->shutdownCount(), 1);
        QVERIFY(!f_.engine->lastSaveSession());

        // A transfer in progress: the session is saved and the task goes back in line.
        f_.restart();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        const auto running =
            f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(running);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(*running)->state == TaskState::Downloading &&
                                     f_.taskOf(*running)->bytesDone > 0,
                                 kDownloadTestTimeout);
        stopped = false;
        f_.manager->shutdown([&] { stopped = true; });
        QVERIFY(stopped);
        QCOMPARE(f_.engine->shutdownCount(), 1);
        QVERIFY(f_.engine->lastSaveSession());
        QCOMPARE((**f_.repository->task(*running)).state, TaskState::Queued);

        // A paused transfer still has bytes in the engine: its session is saved too.
        f_.restart();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*running)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        const auto paused = f_.manager->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(paused);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(*paused)->state == TaskState::Downloading &&
                                     f_.taskOf(*paused)->bytesDone > 0,
                                 kDownloadTestTimeout);
        f_.manager->pause(*paused);
        QCOMPARE(f_.taskOf(*paused)->state, TaskState::Paused);
        stopped = false;
        f_.manager->shutdown([&] { stopped = true; });
        QVERIFY(stopped);
        QVERIFY(f_.engine->lastSaveSession());
        QCOMPARE((**f_.repository->task(*paused)).state, TaskState::Paused);
    }

    void anEpisodeMovesWithinItsSeriesAndStaysThereAcrossRestarts() {
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2, 3}));
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        f_.manager->pauseAll();
        const auto id = [this](double number) { return f_.taskFor(kFrieren, number)->id; };
        const int before = walCommitCount(f_.dbPath);
        f_.manager->reorderEpisodes(kFrieren, {id(3), id(1), id(2)});
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        const QList<Episode> custom{{kFrieren, 3}, {kFrieren, 1}, {kFrieren, 2}, {kBebop, 1}};
        QCOMPARE(f_.listed(), custom);
        f_.restart();
        QCOMPARE(f_.listed(), custom);
        // Its series moves whole, and what joins it goes last.
        f_.manager->reorder({kBebop, kFrieren});
        QCOMPARE(f_.listed(),
                 (QList<Episode>{{kBebop, 1}, {kFrieren, 3}, {kFrieren, 1}, {kFrieren, 2}}));
        QVERIFY(f_.enqueueMany(kFrieren, {4}));
        QCOMPARE(f_.listed().last(), (Episode{kFrieren, 4}));
        // By number again, a new one finds its place by number.
        f_.manager->reorderEpisodes(kFrieren, {id(1), id(2), id(3), id(4)});
        QVERIFY(f_.enqueueMany(kFrieren, {2.5}));
        QCOMPARE(f_.listed(), (QList<Episode>{{kBebop, 1},
                                              {kFrieren, 1},
                                              {kFrieren, 2},
                                              {kFrieren, 2.5},
                                              {kFrieren, 3},
                                              {kFrieren, 4}}));
    }

    void theQueueDownloadsInTheOrderGiven() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.manager->setQueueRunning(false);
        const auto queued = f_.enqueueMany(kFrieren, {1, 2, 3});
        QVERIFY(queued);
        const auto id = [this](double number) { return f_.taskFor(kFrieren, number)->id; };
        f_.manager->reorderEpisodes(kFrieren, {id(3), id(1), id(2)});
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        f_.manager->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, kDownloadTestTimeout);
        QCOMPARE(f_.resolved(), (QList<Episode>{{kFrieren, 3}, {kFrieren, 1}, {kFrieren, 2}}));
    }

    void severalLeaveInOneTransactionAndComeBackWhereTheyWere() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2, 3}));
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->bytesDone > 0, kDownloadTestTimeout);
        f_.manager->pause(f_.taskFor(kFrieren, 3)->id);
        f_.manager->setQueueRunning(false);
        const auto order = f_.listed();
        QList<qint64> ids;
        for (const auto& task : f_.manager->tasks()) {
            if (task.slug == kFrieren || task.number == 2) {
                ids.append(task.id);
            }
        }
        QSignalSpy dismissed(f_.manager.get(), &DownloadManager::dismissed);
        const int before = walCommitCount(f_.dbPath);
        const auto removed = f_.manager->removeAll(ids + ids);
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        QCOMPARE(removed.size(), 4);
        QCOMPARE(dismissed.size(), 2); // once per series
        QCOMPARE(f_.listed(), (QList<Episode>{{kBebop, 1}}));
        QCOMPARE(f_.repository->all()->size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(leftovers(f_.downloadsDir).isEmpty(), kDownloadTestTimeout);

        // Asked for again meanwhile: that one stays, and nothing is twice.
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        const auto again = f_.taskFor(kFrieren, 2)->id;
        QCOMPARE(f_.manager->putBack(removed), 3);
        QCOMPARE(f_.manager->putBack(removed), 0);
        QCOMPARE(f_.taskFor(kFrieren, 2)->id, again);
        QCOMPARE(f_.manager->tasks().size(), 5);
        QCOMPARE(f_.taskFor(kFrieren, 1)->bytesDone, 0);
        QVERIFY(f_.taskFor(kFrieren, 3)->state == TaskState::Paused);
        f_.restart();
        QCOMPARE(f_.manager->tasks().size(), 5);
        QCOMPARE(f_.listed().first(), order.first());
    }

    void aRemovalUndoneAtOnceTransfersAgain() {
        f_.maxConcurrent = 1;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone > 0, kDownloadTestTimeout);
        QCOMPARE(f_.manager->putBack(f_.manager->removeAll({id})), 1);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->state == TaskState::Downloading &&
                                     f_.taskOf(id)->bytesDone > 0,
                                 kDownloadTestTimeout);
        QVERIFY(!leftovers(f_.downloadsDir).isEmpty());
    }

    // Paused, no transfer holds its files; those of the other one, which stays out, do go.
    void aPausedOneBroughtBackKeepsItsFiles() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.engine->activeGids().size(), 2, kDownloadTestTimeout);
        f_.manager->pauseAll();
        // No transfer holds the files any more.
        int found = 0;
        f_.restart(true, [&found](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            found += QFileInfo::exists(entry.partialPath) ? 1 : 0;
            FakeTransferEngine::writeBytes(entry.partialPath, megaEncrypted());
            entry.status = decltype(entry.status)::Complete;
            entry.completedBytes = entry.totalBytes = megaEncrypted().size();
            return std::nullopt;
        });
        const auto back = f_.taskFor(kFrieren, 1)->id;
        const auto gone = f_.taskFor(kFrieren, 2)->id;
        const auto partial = f_.taskOf(back)->targetPath + QStringLiteral(".mega");
        const auto other = f_.taskOf(gone)->targetPath + QStringLiteral(".mega");
        QVERIFY(QFileInfo::exists(partial) && QFileInfo::exists(other));
        const auto removed = f_.manager->removeAll({back, gone});
        QCOMPARE(removed.size(), 2);
        const auto first = std::ranges::find(removed, back, &Task::id);
        QCOMPARE(f_.manager->putBack({*first}), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(other), kDownloadTestTimeout);

        const int added = f_.engine->addCount();
        f_.manager->resume(back);
        f_.manager->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(back)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.engine->addCount(), added + 1);
        QCOMPARE(found, 1);
        QTRY_VERIFY_WITH_TIMEOUT(leftovers(f_.downloadsDir).isEmpty(), kDownloadTestTimeout);
    }

    // Red zone: half done, removed and brought back, it goes on from its bytes.
    void aRemovalUndoneGoesOnFromWhatItHad() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        const auto half = megaEncrypted().size() / 2;
        f_.engine->setAutoHold(half, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        const auto other = f_.taskFor(kFrieren, 2)->id;
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone == half &&
                                     f_.taskOf(other)->bytesDone == half,
                                 kDownloadTestTimeout);
        const auto before = *f_.taskOf(id);
        const auto partial = before.targetPath + QStringLiteral(".mega");
        const auto others = f_.taskOf(other)->targetPath + QStringLiteral(".mega");
        f_.manager->setQueueRunning(false);
        const auto removed = f_.manager->removeAll({id, other});
        QCOMPARE(removed.size(), 2);
        QVERIFY(f_.manager->tasks().isEmpty());

        QCOMPARE(f_.manager->putBack({*std::ranges::find(removed, id, &Task::id)}), 1);
        QCOMPARE(f_.taskOf(id)->bytesDone, half);
        QCOMPARE(f_.taskOf(id)->sourceId, before.sourceId);
        // The one nobody brings back loses its files; by then, so would this one.
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(others), kDownloadTestTimeout);
        QCOMPARE(QFileInfo(partial).size(), half);
        qint64 found = 0;
        f_.engine->setAddHandler([&found](FakeTransferEngine::Entry& entry) {
            found = QFileInfo(entry.partialPath).size();
            FakeTransferEngine::writeBytes(entry.partialPath, megaEncrypted());
            entry.status = decltype(entry.status)::Complete;
            entry.completedBytes = entry.totalBytes = megaEncrypted().size();
            return std::optional<QString>();
        });
        f_.manager->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(found, half);
        QTRY_VERIFY_WITH_TIMEOUT(leftovers(f_.downloadsDir).isEmpty(), kDownloadTestTimeout);
    }

    // The wait for the undo outlives AnimeHub: what was left out goes at the next start, a MEGA
    // file without its control file included; what came back goes on.
    void aRemovalRightBeforeClosingEndsAtTheNextStart() {
        f_.undoTime = std::chrono::minutes(10);
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        const auto half = megaEncrypted().size() / 2;
        f_.engine->setAutoHold(half, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        const auto other = f_.taskFor(kFrieren, 2)->id;
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone == half &&
                                     f_.taskOf(other)->bytesDone == half,
                                 kDownloadTestTimeout);
        const auto partial = f_.taskOf(id)->targetPath + QStringLiteral(".mega");
        const auto gone = f_.taskOf(other)->targetPath + QStringLiteral(".mega");
        f_.manager->setQueueRunning(false);
        const auto removed = f_.manager->removeAll({id, other});
        QCOMPARE(f_.manager->putBack({*std::ranges::find(removed, id, &Task::id)}), 1);
        QVERIFY(QFile::remove(gone + QStringLiteral(".aria2")));
        QCOMPARE(f_.repository->abandoned()->size(), 1);
        f_.restart();
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(gone), kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(f_.repository->abandoned()->isEmpty(), kDownloadTestTimeout);
        QCOMPARE(QFileInfo(partial).size(), half);
        QCOMPARE(f_.taskOf(id)->bytesDone, half);
    }

    // Asked for again instead of brought back, it is another download: from nothing.
    void anEpisodeAskedForAgainStartsFromNothing() {
        f_.undoTime = std::chrono::minutes(10);
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone > 0, kDownloadTestTimeout);
        const auto partial = f_.taskOf(id)->targetPath + QStringLiteral(".mega");
        const auto removed = f_.manager->removeAll({id});
        QVERIFY(QFileInfo::exists(partial));
        std::optional<bool> found;
        f_.engine->setAddHandler([&found](FakeTransferEngine::Entry& entry) {
            found = QFileInfo::exists(entry.partialPath);
            return std::optional<QString>();
        });
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(found.has_value(), kDownloadTestTimeout);
        QVERIFY(!*found);
        QCOMPARE(f_.taskFor(kFrieren, 1)->targetPath + QStringLiteral(".mega"), partial);
        QCOMPARE(f_.manager->putBack(removed), 0);
        QVERIFY(f_.repository->abandoned()->isEmpty());
    }

    // Red zone: a full disk with bytes that only wait for an undo. The oldest go, as many as the
    // download needs, and the rest keep theirs.
    void roomComesFromWhatOnlyWaitsForItsUndo() {
        const auto half = megaEncrypted().size() / 2;
        const auto [removed, partials] = removeHalfDone({2, 1, 3});
        roomLeft(2 * megaEncrypted().size() - half);
        const auto id = downloadBebop();
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(id)->active(), kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Completed);
        QCOMPARE(sha256File(f_.taskOf(id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
        QVERIFY(!QFileInfo::exists(partials[2]));
        QCOMPARE(QFileInfo(partials[1]).size(), half);
        QCOMPARE(QFileInfo(partials[3]).size(), half);
        QCOMPARE(f_.repository->abandoned()->size(), 2);

        // Undone, the ones with bytes go on from them and the other one from the start.
        f_.manager->setQueueRunning(false);
        QCOMPARE(f_.manager->putBack(removed), 3);
        QCOMPARE(f_.taskFor(kFrieren, 1)->bytesDone, half);
        QCOMPARE(f_.taskFor(kFrieren, 2)->bytesDone, 0);
        QCOMPARE(f_.taskFor(kFrieren, 3)->bytesDone, half);
    }

    // Nor is anything given up, or stopped, for a disk that does not say its room.
    void aDiskThatDoesNotSayItsRoomStopsNothing() {
        const auto [removed, partials] = removeHalfDone({1});
        room_ = [] { return qint64(-1); };
        const auto id = downloadBebop();
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(id)->active(), kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Completed);
        QCOMPARE(QFileInfo(partials[1]).size(), megaEncrypted().size() / 2);
    }

    // Red zone: bytes that would not make enough room are not given up for nothing.
    void noUndoIsLostForRoomThatWouldNotBeEnough() {
        const auto half = megaEncrypted().size() / 2;
        const auto [removed, partials] = removeHalfDone({1, 2});
        roomLeft(2 * megaEncrypted().size() - 2 * half - 100);
        const auto id = downloadBebop();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::NoSpace);
        QCOMPARE(QFileInfo(partials[1]).size(), half);
        QCOMPARE(QFileInfo(partials[2]).size(), half);
        f_.manager->setQueueRunning(false);
        QCOMPARE(f_.manager->putBack(removed), 2);
        QCOMPARE(f_.taskFor(kFrieren, 1)->bytesDone, half);
        QCOMPARE(f_.taskFor(kFrieren, 2)->bytesDone, half);
    }

    // The same when the disk fills up during the transfer.
    void aTransferThatFillsTheDiskGetsThatRoomToo() {
        const auto [removed, partials] = removeHalfDone({1});
        int transfers = 0;
        f_.engine->setAddHandler([&](FakeTransferEngine::Entry& entry) {
            if (++transfers == 1) {
                roomLeft(2 * megaEncrypted().size() - 1);
                entry.status = decltype(entry.status)::Error;
                entry.errorCode = 9;
            } else {
                FakeTransferEngine::writeBytes(entry.partialPath, megaEncrypted());
                entry.status = decltype(entry.status)::Complete;
                entry.completedBytes = entry.totalBytes = megaEncrypted().size();
            }
            return std::optional<QString>();
        });
        const auto id = downloadBebop(false);
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(id)->active(), kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Completed);
        QCOMPARE(transfers, 2);
        QVERIFY(!QFileInfo::exists(partials[1]));
    }

    // Red zone: the bytes of a removed episode that are still held are deleted later, by name. The
    // new download of the same episode writes nothing until they are gone: it would lose it.
    void aNewDownloadWaitsForTheOldBytesToGo_data() {
        QTest::addColumn<QString>("again");
        QTest::newRow("undone after its time") << u"undo"_s;
        QTest::newRow("asked for again") << u"ask"_s;
    }
    void aNewDownloadWaitsForTheOldBytesToGo() {
        QFETCH(const QString, again);
        const auto [removed, partials] = removeHalfDone({1});
        // In place of the file, what cannot be deleted either while something is in it.
        const auto partial = partials[1];
        const auto held = partial + u"/held"_s;
        QVERIFY(QFile::remove(partial));
        FakeTransferEngine::writeBytes(held, "old");
        int early = 0;
        f_.engine->setAddHandler([&](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            early += QFileInfo::exists(held) ? 1 : 0;
            QDir(partial).removeRecursively();
            FakeTransferEngine::writeBytes(entry.partialPath, megaEncrypted());
            entry.status = decltype(entry.status)::Active;
            entry.totalBytes = megaEncrypted().size();
            return std::nullopt;
        });
        if (again == u"undo") {
            f_.freeSpace = {};
            f_.manager->setQueueRunning(false);
            // Its time is over, though the file is still held.
            roomLeft(2 * megaEncrypted().size() - 1);
            QVERIFY(f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual));
            f_.manager->setQueueRunning(true);
            QTRY_COMPARE_WITH_TIMEOUT(f_.repository->abandoned()->size(), 0, kDownloadTestTimeout);
            f_.manager->cancelSeries(kBebop);
            QCOMPARE(f_.manager->putBack(removed), 1);
        } else {
            QVERIFY(f_.enqueueMany(kFrieren, {1}));
        }
        const auto id = f_.taskFor(kFrieren, 1)->id;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Resolving, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.repository->abandoned()->size(), 0, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Resolving);
        QVERIFY(QDir(partial).removeRecursively()); // let go
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Downloading,
                                  kDownloadTestTimeout);
        QCOMPARE(early, 0);
        QCOMPARE(QFileInfo(partial).size(), megaEncrypted().size());
    }

    // Never let go, nobody knows whose bytes those are: it says so, and does not go on from them.
    void oldBytesThatStayAreNotGoneOnFrom() {
        const auto [removed, partials] = removeHalfDone({1});
        const auto held = partials[1] + u"/held"_s;
        QVERIFY(QFile::remove(partials[1]));
        FakeTransferEngine::writeBytes(held, "old");
        int transfers = 0;
        f_.engine->setAddHandler([&](FakeTransferEngine::Entry&) -> std::optional<QString> {
            ++transfers;
            return u"refused"_s;
        });
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Failed, 30'000);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::Storage);
        QCOMPARE(transfers, 0);
        QVERIFY(QFile::exists(held));
    }

#ifdef Q_OS_LINUX
    // Red zone: a partial file with holes takes less than it measures. Deleting it would not make
    // the room, and would lose its undo.
    void aFileWithHolesMakesTheRoomItTakes() {
        const auto half = megaEncrypted().size() / 2;
        const auto [removed, partials] = removeHalfDone({1});
        QVERIFY(QFile::resize(partials[1], 0));
        QVERIFY(QFile::resize(partials[1], half)); // all of it a hole
        const auto left = 256LL * 1024 * 1024 + 2 * megaEncrypted().size() - half;
        room_ = [left] { return left; };
        const auto id = downloadBebop();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::NoSpace);
        QCOMPARE(QFileInfo(partials[1]).size(), half);
        f_.manager->setQueueRunning(false);
        QCOMPARE(f_.manager->putBack(removed), 1);
        QCOMPARE(f_.taskFor(kFrieren, 1)->bytesDone, half);
    }

    // Its own holes are still to be written: a download that fills the disk needs their room too,
    // when it stops and when it starts again.
    void aTransferWithHolesNeedsTheirRoom() {
        const auto [removed, partials] = removeHalfDone({1});
        const auto size = megaEncrypted().size();
        const auto short_of = [](qint64 bytes) { return 256LL * 1024 * 1024 + bytes - 1; };
        int transfers = 0;
        f_.engine->setAddHandler([&](FakeTransferEngine::Entry& entry) {
            ++transfers;
            FakeTransferEngine::writeBytes(entry.partialPath, {});
            (void)QFile::resize(entry.partialPath, size / 2);
            // What the removed one leaves is enough the first time.
            room_ = [left = short_of(2 * size), first = partials[1]] {
                return left + (QFileInfo::exists(first) ? 0 : 1);
            };
            entry.status = decltype(entry.status)::Error;
            entry.errorCode = 9;
            return std::optional<QString>();
        });
        const auto id = downloadBebop(false);
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(id)->active(), kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::NoSpace);
        QCOMPARE(transfers, 2);
        QVERIFY(!QFileInfo::exists(partials[1]));
        room_ = [left = short_of(2 * size)] { return left; };
        f_.manager->retry(id);
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(id)->active(), kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::NoSpace);
        QCOMPARE(transfers, 2);
    }
#endif

    // Red zone: with its disk away, an episode asked for by hand, or already in the queue, makes
    // no folder on whatever has its place. It waits, says why, and goes on once the disk is back.
    void aDownloadWaitsForItsDisk_data() {
        QTest::addColumn<QString>("instead");
        QTest::addColumn<bool>("queued"); // before the disk went
        for (const auto* instead : {"another disk", "an empty mount point", "nothing"}) {
            for (const bool queued : {false, true}) {
                QTest::addRow("%s, %s", instead, queued ? "queued before" : "asked for then")
                    << QString::fromLatin1(instead) << queued;
            }
        }
    }
    void aDownloadWaitsForItsDisk() {
        QFETCH(const QString, instead);
        QFETCH(const bool, queued);
        FakeDisk disk(f_.root->path());
        downloadTo(disk);
        const auto first = f_.taskFor(kFrieren, 1)->targetPath;
        if (queued) {
            f_.manager->setQueueRunning(false);
            QVERIFY(f_.enqueueMany(kFrieren, {2}));
        }
        disk.unplug(instead);
        const auto before = filesUnder(disk.place());
        if (queued) {
            f_.manager->setQueueRunning(true);
        } else {
            QVERIFY(f_.enqueueMany(kFrieren, {2}));
            QVERIFY(f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual));
        }
        const auto waits = [this](double number) {
            const auto task = f_.taskFor(kFrieren, number);
            return task && task->state == TaskState::Waiting &&
                   task->issue == TaskIssue::DiskAway && !task->retryAt.isValid();
        };
        QTRY_VERIFY_WITH_TIMEOUT(waits(2), kDownloadTestTimeout);
        // The same folder as its other episodes, though it cannot be seen.
        QCOMPARE(QFileInfo(f_.taskFor(kFrieren, 2)->targetPath).absolutePath(),
                 QFileInfo(first).absolutePath());
        f_.manager->retryWaiting(kFrieren);
        QTRY_VERIFY_WITH_TIMEOUT(waits(2), kDownloadTestTimeout);
        f_.restart();
        QTRY_VERIFY_WITH_TIMEOUT(waits(2), kDownloadTestTimeout);
        QCOMPARE(filesUnder(disk.place()), before);

        disk.plug();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(sha256File(f_.taskFor(kFrieren, 2)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
        QVERIFY(QFile::exists(first));
        if (!queued) {
            QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state, TaskState::Completed,
                                      kDownloadTestTimeout);
        }
    }

    // Pulled out in the middle, it is not an error either.
    void aTransferThatLosesItsDiskWaitsForIt() {
        FakeDisk disk(f_.root->path());
        downloadTo(disk);
        int transfers = 0;
        f_.engine->setAddHandler([&](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            if (++transfers == 1) {
                disk.unplug(u"an empty mount point"_s);
                entry.status = decltype(entry.status)::Error;
                entry.errorCode = 17; // aria2: input or output failed
                return std::nullopt;
            }
            FakeTransferEngine::writeBytes(entry.partialPath, megaEncrypted());
            entry.status = decltype(entry.status)::Complete;
            entry.completedBytes = entry.totalBytes = megaEncrypted().size();
            return std::nullopt;
        });
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kFrieren, 2)->issue, TaskIssue::DiskAway);
        QCOMPARE(filesUnder(disk.place()), QStringList{});
        disk.plug();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(transfers, 2);
    }

    // Who replaced the disk says so, by choosing the same folder again or where it says that there
    // is another: downloads go there. Until then they wait, also after another start.
    void aDiskThatReplacedAnotherIsTakenWhenSaid() {
        FakeDisk disk(f_.root->path());
        downloadTo(disk);
        disk.unplug(u"another disk"_s);
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->issue, TaskIssue::DiskAway,
                                  kDownloadTestTimeout);
        f_.restart();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->issueDetail, kAnotherDisk,
                                  kDownloadTestTimeout);
        QCOMPARE(filesUnder(disk.place()), QStringList{f_.downloadsDir});
        QVERIFY(f_.manager->useDisk(f_.downloadsDir));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QVERIFY(QFile::exists(f_.taskFor(kBebop, 1)->targetPath));
    }

    // aria2 ended while it wrote its control file for the first time: which bytes are good is
    // not known, not even when the file has its whole length.
    void bytesWithoutTheirControlFileAreNotTrusted_data() {
        QTest::addColumn<bool>("whole");
        QTest::newRow("half") << false;
        QTest::newRow("whole length") << true;
    }
    void bytesWithoutTheirControlFileAreNotTrusted() {
        QFETCH(bool, whole);
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(whole ? megaEncrypted().size() : 64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone > 0, kDownloadTestTimeout);
        const auto partial = f_.taskOf(id)->targetPath + u".mega"_s;
        f_.manager->pauseAll();
        QVERIFY(QFile::rename(partial + u".aria2"_s, partial + u".aria2__temp"_s));
        std::optional<bool> found;
        f_.restart(true, [&found](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            found = QFileInfo::exists(entry.partialPath) ||
                    QFileInfo::exists(entry.partialPath + u".aria2__temp"_s);
            FakeTransferEngine::writeBytes(entry.partialPath, megaEncrypted());
            entry.status = decltype(entry.status)::Complete;
            entry.completedBytes = entry.totalBytes = megaEncrypted().size();
            return std::nullopt;
        });
        f_.manager->resumeAll();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(found, false);
        QCOMPARE(sha256File(f_.taskOf(id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
        QCOMPARE(videos(), QStringList{QFileInfo(f_.taskOf(id)->targetPath).fileName()});
    }

    // What aria2 was saving goes with the rest: left behind, it would keep the folder.
    void aRemovedSeriesLeavesNothingAria2WasSaving() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone > 0, kDownloadTestTimeout);
        const auto target = f_.taskOf(id)->targetPath;
        const auto folder = QFileInfo(target).absolutePath();
        FakeTransferEngine::writeBytes(target + u".mega.aria2__temp"_s, "ctrl");
        QCOMPARE(f_.manager->removeAll({id}).size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(folder), kDownloadTestTimeout);
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        QCOMPARE(QFileInfo(f_.taskFor(kFrieren, 2)->targetPath).absolutePath(), folder);
    }

    // Its folder is the series' while its partial files are there, and goes with the last one:
    // left behind, the series would download to another.
    void aSeriesRemovedWholeKeepsItsFolder() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto id = f_.taskFor(kFrieren, 1)->id;
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->bytesDone > 0, kDownloadTestTimeout);
        const auto folder = QFileInfo(f_.taskOf(id)->targetPath).absolutePath();
        QCOMPARE(f_.manager->removeAll({id}).size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(folder), kDownloadTestTimeout);
        QVERIFY(QFileInfo::exists(f_.downloadsDir));
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        QCOMPARE(QFileInfo(f_.taskFor(kFrieren, 2)->targetPath).absolutePath(), folder);

        // At the next start, too, before they are gone.
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 2)->bytesDone > 0, kDownloadTestTimeout);
        f_.undoTime = std::chrono::minutes(10);
        f_.restart();
        QCOMPARE(f_.manager->removeAll({f_.taskFor(kFrieren, 2)->id}).size(), 1);
        f_.restart();
        QVERIFY(f_.enqueueMany(kFrieren, {3}));
        QCOMPARE(QFileInfo(f_.taskFor(kFrieren, 3)->targetPath).absolutePath(), folder);
    }

    // JDownloader 2's: what is added goes behind an order the person made; in the order of the
    // numbers, it finds its place.
    void aNewEpisodeGoesBehindAnOrderOfTheirOwn() {
        f_.manager->setQueueRunning(false);
        QVERIFY(f_.enqueueMany(kFrieren, {2, 5}));
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        f_.manager->reorderEpisodes(kFrieren,
                                    {f_.taskFor(kFrieren, 5)->id, f_.taskFor(kFrieren, 2)->id});
        QVERIFY(f_.manager->enqueue(kFrieren, 1, QStringLiteral("Sousou no Frieren"),
                                    TaskOrigin::Automatic));
        QVERIFY(f_.enqueueMany(kFrieren, {4, 3}));
        const QList<Episode> behind{{kFrieren, 5}, {kFrieren, 2}, {kFrieren, 1},
                                    {kFrieren, 3}, {kFrieren, 4}, {kBebop, 1}};
        QCOMPARE(f_.listed(), behind);
        f_.restart();
        QCOMPARE(f_.listed(), behind);

        QList<qint64> by_number;
        for (const auto number : {1, 2, 3, 4, 5}) {
            by_number.append(f_.taskFor(kFrieren, number)->id);
        }
        f_.manager->reorderEpisodes(kFrieren, by_number);
        QVERIFY(f_.enqueueMany(kFrieren, {2.5}));
        QCOMPARE(f_.listed(), (QList<Episode>{{kFrieren, 1},
                                              {kFrieren, 2},
                                              {kFrieren, 2.5},
                                              {kFrieren, 3},
                                              {kFrieren, 4},
                                              {kFrieren, 5},
                                              {kBebop, 1}}));
    }

    void putBackChangesNothingWhenItCannotBeSaved() {
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2}));
        const auto removed = f_.manager->removeAll({f_.taskFor(kFrieren, 1)->id});
        QCOMPARE(removed.size(), 1);
        QVERIFY(f_.database->run(QStringLiteral(
            "CREATE TEMP TRIGGER fail_download_insert BEFORE INSERT ON download BEGIN SELECT "
            "RAISE(ABORT, 'disk full'); END")));
        QSignalSpy refused(f_.manager.get(), &DownloadManager::actionNotSaved);
        QCOMPARE(f_.manager->putBack(removed), 0);
        QCOMPARE(refused.size(), 1);
        QCOMPARE(f_.manager->tasks().size(), 1);
        QVERIFY(f_.database->run(QStringLiteral("DROP TRIGGER temp.fail_download_insert")));
        QCOMPARE(f_.manager->putBack(removed), 1);
    }

private:
    [[nodiscard]] QList<qint64> idsWhere(const std::function<bool(const Task&)>& is) const {
        QList<qint64> ids;
        for (const auto& task : f_.manager->tasks()) {
            if (is(task)) {
                ids.append(task.id);
            }
        }
        return ids;
    }
    [[nodiscard]] QList<qint64> heldIds() const {
        return idsWhere([](const Task& task) { return task.held; });
    }
    [[nodiscard]] QList<qint64> doneIds() const {
        return idsWhere([](const Task& task) { return task.state == TaskState::Completed; });
    }

    // Episodes of Frieren half done, out of the queue one by one with ten minutes to undo it, and
    // their partial files by number.
    std::pair<QList<Task>, QHash<double, QString>> removeHalfDone(const QList<double>& numbers) {
        f_.undoTime = std::chrono::minutes(10);
        f_.maxConcurrent = static_cast<int>(numbers.size());
        f_.freeSpace = [this](const QString&) { return room_ ? room_() : qint64(1) << 40; };
        room_ = {};
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.serveMegaApi();
        const auto half = megaEncrypted().size() / 2;
        f_.engine->setAutoHold(half, megaEncrypted().size());
        QList<Task> removed;
        QHash<double, QString> partials;
        if (!f_.enqueueMany(kFrieren, numbers) ||
            !QTest::qWaitFor(
                [&] {
                    return std::ranges::all_of(numbers, [&](double number) {
                        return f_.taskFor(kFrieren, number)->bytesDone == half;
                    });
                },
                kDownloadTestTimeout)) {
            qFatal("downloads did not start");
        }
        for (const auto number : numbers) {
            partials.insert(number, f_.taskFor(kFrieren, number)->targetPath + u".mega"_s);
            removed.append(f_.manager->removeAll({f_.taskFor(kFrieren, number)->id}));
        }
        return {removed, partials};
    }

    // The downloads go to `disk`, where the first episode of Frieren already is.
    void downloadTo(const FakeDisk& disk) {
        f_.volumeOf = disk.volumeOf();
        f_.diskPatience = disk.patience();
        f_.downloadsDir = disk.downloads();
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.serveMegaApi();
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
    }

    [[nodiscard]] static QStringList filesUnder(const QString& folder) {
        QStringList names;
        QDirIterator it(folder, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            names.append(it.next());
        }
        names.sort();
        return names;
    }

    // From now on the disk has `bytes` left over the margin, and what is deleted from it.
    void roomLeft(qint64 bytes) {
        const auto used = [this] {
            qint64 sum = 0;
            QDirIterator it(f_.downloadsDir, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                sum += it.nextFileInfo().size();
            }
            return sum;
        };
        room_ = [used, capacity = 256LL * 1024 * 1024 + bytes + used()] {
            return capacity - used();
        };
    }

    qint64 downloadBebop(bool completes = true) {
        if (completes) {
            f_.engine->setAutoComplete(megaEncrypted());
        }
        const auto id = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        return id.value_or(0);
    }

    // Two MEGA episodes of Frieren transferring, with bytes on disk and the engine holding them.
    std::pair<qint64, qint64> startTwoMegaDownloads() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        const auto ep1 = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto ep2 = f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        if (!ep1 || !ep2) {
            qFatal("enqueue failed");
        }
        if (!QTest::qWaitFor(
                [&] {
                    return f_.taskOf(*ep1)->state == TaskState::Downloading &&
                           f_.taskOf(*ep1)->bytesDone > 0 &&
                           f_.taskOf(*ep2)->state == TaskState::Downloading &&
                           f_.taskOf(*ep2)->bytesDone > 0;
                },
                kDownloadTestTimeout)) {
            qFatal("downloads did not start");
        }
        return {*ep1, *ep2};
    }

    // Another program holds the database: every write fails once its wait is over.
    std::unique_ptr<storage::Database> other_;
    void lockDatabase() {
        QVERIFY(f_.database->run(QStringLiteral("PRAGMA busy_timeout = 60")));
        auto opened = storage::Database::open(f_.dbPath);
        QVERIFY(opened);
        other_ = std::move(*opened);
        QVERIFY(other_->run(QStringLiteral("BEGIN IMMEDIATE")));
    }
    void unlockDatabase() {
        QVERIFY(other_->run(QStringLiteral("ROLLBACK")));
        other_.reset();
    }

    [[nodiscard]] QStringList videos() const {
        QStringList names;
        QDirIterator it(f_.downloadsDir, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            names.append(QFileInfo(it.next()).fileName());
        }
        names.sort();
        return names;
    }

    // Makes every UPDATE of the queue fail, as a full disk or an I/O error would.
    void failQueueWrites(bool fail) {
        const auto sql =
            fail ? QStringLiteral("CREATE TEMP TRIGGER fail_download_update BEFORE UPDATE ON "
                                  "download BEGIN SELECT RAISE(ABORT, 'disk full'); END")
                 : QStringLiteral("DROP TRIGGER temp.fail_download_update");
        QVERIFY(f_.database->run(sql));
    }
};

QTEST_GUILESS_MAIN(DownloadManagerQueueTest)
#include "download_manager_queue_test.moc"
