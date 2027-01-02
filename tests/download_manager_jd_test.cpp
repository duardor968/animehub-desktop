#include "download_test_support.h"
#include "folder_link.h"

#include <QSignalSpy>
#include <QTest>
#include <QTimeZone>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

// Fast in-memory DownloadManager suite covering JDownloader / MyJDownloader hand-over, mirror
// deduplication, extraction wait, launch retries, staging rollback, and unchanged-poll zero-write.
class DownloadManagerJdTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;

private slots:
    void init() {
        f_.init();
    }

    void cleanup() {
        f_.cleanup();
    }

    void jdReconcilesAfterRestartAndWaitsForExtraction() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        auto created = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->engineJobId, 77);
        QCOMPARE(f_.taskOf(id)->engineLinkIds, QList<qint64>{88});
        const auto destination = f_.taskOf(id)->engineDestination;
        QCOMPARE(f_.taskOf(id)->targetPath, f_.episodePath(kFrieren, 1));
        QVERIFY(destination.startsWith(QDir(f_.downloadsDir).filePath(titleOf(kFrieren))));
        f_.downloadEngine = DownloadEngine::Native;
        f_.restart();
        QCOMPARE(f_.taskOf(id)->engine, DownloadEngine::JDownloaderLocal);
        QCOMPARE(f_.taskOf(id)->engineDestination, destination);
        QCOMPARE(jd.submissions, 1);
        jd.finished = true;
        jd.extracting = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->enginePhase, QStringLiteral("extracting"),
                                  kDownloadTestTimeout);
        QVERIFY(f_.taskOf(id)->state != TaskState::Completed);
        QVERIFY(QDir(destination).mkpath(QStringLiteral("Extracted/Season 1")));
        QFile media(QDir(destination).filePath(QStringLiteral("Extracted/episode.mkv")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        jd.extracting = false;
        jd.extracted = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
        QVERIFY(f_.library->episodeLocations(kFrieren, 1)->size() == 1);
        QCOMPARE(f_.taskOf(id)->targetPath, f_.episodePath(kFrieren, 1) + QStringLiteral(".mkv"));
        QCOMPARE(sha256File(f_.taskOf(id)->targetPath),
                 QString::fromLatin1(
                     QCryptographicHash::hash("12345678", QCryptographicHash::Sha256).toHex()));
        QVERIFY(!QFileInfo::exists(media.fileName()));
        QVERIFY(!QFileInfo::exists(destination));
        for (const auto& r : f_.server->requests()) {
            QVERIFY(r.path != "/downloadcontroller/start" && r.path != "/downloadcontroller/stop" &&
                    r.path != "/downloadcontroller/pause");
        }
    }

    // With everything in JDownloader, adding leaves it working and AnimeHub's queue as it was; what
    // is added for later is not sent until the person says so.
    void addingNeverTouchesTheQueueWithEverythingInJDownloader_data() {
        QTest::addColumn<bool>("starts");
        QTest::newRow("on") << true;
        QTest::newRow("off") << false;
    }
    void addingNeverTouchesTheQueueWithEverythingInJDownloader() {
        QFETCH(bool, starts);
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        for (const auto& slug : {kFrieren, kBebop}) {
            f_.resolveTo(
                resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}),
                slug);
        }
        QVERIFY(f_.enqueueMany(kBebop, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved && f_.taskFor(kBebop, 1)->handedOver() &&
                                     f_.taskFor(kBebop, 1)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        f_.enqueueStartsQueue = starts;
        QSignalSpy told(f_.manager.get(), &DownloadManager::queueStateChanged);
        const auto added = f_.enqueueMany(kFrieren, {1});
        QCOMPARE(added->started, starts);
        QCOMPARE(told.size(), 0);
        QVERIFY(f_.manager->queueRunning());
        QCOMPARE(f_.manager->heldCount(), starts ? 0 : 1);
        if (!starts) {
            const auto polls = jd.polls; // it goes on being watched, alone
            QTRY_VERIFY_WITH_TIMEOUT(jd.polls > polls + 1, kDownloadTestTimeout);
            QCOMPARE(jd.submissions, 1);
            QCOMPARE(f_.taskFor(kBebop, 1)->state, TaskState::Downloading);
            QVERIFY(!f_.taskFor(kFrieren, 1)->handedOver());
            f_.manager->resume(f_.taskFor(kFrieren, 1)->id);
        }
        QTRY_COMPARE_WITH_TIMEOUT(jd.submissions, 2, kDownloadTestTimeout);
    }

    // What JDownloader has cannot be held: failed there and added again with the switch off, it is
    // tried again, and only what is new waits. One it never answered for is not sent twice.
    void whatFailedInJDownloaderIsTriedAgainWithTheSwitchOff() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        f_.server->json("/downloadsV2/queryLinks", R"({"data":{}})");
        const auto fails = [this] {
            QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->state, TaskState::Failed,
                                      kDownloadTestTimeout);
            QVERIFY(f_.taskFor(kFrieren, 1)->handedOver());
        };
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        fails();
        f_.enqueueStartsQueue = false;
        const auto again = f_.enqueueMany(kFrieren, {1});
        QCOMPARE(again->restarted, 1);
        QVERIFY(again->started);
        QCOMPARE(again->taskIds, QList{f_.taskFor(kFrieren, 1)->id});
        QCOMPARE(f_.manager->heldCount(), 0);
        fails();
        QVERIFY(f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual));
        QVERIFY(f_.taskFor(kFrieren, 1)->state != TaskState::Failed);
        fails();
        const auto more = f_.enqueueMany(kFrieren, {1, 2});
        QCOMPARE(more->added, 1);
        QCOMPARE(more->restarted, 1);
        QVERIFY(!more->started);
        QVERIFY(f_.taskFor(kFrieren, 2)->held);
        fails();
        QCOMPARE(jd.submissions, 1);

        auto unanswered = *f_.taskFor(kFrieren, 1);
        unanswered.engineJobId = 0;
        QVERIFY(f_.repository->save(unanswered));
        f_.restart();
        const auto refused = f_.enqueueMany(kFrieren, {1});
        QCOMPARE(refused->restarted, 0);
        QVERIFY(!refused->started);
        QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Failed);
    }

    // What each one ends as says whether it goes, not the switch nor the queue: JDownloader's own
    // is watched whatever they say, also while it cannot be reached; one it never answered for
    // stays failed, and one that waits for the person does not go because a rule asks for it.
    void whatJDownloaderHasSaysWhetherItGoes_data() {
        QTest::addColumn<QString>("task");
        QTest::addColumn<QString>("queue");
        QTest::addColumn<bool>("starts");
        for (const auto* queue : {"running", "paused", "out of hours"}) {
            for (const auto* task : {"failed there", "out of reach", "never answered for"}) {
                for (const bool starts : {true, false}) {
                    QTest::addRow("%s, %s, %s", task, queue, starts ? "on" : "off")
                        << QString::fromLatin1(task) << QString::fromLatin1(queue) << starts;
                }
            }
            QTest::addRow("held and asked for by a rule, %s", queue)
                << QStringLiteral("held") << QString::fromLatin1(queue) << false;
        }
    }
    void whatJDownloaderHasSaysWhetherItGoes() {
        QFETCH(QString, task);
        QFETCH(QString, queue);
        QFETCH(bool, starts);
        const bool held = task == u"held";
        const bool goes = task == u"failed there" || task == u"out of reach";
        auto now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(23, 30),
                                               QTimeZone::fromSecondsAheadOfUtc(2 * 3600));
        f_.nowLocal = [now] { return *now; };
        f_.schedule = {.mode = ScheduleMode::Window,
                       .startMinute = 23 * 60,
                       .endMinute = 7 * 60,
                       .daysMask = kAllDaysMask};
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        f_.server->json("/downloadsV2/queryLinks", R"({"data":{}})");
        f_.restart();
        f_.enqueueStartsQueue = !held;
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        if (!held) {
            QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kFrieren, 1)->state, TaskState::Failed,
                                      kDownloadTestTimeout);
            QVERIFY(f_.taskFor(kFrieren, 1)->handedOver());
        }
        auto kept = *f_.taskFor(kFrieren, 1);
        if (task == u"never answered for") {
            kept.engineJobId = 0;
        } else if (task == u"out of reach") {
            kept.state = TaskState::Waiting;
            kept.issue = TaskIssue::Engine;
            kept.retryAt = QDateTime::currentDateTimeUtc().addSecs(3600);
        }
        QVERIFY(f_.repository->save(kept));
        if (queue == u"out of hours") {
            now->setTime(QTime(12, 0));
        }
        f_.restart();
        f_.manager->setQueueRunning(queue != u"paused");
        QCOMPARE(f_.manager->scheduleBlocked(), queue == u"out of hours");

        f_.enqueueStartsQueue = starts;
        const auto again = f_.manager->enqueueMany(
            kFrieren, {1}, titleOf(kFrieren), held ? TaskOrigin::Automatic : TaskOrigin::Manual);
        const auto state = f_.taskFor(kFrieren, 1)->state;
        QCOMPARE(again->started, goes);
        QCOMPARE(state, held                      ? TaskState::Paused
                        : task == u"out of reach" ? TaskState::Waiting
                        : task == u"failed there" ? TaskState::Downloading
                                                  : TaskState::Failed);
        QCOMPARE(again->restarted, task == u"failed there" ? 1 : 0);
        QCOMPARE(jd.submissions, held ? 0 : 1);
        // Forced, one it never answered for does not go either.
        const auto forced =
            f_.manager->enqueueMany(kFrieren, {1}, titleOf(kFrieren), TaskOrigin::Manual, {},
                                    std::nullopt, EnqueuePolicy::Force);
        QCOMPARE(forced->started, task != u"never answered for");
    }

    void jdCanonicalDestinationNeverOverwritesExistingCopy() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto created =
            f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        const auto base = f_.taskOf(id)->targetPath;
        QFile existing(base + QStringLiteral(".mkv"));
        QVERIFY(existing.open(QIODevice::WriteOnly));
        QCOMPARE(existing.write("old-copy"), 8);
        existing.close();
        const auto oldHash = sha256File(existing.fileName());
        const auto stage = f_.taskOf(id)->engineDestination;
        QFile media(QDir(stage).filePath(QStringLiteral("provider.mkv")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("new-copy"), 8);
        media.close();
        const auto newHash = sha256File(media.fileName());
        QVERIFY(QDir(stage).mkpath(QStringLiteral("Sample")));
        QFile notes(QDir(stage).filePath(QStringLiteral("provider.nfo")));
        QVERIFY(notes.open(QIODevice::WriteOnly));
        QCOMPARE(notes.write("notes"), 5);
        notes.close();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->targetPath, base + QStringLiteral(" (2).mkv"));
        QCOMPARE(sha256File(f_.taskOf(id)->targetPath), newHash);
        QCOMPARE(sha256File(existing.fileName()), oldHash);
        QVERIFY(!QFileInfo::exists(media.fileName()));
        QVERIFY(QFileInfo::exists(notes.fileName()));
        QVERIFY(QFileInfo(QDir(stage).filePath(QStringLiteral("Sample"))).isDir());
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    void jdTasksLeaveTheNativeSlotsFree() {
        const DownloadManager::Services defaults{*f_.api,        *f_.engine,     *f_.mega,
                                                 *f_.pixeldrain, *f_.repository, *f_.library};
        QCOMPARE(defaults.jdPollInterval, std::chrono::seconds(5));
        QVERIFY(defaults.jdPollInterval > defaults.pollInterval);
        f_.maxConcurrent = 1;
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto handed = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(handed);
        // JDownloader's own pace asks for it, with nothing native to watch.
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved && jd.polls >= 5, kDownloadTestTimeout);
        // At a pace that never comes, only the question of a start is left: a whole native
        // download, watched every 10 ms, asks JDownloader nothing.
        f_.jdPollInterval = std::chrono::hours(1);
        const auto before = jd.polls;
        f_.restart();
        QTRY_VERIFY_WITH_TIMEOUT(jd.polls > before, kDownloadTestTimeout);
        f_.downloadEngine = DownloadEngine::Native;
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.serveMegaApi();
        const auto native = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(native);
        QTRY_VERIFY_WITH_TIMEOUT(f_.megaCalls > 0, kDownloadTestTimeout);
        const auto asked = jd.polls;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*native)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*handed)->state, TaskState::Downloading);
        QCOMPARE(jd.polls, asked);
    }

    void jdJobWithoutFilesFailsAndARetryHandsItOverAgain() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.server->route("GET", "/linkgrabberv2/queryLinks", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":[]}"};
        });
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::SourceRemoved);
        QCOMPARE(f_.taskOf(*id)->issueDetail,
                 QStringLiteral("JDownloader no encontró ningún archivo en el enlace."));
        QVERIFY(!f_.taskOf(*id)->handedOver());
        QCOMPARE(jd.submissions, 1);

        jd.install(*f_.server);
        f_.manager->retry(*id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(jd.submissions, 2);
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Downloading);
    }

    // Its folder turned into a way to another one: what is in that one is not its to take. The way
    // to the downloads folder can be a link, though: the person made it.
    void jdTakesNothingFromWhereItsFolderLeads_data() {
        QTest::addColumn<bool>("own");
        QTest::newRow("its folder is a link") << false;
        QTest::newRow("the downloads folder is one") << true;
    }
    void jdTakesNothingFromWhereItsFolderLeads() {
        QFETCH(bool, own);
        const auto outside = f_.root->filePath(QStringLiteral("Videos"));
        QVERIFY(QDir().mkpath(outside));
        if (own) {
            f_.downloadsDir = f_.root->filePath(QStringLiteral("Linked"));
            QVERIFY(linkFolder(outside, f_.downloadsDir));
        }
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        const auto stage = f_.taskOf(*id)->engineDestination;
        if (!own) {
            QDir(stage).removeRecursively();
            QVERIFY(QDir().mkpath(QFileInfo(stage).absolutePath()));
            QVERIFY(linkFolder(outside, stage));
        }
        QFile media(QDir(stage).filePath(QStringLiteral("a.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly) && media.write("video") == 5);
        media.close();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state,
                                  own ? TaskState::Completed : TaskState::Failed,
                                  kDownloadTestTimeout);
        QCOMPARE(QFile::exists(media.fileName()), !own);
    }

    void jdOrganizationFailurePreservesSourceAndRetriesSameJob() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto created =
            f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        const auto base = f_.taskOf(id)->targetPath;
        const auto stage = f_.taskOf(id)->engineDestination;
        QFile media(QDir(stage).filePath(QStringLiteral("provider.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("verified"), 8);
        media.close();
        const auto hash = sha256File(media.fileName());
        QFile blocker(f_.root->filePath(QStringLiteral("blocked-directory")));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.write("file");
        blocker.close();
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        auto pinned = *f_.taskOf(id);
        pinned.targetPath = blocker.fileName() + QStringLiteral("/episode");
        QVERIFY(f_.repository->save(pinned));
        f_.manager.reset();
        f_.engine.reset();
        f_.makeManager();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->issue, TaskIssue::Storage);
        QCOMPARE(sha256File(media.fileName()), hash);
        QVERIFY(f_.library->episodeLocations(kFrieren, 1)->isEmpty());
        QCOMPARE(jd.submissions, 1);
        pinned = *f_.taskOf(id);
        pinned.targetPath = base;
        QVERIFY(f_.repository->save(pinned));
        f_.restart();
        f_.manager->retry(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->targetPath, base + QStringLiteral(".mp4"));
        QCOMPARE(sha256File(f_.taskOf(id)->targetPath), hash);
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    void jdCancellationDuringSubmissionWaitsForOwnedIds() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.submitDelay = 80;
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE(jd.submissions, 1);
        f_.manager->cancel(*id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Cancelled,
                                  kDownloadTestTimeout);
        QVERIFY(jd.scoped);
        QCOMPARE(jd.removed, 1);
        QVERIFY(!jd.moved);
    }

    // Taken out of the queue by AnimeHub and not let go by JDownloader, it is there to be seen;
    // what the person does with it from then on is as with any other.
    void whatJDownloaderDoesNotLetGoIsThePersonsAgain() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Automatic);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        f_.server->json("/downloadsV2/queryLinks", "{\"data\":null}");
        f_.manager->withdraw({*id}, {});
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        jd.install(*f_.server);
        f_.manager->retry(*id);
        f_.manager->cancel(*id);
        QTRY_COMPARE_WITH_TIMEOUT(jd.removed, 1, kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(*id) || !f_.taskOf(*id)->active(),
                                 kDownloadTestTimeout);
        QVERIFY(f_.taskOf(*id));
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Cancelled);
    }

    // Red zone: asked for again while JDownloader lets go of it, it starts over once it has.
    void askedForAgainWhileJDownloaderLetsGoItStartsOver_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<bool>("withdrawn"); // by AnimeHub, else cancelled by hand
        QTest::addColumn<bool>("closes");    // AnimeHub, between each two steps
        for (const bool closes : {false, true}) {
            for (const bool withdrawn : {true, false}) {
                for (const auto* how :
                     {"added", "one by one", "for later", "first", "from the list",
                      "later and then first", "by itself", "then cancelled"}) {
                    QTest::addRow("%s, %s%s", withdrawn ? "withdrawn" : "cancelled", how,
                                  closes ? ", closed" : "")
                        << QString::fromLatin1(how) << withdrawn << closes;
                }
            }
        }
    }
    void askedForAgainWhileJDownloaderLetsGoItStartsOver() {
        QFETCH(const QString, how);
        QFETCH(const bool, withdrawn);
        QFETCH(const bool, closes);
        const auto step = [&] {
            if (closes) {
                f_.restart();
            }
        };
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        bool letsGo = false;
        f_.server->route("GET", "/linkgrabberv2/abort", [&letsGo](const auto&) {
            return letsGo ? HttpTestServer::Response{.body = "{\"data\":true}"}
                          : HttpTestServer::Response{.status = 503};
        });
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Automatic);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        if (withdrawn) {
            f_.manager->withdraw({id}, {});
        } else {
            f_.manager->cancel(id);
        }
        QVERIFY(f_.taskOf(id)->beingCancelled());
        step();
        const bool later = how.contains(u"later");
        const bool forced = how.contains(u"first") || how == u"from the list";
        f_.enqueueStartsQueue = !later;
        if (how == u"one by one") {
            QCOMPARE(*f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual), id);
        } else if (how == u"from the list") {
            f_.manager->forceTask(id);
        } else {
            const auto queued = f_.manager->enqueueMany(
                kFrieren, {1}, titleOf(kFrieren),
                how == u"by itself" ? TaskOrigin::Automatic : TaskOrigin::Manual, {}, {},
                forced && !later ? EnqueuePolicy::Force : EnqueuePolicy::FollowSettings);
            QVERIFY(queued);
            QCOMPARE(queued->restarted, 1);
            QCOMPARE(queued->taskIds, QList<qint64>{id});
            QCOMPARE(queued->started, !later);
        }
        step();
        if (later && forced) {
            f_.manager->forceTask(id);
            // Asked for by AnimeHub too, it is still the person's.
            QCOMPARE(*f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Automatic),
                     id);
            step();
        }
        if (how == u"then cancelled") {
            f_.manager->cancel(id);
            step();
        }
        letsGo = true;
        jd.moved = false;
        if (how == u"then cancelled") {
            QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id)->state == TaskState::Cancelled,
                                     kDownloadTestTimeout);
            QCOMPARE(jd.submissions, 1);
            return;
        }
        // Closed in the turn it is let go: a moment later it may be on its way to JDownloader.
        QSignalSpy changed(f_.manager.get(), &DownloadManager::taskChanged);
        while (f_.taskOf(id)->beingCancelled()) {
            QVERIFY(changed.wait(kDownloadTestTimeout));
        }
        step();
        QCOMPARE(f_.taskOf(id)->origin,
                 how == u"by itself" ? TaskOrigin::Automatic : TaskOrigin::Manual);
        QCOMPARE(f_.taskOf(id)->held, later && !forced);
        QCOMPARE(f_.taskOf(id)->forced, forced);
        if (later && !forced) {
            QCOMPARE(f_.taskOf(id)->state, TaskState::Paused);
            QCOMPARE(jd.submissions, 1);
            f_.manager->resume(id);
        }
        QTRY_COMPARE_WITH_TIMEOUT(jd.submissions, 2, kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(f_.manager->tasks().size(), 1);
    }

    // JDownloader could not let it go: retrying is still for the download that was asked for.
    void askedForAgainItIsRetriedToo() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        f_.manager->cancel(id);
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        f_.server->json("/downloadsV2/queryLinks", "{\"data\":null}");
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Failed, kDownloadTestTimeout);
        f_.restart();
        jd.install(*f_.server);
        jd.moved = false;
        f_.manager->retry(id);
        QTRY_COMPARE_WITH_TIMEOUT(jd.submissions, 2, kDownloadTestTimeout);
    }

    // Closed before JDownloader said whether it had it: nobody sends it twice, and it is told.
    void askedForAgainWithoutKnowingWhetherItHasItItFails() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        jd.submitDelay = 60'000;
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Automatic);
        QTRY_COMPARE_WITH_TIMEOUT(jd.submissions, 1, kDownloadTestTimeout);
        f_.manager->withdraw({id}, {});
        QVERIFY(f_.enqueueMany(kFrieren, {1})->started);
        f_.restart();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->origin, TaskOrigin::Manual);
        QVERIFY(!f_.enqueueMany(kFrieren, {1})->started);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Failed);
        QCOMPARE(jd.submissions, 1);
    }

    // Taken out of the list and put back, it is one more download, and not one asked for again.
    void askedForAgainAndPutBackItIsLikeAnyOther() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        f_.manager->cancel(id);
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        const auto before = f_.manager->removeAll({id});
        jd.moved = false;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Cancelled, kDownloadTestTimeout);
        f_.enqueueStartsQueue = false;
        QCOMPARE(f_.manager->putBack(before), 1);
        QCOMPARE(f_.taskOf(id)->again, downloads::Again::No);
        QCOMPARE(f_.repository->task(id)->value().again, downloads::Again::No);
    }

    // Withdrawn by AnimeHub, and closed before JDownloader let it go: it leaves no trace either.
    void whatWasWithdrawnLeavesNoRowAfterAClose() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        bool letsGo = false;
        f_.server->route("GET", "/linkgrabberv2/abort", [&letsGo](const auto&) {
            return letsGo ? HttpTestServer::Response{.body = "{\"data\":true}"}
                          : HttpTestServer::Response{.status = 503};
        });
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Automatic);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        f_.manager->withdraw({id}, {});
        f_.restart();
        QVERIFY(f_.taskOf(id));
        letsGo = true;
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(id), kDownloadTestTimeout);
        QCOMPARE(f_.repository->all()->size(), 0);
    }

    void jdFinishedWithoutLocalMediaDoesNotComplete() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        jd.finished = true;
        QFile outside(f_.root->filePath(QStringLiteral("outside-owned.mp4")));
        QVERIFY(outside.open(QIODevice::WriteOnly));
        QCOMPARE(outside.write("outside!"), 8);
        outside.close();
        const auto outsideHash = sha256File(outside.fileName());
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Storage);
        QVERIFY(f_.library->episodeLocations(kFrieren, 1)->isEmpty());
        QCOMPARE(jd.submissions, 1);
        QCOMPARE(sha256File(outside.fileName()), outsideHash);
    }

    void jdUncertainSubmissionNeverResubmitsOnRestart() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        f_.server->route("GET", "/linkgrabberv2/addLinks", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":null}"};
        });
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QVERIFY(!f_.taskOf(*id)->engineSubmission.isEmpty());
        f_.restart();
        f_.manager->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.server->count("/linkgrabberv2/addLinks"), 1);
        QCOMPARE(f_.server->count("/api/v1/anime/sousou-no-frieren/downloads/resolve"), 1);
    }

    void episodeOnlyOnOtherServersGoesOnWithJDownloaderIntoTheLibrary() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        const auto mp4upload = QStringLiteral("https://www.mp4upload.com/abc123");
        f_.resolveTo(resolution({{"MP4UPLOAD", mp4upload},
                                 {"ONE_FICHIER", QStringLiteral("https://1fichier.com/?x")}}));
        const auto created =
            f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(f_.manager->tasks().size(), 1);
        QCOMPARE(f_.server->count("/api/v1/anime/sousou-no-frieren/downloads/resolve"), 1);
        QCOMPARE(f_.askedProviders(),
                 (QStringList{QStringLiteral("MEGA"), QStringLiteral("PIXELDRAIN"),
                              QStringLiteral("MP4UPLOAD"), QStringLiteral("TRANSFERIT"),
                              QStringLiteral("ONE_FICHIER")}));
        QCOMPARE(jd.links, mp4upload);
        const auto handed = *f_.taskOf(id);
        QCOMPARE(handed.engine, DownloadEngine::JDownloaderLocal);
        QCOMPARE(handed.engineEndpoint, f_.server->url().toString());
        QCOMPARE(handed.provider, api::Provider::Mp4Upload);
        QCOMPARE(handed.state, TaskState::Downloading);
        QVERIFY(handed.engineDestination.startsWith(
            QDir(f_.downloadsDir).filePath(titleOf(kFrieren)) + QStringLiteral("/.jd-")));
        QCOMPARE(QDir::fromNativeSeparators(jd.destination), handed.engineDestination);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->bytesTotal, 8, kDownloadTestTimeout);
        QFile media(QDir(handed.engineDestination).filePath(QStringLiteral("abc123.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
        const auto path = f_.episodePath(kFrieren, 1) + QStringLiteral(".mp4");
        QCOMPARE(f_.taskOf(id)->targetPath, path);
        const auto episode = f_.library->episode(kFrieren, 1);
        QVERIFY(episode && *episode);
        QCOMPARE((*episode)->filePath, path);
        QVERIFY(!QFileInfo::exists(handed.engineDestination));
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    void withoutJDownloaderAnEpisodeOnlyOnOtherServersFails() {
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::NoSource);
        QCOMPARE(f_.taskOf(*id)->engine, DownloadEngine::Native);
        QCOMPARE(f_.askedProviders(),
                 (QStringList{QStringLiteral("MEGA"), QStringLiteral("PIXELDRAIN"),
                              QStringLiteral("TRANSFERIT"), QStringLiteral("MP4UPLOAD"),
                              QStringLiteral("ONE_FICHIER")}));
        QCOMPARE(f_.taskOf(*id)->excludedServers, QList<api::Provider>{api::Provider::Mp4Upload});
        QCOMPARE(jd.submissions, 0);
    }

    void anEpisodeOnlyOnServersTurnedOffNamesThem() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain};
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"ONE_FICHIER", QStringLiteral("https://1fichier.com/?x")},
                        {"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::NoSource);
        QCOMPARE(f_.taskOf(*id)->excludedServers,
                 (QList<api::Provider>{api::Provider::OneFichier, api::Provider::Mp4Upload}));
        QCOMPARE(jd.submissions, 0);
        f_.resolveTo(resolution({}));
        f_.manager->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(
            f_.server->count("/api/v1/anime/sousou-no-frieren/downloads/resolve"), 2,
            kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QVERIFY(f_.taskOf(*id)->excludedServers.isEmpty());
    }

    void otherServersStopWithTheReasonWhenJDownloaderDoesNotAnswer() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = closedPort();
        QVERIFY(f_.jdEndpoint.isValid());
        QVERIFY(f_.jdEndpoint.port() != 3128);
        f_.resolveTo(
            resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Engine);
        QCOMPARE(f_.taskOf(*id)->issueDetail,
                 QStringLiteral("JDownloader no responde en este equipo. Activa su API local o usa "
                                "MyJDownloader."));
        QVERIFY(!f_.taskOf(*id)->handedOver());

        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.jdEndpoint = f_.server->url();
        f_.manager->retry(*id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(jd.submissions, 1);
        QCOMPARE(f_.taskOf(*id)->engineEndpoint, f_.server->url().toString());
        QCOMPARE(f_.jdLaunches, 1);
    }

    void otherServersThroughMyJDownloaderStopWithoutTheAccount() {
        f_.otherServers = DownloadEngine::JDownloaderCloud;
        f_.jdDevice = QStringLiteral("dev1");
        f_.resolveTo(
            resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->engine, DownloadEngine::JDownloaderCloud);
        QCOMPARE(f_.taskOf(*id)->issueDetail,
                 QStringLiteral("Conecta tu cuenta de MyJDownloader en Ajustes."));
        QVERIFY(!f_.taskOf(*id)->handedOver());
    }

    void megaQuotaHandsTheEpisodeToJDownloaderWithEveryServer() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        const auto pixeldrain = QStringLiteral("https://pixeldrain.com/u/abc123");
        const auto mp4upload = QStringLiteral("https://www.mp4upload.com/abc123");
        f_.resolveTo(resolution({{"MEGA", megaUrl()},
                                 {"PIXELDRAIN", pixeldrain},
                                 {"MP4UPLOAD", mp4upload},
                                 {"ONE_FICHIER", QStringLiteral("https://1fichier.com/?x")}}));
        f_.server->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[{\"e\":-17}]"};
        });
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(jd.links, QStringList({megaUrl(), pixeldrain, mp4upload}).join(u'\n'));
        QCOMPARE(f_.taskOf(*id)->engine, DownloadEngine::JDownloaderLocal);
        QCOMPARE(f_.taskOf(*id)->detour, TaskIssue::Quota);
        QVERIFY(f_.manager->megaQuota() && !f_.manager->megaQuota()->known);
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    void mirrorsShareOneNameAndCountOnce() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.mirrors = true;
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(jd.renamed, QStringList{QStringLiteral("89&\"a.mp4\"")});
        QCOMPARE(jd.removed, 1);
        QCOMPARE(f_.taskOf(*id)->engineLinkIds, (QList<qint64>{88, 89}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->bytesTotal, 8, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->bytesDone, 2);
        QVERIFY(jd.scoped);
    }

    void startsJDownloaderWhenAHandOverFindsItClosed() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = closedPort();
        QVERIFY(f_.jdEndpoint.isValid());
        QVERIFY(f_.jdEndpoint.port() != 3128);
        HttpTestServer started;
        FakeJd jd;
        f_.launchJd = [&] {
            jd.install(started);
            return started.listen(static_cast<quint16>(f_.jdEndpoint.port()));
        };
        f_.resolveTo(
            resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        started.json("/jd/version", "{\"data\":1}");
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QCOMPARE(f_.jdLaunches, 1);
        QCOMPARE(jd.submissions, 1);
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Downloading);
        QVERIFY(jd.scoped);
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        f_.manager.reset();
        f_.makeManager();
    }

    void withoutJDownloaderTheQuotaEpisodeGoesOnNatively() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = closedPort();
        QVERIFY(f_.jdEndpoint.isValid());
        QVERIFY(f_.jdEndpoint.port() != 3128);
        f_.resolveTo(
            resolution({{"MEGA", megaUrl()},
                        {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        f_.server->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
        });
        const auto data = megaPlaintext();
        f_.server->json("/api/file/abc123/info",
                        QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                            QByteArray::number(data.size()) + '}');
        f_.engine->setAutoHold(32 * 1024, data.size());
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Downloading,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->provider, api::Provider::Pixeldrain,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->engine, DownloadEngine::Native);
        QVERIFY(f_.taskOf(*id)->jdUnreachable);
        QCOMPARE(f_.taskOf(*id)->detour, TaskIssue::Quota);
        QCOMPARE(f_.jdLaunches, 1);

        f_.engine->complete(f_.engine->findGidByUrlContains(QStringLiteral("/abc123")), data);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QVERIFY(leftovers(f_.downloadsDir).isEmpty());
        QVERIFY(!QDir(QDir(f_.downloadsDir).filePath(titleOf(kFrieren)))
                     .entryList({QStringLiteral(".jd-*")}, QDir::Dirs | QDir::Hidden)
                     .size());
    }

    void jdMultiFileCompletionRegistersCleanlyAndDbFailureFailsComplete() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto handed = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(handed);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        const auto stage = f_.taskOf(*handed)->engineDestination;
        for (const auto* name : {"part1.mp4", "part2.mkv"}) {
            QFile media(QDir(stage).filePath(QString::fromLatin1(name)));
            QVERIFY(media.open(QIODevice::WriteOnly));
            QCOMPARE(media.write("12345678"), 8);
            media.close();
        }
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*handed)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        const auto locations = f_.library->episodeLocations(kFrieren, 1);
        QVERIFY(locations);
        QCOMPARE(locations->size(), 2);
        QVERIFY(!QFileInfo::exists(stage));

        // When setEpisodeFile fails during native complete(), the task must fail with Storage
        // rather than falsely completing, while preserving the downloaded file on disk.
        f_.downloadEngine = DownloadEngine::Native;
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/bebop1")}}),
            kBebop);
        f_.server->json("/api/file/bebop1/info", "{\"name\":\"b.mp4\",\"size\":8}");
        f_.engine->setAddHandler([this](
                                     FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            (void)f_.database->run(QStringLiteral("DELETE FROM anime WHERE slug = ?"), {kBebop});
            FakeTransferEngine::writeBytes(entry.partialPath, QByteArrayLiteral("video123"));
            entry.status = ITransferEngine::Transfer::Status::Complete;
            entry.completedBytes = 8;
            entry.totalBytes = 8;
            return std::nullopt;
        });
        const auto native = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(native);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*native)->state, TaskState::Failed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*native)->issue, TaskIssue::Storage);
        QVERIFY(f_.taskOf(*native)->issueDetail.contains(
            QStringLiteral("No se pudo guardar el vídeo en la biblioteca")));
        QVERIFY(QFileInfo::exists(f_.episodePath(kBebop, 1) + QStringLiteral(".mp4")));
    }

    void jdMultiFileDbFailureRollsBackMovedFilesToStaging() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto handed = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(handed);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        const auto stage = f_.taskOf(*handed)->engineDestination;
        QStringList staged_files;
        for (const auto* name : {"part1.mp4", "part2.mkv"}) {
            const auto path = QDir(stage).filePath(QString::fromLatin1(name));
            QFile media(path);
            QVERIFY(media.open(QIODevice::WriteOnly));
            QCOMPARE(media.write("12345678"), 8);
            media.close();
            staged_files.append(path);
        }
        QVERIFY(f_.database->run(QStringLiteral("DELETE FROM anime WHERE slug = ?"), {kFrieren}));
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*handed)->state, TaskState::Failed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*handed)->issue, TaskIssue::Storage);
        QCOMPARE(f_.taskOf(*handed)->issueDetail,
                 QStringLiteral("No se pudo guardar el vídeo en la biblioteca."));
        for (const auto& path : staged_files) {
            QVERIFY(QFileInfo::exists(path));
        }
        QVERIFY(!QFileInfo::exists(f_.episodePath(kFrieren, 1) + QStringLiteral(".mp4")));
        QVERIFY(!QFileInfo::exists(f_.episodePath(kFrieren, 1) + QStringLiteral(".mkv")));
    }

    // The database is locked while JDownloader works and ends: nothing is sent twice, nothing
    // fails, and the video is recorded once the lock goes.
    void aLockedDatabaseOnlyDelaysTheEndOfAJDownloaderEpisode() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.submitDelay = 300;
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(jd.submissions, 1, kDownloadTestTimeout);
        QVERIFY(f_.database->run(QStringLiteral("PRAGMA busy_timeout = 60")));
        auto other = storage::Database::open(f_.dbPath);
        QVERIFY(other);
        QVERIFY((*other)->run(QStringLiteral("BEGIN IMMEDIATE")));
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QFile media(QDir(f_.taskOf(*id)->engineDestination).filePath(QStringLiteral("part1.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->bytesDone, 8, kDownloadTestTimeout);
        QTest::qWait(300);
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Downloading);
        QVERIFY((*other)->run(QStringLiteral("ROLLBACK")));
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE((**f_.repository->task(*id)).state, TaskState::Completed);
        QCOMPARE(jd.submissions, 1);
        QCOMPARE(f_.library->episodeLocations(kFrieren, 1)->size(), 1);
    }

    // JDownloader's episode was recorded but its row was not saved before quitting.
    void aRecordedJDownloaderEpisodeIsFinishedOnTheNextStart() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        QFile media(QDir(f_.taskOf(*id)->engineDestination).filePath(QStringLiteral("part1.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        QVERIFY(f_.database->run(
            QStringLiteral("CREATE TEMP TRIGGER no_end BEFORE UPDATE ON download WHEN NEW.state = "
                           "'completed' BEGIN SELECT RAISE(ABORT, 'disk full'); END")));
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        f_.manager->shutdown([] {}, false);
        QVERIFY(f_.database->run(QStringLiteral("DROP TRIGGER temp.no_end")));
        QCOMPARE((**f_.repository->task(*id)).state, TaskState::Downloading);
        f_.makeManager();
        QTest::qWait(200);
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Completed);
        QCOMPARE(jd.submissions, 1);
    }

    void observeJdSkipsDatabaseWritesWhenPollStateIsUnchanged() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.bytesLoaded = 2;
        jd.speed = 100;
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto created =
            f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->bytesDone, 2, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->enginePhase, QStringLiteral("transferring"));

        // Install a temp SQLite trigger to count every UPDATE on `download`.
        QVERIFY(f_.database->run(QStringLiteral("CREATE TEMP TABLE jd_update_log (n INTEGER)")));
        QVERIFY(f_.database->run(
            QStringLiteral("CREATE TEMP TRIGGER jd_track_updates AFTER UPDATE ON download "
                           "BEGIN INSERT INTO jd_update_log VALUES (1); END")));
        const auto writeCount = [&] {
            auto q = f_.database->run(QStringLiteral("SELECT COUNT(*) FROM jd_update_log"));
            return q && q->next() ? q->value(0).toInt() : -1;
        };

        const int polls_before = f_.server->count("/downloadsV2/queryLinks");
        const int wal_before = walCommitCount(f_.dbPath);
        QSignalSpy changed(f_.manager.get(), &DownloadManager::taskChanged);

        // Wait for at least 3 identical JD polls: zero DB updates, zero WAL commits, zero signals.
        QTRY_VERIFY_WITH_TIMEOUT(f_.server->count("/downloadsV2/queryLinks") >= polls_before + 3,
                                 kDownloadTestTimeout);
        QCOMPARE(writeCount(), 0);
        QCOMPARE(walCommitCount(f_.dbPath), wal_before);
        QCOMPARE(changed.size(), 0);

        // Speed-only change emits taskChanged (live telemetry) without writing to SQLite.
        jd.speed = 250;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->bytesPerSecond, 250, kDownloadTestTimeout);
        QCOMPARE(writeCount(), 0);
        QCOMPARE(walCommitCount(f_.dbPath), wal_before);
        QVERIFY(changed.size() >= 1);

        // Progress change writes once to SQLite.
        jd.bytesLoaded = 5;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->bytesDone, 5, kDownloadTestTimeout);
        QCOMPARE(writeCount(), 1);
        QCOMPARE(walCommitCount(f_.dbPath), wal_before + 1);
    }

    // Cancelling or removing a Failed or Waiting handed-over JD task while JD is online must
    // deliver abort + removeLinks instead of being silently dropped by !task.active().
    void cancelOnFailedAndWaitingHandedOverJdTaskDeliversAbortAndRemoveLinksOnline_data() {
        QTest::addColumn<int>("state");
        QTest::addColumn<bool>("remove");
        QTest::newRow("failed, cancel") << int(TaskState::Failed) << false;
        QTest::newRow("waiting, cancel") << int(TaskState::Waiting) << false;
        QTest::newRow("failed, removeAll") << int(TaskState::Failed) << true;
        QTest::newRow("waiting, removeAll") << int(TaskState::Waiting) << true;
    }
    void cancelOnFailedAndWaitingHandedOverJdTaskDeliversAbortAndRemoveLinksOnline() {
        QFETCH(int, state);
        QFETCH(bool, remove);
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved && f_.taskOf(id) &&
                                     f_.taskOf(id)->state == TaskState::Downloading &&
                                     !f_.taskOf(id)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);
        const auto staging = f_.taskOf(id)->engineDestination;
        QVERIFY(QFileInfo(staging).isDir());

        auto saved = *f_.taskOf(id);
        saved.state = static_cast<TaskState>(state);
        saved.issue = TaskIssue::Engine;
        if (saved.state == TaskState::Waiting) {
            saved.retryAt = QDateTime::currentDateTimeUtc().addSecs(3600);
        }
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        QVERIFY(f_.repository->save(saved));
        f_.manager.reset();
        f_.engine.reset();
        f_.makeManager();
        QCOMPARE(f_.taskOf(id)->state, static_cast<TaskState>(state));

        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        if (remove) {
            f_.manager->removeAll({id});
        } else {
            f_.manager->cancel(id);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!f_.manager->activeTaskFor(kFrieren, 1), kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(jd.removed, 1, kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging), kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QVERIFY(jd.scoped);
        QCOMPARE(f_.server->count("/linkgrabberv2/abort"), 1);
        QCOMPARE(deferred.size(), 0);
    }

    // Cancelling a handed-over JD task while JD is offline removes it from the visible queue
    // immediately and silently aborts + removes it in JD once JD reconnects (even after restart).
    void offlineJdCancelDisappearsImmediatelyAndCancelsSilentlyOnReconnect_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("downloading, cancel") << QStringLiteral("downloading-cancel");
        QTest::newRow("downloading, removeAll") << QStringLiteral("downloading-remove");
        QTest::newRow("failed, cancel") << QStringLiteral("failed-cancel");
        QTest::newRow("failed, removeAll") << QStringLiteral("failed-remove");
        QTest::newRow("waiting, cancel") << QStringLiteral("waiting-cancel");
        QTest::newRow("restart while offline") << QStringLiteral("restart");
    }
    void offlineJdCancelDisappearsImmediatelyAndCancelsSilentlyOnReconnect() {
        QFETCH(QString, mode);
        auto jd_server = std::make_unique<HttpTestServer>();
        QVERIFY(jd_server->listen());
        const auto port = static_cast<quint16>(jd_server->url().port());
        auto& jd = f_.jds.emplace_back();
        jd.install(*jd_server);
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = jd_server->url();
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));

        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved && f_.taskOf(id) &&
                                     f_.taskOf(id)->state == TaskState::Downloading &&
                                     !f_.taskOf(id)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);
        const auto staging = f_.taskOf(id)->engineDestination;
        QVERIFY(QFileInfo(staging).isDir());

        if (mode.startsWith(u"failed") || mode.startsWith(u"waiting")) {
            auto saved = *f_.taskOf(id);
            saved.state = mode.startsWith(u"failed") ? TaskState::Failed : TaskState::Waiting;
            saved.issue = TaskIssue::Engine;
            if (saved.state == TaskState::Waiting) {
                saved.retryAt = QDateTime::currentDateTimeUtc().addSecs(3600);
            }
            jd_server.reset(); // JD goes offline before restart
            bool stopped = false;
            f_.manager->shutdown([&] { stopped = true; }, false);
            QVERIFY(stopped);
            QVERIFY(f_.repository->save(saved));
            f_.manager.reset();
            f_.engine.reset();
            f_.makeManager();
            QCOMPARE(f_.taskOf(id)->state, saved.state);
        } else {
            jd_server.reset(); // JD goes offline while Downloading
        }

        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        const bool remove = mode.endsWith(u"remove");
        if (remove) {
            f_.manager->removeAll({id});
        } else {
            f_.manager->cancelAll({id});
        }
        // Windows TCP connect() to a closed loopback port retries SYN for ~2-15 s under CI load.
        QTRY_VERIFY_WITH_TIMEOUT(!f_.manager->activeTaskFor(kFrieren, 1), 2 * kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(deferred.size(), 1, 2 * kDownloadTestTimeout);
        QCOMPARE(f_.manager->pendingJdCancelCount(), 1);
        if (remove) {
            QVERIFY(!f_.taskOf(id));
        } else {
            QVERIFY(f_.taskOf(id));
            QCOMPARE(f_.taskOf(id)->state, TaskState::Cancelled);
        }
        QVERIFY(std::ranges::none_of(f_.manager->tasks(), [](const Task& t) {
            return t.state != TaskState::Completed && t.state != TaskState::Cancelled;
        }));

        if (mode == u"restart") {
            f_.restart();
            QSignalSpy after_restart(f_.manager.get(), &DownloadManager::jdCancelDeferred);
            QCOMPARE(f_.manager->pendingJdCancelCount(), 1);
            QVERIFY(!f_.manager->activeTaskFor(kFrieren, 1));
            QVERIFY(std::ranges::none_of(f_.manager->tasks(), [](const Task& t) {
                return t.state != TaskState::Completed && t.state != TaskState::Cancelled;
            }));
            QTest::qWait(80);
            QCOMPARE(after_restart.size(), 0); // silent across restart while still offline
        }

        // Bring JD back online on the same endpoint: silent cleanup runs automatically.
        jd_server = std::make_unique<HttpTestServer>();
        jd.install(*jd_server);
        QVERIFY(jd_server->listen(port));
        QTRY_COMPARE_WITH_TIMEOUT(jd.removed, 1, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging), kDownloadTestTimeout);
        QVERIFY(jd.scoped);
        QCOMPARE(jd_server->count("/linkgrabberv2/abort"), 1);
        QCOMPARE(f_.repository->pendingJdCancels()->size(), 0);
    }

    // Cancelling while JD is online must cancel cleanly with zero offline-reconnect notice.
    void onlineJdCancelEmitsNoOfflineNotice() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);

        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        f_.manager->cancel(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Cancelled, kDownloadTestTimeout);
        QCOMPARE(jd.removed, 1);
        QCOMPARE(f_.manager->pendingJdCancelCount(), 0);
        QCOMPARE(deferred.size(), 0);
    }

    // Legacy tasks left stuck in Failed + enginePhase='cancelling' (from schema 12 before silent
    // offline JD cancellation) are automatically cleared visibly on startup and drained on JD
    // reconnect without emitting a surprise toast on boot.
    void legacyStuckFailedCancellingJdTaskHealsOnStartupAndCancelsOnReconnect() {
        auto jd_server = std::make_unique<HttpTestServer>();
        QVERIFY(jd_server->listen());
        const auto port = static_cast<quint16>(jd_server->url().port());
        auto& jd = f_.jds.emplace_back();
        jd.install(*jd_server);
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = jd_server->url();
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved && f_.taskOf(id) &&
                                     f_.taskOf(id)->state == TaskState::Downloading &&
                                     !f_.taskOf(id)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);
        const auto staging = f_.taskOf(id)->engineDestination;

        auto stuck = *f_.taskOf(id);
        stuck.state = TaskState::Failed;
        stuck.issue = TaskIssue::Engine;
        stuck.enginePhase = QStringLiteral("cancelling");
        jd_server.reset();
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        QVERIFY(f_.repository->save(stuck));
        f_.manager.reset();
        f_.engine.reset();
        f_.makeManager();

        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        QCOMPARE(f_.taskOf(id)->state, TaskState::Cancelled);
        QVERIFY(!f_.manager->activeTaskFor(kFrieren, 1));
        QCOMPARE(f_.manager->pendingJdCancelCount(), 1);
        QTest::qWait(80);
        QCOMPARE(deferred.size(), 0);

        jd_server = std::make_unique<HttpTestServer>();
        jd.install(*jd_server);
        QVERIFY(jd_server->listen(port));
        QTRY_COMPARE_WITH_TIMEOUT(jd.removed, 1, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging), kDownloadTestTimeout);
    }

    // Re-downloading the same episode while an old JD job awaits silent offline cancellation must
    // complete the new download untouched while silently removing only the old JD job on reconnect.
    void redownloadWhileOldJdCancelPendingDoesNotCollide() {
        auto jd_server = std::make_unique<HttpTestServer>();
        QVERIFY(jd_server->listen());
        const auto port = static_cast<quint16>(jd_server->url().port());
        qint64 next_job = 77;
        QHash<qint64, qint64> job_links; // jobId -> link uuid
        QHash<qint64, bool> job_moved;
        QHash<qint64, bool> job_finished;
        QSet<qint64> aborted_jobs;
        QSet<qint64> removed_links;
        const auto install_multi = [&](HttpTestServer& server) {
            server.route("GET", "/linkgrabberv2/addLinks", [&](const auto&) {
                const qint64 job = next_job++;
                job_links.insert(job, job + 11); // 77 -> 88, 78 -> 89
                return HttpTestServer::Response{.body = QByteArrayLiteral("{\"data\":{\"id\":") +
                                                        QByteArray::number(job) +
                                                        QByteArrayLiteral("}}")};
            });
            server.route("GET", "/linkgrabberv2/queryLinkCrawlerJobs", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (const auto job : job_links.keys()) {
                    if (q.contains(QString::number(job))) {
                        arr.append(QJsonObject{
                            {u"jobId"_s, job}, {u"checking"_s, false}, {u"crawling"_s, false}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/queryLinks", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.key())) && !job_moved.value(it.key()) &&
                        !removed_links.contains(it.value())) {
                        arr.append(QJsonObject{{u"uuid"_s, it.value()},
                                               {u"name"_s, u"ep.mp4"_s},
                                               {u"availability"_s, u"ONLINE"_s},
                                               {u"bytesTotal"_s, 8}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/moveToDownloadlist", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.value()))) {
                        job_moved.insert(it.key(), true);
                    }
                }
                return HttpTestServer::Response{.body = "{\"data\":null}"};
            });
            server.route("GET", "/downloadsV2/forceDownload", [](const auto&) {
                return HttpTestServer::Response{.body = "{\"data\":null}"};
            });
            server.route("GET", "/downloadsV2/queryLinks", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.key())) && job_moved.value(it.key()) &&
                        !removed_links.contains(it.value())) {
                        const bool done = job_finished.value(it.key());
                        arr.append(QJsonObject{{u"uuid"_s, it.value()},
                                               {u"name"_s, u"ep.mp4"_s},
                                               {u"finished"_s, done},
                                               {u"running"_s, !done},
                                               {u"bytesLoaded"_s, done ? 8 : 2},
                                               {u"bytesTotal"_s, 8},
                                               {u"speed"_s, 0}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/abort", [&](const auto& r) {
                aborted_jobs.insert(QUrl::fromPercentEncoding(r.query).toLongLong());
                return HttpTestServer::Response{.body = "{\"data\":true}"};
            });
            for (const auto& prefix :
                 {QByteArray("/linkgrabberv2/"), QByteArray("/downloadsV2/")}) {
                server.route("GET", prefix + "removeLinks", [&](const auto& r) {
                    const auto q = QUrl::fromPercentEncoding(r.query);
                    for (const auto uuid : job_links.values()) {
                        if (q.contains(QString::number(uuid))) {
                            removed_links.insert(uuid);
                        }
                    }
                    return HttpTestServer::Response{.body = "{\"data\":null}"};
                });
            }
        };
        install_multi(*jd_server);
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = jd_server->url();
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));

        const auto id1 = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(job_moved.value(77) && f_.taskOf(id1) &&
                                     f_.taskOf(id1)->state == TaskState::Downloading &&
                                     !f_.taskOf(id1)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);
        const auto staging1 = f_.taskOf(id1)->engineDestination;
        QVERIFY(QFileInfo(staging1).isDir());

        // Take JD offline and cancel the first download.
        // Windows TCP connect() to a closed loopback port retries SYN for ~2-15 s under CI load.
        jd_server.reset();
        f_.manager->cancelAll({id1});
        QTRY_VERIFY_WITH_TIMEOUT(!f_.manager->activeTaskFor(kFrieren, 1), 2 * kDownloadTestTimeout);

        // Bring JD back online and immediately re-download the exact same episode.
        jd_server = std::make_unique<HttpTestServer>();
        install_multi(*jd_server);
        QVERIFY(jd_server->listen(port));

        const auto id2 = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id2 != id1);
        QTRY_VERIFY_WITH_TIMEOUT(job_moved.value(78), kDownloadTestTimeout);
        const auto staging2 = f_.taskOf(id2)->engineDestination;
        QVERIFY(staging2 != staging1);

        QFile media(QDir(staging2).filePath(QStringLiteral("ep.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        job_finished.insert(78, true);

        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id2)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(aborted_jobs.contains(77) && removed_links.contains(88),
                                 kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging1), kDownloadTestTimeout);
        QVERIFY(!aborted_jobs.contains(78));
        QVERIFY(!removed_links.contains(89));
    }

    // B2: Multi-task removeAll on a disconnected JDownloaderCloud client must never re-enter
    // synchronously, default-construct ghost Task{id=0} rows, or emit taskChanged after
    // taskRemoved.
    void disconnectedCloudJdCancelBatchRemovesAllWithoutGhostTask() {
        FakeMyJdServer cloud_server;
        cloud_server.install(*f_.server);
        downloads::myjd::Client cloud(*f_.network, nullptr,
                                      f_.server->url(QString()).adjusted(QUrl::StripTrailingSlash));
        bool connected = false;
        cloud.connectAccount(cloud_server.secrets, this,
                             [&](const auto& r) { connected = r.has_value(); });
        QTRY_VERIFY_WITH_TIMEOUT(connected, kDownloadTestTimeout);

        f_.downloadEngine = DownloadEngine::JDownloaderCloud;
        f_.jdDevice = cloud_server.deviceId;
        f_.myJDownloader = &cloud;
        f_.jdPollInterval = std::chrono::seconds(5);
        f_.restart();
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}));

        const auto id1 = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto id2 = *f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskOf(id1)->enginePhase == u"transferring" &&
                                     f_.taskOf(id2)->enginePhase == u"transferring",
                                 kDownloadTestTimeout);

        // Disconnect MyJDownloader while neither task has an in-flight JD request (jdBusy == false)
        // so cancelBatch takes CancelKind::JdAbort directly.
        cloud.disconnectAccount();
        QVERIFY(!cloud.isConnected());

        QSet<qint64> removed_ids;
        bool changed_after_removed = false;
        QObject::connect(f_.manager.get(), &DownloadManager::taskRemoved, this,
                         [&](qint64 id) { removed_ids.insert(id); });
        QObject::connect(f_.manager.get(), &DownloadManager::taskChanged, this, [&](qint64 id) {
            if (removed_ids.contains(id)) {
                changed_after_removed = true;
            }
        });
        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);

        f_.manager->removeAll({id1, id2});
        QCOMPARE(deferred.size(), 0); // must be asynchronous, never synchronous re-entrancy

        QTRY_COMPARE_WITH_TIMEOUT(deferred.size(), 1, kDownloadTestTimeout);
        QCOMPARE(f_.manager->pendingJdCancelCount(), 2);
        QCOMPARE(f_.manager->tasks().size(), 0);
        QCOMPARE(f_.repository->all()->size(), 0);
        QVERIFY(!changed_after_removed);
        QVERIFY(removed_ids.contains(id1) && removed_ids.contains(id2));
    }

    // B3: Undoing removeAll (putBack) while JD is offline must allocate a fresh .jd-<uuid> staging
    // folder so reconnecting JD and finishing the old pending cancel never deletes the new job's
    // active staging folder.
    void undoPutBackWhileJdOfflineUsesFreshStagingAndPreservesNewFolderOnReconnect() {
        auto jd_server = std::make_unique<HttpTestServer>();
        QVERIFY(jd_server->listen());
        const auto port = static_cast<quint16>(jd_server->url().port());
        qint64 next_job = 77;
        QHash<qint64, qint64> job_links;
        QHash<qint64, bool> job_moved;
        QHash<qint64, bool> job_finished;
        QHash<qint64, QString> job_dest;
        QSet<qint64> aborted_jobs;
        QSet<qint64> removed_links;
        const auto install_multi = [&](HttpTestServer& server) {
            server.route("GET", "/linkgrabberv2/addLinks", [&](const auto& r) {
                const qint64 job = next_job++;
                job_links.insert(job, job + 11);
                const auto obj =
                    QJsonDocument::fromJson(QUrl::fromPercentEncoding(r.query).toUtf8()).object();
                job_dest.insert(job, obj.value(u"destinationFolder").toString());
                return HttpTestServer::Response{.body = QByteArrayLiteral("{\"data\":{\"id\":") +
                                                        QByteArray::number(job) +
                                                        QByteArrayLiteral("}}")};
            });
            server.route("GET", "/linkgrabberv2/queryLinkCrawlerJobs", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (const auto job : job_links.keys()) {
                    if (q.contains(QString::number(job))) {
                        arr.append(QJsonObject{
                            {u"jobId"_s, job}, {u"checking"_s, false}, {u"crawling"_s, false}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/queryLinks", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.key())) && !job_moved.value(it.key()) &&
                        !removed_links.contains(it.value())) {
                        arr.append(QJsonObject{{u"uuid"_s, it.value()},
                                               {u"name"_s, u"ep.mp4"_s},
                                               {u"availability"_s, u"ONLINE"_s},
                                               {u"bytesTotal"_s, 8}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/moveToDownloadlist", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.value()))) {
                        job_moved.insert(it.key(), true);
                    }
                }
                return HttpTestServer::Response{.body = "{\"data\":null}"};
            });
            server.route("GET", "/downloadsV2/forceDownload", [](const auto&) {
                return HttpTestServer::Response{.body = "{\"data\":null}"};
            });
            server.route("GET", "/downloadsV2/queryLinks", [&](const auto& r) {
                const auto q = QUrl::fromPercentEncoding(r.query);
                QJsonArray arr;
                for (auto it = job_links.cbegin(); it != job_links.cend(); ++it) {
                    if (q.contains(QString::number(it.key())) && job_moved.value(it.key()) &&
                        !removed_links.contains(it.value())) {
                        const bool done = job_finished.value(it.key());
                        arr.append(QJsonObject{{u"uuid"_s, it.value()},
                                               {u"name"_s, u"ep.mp4"_s},
                                               {u"finished"_s, done},
                                               {u"running"_s, !done},
                                               {u"bytesLoaded"_s, done ? 8 : 2},
                                               {u"bytesTotal"_s, 8},
                                               {u"speed"_s, 0}});
                    }
                }
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
            });
            server.route("GET", "/linkgrabberv2/abort", [&](const auto& r) {
                aborted_jobs.insert(QUrl::fromPercentEncoding(r.query).toLongLong());
                return HttpTestServer::Response{.body = "{\"data\":true}"};
            });
            for (const auto& prefix :
                 {QByteArray("/linkgrabberv2/"), QByteArray("/downloadsV2/")}) {
                server.route("GET", prefix + "removeLinks", [&](const auto& r) {
                    const auto q = QUrl::fromPercentEncoding(r.query);
                    for (const auto uuid : job_links.values()) {
                        if (q.contains(QString::number(uuid))) {
                            removed_links.insert(uuid);
                        }
                    }
                    return HttpTestServer::Response{.body = "{\"data\":null}"};
                });
            }
        };
        install_multi(*jd_server);
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = jd_server->url();
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));

        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(job_moved.value(77) && f_.taskOf(id) &&
                                     f_.taskOf(id)->state == TaskState::Downloading &&
                                     !f_.taskOf(id)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);
        const auto staging1 = f_.taskOf(id)->engineDestination;
        QVERIFY(QFileInfo(staging1).isDir());

        // JD goes offline; user removes task, then presses Undo (Ctrl+Z -> putBack).
        // Windows TCP connect() to a closed loopback port retries SYN for ~2-15 s under CI load.
        jd_server.reset();
        const auto before = f_.manager->removeAll({id});
        QTRY_VERIFY_WITH_TIMEOUT(!f_.taskOf(id), 2 * kDownloadTestTimeout);
        QCOMPARE(f_.manager->pendingJdCancelCount(), 1);

        QCOMPARE(f_.manager->putBack(before), 1);
        const auto staging2 = f_.taskOf(id)->engineDestination;
        QVERIFY(!staging2.isEmpty());
        QVERIFY(staging2 != staging1);

        // JD reconnects: new job 78 submits to staging2 while pending cancel cleans up job 77.
        jd_server = std::make_unique<HttpTestServer>();
        install_multi(*jd_server);
        QVERIFY(jd_server->listen(port));

        QTRY_VERIFY_WITH_TIMEOUT(job_moved.value(78), kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QVERIFY(aborted_jobs.contains(77) && removed_links.contains(88));
        QVERIFY(job_dest.value(78) != job_dest.value(77));
        QVERIFY(!QFileInfo::exists(staging1));
        QVERIFY(QFileInfo(staging2).isDir());

        // Active job 78 completes cleanly in its own staging folder.
        QFile media(QDir(staging2).filePath(QStringLiteral("ep.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        job_finished.insert(78, true);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Completed, kDownloadTestTimeout);
    }

    // B4: Online JD returning Failure::Protocol (HTTP 200 without "data", e.g. BAD_PARAMETERS,
    // or HTTP 400) must stop after bounded attempts, never emit a false offline toast, and never
    // have its error count reset by healthy polls on the same target.
    void onlineJdProtocolErrorStopsRetryingWithoutFalseOfflineToast() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        qint64 next_job = 77;
        QHash<qint64, bool> moved;
        int abort_attempts = 0;
        int abort_status = 200;
        f_.server->route("GET", "/linkgrabberv2/addLinks", [&](const auto&) {
            const qint64 job = next_job++;
            return HttpTestServer::Response{.body = QByteArrayLiteral("{\"data\":{\"id\":") +
                                                    QByteArray::number(job) +
                                                    QByteArrayLiteral("}}")};
        });
        f_.server->route("GET", "/linkgrabberv2/queryLinkCrawlerJobs", [&](const auto& r) {
            const auto q = QUrl::fromPercentEncoding(r.query);
            QJsonArray arr;
            for (const qint64 job : {77, 78}) {
                if (q.contains(QString::number(job))) {
                    arr.append(QJsonObject{
                        {u"jobId"_s, job}, {u"checking"_s, false}, {u"crawling"_s, false}});
                }
            }
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
        });
        f_.server->route("GET", "/linkgrabberv2/queryLinks", [&](const auto& r) {
            const auto q = QUrl::fromPercentEncoding(r.query);
            QJsonArray arr;
            for (const qint64 job : {77, 78}) {
                if (q.contains(QString::number(job)) && !moved.value(job)) {
                    arr.append(QJsonObject{{u"uuid"_s, job + 11},
                                           {u"name"_s, u"ep.mp4"_s},
                                           {u"availability"_s, u"ONLINE"_s},
                                           {u"bytesTotal"_s, 8}});
                }
            }
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
        });
        f_.server->route("GET", "/linkgrabberv2/moveToDownloadlist", [&](const auto& r) {
            const auto q = QUrl::fromPercentEncoding(r.query);
            for (const qint64 job : {77, 78}) {
                if (q.contains(QString::number(job + 11))) {
                    moved.insert(job, true);
                }
            }
            return HttpTestServer::Response{.body = "{\"data\":null}"};
        });
        f_.server->route("GET", "/downloadsV2/forceDownload", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":null}"};
        });
        int healthy_polls = 0;
        f_.server->route("GET", "/downloadsV2/queryLinks", [&](const auto& r) {
            const auto q = QUrl::fromPercentEncoding(r.query);
            QJsonArray arr;
            for (const qint64 job : {77, 78}) {
                if (q.contains(QString::number(job)) && moved.value(job)) {
                    if (job == 78) {
                        ++healthy_polls;
                    }
                    arr.append(QJsonObject{{u"uuid"_s, job + 11},
                                           {u"name"_s, u"ep.mp4"_s},
                                           {u"finished"_s, false},
                                           {u"running"_s, true},
                                           {u"bytesLoaded"_s, 2},
                                           {u"bytesTotal"_s, 8},
                                           {u"speed"_s, 0}});
                }
            }
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonObject{{u"data"_s, arr}}).toJson()};
        });
        f_.server->route("GET", "/linkgrabberv2/abort", [&](const auto&) {
            ++abort_attempts;
            return HttpTestServer::Response{
                .status = abort_status, .body = "{\"src\":\"DEVICE\",\"type\":\"BAD_PARAMETERS\"}"};
        });
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));

        // Enqueue sequentially so job 77 is deterministically id1 (Failed) and job 78 is id2
        // (healthy polling task) without racing on /linkgrabberv2/addLinks.
        const auto id1 = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(moved.value(77) && f_.taskOf(id1) &&
                                     f_.taskOf(id1)->state == TaskState::Downloading &&
                                     !f_.taskOf(id1)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);
        const auto id2 = *f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(moved.value(78) && f_.taskOf(id2) &&
                                     f_.taskOf(id2)->state == TaskState::Downloading &&
                                     !f_.taskOf(id2)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);

        // Put ep 1 in Failed + Engine while ep 2 stays healthy and keeps polling the same target.
        auto failed = *f_.taskOf(id1);
        failed.state = TaskState::Failed;
        failed.issue = TaskIssue::Engine;
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        QVERIFY(f_.repository->save(failed));
        f_.manager.reset();
        f_.engine.reset();
        healthy_polls = 0;
        f_.makeManager();
        QTRY_VERIFY_WITH_TIMEOUT(healthy_polls >= 2, kDownloadTestTimeout);

        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        f_.manager->cancel(id1);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QCOMPARE(deferred.size(), 0);
        QCOMPARE(abort_attempts, 3);
        QCOMPARE(f_.repository->pendingJdCancels()->size(), 0);
        const int polls_before = healthy_polls;
        QTRY_VERIFY_WITH_TIMEOUT(healthy_polls >= polls_before + 3, kDownloadTestTimeout);
        QCOMPARE(abort_attempts, 3);

        // HTTP 400 on a pending cancel is also a Protocol error: bounded retries, 0 false toasts.
        abort_attempts = 0;
        abort_status = 400;
        QVERIFY(f_.repository->write(
            {.addPendingJdCancels = {{.engine = DownloadEngine::JDownloaderLocal,
                                      .engineEndpoint = f_.server->url().toString(),
                                      .engineJobId = 901,
                                      .createdAt = QDateTime::currentDateTimeUtc()}}}));
        f_.restart();
        QSignalSpy deferred_http400(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QCOMPARE(abort_attempts, 3);
        QCOMPARE(deferred_http400.size(), 0);

        // Permanently invalid target in jd_pending_cancel is dropped immediately on startup.
        QVERIFY(f_.repository->write(
            {.addPendingJdCancels = {{.engine = DownloadEngine::JDownloaderLocal,
                                      .engineEndpoint = QStringLiteral("http://192.0.2.1:3128"),
                                      .engineJobId = 902,
                                      .createdAt = QDateTime::currentDateTimeUtc()}}}));
        f_.restart();
        QCOMPARE(f_.manager->pendingJdCancelCount(), 0);
        QCOMPARE(f_.repository->pendingJdCancels()->size(), 0);
        Q_UNUSED(id2);
    }

    // M2: HTTP 503 on /linkgrabberv2/abort is transient Busy, never offline defer, so the task
    // stays in beingCancelled() even when the 503 reply is processed before restart/enqueue.
    void http503AbortDoesNotDeferAsOffline() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.server->route("GET", "/linkgrabberv2/abort",
                         [](const auto&) { return HttpTestServer::Response{.status = 503}; });
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);

        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        f_.manager->cancel(id);
        QTRY_VERIFY_WITH_TIMEOUT(f_.server->count("/linkgrabberv2/abort") >= 1,
                                 kDownloadTestTimeout);
        QTest::qWait(50);
        QVERIFY(f_.taskOf(id) && f_.taskOf(id)->beingCancelled());
        QCOMPARE(f_.manager->pendingJdCancelCount(), 0);
        QCOMPARE(deferred.size(), 0);
    }

    // M1 (core): JDownloaderCloud offline cancel persists silently and drains via encrypted RPCs
    // when the MyJDownloader account / device comes back online.
    void cloudJdOfflineCancelPersistsAndDrainsOnReconnect() {
        FakeMyJdServer cloud_server;
        cloud_server.install(*f_.server);
        downloads::myjd::Client cloud(*f_.network, nullptr,
                                      f_.server->url(QString()).adjusted(QUrl::StripTrailingSlash));
        bool connected = false;
        cloud.connectAccount(cloud_server.secrets, this,
                             [&](const auto& r) { connected = r.has_value(); });
        QTRY_VERIFY_WITH_TIMEOUT(connected, kDownloadTestTimeout);

        f_.downloadEngine = DownloadEngine::JDownloaderCloud;
        f_.jdDevice = cloud_server.deviceId;
        f_.myJDownloader = &cloud;
        f_.restart();
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1")}}));

        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(cloud_server.jobMoved.value(77), kDownloadTestTimeout);
        const auto staging = f_.taskOf(id)->engineDestination;
        QVERIFY(QFileInfo(staging).isDir());

        // Remote JD device goes OFFLINE; cancelling vanishes immediately and queues silently.
        cloud_server.deviceOffline = true;
        QSignalSpy deferred(f_.manager.get(), &DownloadManager::jdCancelDeferred);
        f_.manager->cancel(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Cancelled, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(deferred.size(), 1, kDownloadTestTimeout);
        QCOMPARE(f_.manager->pendingJdCancelCount(), 1);

        // Device comes back online: pending cancel drains silently via encrypted RPCs.
        cloud_server.deviceOffline = false;
        f_.manager->retryPendingJdCancels();
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QVERIFY(cloud_server.abortedJobs.contains(77));
        QVERIFY(cloud_server.removedLinks.contains(88));
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging), kDownloadTestTimeout);
        QCOMPARE(deferred.size(), 1);
    }

    // B3 defensive guard: even if a pending JD cancel somehow points at the same staging folder
    // as an active task, finishPendingJdCancel must never delete the active task's directory.
    void finishPendingJdCancelNeverDeletesStagingOwnedByActiveTask() {
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));

        const auto id = *f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        const auto active_staging = f_.taskOf(id)->engineDestination;
        QVERIFY(QFileInfo(active_staging).isDir());

        // Seed a separate old job (job 55) pointing at the same staging folder, then restart.
        f_.server->route("GET", "/linkgrabberv2/abort", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":true}"};
        });
        QVERIFY(f_.repository->write(
            {.addPendingJdCancels = {{.engine = DownloadEngine::JDownloaderLocal,
                                      .engineEndpoint = f_.server->url().toString(),
                                      .engineJobId = 55,
                                      .engineDestination = active_staging,
                                      .createdAt = QDateTime::currentDateTimeUtc()}}}));
        f_.restart();
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QVERIFY(QFileInfo(active_staging).isDir());
    }

    // Minor 2: Legacy Failed + beingCancelled() + engineJobId <= 0 heals cleanly on startup to
    // Cancelled, cleans up its empty staging directory, and creates zero jd_pending_cancel rows.
    void legacyStuckFailedUnconfirmedJdTaskHealsOnStartup() {
        auto task =
            f_.repository->create(kFrieren, 1, titleOf(kFrieren), api::Audio::Sub,
                                  TaskOrigin::Manual, f_.episodePath(kFrieren, 1),
                                  DownloadEngine::JDownloaderLocal, f_.server->url().toString());
        QVERIFY(task);
        task->state = TaskState::Failed;
        task->issue = TaskIssue::Engine;
        task->engineSubmission = QStringLiteral("sub-unconfirmed");
        task->engineJobId = 0;
        task->enginePhase = QStringLiteral("cancel_requested");
        QVERIFY(QDir().mkpath(task->engineDestination));
        QVERIFY(f_.repository->save(*task));

        f_.restart();
        QCOMPARE(f_.taskOf(task->id)->state, TaskState::Cancelled);
        QVERIFY(!f_.taskOf(task->id)->handedOver());
        QCOMPARE(f_.manager->pendingJdCancelCount(), 0);
        QVERIFY(!QFileInfo::exists(task->engineDestination));
    }

    // Minor 3: Abandoned jd_pending_cancel rows older than the 30-day TTL are dropped cleanly
    // without retrying forever across months.
    void expiredPendingJdCancelDropsAfterTtl() {
        const auto base_time = QDateTime(QDate(2027, 1, 1), QTime(12, 0), QTimeZone::UTC);
        auto now = base_time.addDays(31);
        f_.nowUtc = [&now] { return now; };
        const auto closed = closedPort();
        QVERIFY(closed.isValid());
        QVERIFY(f_.repository->write(
            {.addPendingJdCancels = {{.engine = DownloadEngine::JDownloaderLocal,
                                      .engineEndpoint = closed.toString(),
                                      .engineJobId = 777,
                                      .createdAt = base_time}}}));
        f_.restart();
        QCOMPARE(f_.manager->pendingJdCancelCount(), 0);
        QCOMPARE(f_.repository->pendingJdCancels()->size(), 0);
    }
};

QTEST_GUILESS_MAIN(DownloadManagerJdTest)
#include "download_manager_jd_test.moc"
