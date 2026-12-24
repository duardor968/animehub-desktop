#include "download_test_support.h"

#include <QTest>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

// Separated from download-manager-jd-test so Windows closed-port TCP connect retries run in
// parallel with the rest of ctest.
namespace {
constexpr int kJdLaunchTimeout = 30'000;
} // namespace

class DownloadManagerJdLaunchTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;

private slots:
    void init() {
        f_.init();
    }

    void cleanup() {
        f_.cleanup();
    }

    void startsJDownloaderThreeTimesThenStops() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = closedPort();
        QVERIFY(f_.jdEndpoint.isValid());
        QVERIFY(f_.jdEndpoint.port() != 3128);
        f_.launchJd = [] { return true; };
        f_.jdLaunchWait = std::chrono::milliseconds(60);
        f_.jdStartPoll = std::chrono::milliseconds(10);
        f_.restart();
        f_.resolveTo(
            resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->enginePhase, QStringLiteral("launching"),
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(*id)->state, TaskState::Resolving);
        const auto staging = f_.taskOf(*id)->engineDestination;
        QVERIFY(QFileInfo(staging).isDir());
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kJdLaunchTimeout);
        QCOMPARE(f_.jdLaunches, 3);
        for (qsizetype i = 1; i < f_.jdLaunchedAt.size(); ++i) {
            QVERIFY(f_.jdLaunchedAt[i - 1].msecsTo(f_.jdLaunchedAt[i]) >= 45);
        }
        QVERIFY(f_.jdLaunchedAt.last().msecsTo(QDateTime::currentDateTimeUtc()) >= 45);
        QCOMPARE(f_.taskOf(*id)->issue, TaskIssue::Engine);
        QCOMPARE(f_.taskOf(*id)->issueDetail,
                 QStringLiteral("JDownloader no responde en este equipo. Activa su API local o usa "
                                "MyJDownloader."));
        QVERIFY(!QFileInfo::exists(staging));
        QVERIFY(f_.stagingFolders().isEmpty());

        f_.manager->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->enginePhase, QStringLiteral("launching"),
                                  kDownloadTestTimeout);
        QVERIFY(QFileInfo(staging).isDir());
        QFile left(QDir(staging).filePath(QStringLiteral("not-animehubs.txt")));
        QVERIFY(left.open(QIODevice::WriteOnly));
        left.close();
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Failed, kJdLaunchTimeout);
        QCOMPARE(f_.jdLaunches, 6);
        QVERIFY(QFileInfo::exists(left.fileName()));
    }

    void cancellingWhileJDownloaderOpensRemovesItsEmptyFolder() {
        f_.otherServers = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = closedPort();
        QVERIFY(f_.jdEndpoint.isValid());
        QVERIFY(f_.jdEndpoint.port() != 3128);
        f_.launchJd = [] { return true; };
        f_.jdLaunchWait = std::chrono::seconds(20);
        f_.jdStartPoll = std::chrono::milliseconds(10);
        f_.restart();
        f_.resolveTo(
            resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = f_.manager->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->enginePhase, QStringLiteral("launching"),
                                  kDownloadTestTimeout);
        const auto staging = f_.taskOf(*id)->engineDestination;
        QVERIFY(QFileInfo(staging).isDir());
        f_.manager->cancel(*id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(*id)->state, TaskState::Cancelled,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.jdLaunches, 1);
        QVERIFY(!QFileInfo::exists(staging));
    }
};

QTEST_GUILESS_MAIN(DownloadManagerJdLaunchTest)
#include "download_manager_jd_launch_test.moc"
