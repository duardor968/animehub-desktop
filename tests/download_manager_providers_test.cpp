#include "download_test_support.h"

#include <QSignalSpy>
#include <QTest>
#include <QTimeZone>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

// Fast in-memory DownloadManager suite covering provider selection, fallback, MEGA & transfer.it
// over-quota handling, retry/refresh policy, and file-server connection errors.
class DownloadManagerProvidersTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;

private slots:
    void init() {
        f_.init();
    }

    void cleanup() {
        f_.cleanup();
    }

    void onlyARetryByTheUserAsksTheApiToLookAgain() {
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        f_.server->json("/api/file/abc123/info", "{\"name\":\"a.mp4\",\"size\":8}");
        // Simulate HTTP 404 (aria2 exit code 3 = NotFound).
        f_.engine->setAutoFail(3, QStringLiteral("Resource not found"));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::SourceRemoved);
        QCOMPARE(f_.refreshes(), (QList<bool>{false, false, false}));

        f_.manager->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.refreshes().size(), 6, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.refreshes(), (QList<bool>{false, false, false, true, false, false}));

        f_.manager->retryFailed(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(f_.refreshes().size(), 9, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kDownloadTestTimeout);
        QCOMPARE(f_.refreshes().mid(6), (QList<bool>{true, false, false}));
    }

    void triesTransferItAfterMegaAndPixeldrain() {
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        const auto data = megaPlaintext();
        f_.resolveTo(
            resolution({{"TRANSFERIT", transferUrl()},
                        {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        f_.serveTransferApi();
        f_.server->json("/api/file/abc123/info",
                        QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                            QByteArray::number(data.size()) + '}');
        f_.engine->setAddHandler(
            [data](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
                const auto payload = entry.partialPath.endsWith(u".mega") ? megaEncrypted() : data;
                FakeTransferEngine::writeBytes(entry.partialPath, payload);
                entry.status = ITransferEngine::Transfer::Status::Complete;
                entry.completedBytes = payload.size();
                entry.totalBytes = payload.size();
                return std::nullopt;
            });
        const auto first = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*first)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*first)->provider, api::Provider::Pixeldrain);
        QCOMPARE(f_.transferCalls, 0);

        f_.server->route("GET", "/api/file/abc123/info", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 404};
        });
        f_.resolveTo(
            resolution({{"TRANSFERIT", transferUrl()},
                        {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}),
            kBebop);
        const auto second = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(second);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*second)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*second)->provider, api::Provider::TransferIt);
        QCOMPARE(sha256File(f_.taskOf(*second)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
    }

    void asksTransferItWhileMegaIsBlocked() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        f_.resolveTo(resolution({{"MEGA", megaUrl()}, {"TRANSFERIT", transferUrl()}}));
        f_.server->route("POST", "/cs", [this](const HttpTestServer::Request& request) {
            if (request.query.contains("x=")) {
                ++f_.transferCalls;
            } else {
                ++f_.megaCalls;
            }
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":1200}]"};
        });
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(f_.megaCalls, 1);
        QCOMPARE(f_.transferCalls, 1);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*id)->retryAt), 1200);
    }

    void transferItOverQuotaLeavesMegasAlone() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        f_.resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        f_.server->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++f_.transferCalls;
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
        });
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Quota);
        QVERIFY(!f_.manager->megaQuota());
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*id)->retryAt), 900);
        QCOMPARE(f_.transferCalls, 1);
    }

    void fallsBackToTheNextProvider() {
        f_.resolveTo(
            resolution({{"MEGA", megaUrl()},
                        {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        f_.server->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[-9]"};
        });
        const auto data = megaPlaintext();
        f_.server->json("/api/file/abc123/info",
                        QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                            QByteArray::number(data.size()) + '}');
        f_.engine->setAutoComplete(data);
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->provider, api::Provider::Pixeldrain);
    }

    void failsWhenNoNativeProviderHasTheEpisode() {
        f_.resolveTo(resolution({}));
        QSignalSpy failed(f_.manager.get(), &DownloadManager::taskFailed);
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::NoSource);
    }

    void waitsWhenTheMegaQuotaRunsOut() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi(509);
        f_.engine->setAutoFail(22, QStringLiteral("HTTP status 509"));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*id)->retryAt), 30 * 60);
        QVERIFY(f_.manager->megaQuota());
        QVERIFY(!f_.manager->megaQuota()->known);
    }

    void waitsUntilTheTimeMegaStates() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi(509, {{"X-MEGA-Time-Left", "600"}});
        f_.engine->setAutoFail(22, QStringLiteral("HTTP status 509"));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(f_.manager->megaQuota() && f_.manager->megaQuota()->known,
                                 kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*id)->retryAt), 600);
        QCOMPARE(f_.taskOf(*id)->retryAt, f_.manager->megaQuota()->until);
    }

    // The time MEGA states arrives after the episode already waits: every taskChanged slot reads
    // that time from task(), as AnimeView does, not the one it replaces.
    void taskChangedSlotsReadTheTimeMegaStatesLater() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        f_.server->route("GET", "/files/episode", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{
                .status = 509, .headers = {{"X-MEGA-Time-Left", "600"}}, .delayMs = 1000};
        });
        f_.engine->setAutoFail(22, QStringLiteral("HTTP status 509"));
        QList<QDateTime> seen;
        QObject receiver;
        connect(f_.manager.get(), &DownloadManager::taskChanged, &receiver, [&](qint64 changed) {
            if (const auto task = f_.manager->task(changed);
                task && task->state == TaskState::Waiting) {
                seen.append(task->retryAt);
            }
        });

        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        // MEGA's own time is not in yet: the update below happens to a task already waiting.
        QVERIFY(f_.manager->megaQuota() && !f_.manager->megaQuota()->known);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*id)->retryAt), 30 * 60);
        QCOMPARE(seen.size(), 1);

        QTRY_VERIFY_WITH_TIMEOUT(f_.manager->megaQuota() && f_.manager->megaQuota()->known,
                                 kDownloadTestTimeout);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*id)->retryAt), 600);
        QCOMPARE(seen.size(), 2);
        QCOMPARE(seen.last(), f_.taskOf(*id)->retryAt);
        QCOMPARE((**f_.repository->task(*id)).retryAt, f_.taskOf(*id)->retryAt);
        QCOMPARE(f_.taskOf(*id)->issueDetail, kMegaStatedTime);
    }

    // transfer.it's quota is its own: MEGA running out never moves a transfer.it wait, an
    // episode only on MEGA never waits for transfer.it, and a restart keeps both apart.
    void megaQuotaLeavesTransferItWaitsAtTheirOwnTime() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        f_.resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.server->route("POST", "/cs", [this](const HttpTestServer::Request& request) {
            if (request.query.contains("x=HJGrbGh1nZzI")) {
                ++f_.transferCalls;
                return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
            }
            ++f_.megaCalls;
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":1800}]"};
        });

        const auto transfer_it =
            f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(transfer_it);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*transfer_it)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*transfer_it)->retryAt), 900);
        QCOMPARE(f_.taskOf(*transfer_it)->issueDetail, kTransferItQuota);
        QVERIFY(!f_.manager->megaQuota());

        const auto mega_only = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(mega_only);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*mega_only)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*mega_only)->issue, TaskIssue::Quota);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*mega_only)->retryAt), 1800);
        QCOMPARE(f_.taskOf(*mega_only)->issueDetail, kMegaStatedTime);
        QVERIFY(f_.manager->megaQuota() && f_.manager->megaQuota()->known);
        QCOMPARE(f_.megaCalls, 1);
        for (const auto& task : {*f_.taskOf(*transfer_it), **f_.repository->task(*transfer_it)}) {
            QCOMPARE(mock_utc->secsTo(task.retryAt), 900);
            QCOMPARE(task.issueDetail, kTransferItQuota);
        }

        f_.restart();
        QVERIFY(f_.manager->megaQuota() && f_.manager->megaQuota()->known);
        QCOMPARE(mock_utc->secsTo(f_.manager->megaQuota()->until), 1800);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*transfer_it)->retryAt), 900);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*mega_only)->retryAt), 1800);
        // transfer.it is still out after the restart: a new episode waits without asking it.
        const auto calls = f_.transferCalls;
        const auto next = f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(next);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*next)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*next)->retryAt), 900);
        QCOMPARE(f_.taskOf(*next)->issueDetail, kTransferItQuota);
        QCOMPARE(f_.transferCalls, calls);
    }

    // transfer.it says when it frees after its episodes already wait: they take its time, in one
    // transaction, and MEGA's waits keep theirs.
    void transferItWaitsTakeTheTimeItStatesLater_data() {
        QTest::addColumn<int>("left");
        QTest::newRow("2 min") << 120;
        QTest::newRow("3 h") << 10'800;
    }
    void transferItWaitsTakeTheTimeItStatesLater() {
        QFETCH(const int, left);
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.maxConcurrent = 1;
        f_.restart();
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        // An episode already waiting for MEGA.
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.server->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
        });
        const auto mega = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(mega);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*mega)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);

        f_.resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        f_.serveTransferApi();
        f_.server->route("GET", "/files/episode", [left](const HttpTestServer::Request&) {
            return HttpTestServer::Response{
                .status = 509,
                .headers = {{"X-MEGA-Time-Left", QByteArray::number(left)}},
                .delayMs = 700};
        });
        f_.engine->setAutoFail(22, QStringLiteral("HTTP status 509"));
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2, 3}));
        const auto waits = [&](double number) {
            const auto task = f_.taskFor(kFrieren, number);
            return task->state == TaskState::Waiting ? mock_utc->secsTo(task->retryAt) : -1;
        };
        for (const double number : {1.0, 2.0, 3.0}) {
            QTRY_COMPARE_WITH_TIMEOUT(waits(number), 1800, kDownloadTestTimeout);
        }
        const int before = walCommitCount(f_.dbPath);
        for (const double number : {1.0, 2.0, 3.0}) {
            QTRY_COMPARE_WITH_TIMEOUT(waits(number), left, kDownloadTestTimeout);
            const auto row = **f_.repository->task(f_.taskFor(kFrieren, number)->id);
            QCOMPARE(mock_utc->secsTo(row.retryAt), left);
            QCOMPARE(row.issueDetail, kTransferItQuota);
        }
        QCOMPARE(walCommitCount(f_.dbPath) - before, 1);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*mega)->retryAt), 900);

        // Once that time passes they are asked for again.
        *mock_utc = mock_utc->addSecs(left + 1);
        const auto calls = f_.transferCalls;
        f_.manager->reconcileConcurrency();
        QTRY_VERIFY_WITH_TIMEOUT(f_.transferCalls > calls, kDownloadTestTimeout);
    }

    void megaQuotaMovesTheEpisodeToTheNextServer() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.resolveTo(
            resolution({{"MEGA", megaUrl()},
                        {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        f_.server->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++f_.megaCalls;
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":1200}]"};
        });
        const auto data = megaPlaintext();
        f_.server->json("/api/file/abc123/info",
                        QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                            QByteArray::number(data.size()) + '}');
        f_.engine->setAutoComplete(data);
        QSignalSpy quota(f_.manager.get(), &DownloadManager::megaQuotaChanged);
        const auto first = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(first);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*first)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*first)->provider, api::Provider::Pixeldrain);
        QVERIFY(quota.size() >= 1);
        const auto state = f_.manager->megaQuota();
        QVERIFY(state && state->known);
        QCOMPARE(mock_utc->secsTo(state->until), 1200);

        const auto calls = f_.megaCalls;
        const auto second = f_.manager->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(second);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*second)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.megaCalls, calls);
        QCOMPARE(f_.taskOf(*second)->provider, api::Provider::Pixeldrain);
    }

    void retryingNowWhileMegaRefusesWaitsForItsNewTime() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        int time_left = 1200;
        f_.server->route("POST", "/cs", [this, &time_left](const HttpTestServer::Request&) {
            ++f_.megaCalls;
            return HttpTestServer::Response{
                .body = QStringLiteral("[{\"e\":-17,\"tl\":%1}]").arg(time_left).toLatin1()};
        });
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(f_.megaCalls, 1);

        time_left = 600;
        QSignalSpy quota(f_.manager.get(), &DownloadManager::megaQuotaChanged);
        f_.manager->retryMegaQuota();
        QVERIFY(f_.taskOf(*id)->state != TaskState::Waiting);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.megaCalls, 2);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(f_.taskOf(*id)->issueDetail, kMegaStatedTime);
        const auto state = f_.manager->megaQuota();
        QVERIFY(state && state->known);
        QCOMPARE(f_.taskOf(*id)->retryAt, state->until);
        QCOMPARE(mock_utc->secsTo(state->until), 600);
        QVERIFY(quota.size() >= 2);
    }

    void retryingNowAfterTheQuotaClearsDownloads() {
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        f_.server->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":1200}]"};
        });
        const auto first = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto second = f_.manager->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(first && second);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*first)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*second)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);
        QVERIFY(f_.manager->megaQuota());

        f_.serveMegaApi();
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        f_.manager->retry(*first);
        QVERIFY(!f_.manager->megaQuota());
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 2, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*first)->state, TaskState::Completed);
        QCOMPARE(f_.taskOf(*second)->state, TaskState::Completed);
        QCOMPARE(f_.taskOf(*first)->provider, api::Provider::Mega);
    }

    void retryingNowANetworkWaitRetriesAtOnce() {
        auto mock_utc =
            std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(12, 0, 0), QTimeZone::UTC);
        f_.nowUtc = [mock_utc] { return *mock_utc; };
        f_.restart();
        f_.server->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) { return HttpTestServer::Response{.status = 503}; });
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Network);
        QCOMPARE(mock_utc->secsTo(f_.taskOf(*id)->retryAt), 30);
        QVERIFY(!f_.manager->megaQuota());

        f_.resolveTo(resolution({{"MEGA", megaUrl()}}));
        f_.serveMegaApi();
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        f_.manager->retryWaiting(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Completed);
    }

    void aCutTransferBlamesTheFileServer() {
        f_.resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        f_.server->json("/api/file/abc123/info", "{\"name\":\"a.mp4\",\"size\":5000000}");
        // Simulate a network disconnect (aria2 exit code 6 = Network).
        f_.engine->setAutoFail(6, QStringLiteral("connection reset by peer"));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Connection);
        QCOMPARE(f_.taskOf(*id)->issueProvider, api::Provider::Pixeldrain);
    }

    void retryingTransferItQuotaWaitClearsCooldownImmediately() {
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        f_.resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        f_.server->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++f_.transferCalls;
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
        });
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Quota);
        QVERIFY(!f_.manager->megaQuota());
        QCOMPARE(f_.transferCalls, 1);

        f_.serveTransferApi();
        QSignalSpy completed(f_.manager.get(), &DownloadManager::taskCompleted);
        f_.manager->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kDownloadTestTimeout);
        QVERIFY(f_.transferCalls >= 2);
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Completed);
        QCOMPARE(f_.taskOf(*id)->provider, api::Provider::TransferIt);
        QCOMPARE(sha256File(f_.taskOf(*id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
    }
};

QTEST_GUILESS_MAIN(DownloadManagerProvidersTest)
#include "download_manager_providers_test.moc"
