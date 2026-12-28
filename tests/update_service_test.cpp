#include "http_test_server.h"
#include "monocypher-ed25519.h"
#include "update/ahpack.h"
#include "update/update_service.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUuid>

#include <array>
#include <functional>
#include <thread>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#ifndef Q_OS_WIN // clang-format gets lost in this file with an #else
#include <csignal>
#include <sys/resource.h>
#endif

using namespace animehub::update;
using animehub::testing::HttpTestServer;

namespace {

struct TestKey {
    std::array<std::uint8_t, 32> seed{};
    std::array<std::uint8_t, 64> secret{};
    Ed25519PublicKey pub{};
    QString seedHex;
};

TestKey makeTestKey(std::uint8_t fill) {
    TestKey k;
    for (std::size_t i = 0; i < k.seed.size(); ++i) {
        k.seed[i] = static_cast<std::uint8_t>(fill + i * 11);
    }
    std::array<std::uint8_t, 32> seed_copy = k.seed;
    crypto_ed25519_key_pair(k.secret.data(), k.pub.data(), seed_copy.data());
    k.seedHex =
        QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(k.seed.data()), 32).toHex());
    return k;
}

void writeFileBytes(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(data), data.size());
    f.close();
}

QByteArray readFileBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return f.readAll();
}

bool runUpdateTool(const QStringList& args, QString* output_out = nullptr) {
    const QString script = QDir(QStringLiteral(ANIMEHUB_SOURCE_DIR))
                               .filePath(QStringLiteral("scripts/update-tool.py"));
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    proc.start(QStringLiteral("python"), QStringList{script} + args);
    if (!proc.waitForFinished(30'000)) {
        return false;
    }
    if (output_out != nullptr) {
        *output_out = QString::fromUtf8(proc.readAllStandardOutput());
    }
    return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}

bool createSampleSqliteDb(const QString& db_path, const QString& marker_value) {
    const QString conn = QStringLiteral("test-db-") + QUuid::createUuid().toString(QUuid::Id128);
    bool ok = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
        db.setDatabaseName(db_path);
        if (db.open()) {
            QSqlQuery q(db);
            ok = q.exec(QStringLiteral("CREATE TABLE kv (k TEXT PRIMARY KEY, v TEXT NOT NULL)")) &&
                 q.prepare(QStringLiteral("INSERT INTO kv(k, v) VALUES ('state', ?)"));
            if (ok) {
                q.addBindValue(marker_value);
                ok = q.exec();
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(conn);
    return ok;
}

QString readSampleSqliteMarker(const QString& db_path) {
    const QString conn = QStringLiteral("test-db-r-") + QUuid::createUuid().toString(QUuid::Id128);
    QString out;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
        db.setDatabaseName(db_path);
        if (db.open()) {
            QSqlQuery q(db);
            if (q.exec(QStringLiteral("SELECT v FROM kv WHERE k = 'state'")) && q.next()) {
                out = q.value(0).toString();
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(conn);
    return out;
}

// Handles `--post-update-verify <token>` when this test binary is copied as a fake AnimeHub.exe
// inside a QTemporaryDir during real AnimeHubUpdater.exe end-to-end swap & rollback tests.
int maybeRunStubVerifyMode(int argc, char** argv) {
    // As the AnimeHub that is opened once an update ends: writes down how, one line per start.
    if (QFileInfo(QString::fromLocal8Bit(argv[0])).fileName() == u"AnimeHub.exe" &&
        (argc < 2 || QByteArrayView(argv[1]) != "--post-update-verify")) {
        const QCoreApplication app(argc, argv);
        const QDir folder(QCoreApplication::applicationDirPath());
        QFile opened(folder.filePath(QStringLiteral("opened.txt")));
        if (!opened.open(QIODevice::Append)) {
            return 1;
        }
        opened.write(QCoreApplication::arguments().sliced(1).join(u'|').toUtf8() + '\n');
        opened.close();
        while (QFileInfo::exists(folder.filePath(QStringLiteral("stay-open")))) {
            QThread::sleep(std::chrono::milliseconds(20));
        }
        return 0;
    }
    QString token;
    QString data_dir;
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg(argv[i]);
        if (arg == "--post-update-verify" && i + 1 < argc) {
            token = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = QString::fromLocal8Bit(argv[++i]);
        }
    }
    if (token.isEmpty()) {
        return -1; // normal Qt Test execution
    }
    QCoreApplication app(argc, argv);
    const QString behavior_path =
        QDir(app.applicationDirPath()).filePath(QStringLiteral("stub-behavior.txt"));
    const QByteArray behavior = readFileBytes(behavior_path).trimmed();
    if (behavior == "crash-after-db-migrate") {
        if (!data_dir.isEmpty()) {
            const QString db = QDir(data_dir).filePath(QStringLiteral("library.sqlite3"));
            QFile f(db);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write("CORRUPTED_MIGRATED_DB_V050");
                f.close();
            }
            QFile wal(db + QStringLiteral("-wal"));
            if (wal.open(QIODevice::WriteOnly)) {
                wal.write("STALE_WAL");
                wal.close();
            }
            QFile shm(db + QStringLiteral("-shm"));
            if (shm.open(QIODevice::WriteOnly)) {
                shm.write("STALE_SHM");
                shm.close();
            }
            QFile settings(QDir(data_dir).filePath(QStringLiteral("settings.ini")));
            if (settings.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                settings.write("broken=true\n");
                settings.close();
            }
            // Simulate a crashing update mutating update-state.json before dying.
            QFile state(QDir(data_dir).filePath(QStringLiteral("update-state.json")));
            if (state.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                state.write(R"({"schemaVersion":1,"installedReleaseSeq":99})");
                state.close();
            }
        }
        return 42; // crash without signaling healthy event!
    }
    if (behavior == "hand-over") {
        return 0; // as a start that finds another AnimeHub open
    }
    if (behavior == "slow") {
        QThread::sleep(std::chrono::seconds(3));
        return 0;
    }
    if (behavior == "stay") {
        QFile input;
        if (input.open(stdin, QIODevice::ReadOnly)) {
            input.readAll(); // until the test closes it
        }
        return 0;
    }
    // Default healthy behavior: signal Local\AnimeHubUpdateHealthy_<token>.
#ifdef Q_OS_WIN
    const std::wstring name =
        (QStringLiteral("Local\\AnimeHubUpdateHealthy_") + token).toStdWString();
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str());
    if (ev != nullptr) {
        SetEvent(ev);
        CloseHandle(ev);
    }
#endif
    return 0;
}

#ifdef Q_OS_WIN
// A folder that an updater is at work in, and the program that opens AnimeHub once it ends.
class UpdatedFolder {
public:
    explicit UpdatedFolder(const QString& installed)
        : folder_(temp_.filePath(QStringLiteral("install"))) {
        const auto self = QCoreApplication::applicationFilePath();
        writeFileBytes(path(QStringLiteral(".update/stub-behavior.txt")), "stay");
        writeFileBytes(path(QStringLiteral("installed-manifest.json")),
                       QJsonDocument(QJsonObject{{QStringLiteral("version"), installed}}).toJson());
        ready_ = QFile::copy(self, path(QStringLiteral("AnimeHub.exe"))) &&
                 QFile::copy(self, path(QStringLiteral(".update/AnimeHubUpdater-run.exe"))) &&
                 QFile::copy(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE),
                             path(QStringLiteral("AnimeHubUpdater.exe")));
        updater_.start(path(QStringLiteral(".update/AnimeHubUpdater-run.exe")),
                       {QStringLiteral("--post-update-verify"), QStringLiteral("updating")});
        ready_ = updater_.waitForStarted() && ready_;
    }
    ~UpdatedFolder() {
        endUpdate();
        QFile::remove(path(QStringLiteral("stay-open")));
    }
    UpdatedFolder(const UpdatedFolder&) = delete;
    UpdatedFolder& operator=(const UpdatedFolder&) = delete;

    [[nodiscard]] bool isReady() const {
        return ready_;
    }
    [[nodiscard]] QString path(const QString& name = {}) const {
        return QDir(folder_).filePath(name);
    }
    // How AnimeHub was opened, one line per start.
    [[nodiscard]] QByteArrayList opened() const {
        auto lines = readFileBytes(path(QStringLiteral("opened.txt"))).split('\n');
        lines.removeLast();
        return lines;
    }
    bool endUpdate() {
        updater_.closeWriteChannel();
        return updater_.state() == QProcess::NotRunning || updater_.waitForFinished();
    }
    void startOpener(QProcess& opener, const QStringList& options,
                     const QStringList& arguments) const {
        const auto program = path(QStringLiteral(".update/AnimeHubOpener.exe"));
        QVERIFY(QFile::copy(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE), program));
        opener.start(program,
                     QStringList{QStringLiteral("--open-once-updated"), QStringLiteral("0.5.0")} +
                         options + QStringList(QStringLiteral("--")) + arguments);
        QVERIFY(opener.waitForStarted());
    }

private:
    QTemporaryDir temp_;
    QString folder_;
    QProcess updater_;
    bool ready_ = false;
};

// A desktop that nobody sees, for a program that shows a message.
class UnseenDesktop {
public:
    explicit UnseenDesktop(QProcess& program)
        : name_(QStringLiteral("animehub-test-%1").arg(GetCurrentProcessId()).toStdWString()),
          desktop_(CreateDesktopW(name_.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr)) {
        program.setCreateProcessArgumentsModifier([this](QProcess::CreateProcessArguments* with) {
            with->startupInfo->lpDesktop = name_.data();
        });
    }
    ~UnseenDesktop() {
        CloseDesktop(desktop_);
    }
    UnseenDesktop(const UnseenDesktop&) = delete;
    UnseenDesktop& operator=(const UnseenDesktop&) = delete;

    // What the message there says, once there is one; empty without any.
    QString message(int within_ms, bool close) {
        QString said;
        std::thread([&] { // only a thread without windows can go to another desktop
            if (SetThreadDesktop(desktop_) == FALSE) {
                return;
            }
            const QDeadlineTimer limit(within_ms);
            HWND box = nullptr;
            // Its text comes after the box, and before it is seen.
            while (((box = FindWindowW(L"#32770", L"AnimeHub")) == nullptr ||
                    IsWindowVisible(box) == FALSE) &&
                   !limit.hasExpired()) {
                QThread::sleep(std::chrono::milliseconds(20));
            }
            // Its icon is a label too.
            for (HWND label = nullptr;
                 box != nullptr &&
                 (label = FindWindowExW(box, label, L"Static", nullptr)) != nullptr;) {
                std::array<wchar_t, 512> text{};
                SendMessageW(label, WM_GETTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
                said += QString::fromWCharArray(text.data());
            }
            if (box != nullptr && close) {
                PostMessageW(box, WM_CLOSE, 0, 0);
            }
        })
            .join();
        return said;
    }

private:
    std::wstring name_;
    HDESK desktop_;
};

// The files of an update whose new version, that has changed the library, does not say it is well.
class WayBack {
public:
    explicit WayBack(const QByteArray& behavior = "hand-over") {
        const auto self = QCoreApplication::applicationFilePath();
        writeFileBytes(path(QStringLiteral("install/stub-behavior.txt")), behavior);
        writeFileBytes(path(QStringLiteral("install/obsolete.txt")), "remove-me");
        writeFileBytes(settings(), "theme=light\n");
        writeFileBytes(settings() + QStringLiteral(".bak"), "theme=dark\n");
        QDir().mkpath(path(QStringLiteral("work")));
        // The change is still beside the library, as SQLite leaves it when a program is ended.
        const auto connection = QStringLiteral("way-back");
        {
            const auto work = path(QStringLiteral("work/library.sqlite3"));
            ready_ = QFile::copy(self, path(QStringLiteral("install/AnimeHub.exe"))) &&
                     createSampleSqliteDb(work, QStringLiteral("before")) &&
                     QFile::copy(work, library() + QStringLiteral(".bak"));
            auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            db.setDatabaseName(work);
            QSqlQuery query(db.open() ? db : QSqlDatabase());
            ready_ = ready_ && query.exec(QStringLiteral("PRAGMA journal_mode = WAL")) &&
                     query.exec(QStringLiteral("UPDATE kv SET v = 'new'")) &&
                     QFile::copy(work, library()) &&
                     QFile::copy(work + QStringLiteral("-wal"), library() + QStringLiteral("-wal"));
        }
        QSqlDatabase::removeDatabase(connection);
        writeFileBytes(library() + QStringLiteral("-shm"), "stale");
        const auto native = [this](const QString& name) {
            return QDir::toNativeSeparators(path(name));
        };
        writeFileBytes(
            path(QStringLiteral("install/.update/plan.json")),
            QJsonDocument(
                QJsonObject{
                    {QStringLiteral("installDir"), native(QStringLiteral("install"))},
                    {QStringLiteral("backupDir"), native(QStringLiteral("install/.update/backup"))},
                    {QStringLiteral("stagingDir"), native(QStringLiteral("install/.update/new"))},
                    {QStringLiteral("oldVersion"), QStringLiteral("0.4.0")},
                    {QStringLiteral("newVersion"), QStringLiteral("0.5.0")},
                    {QStringLiteral("verifyToken"), QStringLiteral("way-back")},
                    {QStringLiteral("dbPath"), native(QStringLiteral("data/library.sqlite3"))},
                    {QStringLiteral("dbBackupPath"),
                     native(QStringLiteral("data/library.sqlite3.bak"))},
                    {QStringLiteral("settingsPath"), native(QStringLiteral("data/settings.ini"))},
                    {QStringLiteral("settingsBackupPath"),
                     native(QStringLiteral("data/settings.ini.bak"))},
                    {QStringLiteral("filesToDelete"), QJsonArray{QStringLiteral("obsolete.txt")}}})
                .toJson());
    }
    [[nodiscard]] bool isReady() const {
        return ready_;
    }
    [[nodiscard]] QString path(const QString& name) const {
        return temp_.filePath(name);
    }
    [[nodiscard]] QString library() const {
        QDir().mkpath(temp_.filePath(QStringLiteral("data")));
        return temp_.filePath(QStringLiteral("data/library.sqlite3"));
    }
    [[nodiscard]] QString settings() const {
        return temp_.filePath(QStringLiteral("data/settings.ini"));
    }
    [[nodiscard]] QString reason() const {
        return QJsonDocument::fromJson(
                   readFileBytes(path(QStringLiteral("install/.update/rollback.json"))))
            .object()
            .value(QStringLiteral("reason"))
            .toString();
    }
    void start(QProcess& updater) const {
        updater.start(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE),
                      {QStringLiteral("--apply"), path(QStringLiteral("install/.update/plan.json")),
                       QStringLiteral("--no-rollback-relaunch"),
                       QStringLiteral("--health-timeout-ms"), QStringLiteral("1500")});
        QVERIFY(updater.waitForStarted());
    }

private:
    QTemporaryDir temp_;
    bool ready_ = false;
};

// Keeps a file as another program would, so that nobody can write, move or remove it.
class Held {
public:
    explicit Held(const QString& path)
        : file_(CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), GENERIC_READ,
                            FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr)) {}
    ~Held() {
        letGo();
    }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    [[nodiscard]] bool is() const {
        return file_ != INVALID_HANDLE_VALUE;
    }
    void letGo() {
        if (is()) {
            CloseHandle(std::exchange(file_, INVALID_HANDLE_VALUE));
        }
    }

private:
    HANDLE file_;
};
#endif

} // namespace

class UpdateServiceTest final : public QObject {
    Q_OBJECT

private slots:
    void apiPausedKillSwitchHonoredWithoutFallback() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/desktop/releases/latest",
                    R"({"channel":"stable","paused":true,"minSupportedVersion":"0.3.0"})");
        server.json("/github/update-win64.json", R"({"schemaVersion":1})");

        InstallContext ctx;
        ctx.installDir = temp.filePath(QStringLiteral("app"));
        ctx.dataDir = temp.filePath(QStringLiteral("data"));
        ctx.currentVersion = SemVer{0, 4, 0};
        ctx.installMode = InstallMode::WindowsPortable;
        ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
        ctx.githubFallbackUrl = server.url(QStringLiteral("/github/update-win64.json"));
        ctx.urlPolicy.allowInsecureLoopback = true;

        QNetworkAccessManager network;
        UpdateService svc(network, ctx);
        QSignalSpy check_spy(&svc, &UpdateService::checkFinished);
        svc.checkNow(true);
        QVERIFY(check_spy.wait(5'000));
        QVERIFY(svc.isPaused());
        QVERIFY(!svc.updateAvailable());
        QCOMPARE(svc.state(), UpdateState::Idle);
        // Critical: paused API MUST NOT fall back to GitHub!
        QCOMPARE(server.count("/github/update-win64.json"), 0);
    }

    void githubFallbackRefusesSilentAutoApplyAndSupportsCancelRetry() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const TestKey key = makeTestKey(0x6C);
        const QString key_file = temp.filePath(QStringLiteral("rel.key"));
        writeFileBytes(key_file, key.seedHex.toLatin1());

        const QString install_dir = temp.filePath(QStringLiteral("install"));
        const QString stage_v2 = temp.filePath(QStringLiteral("stage-v2"));
        writeFileBytes(install_dir + QStringLiteral("/AnimeHub.exe"), QByteArray(16 * 1024, '1'));
        // Use incompressible pseudo-random bytes so the zstd pack spans multiple ticks and stalls
        // cleanly mid-transfer until cancelDownload() runs.
        QByteArray stage_payload(16 * 1024, Qt::Uninitialized);
        std::uint32_t prng = 0x12345678U;
        for (qsizetype i = 0; i < stage_payload.size(); ++i) {
            prng = prng * 1664525U + 1013904223U;
            stage_payload[i] = static_cast<char>((prng >> 16U) & 0xFFU);
        }
        writeFileBytes(stage_v2 + QStringLiteral("/AnimeHub.exe"), stage_payload);

        HttpTestServer server;
        QVERIFY(server.listen());
        const QString out_v2 = temp.filePath(QStringLiteral("out-v2"));
        QString tool_out;
        QVERIFY2(runUpdateTool({QStringLiteral("pack-win64"), QStringLiteral("--stage"), stage_v2,
                                QStringLiteral("--version"), QStringLiteral("0.5.0"),
                                QStringLiteral("--release-seq"), QStringLiteral("5"),
                                QStringLiteral("--out-dir"), out_v2, QStringLiteral("--base-url"),
                                server.url(QStringLiteral("/dl")).toString(),
                                QStringLiteral("--key-file"), key_file, QStringLiteral("--key-id"),
                                QStringLiteral("release-test"), QStringLiteral("--zstd-level"),
                                QStringLiteral("1")},
                               &tool_out),
                 qPrintable(tool_out));

        const QByteArray env_bytes = readFileBytes(out_v2 + QStringLiteral("/update-win64.json"));
        const QByteArray pack_bytes =
            readFileBytes(out_v2 + QStringLiteral("/AnimeHub-0.5.0-win64.ahpack"));
        QVERIFY(pack_bytes.size() > 4096);

        // API returns 503 -> triggers GitHub fallback.
        server.json("/api/v1/desktop/releases/latest", R"({"error":"down"})", 503);
        server.json("/github/update-win64.json", env_bytes);
        server.file("/dl/AnimeHub-0.5.0-win64.ahpack", pack_bytes, 512, 1024);

        InstallContext ctx;
        ctx.installDir = install_dir;
        ctx.dataDir = temp.filePath(QStringLiteral("data"));
        ctx.currentVersion = SemVer{0, 4, 0};
        ctx.installMode = InstallMode::WindowsPortable;
        ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
        ctx.githubFallbackUrl = server.url(QStringLiteral("/github/update-win64.json"));
        ctx.keyRing = KeyRing{.keys = {TrustedKey{.id = QStringLiteral("release-test"),
                                                  .publicKey = key.pub,
                                                  .isRecovery = false}}};
        ctx.urlPolicy.allowInsecureLoopback = true;

        QNetworkAccessManager network;
        UpdateService svc(network, ctx);
        svc.setUpdateMode(UpdateMode::Auto);

        // Background check via GitHub fallback MUST NOT silently auto-download!
        QSignalSpy check_spy(&svc, &UpdateService::checkFinished);
        svc.checkNow(false);
        QVERIFY(check_spy.wait(5'000));
        QCOMPARE(svc.lastCheckSource(), CheckSource::GitHubFallback);
        QCOMPARE(svc.state(), UpdateState::Available);
        QCOMPARE(svc.availableVersion(), QStringLiteral("0.5.0"));

        // Explicit download -> emit progress -> cancel -> retry to Ready.
        QSignalSpy progress_spy(&svc, &UpdateService::progressChanged);
        QSignalSpy ready_spy(&svc, &UpdateService::readyToApply);
        svc.downloadNow();
        QCOMPARE(svc.state(), UpdateState::Downloading);
        QVERIFY(progress_spy.wait(5'000));
        svc.cancelDownload();
        QCOMPARE(svc.state(), UpdateState::Available);

        // Serve fast for retry.
        server.file("/dl/AnimeHub-0.5.0-win64.ahpack", pack_bytes);
        svc.downloadNow();
        QVERIFY(ready_spy.wait(5'000));
        QCOMPARE(svc.state(), UpdateState::Ready);

        // Even when Ready in Auto mode, GitHubFallback MUST refuse silent applyOnQuitIfReady()!
        QVERIFY(!svc.applyOnQuitIfReady());
    }

    void pendingEnginesDeferredWhenMpvRunningAndConsumedLater() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const TestKey key = makeTestKey(0x7D);
        const QString key_file = temp.filePath(QStringLiteral("rel.key"));
        writeFileBytes(key_file, key.seedHex.toLatin1());

        const QString install_dir = temp.filePath(QStringLiteral("install"));
        const QString data_dir = temp.filePath(QStringLiteral("data"));
        const QString stage_v2 = temp.filePath(QStringLiteral("stage-v2"));
        writeFileBytes(install_dir + QStringLiteral("/AnimeHub.exe"), QByteArray("exe-v1"));
        writeFileBytes(install_dir + QStringLiteral("/engines/mpv/mpv.exe"), QByteArray("mpv-v1"));
        writeFileBytes(stage_v2 + QStringLiteral("/AnimeHub.exe"), QByteArray("exe-v2"));
        writeFileBytes(stage_v2 + QStringLiteral("/engines/mpv/mpv.exe"), QByteArray("mpv-v2"));

        HttpTestServer server;
        QVERIFY(server.listen());
        const QString out_v2 = temp.filePath(QStringLiteral("out-v2"));
        QString tool_out;
        QVERIFY2(runUpdateTool({QStringLiteral("pack-win64"), QStringLiteral("--stage"), stage_v2,
                                QStringLiteral("--version"), QStringLiteral("0.5.0"),
                                QStringLiteral("--release-seq"), QStringLiteral("5"),
                                QStringLiteral("--out-dir"), out_v2, QStringLiteral("--base-url"),
                                server.url(QStringLiteral("/dl")).toString(),
                                QStringLiteral("--key-file"), key_file, QStringLiteral("--key-id"),
                                QStringLiteral("release-test"), QStringLiteral("--zstd-level"),
                                QStringLiteral("1")},
                               &tool_out),
                 qPrintable(tool_out));

        const QJsonObject api_resp{
            {QStringLiteral("channel"), QStringLiteral("stable")},
            {QStringLiteral("paused"), false},
            {QStringLiteral("manifests"),
             QJsonObject{
                 {QStringLiteral("win64"),
                  QJsonObject{{QStringLiteral("envelope"),
                               QJsonDocument::fromJson(
                                   readFileBytes(out_v2 + QStringLiteral("/update-win64.json")))
                                   .object()}}}}},
        };
        server.json("/api/v1/desktop/releases/latest",
                    QJsonDocument(api_resp).toJson(QJsonDocument::Compact));
        server.file("/dl/AnimeHub-0.5.0-win64.ahpack",
                    readFileBytes(out_v2 + QStringLiteral("/AnimeHub-0.5.0-win64.ahpack")));

        bool mpv_running = true;
        QString launched_helper;
        InstallContext ctx;
        ctx.installDir = install_dir;
        ctx.dataDir = data_dir;
        ctx.currentVersion = SemVer{0, 4, 0};
        ctx.installMode = InstallMode::WindowsPortable;
        ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
        ctx.keyRing = KeyRing{.keys = {TrustedKey{.id = QStringLiteral("release-test"),
                                                  .publicKey = key.pub,
                                                  .isRecovery = false}}};
        ctx.urlPolicy.allowInsecureLoopback = true;
        ctx.hooks.isMpvRunning = [&](const QString&) { return mpv_running; };
        ctx.hooks.launchUpdater = [&](const QString& helper, const QStringList&) {
            launched_helper = helper;
            return std::expected<void, UpdateError>{};
        };

        QNetworkAccessManager network;
        UpdateService svc(network, ctx);
        QSignalSpy ready_spy(&svc, &UpdateService::readyToApply);
        svc.checkNow(false); // Auto mode + API source -> auto downloads!
        QVERIFY(ready_spy.wait(5'000));

        QVERIFY(svc.applyAndRestart());
        QVERIFY(!launched_helper.isEmpty());
        // mpv.exe MUST have been deferred into .update/pending-engines and removed from
        // filesToInstall!
        QVERIFY(QFileInfo::exists(install_dir +
                                  QStringLiteral("/.update/pending-engines/engines/mpv/mpv.exe")));
        QCOMPARE(readFileBytes(install_dir + QStringLiteral("/engines/mpv/mpv.exe")),
                 QByteArray("mpv-v1"));
        for (const auto& f : svc.preparedPlan()->filesToInstall) {
            QVERIFY(!f.relativePath.startsWith(QLatin1StringView("engines/mpv/")));
        }

        // Still running -> consumePendingEnginesOnStartup() leaves it alone.
        QVERIFY(!svc.consumePendingEnginesOnStartup());
        QCOMPARE(readFileBytes(install_dir + QStringLiteral("/engines/mpv/mpv.exe")),
                 QByteArray("mpv-v1"));

        // Once mpv exits -> consumePendingEnginesOnStartup() installs it!
        mpv_running = false;
        QVERIFY(svc.consumePendingEnginesOnStartup());
        QCOMPARE(readFileBytes(install_dir + QStringLiteral("/engines/mpv/mpv.exe")),
                 QByteArray("mpv-v2"));
        QVERIFY(!QDir(install_dir + QStringLiteral("/.update/pending-engines")).exists());
    }

#ifdef Q_OS_WIN
    void win32UpdaterEndToEndSwapAndCrashRollback() {
        const QString updater_exe = QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE);
        QVERIFY2(QFileInfo::exists(updater_exe), qPrintable(updater_exe));
        const QString stub_src = QCoreApplication::applicationFilePath();

        std::function<void(const QString&)> before_helper;
        // Helper lambda to run a full staged update through the REAL AnimeHubUpdater.exe.
        auto runScenario = [&](const QString& stub_behavior, int expected_exit, QTemporaryDir& temp,
                               QString& install_dir, QString& data_dir, bool portable = false) {
            QVERIFY(temp.isValid());
            install_dir = temp.filePath(QStringLiteral("install"));
            data_dir = portable ? install_dir + QStringLiteral("/data")
                                : temp.filePath(QStringLiteral("data"));
            QDir().mkpath(install_dir);

            const TestKey key = makeTestKey(0x91);
            const QString key_file = temp.filePath(QStringLiteral("rel.key"));
            writeFileBytes(key_file, key.seedHex.toLatin1());

            // Seed v1 install with real stub executable as AnimeHub.exe.
            QVERIFY(QFile::copy(stub_src, install_dir + QStringLiteral("/AnimeHub.exe")));
            writeFileBytes(install_dir + QStringLiteral("/resource.txt"), QByteArray("version-1"));
            writeFileBytes(install_dir + QStringLiteral("/obsolete.txt"), QByteArray("remove-me"));
            writeFileBytes(install_dir + QStringLiteral("/stub-behavior.txt"),
                           QByteArray("healthy"));

            HttpTestServer server;
            QVERIFY(server.listen());
            QString tool_out;
            // Pack v1 once so install_dir receives installed-manifest.json.
            QVERIFY2(
                runUpdateTool({QStringLiteral("pack-win64"), QStringLiteral("--stage"), install_dir,
                               QStringLiteral("--version"), QStringLiteral("0.4.0"),
                               QStringLiteral("--release-seq"), QStringLiteral("4"),
                               QStringLiteral("--out-dir"), temp.filePath(QStringLiteral("out-v1")),
                               QStringLiteral("--base-url"),
                               server.url(QStringLiteral("/dl")).toString(),
                               QStringLiteral("--key-file"), key_file, QStringLiteral("--key-id"),
                               QStringLiteral("release-test"), QStringLiteral("--zstd-level"),
                               QStringLiteral("1")},
                              &tool_out),
                qPrintable(tool_out));

            // The person's data comes after what was published: real SQLite DB + settings.
            QDir().mkpath(data_dir);
            QVERIFY(createSampleSqliteDb(data_dir + QStringLiteral("/library.sqlite3"),
                                         QStringLiteral("v1-intact-row")));
            writeFileBytes(data_dir + QStringLiteral("/settings.ini"),
                           QByteArray("theme=dark\nversion=1\n"));
            if (portable)
                writeFileBytes(install_dir + QStringLiteral("/portable"), QByteArray());

            // Prepare v2 stage.
            const QString stage_v2 = temp.filePath(QStringLiteral("stage-v2"));
            QDir().mkpath(stage_v2);
            QVERIFY(QFile::copy(stub_src, stage_v2 + QStringLiteral("/AnimeHub.exe")));
            writeFileBytes(stage_v2 + QStringLiteral("/resource.txt"), QByteArray("version-2"));
            writeFileBytes(stage_v2 + QStringLiteral("/added.txt"), QByteArray("brand-new"));
            writeFileBytes(stage_v2 + QStringLiteral("/stub-behavior.txt"), stub_behavior.toUtf8());

            const QString out_v2 = temp.filePath(QStringLiteral("out-v2"));
            QVERIFY2(
                runUpdateTool({QStringLiteral("pack-win64"), QStringLiteral("--stage"), stage_v2,
                               QStringLiteral("--version"), QStringLiteral("0.5.0"),
                               QStringLiteral("--release-seq"), QStringLiteral("5"),
                               QStringLiteral("--out-dir"), out_v2, QStringLiteral("--base-url"),
                               server.url(QStringLiteral("/dl")).toString(),
                               QStringLiteral("--key-file"), key_file, QStringLiteral("--key-id"),
                               QStringLiteral("release-test"), QStringLiteral("--zstd-level"),
                               QStringLiteral("1")},
                              &tool_out),
                qPrintable(tool_out));

            const QJsonObject api_resp{
                {QStringLiteral("channel"), QStringLiteral("stable")},
                {QStringLiteral("paused"), false},
                {QStringLiteral("manifests"),
                 QJsonObject{
                     {QStringLiteral("win64"),
                      QJsonObject{{QStringLiteral("envelope"),
                                   QJsonDocument::fromJson(
                                       readFileBytes(out_v2 + QStringLiteral("/update-win64.json")))
                                       .object()}}}}},
            };
            server.json("/api/v1/desktop/releases/latest",
                        QJsonDocument(api_resp).toJson(QJsonDocument::Compact));
            server.file("/dl/AnimeHub-0.5.0-win64.ahpack",
                        readFileBytes(out_v2 + QStringLiteral("/AnimeHub-0.5.0-win64.ahpack")));

            QString helper_bin;
            QStringList helper_args;
            InstallContext ctx;
            ctx.installDir = install_dir;
            ctx.dataDir = data_dir;
            ctx.executablePath = install_dir + QStringLiteral("/AnimeHub.exe");
            ctx.updaterHelperPath = updater_exe;
            ctx.currentVersion = SemVer{0, 4, 0};
            ctx.installMode = InstallMode::WindowsPortable;
            ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
            ctx.keyRing = KeyRing{.keys = {TrustedKey{.id = QStringLiteral("release-test"),
                                                      .publicKey = key.pub,
                                                      .isRecovery = false}}};
            ctx.urlPolicy.allowInsecureLoopback = true;
            // Use parentPid = 0 so the helper does not wait for our test runner to exit!
            ctx.hooks.currentPid = [] { return 0LL; };
            ctx.hooks.launchUpdater = [&](const QString& bin, const QStringList& args) {
                helper_bin = bin;
                helper_args = args;
                return std::expected<void, UpdateError>{};
            };

            QNetworkAccessManager network;
            UpdateService svc(network, ctx);
            QSignalSpy ready_spy(&svc, &UpdateService::readyToApply);
            svc.checkNow(false);
            QVERIFY(ready_spy.wait(5'000));
            QVERIFY(svc.applyAndRestart({QStringLiteral("--data-dir"), data_dir}));
            QVERIFY(!helper_bin.isEmpty());

            if (before_helper) {
                before_helper(data_dir);
            }
            // Execute the REAL AnimeHubUpdater.exe synchronously and assert exact exit code!
            QProcess helper;
            helper.start(helper_bin,
                         helper_args + QStringList{QStringLiteral("--no-rollback-relaunch"),
                                                   QStringLiteral("--health-timeout-ms"),
                                                   QStringLiteral("4000")});
            QVERIFY(helper.waitForFinished(15'000));
            QCOMPARE(helper.exitStatus(), QProcess::NormalExit);
            QCOMPARE(helper.exitCode(), expected_exit);
        };

        // --- Subcase A: Healthy update swap ---
        {
            QTemporaryDir temp;
            QString install_dir;
            QString data_dir;
            runScenario(QStringLiteral("healthy"), 0, temp, install_dir, data_dir);

            QCOMPARE(readFileBytes(install_dir + QStringLiteral("/resource.txt")),
                     QByteArray("version-2"));
            QCOMPARE(readFileBytes(install_dir + QStringLiteral("/added.txt")),
                     QByteArray("brand-new"));
            QVERIFY(!QFileInfo::exists(install_dir + QStringLiteral("/obsolete.txt")));
            QVERIFY(QFileInfo::exists(data_dir +
                                      QStringLiteral("/library.sqlite3.pre-update-0.4.0.bak")));
            const auto installed =
                loadInstalledManifest(install_dir + QStringLiteral("/installed-manifest.json"));
            QVERIFY(installed.has_value());
            QCOMPARE(installed->version, QStringLiteral("0.5.0"));
            QCOMPARE(installed->releaseSeq, 5ULL);
        }

        // --- Subcase B: Startup crash -> automatic binary + SQLite DB rollback + anti-loop ---
        {
            QTemporaryDir temp;
            QString install_dir;
            QString data_dir;
            runScenario(QStringLiteral("crash-after-db-migrate"), 10, temp, install_dir, data_dir);

            // Binaries & resources restored to v1!
            QCOMPARE(readFileBytes(install_dir + QStringLiteral("/resource.txt")),
                     QByteArray("version-1"));
            QCOMPARE(readFileBytes(install_dir + QStringLiteral("/obsolete.txt")),
                     QByteArray("remove-me"));
            QVERIFY(!QFileInfo::exists(install_dir + QStringLiteral("/added.txt")));

            // Migrated/corrupted DB preserved as .failed-0.5.0, stale WAL/SHM deleted, original v1
            // SQLite DB & settings.ini cleanly restored!
            QCOMPARE(readFileBytes(data_dir + QStringLiteral("/library.sqlite3.failed-0.5.0")),
                     QByteArray("CORRUPTED_MIGRATED_DB_V050"));
            QVERIFY(!QFileInfo::exists(data_dir + QStringLiteral("/library.sqlite3-wal")));
            QVERIFY(!QFileInfo::exists(data_dir + QStringLiteral("/library.sqlite3-shm")));
            QCOMPARE(readSampleSqliteMarker(data_dir + QStringLiteral("/library.sqlite3")),
                     QStringLiteral("v1-intact-row"));
            QCOMPARE(readFileBytes(data_dir + QStringLiteral("/settings.ini")),
                     QByteArray("theme=dark\nversion=1\n"));

            // rollback.json ingested by UpdateService -> adds 0.5.0 to failedVersions anti-loop!
            QVERIFY(QFileInfo::exists(install_dir + QStringLiteral("/.update/rollback.json")));
            InstallContext ctx;
            ctx.installDir = install_dir;
            ctx.dataDir = data_dir;
            ctx.currentVersion = SemVer{0, 4, 0};
            ctx.installMode = InstallMode::WindowsPortable;
            QNetworkAccessManager network;
            UpdateService svc(network, ctx);
            QVERIFY(svc.failedVersions().contains(QStringLiteral("0.5.0")));
            QCOMPARE(svc.lastRollbackVersion(), QStringLiteral("0.5.0"));
            QVERIFY(svc.lastRollbackReason().contains(QLatin1StringView("42")));
            QVERIFY(!QFileInfo::exists(install_dir + QStringLiteral("/.update/rollback.json")));
            // update-state.json MUST have been restored and installedReleaseSeq MUST NOT be
            // poisoned (neither 99 nor 5), so the user can still retry v0.5.0 manually!
            const QJsonObject restored_state =
                QJsonDocument::fromJson(
                    readFileBytes(data_dir + QStringLiteral("/update-state.json")))
                    .object();
            QCOMPARE(restored_state.value(QStringLiteral("installedReleaseSeq")).toInteger(-1),
                     4LL);
        }

        // --- Subcase C: Portable mode, with the data inside the folder that is updated ---
        for (const bool healthy : {true, false}) {
            QTemporaryDir temp;
            QString install_dir;
            QString data_dir;
            runScenario(healthy ? QStringLiteral("healthy")
                                : QStringLiteral("crash-after-db-migrate"),
                        healthy ? 0 : 10, temp, install_dir, data_dir, true);
            QCOMPARE(readFileBytes(install_dir + QStringLiteral("/resource.txt")),
                     healthy ? QByteArray("version-2") : QByteArray("version-1"));
            QVERIFY(QFileInfo::exists(install_dir + QStringLiteral("/portable")));
            QCOMPARE(readSampleSqliteMarker(data_dir + QStringLiteral("/library.sqlite3")),
                     QStringLiteral("v1-intact-row"));
            QCOMPARE(readFileBytes(data_dir + QStringLiteral("/settings.ini")),
                     QByteArray("theme=dark\nversion=1\n"));
        }

        // --- Subcase D: AnimeHub was opened again while it was updated and has the library ---
        {
            QTemporaryDir temp;
            QString install_dir;
            QString data_dir;
            const auto name = QStringLiteral("opened-meanwhile");
            {
                auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
                before_helper = [&](const QString& data) {
                    db.setDatabaseName(data + QStringLiteral("/library.sqlite3"));
                    QVERIFY(db.open());
                    QSqlQuery query(db);
                    QVERIFY(query.exec(QStringLiteral("PRAGMA journal_mode = WAL")));
                    QVERIFY(query.exec(QStringLiteral("CREATE TABLE meanwhile(id INTEGER)")));
                    // In the file itself: written over with the copy, it would be missed.
                    QVERIFY(query.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)")));
                };
                runScenario(QStringLiteral("hand-over"), 10, temp, install_dir, data_dir);
                before_helper = {};
                QSqlQuery query(db);
                QVERIFY(query.exec(QStringLiteral("INSERT INTO meanwhile VALUES (7)")));
                db.close();
            }
            {
                auto db = QSqlDatabase::database(name);
                QSqlQuery query(db);
                QVERIFY(query.exec(QStringLiteral("PRAGMA integrity_check")) && query.next());
                QCOMPARE(query.value(0).toString(), QStringLiteral("ok"));
                QVERIFY(query.exec(QStringLiteral("SELECT id FROM meanwhile")) && query.next());
                QCOMPARE(query.value(0).toInt(), 7);
            }
            QSqlDatabase::removeDatabase(name);
            QCOMPARE(readFileBytes(install_dir + QStringLiteral("/resource.txt")),
                     QByteArray("version-1"));
            QCOMPARE(readSampleSqliteMarker(data_dir + QStringLiteral("/library.sqlite3")),
                     QStringLiteral("v1-intact-row"));
        }

        // --- Subcase E: the new version never ran: what the person changed meanwhile stays ---
        {
            QTemporaryDir temp;
            QString install_dir;
            QString data_dir;
            HANDLE held = INVALID_HANDLE_VALUE;
            before_helper = [&](const QString& data) {
                writeFileBytes(data + QStringLiteral("/settings.ini"), QByteArray("theme=light\n"));
                const auto file =
                    QDir::toNativeSeparators(install_dir) + QStringLiteral("\\obsolete.txt");
                held = CreateFileW(file.toStdWString().c_str(), GENERIC_READ, 0, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
                QVERIFY(held != INVALID_HANDLE_VALUE);
            };
            runScenario(QStringLiteral("healthy"), 7, temp, install_dir, data_dir);
            before_helper = {};
            CloseHandle(held);
            QCOMPARE(readFileBytes(install_dir + QStringLiteral("/resource.txt")),
                     QByteArray("version-1"));
            QCOMPARE(readFileBytes(data_dir + QStringLiteral("/settings.ini")),
                     QByteArray("theme=light\n"));
            QVERIFY(!QFileInfo::exists(data_dir + QStringLiteral("/library.sqlite3.failed-0.5.0")));
        }
    }

    void theCopyTheUpdaterMovedAsideIsTheEarlierOne() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto folder = temp.filePath(QStringLiteral("install"));
        const auto aside = folder + QStringLiteral("/.update/backup");
        QVERIFY(QDir().mkpath(aside));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(),
                            folder + QStringLiteral("/AnimeHub.exe")));
        writeFileBytes(folder + QStringLiteral("/stub-behavior.txt"), QByteArray("stay"));
        QVERIFY(!UpdateService::isEarlierCopyRunning(folder));
        QProcess copy;
        copy.start(folder + QStringLiteral("/AnimeHub.exe"),
                   {QStringLiteral("--post-update-verify"), QStringLiteral("token")});
        QVERIFY(copy.waitForStarted());
        // It is the version of the folder: a second start of the new one is no earlier one.
        QVERIFY(!UpdateService::isEarlierCopyRunning(folder));
        QVERIFY(QFile::rename(folder + QStringLiteral("/AnimeHub.exe"),
                              aside + QStringLiteral("/AnimeHub.exe")));
        QVERIFY(UpdateService::isEarlierCopyRunning(folder));
        QVERIFY(!UpdateService::isEarlierCopyRunning(temp.filePath(QStringLiteral("other"))));
        copy.closeWriteChannel();
        QVERIFY(copy.waitForFinished());
        QVERIFY(!UpdateService::isEarlierCopyRunning(folder));
        UpdateService::removeEarlierCopy(folder);
        QVERIFY(!QFileInfo::exists(aside));
        QVERIFY(QFileInfo::exists(folder + QStringLiteral("/stub-behavior.txt")));
    }

    void whoWaitsForAnUpdateOpensAnimeHub_data() {
        QTest::addColumn<QString>("installed");
        QTest::addColumn<int>("open"); // for how long one runs in the folder, in ms; -1 all along
        QTest::addColumn<QByteArrayList>("opened");
        const auto updated = QStringLiteral("0.5.0");
        const auto back = QStringLiteral("0.4.0");
        const QByteArray asked = "--sign-in|animehub://a b\"c#d=e|";
        QTest::newRow("updated") << updated << 0 << QByteArrayList{asked};
        // That one tells the other, which has the lock of the library.
        QTest::newRow("updated, and open") << updated << -1 << QByteArrayList{{}, asked};
        // What it is called with may be unknown to the version before.
        QTest::newRow("gone back") << back << 0 << QByteArrayList{{}};
        QTest::newRow("gone back, and open") << back << -1 << QByteArrayList{{}};
        QTest::newRow("gone back, and closing") << back << 1'500 << QByteArrayList{{}, {}};
    }
    void whoWaitsForAnUpdateOpensAnimeHub() {
        QFETCH(QString, installed);
        QFETCH(int, open);
        QFETCH(QByteArrayList, opened);
        UpdatedFolder folder(installed);
        QVERIFY(folder.isReady());
        const auto stay = folder.path(QStringLiteral("stay-open"));
        QProcess running;
        if (open != 0) {
            writeFileBytes(stay, {});
            running.start(folder.path(QStringLiteral("AnimeHub.exe")), QStringList());
            QTRY_COMPARE(folder.opened().size(), 1);
        }
        QProcess opener;
        folder.startOpener(
            opener, {},
            {QStringLiteral("--sign-in"), QStringLiteral("animehub://a b\"c#d=e"), QString()});
        QVERIFY(!opener.waitForFinished(700));
        QCOMPARE(folder.opened().size(), open != 0 ? 1 : 0); // not while the updater works
        QVERIFY(folder.endUpdate());
        if (open > 0) {
            QVERIFY(!opener.waitForFinished(open));
            QVERIFY(QFile::remove(stay));
        }
        QVERIFY(opener.waitForFinished(10'000));
        QCOMPARE(opener.exitCode(), 0);
        QTRY_COMPARE(folder.opened(), opened);
        QFile::remove(stay);
        QVERIFY(running.state() == QProcess::NotRunning || running.waitForFinished());
        QTest::qWait(300);
        QCOMPARE(folder.opened(), opened);
    }

    void anUpdateThatDoesNotEndIsToldAndGivenUp() {
        UpdatedFolder folder(QStringLiteral("0.5.0"));
        QVERIFY(folder.isReady());
        const auto text = QStringLiteral("AnimeHub se está actualizando.\n\nSe abrirá en cuanto "
                                         "termine. Si no termina, reinicia el equipo: tu "
                                         "biblioteca y tus descargas se conservan.");
        QProcess opener;
        UnseenDesktop desktop(opener);
        const auto start = [&](const QStringList& options) {
            QFile::remove(folder.path(QStringLiteral(".update/AnimeHubOpener.exe")));
            folder.startOpener(opener, options, {});
        };
        const QStringList limits{QStringLiteral("--tell-after-ms"), QStringLiteral("300"),
                                 QStringLiteral("--give-up-after-ms"), QStringLiteral("900")};
        // With nobody at the screen.
        start(limits + QStringList(QStringLiteral("--quiet")));
        QCOMPARE(desktop.message(800, true), QString());
        QVERIFY(opener.waitForFinished(5'000));
        QCOMPARE(opener.exitCode(), 11);
        // What it says stays until it is read.
        start(limits);
        QCOMPARE(desktop.message(5'000, false), text);
        QVERIFY(!opener.waitForFinished(1'500));
        QCOMPARE(desktop.message(5'000, true), text);
        QVERIFY(opener.waitForFinished(5'000));
        QCOMPARE(opener.exitCode(), 11);
        QVERIFY(folder.opened().isEmpty());
        // Told once; it opens AnimeHub all the same.
        start(limits.first(2));
        QCOMPARE(desktop.message(5'000, true), text);
        QTest::qWait(500);
        QCOMPARE(desktop.message(500, true), QString());
        QVERIFY(opener.state() == QProcess::Running);
        QVERIFY(folder.endUpdate());
        QVERIFY(opener.waitForFinished(5'000));
        QCOMPARE(opener.exitCode(), 0);
        QTRY_COMPARE(folder.opened(), QByteArrayList{{}});
    }

    void whoCannotOpenAnimeHubSaysSo() {
        UpdatedFolder folder(QStringLiteral("0.5.0"));
        QVERIFY(folder.isReady());
        QVERIFY(QFile::remove(folder.path(QStringLiteral("AnimeHub.exe"))));
        QVERIFY(folder.endUpdate());
        QProcess opener;
        UnseenDesktop desktop(opener);
        folder.startOpener(opener, {}, {});
        QCOMPARE(desktop.message(10'000, true),
                 QStringLiteral("No se pudo abrir AnimeHub: faltan archivos del programa o están "
                                "dañados.\n\nVuelve a instalar AnimeHub: tu biblioteca y tus "
                                "descargas se conservan."));
        QVERIFY(opener.waitForFinished(5'000));
        QCOMPARE(opener.exitCode(), 12);
    }

    // Pressed twice, AnimeHub opens once, with what it was called with last.
    void aNewStartTakesThePlaceOfTheOneThatWaits() {
        UpdatedFolder folder(QStringLiteral("0.5.0"));
        QVERIFY(folder.isReady());
        const auto opener = folder.path(QStringLiteral(".update/AnimeHubOpener.exe"));
        const UpdatedFolder other(QStringLiteral("0.5.0"));
        QVERIFY(other.isReady());
        QProcess elsewhere;
        other.startOpener(elsewhere, {}, {});
        for (const auto* arguments : {"--first", "--second"}) {
            UpdateService::openOnceUpdated(folder.path(), QStringLiteral("0.5.0"),
                                           {QString::fromLatin1(arguments)}, true);
            QVERIFY(QFileInfo::exists(opener));
            QTest::qWait(300);
        }
        QVERIFY(folder.opened().isEmpty());
        QVERIFY(folder.endUpdate());
        QTRY_COMPARE(folder.opened(), QByteArrayList{"--second"});
        QTest::qWait(500);
        QCOMPARE(folder.opened(), QByteArrayList{"--second"});
        QVERIFY(elsewhere.state() == QProcess::Running);
        elsewhere.kill();
        QVERIFY(elsewhere.waitForFinished());
        UpdateService::removeEarlierCopy(folder.path());
        QVERIFY(!QFileInfo::exists(opener));
    }

    void theWayBackKeepsWhatTheNewVersionLeft() {
        WayBack back;
        QVERIFY(back.isReady());
        QCOMPARE(readSampleSqliteMarker(back.library()), QStringLiteral("new"));
        QProcess updater;
        back.start(updater);
        QVERIFY(updater.waitForFinished(20'000));
        QCOMPARE(updater.exitCode(), 10);
        QCOMPARE(back.reason(), QStringLiteral("startup_crash_exit_0"));
        QCOMPARE(readSampleSqliteMarker(back.library()), QStringLiteral("before"));
        QCOMPARE(readSampleSqliteMarker(back.library() + QStringLiteral(".bak")),
                 QStringLiteral("before"));
        QCOMPARE(readSampleSqliteMarker(back.library() + QStringLiteral(".failed-0.5.0")),
                 QStringLiteral("new"));
        QCOMPARE(readFileBytes(back.settings()), QByteArray("theme=dark\n"));
        QVERIFY(QFileInfo::exists(back.path(QStringLiteral("install/obsolete.txt"))));
        QVERIFY(!QFileInfo::exists(back.library() + QStringLiteral(".restoring")));
    }

    // Held at each of its steps, and ended there.
    void theWayBackCutShortLeavesALibrary_data() {
        QTest::addColumn<QString>("held");
        QTest::addColumn<QString>("library");
        QTest::addColumn<QByteArray>("settings");
        const auto left = QStringLiteral("new");
        const auto before = QStringLiteral("before");
        const QByteArray light = "theme=light\n";
        QTest::newRow("before it begins")
            << QStringLiteral("data/library.sqlite3") << left << light;
        QTest::newRow("as the copy is written")
            << QStringLiteral("data/library.sqlite3.restoring") << left << light;
        QTest::newRow("with the copy written")
            << QStringLiteral("data/library.sqlite3-wal") << left << light;
        QTest::newRow("with the library back")
            << QStringLiteral("data/settings.ini") << before << light;
        QTest::newRow("before the program") << QStringLiteral("install/.update/backup/obsolete.txt")
                                            << before << QByteArray("theme=dark\n");
    }
    void theWayBackCutShortLeavesALibrary() {
        QFETCH(QString, held);
        QFETCH(QString, library);
        QFETCH(QByteArray, settings);
        WayBack back("slow");
        QVERIFY(back.isReady());
        QProcess updater;
        std::unique_ptr<Held> file;
        if (held.startsWith(u"data")) {
            file = std::make_unique<Held>(back.path(held));
        }
        back.start(updater);
        if (!file) {
            QTRY_VERIFY(QFileInfo::exists(back.path(held)));
            file = std::make_unique<Held>(back.path(held));
        }
        QVERIFY(file->is());
        QVERIFY(!updater.waitForFinished(3'000)); // 1.5 s for the new version, and 3 s for a file
        updater.kill();
        QVERIFY(updater.waitForFinished());
        file->letGo();
        QVERIFY(!QFileInfo::exists(back.path(QStringLiteral("install/obsolete.txt"))));
        QCOMPARE(readSampleSqliteMarker(back.library()), library);
        QCOMPARE(readFileBytes(back.settings()), settings);
        QCOMPARE(readSampleSqliteMarker(back.library() + QStringLiteral(".bak")),
                 QStringLiteral("before"));
    }

    // As with a full disk.
    void theWayBackWithoutRoomForACopyUsesTheOneThereIs() {
        WayBack back;
        QVERIFY(back.isReady());
        QVERIFY(QDir().mkpath(back.library() + QStringLiteral(".restoring")));
        QProcess updater;
        back.start(updater);
        QVERIFY(updater.waitForFinished(20'000));
        QCOMPARE(back.reason(), QStringLiteral("startup_crash_exit_0"));
        QCOMPARE(readSampleSqliteMarker(back.library()), QStringLiteral("before"));
        QVERIFY(!QFileInfo::exists(back.library() + QStringLiteral(".bak")));
    }

    void whatDoesNotGoBackIsSaidAndStaysAsItWas_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("held");
        QTest::addColumn<QString>("library");
        QTest::newRow("library, open")
            << QStringLiteral("library.sqlite3") << true << QStringLiteral("new");
        QTest::newRow("library") << QStringLiteral("library.sqlite3") << false
                                 << QStringLiteral("new");
        QTest::newRow("what goes with it")
            << QStringLiteral("library.sqlite3-wal") << true << QStringLiteral("new");
        QTest::newRow("settings") << QStringLiteral("settings.ini") << false
                                  << QStringLiteral("before");
    }
    void whatDoesNotGoBackIsSaidAndStaysAsItWas() {
        QFETCH(QString, name);
        QFETCH(bool, held);
        QFETCH(QString, library);
        WayBack back;
        QVERIFY(back.isReady());
        const auto path = back.path(QStringLiteral("data/")) + name;
        const auto native = QDir::toNativeSeparators(path).toStdWString();
        std::unique_ptr<Held> file;
        if (held) {
            file = std::make_unique<Held>(path);
            QVERIFY(file->is());
        } else {
            QVERIFY(SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_READONLY)); // not replaced
        }
        QProcess updater;
        back.start(updater);
        QVERIFY(updater.waitForFinished(20'000));
        QCOMPARE(updater.exitCode(), 10);
        QCOMPARE(back.reason(), QStringLiteral("startup_crash_exit_0;data_not_restored"));
        // The program goes back all the same.
        QVERIFY(QFileInfo::exists(back.path(QStringLiteral("install/obsolete.txt"))));
        file.reset();
        QVERIFY(SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_NORMAL));
        // Another name of it, or none.
        SetFileAttributesW((native + L".failed-0.5.0").c_str(), FILE_ATTRIBUTE_NORMAL);
        QCOMPARE(readSampleSqliteMarker(back.library()), library);
        QCOMPARE(readFileBytes(back.settings()), QByteArray("theme=light\n"));
        QVERIFY(!QFileInfo::exists(back.library() + QStringLiteral(".restoring")));
        QVERIFY(!QFileInfo::exists(back.settings() + QStringLiteral(".restoring")));
    }
#endif

    // What was kept before an earlier update stays until the new copy is whole.
    void aCopyThatFailsLeavesTheOneThereWas_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("library") << QStringLiteral("library.sqlite3");
        QTest::newRow("settings") << QStringLiteral("settings.ini");
        QTest::newRow("state") << QStringLiteral("update-state.json");
    }
    void aCopyThatFailsLeavesTheOneThereWas() {
        QFETCH(QString, name);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const TestKey key = makeTestKey(0x35);
        const auto key_file = temp.filePath(QStringLiteral("rel.key"));
        writeFileBytes(key_file, key.seedHex.toLatin1());
        const auto stage = temp.filePath(QStringLiteral("stage"));
        const auto out = temp.filePath(QStringLiteral("out"));
        const auto install = temp.filePath(QStringLiteral("install"));
        writeFileBytes(install + QStringLiteral("/AnimeHub.exe"), "exe-v1");
        writeFileBytes(stage + QStringLiteral("/AnimeHub.exe"), "exe-v2");
        HttpTestServer server;
        QVERIFY(server.listen());
        QString said;
        QVERIFY2(runUpdateTool({QStringLiteral("pack-win64"), QStringLiteral("--stage"), stage,
                                QStringLiteral("--version"), QStringLiteral("0.5.0"),
                                QStringLiteral("--release-seq"), QStringLiteral("5"),
                                QStringLiteral("--out-dir"), out, QStringLiteral("--base-url"),
                                server.url(QStringLiteral("/dl")).toString(),
                                QStringLiteral("--key-file"), key_file, QStringLiteral("--key-id"),
                                QStringLiteral("release-test"), QStringLiteral("--zstd-level"),
                                QStringLiteral("1")},
                               &said),
                 qPrintable(said));
        const auto envelope =
            QJsonDocument::fromJson(readFileBytes(out + QStringLiteral("/update-win64.json")));
        const QJsonObject release{
            {QStringLiteral("channel"), QStringLiteral("stable")},
            {QStringLiteral("paused"), false},
            {QStringLiteral("manifests"),
             QJsonObject{{QStringLiteral("win64"),
                          QJsonObject{{QStringLiteral("envelope"), envelope.object()}}}}}};
        server.json("/api/v1/desktop/releases/latest", QJsonDocument(release).toJson());
        server.file("/dl/AnimeHub-0.5.0-win64.ahpack",
                    readFileBytes(out + QStringLiteral("/AnimeHub-0.5.0-win64.ahpack")));

        // The one that will not fit is much larger than the rest.
        const auto data = temp.filePath(QStringLiteral("data"));
        const auto size = [&name](QLatin1StringView file) { return name == file ? 200'000 : 1; };
        QVERIFY(QDir().mkpath(data));
        const auto marker = QString(size(QLatin1StringView("library.sqlite3")), u'x');
        QVERIFY(createSampleSqliteDb(data + QStringLiteral("/library.sqlite3"), marker));
        writeFileBytes(data + QStringLiteral("/settings.ini"),
                       QByteArray(size(QLatin1StringView("settings.ini")), 'x'));
        writeFileBytes(data + QStringLiteral("/update-state.json"),
                       R"({"lastRollbackReason":")" +
                           QByteArray(size(QLatin1StringView("update-state.json")), 'x') + R"("})");
        const auto kept = data + u'/' + name + QStringLiteral(".pre-update-0.4.0.bak");
        writeFileBytes(kept, "before");

        InstallContext ctx;
        ctx.installDir = install;
        ctx.dataDir = data;
        ctx.currentVersion = SemVer{0, 4, 0};
        ctx.installMode = InstallMode::WindowsPortable;
        ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
        ctx.keyRing = KeyRing{.keys = {TrustedKey{.id = QStringLiteral("release-test"),
                                                  .publicKey = key.pub,
                                                  .isRecovery = false}}};
        ctx.urlPolicy.allowInsecureLoopback = true;
        ctx.hooks.launchUpdater = [](const QString&, const QStringList&) {
            return std::expected<void, UpdateError>{};
        };
        QNetworkAccessManager network;
        UpdateService service(network, ctx);
        QSignalSpy ready(&service, &UpdateService::readyToApply);
        service.checkNow(false);
        QVERIFY(ready.wait(5'000));
#ifndef Q_OS_WIN
        // No file can be larger: the disk is full halfway through the copy.
        rlimit before{};
        QCOMPARE(::getrlimit(RLIMIT_FSIZE, &before), 0);
        const auto ignored = std::signal(SIGXFSZ, SIG_IGN);
        const rlimit full{.rlim_cur = 100'000, .rlim_max = before.rlim_max};
        QCOMPARE(::setrlimit(RLIMIT_FSIZE, &full), 0);
        const bool applied = service.applyAndRestart();
        QCOMPARE(::setrlimit(RLIMIT_FSIZE, &before), 0);
        std::signal(SIGXFSZ, ignored);
        QVERIFY(!applied);
        QVERIFY(!service.errorMessage().isEmpty());
        QCOMPARE(readFileBytes(kept), QByteArray("before"));
        QCOMPARE(QDir(data).entryList({name + QStringLiteral(".pre-update-*")}, QDir::Files),
                 QStringList(QFileInfo(kept).fileName()));
        service.downloadNow();
        QVERIFY(ready.wait(5'000));
#endif
        // What a cut left halfway is no obstacle.
        writeFileBytes(kept + QStringLiteral(".tmp"), "half");
        QVERIFY(service.applyAndRestart());
        if (name == u"library.sqlite3") {
            QCOMPARE(readSampleSqliteMarker(kept), marker);
            QVERIFY(!QFileInfo::exists(kept + QStringLiteral(".tmp")));
        } else {
            QCOMPARE(readFileBytes(kept), readFileBytes(data + u'/' + name));
        }
    }

    void wrappedApiResponsePreservesNotesAndReleaseUrl() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const TestKey key = makeTestKey(0xA4);
        const QString key_file = temp.filePath(QStringLiteral("rel.key"));
        writeFileBytes(key_file, key.seedHex.toLatin1());

        const QString install_dir = temp.filePath(QStringLiteral("install"));
        const QString stage_v2 = temp.filePath(QStringLiteral("stage-v2"));
        writeFileBytes(install_dir + QStringLiteral("/AnimeHub.exe"), QByteArray("exe-v1"));
        writeFileBytes(stage_v2 + QStringLiteral("/AnimeHub.exe"), QByteArray("exe-v2"));

        HttpTestServer server;
        QVERIFY(server.listen());
        const QString out_v2 = temp.filePath(QStringLiteral("out-v2"));
        QString tool_out;
        QVERIFY2(runUpdateTool({QStringLiteral("pack-win64"), QStringLiteral("--stage"), stage_v2,
                                QStringLiteral("--version"), QStringLiteral("0.5.0"),
                                QStringLiteral("--release-seq"), QStringLiteral("5"),
                                QStringLiteral("--out-dir"), out_v2, QStringLiteral("--base-url"),
                                server.url(QStringLiteral("/dl")).toString(),
                                QStringLiteral("--key-file"), key_file, QStringLiteral("--key-id"),
                                QStringLiteral("release-test"), QStringLiteral("--zstd-level"),
                                QStringLiteral("1")},
                               &tool_out),
                 qPrintable(tool_out));

        // Serve real production {"data": {...}} wrapper with notes & releaseUrl while signed
        // manifest has empty notes & releaseUrl.
        const QJsonObject api_resp{
            {QStringLiteral("data"),
             QJsonObject{
                 {QStringLiteral("version"), QStringLiteral("0.5.0")},
                 {QStringLiteral("channel"), QStringLiteral("stable")},
                 {QStringLiteral("paused"), false},
                 {QStringLiteral("notes"), QStringLiteral("• Corrección de actualizaciones.")},
                 {QStringLiteral("releaseUrl"),
                  QStringLiteral("https://github.com/duardor968/animehub-desktop/releases/"
                                 "tag/v0.5.0")},
                 {QStringLiteral("manifests"),
                  QJsonObject{{QStringLiteral("win64"),
                               QJsonObject{{QStringLiteral("envelope"),
                                            QJsonDocument::fromJson(
                                                readFileBytes(out_v2 +
                                                              QStringLiteral("/update-win64.json")))
                                                .object()}}}}},
             }},
        };
        server.json("/api/v1/desktop/releases/latest",
                    QJsonDocument(api_resp).toJson(QJsonDocument::Compact));
        server.json("/github/update-win64.json", R"({"schemaVersion":1})");

        InstallContext ctx;
        ctx.installDir = install_dir;
        ctx.dataDir = temp.filePath(QStringLiteral("data"));
        ctx.currentVersion = SemVer{0, 4, 0};
        ctx.installMode = InstallMode::WindowsPortable;
        ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
        ctx.githubFallbackUrl = server.url(QStringLiteral("/github/update-win64.json"));
        ctx.keyRing = KeyRing{.keys = {TrustedKey{.id = QStringLiteral("release-test"),
                                                  .publicKey = key.pub,
                                                  .isRecovery = false}}};
        ctx.urlPolicy.allowInsecureLoopback = true;

        QNetworkAccessManager network;
        UpdateService svc(network, ctx);
        svc.setUpdateMode(UpdateMode::NotifyOnly);
        QSignalSpy check_spy(&svc, &UpdateService::checkFinished);
        svc.checkNow(true);
        QVERIFY(check_spy.wait(5'000));
        QCOMPARE(svc.lastCheckSource(), CheckSource::Api);
        QCOMPARE(server.count("/github/update-win64.json"), 0);
        QCOMPARE(svc.state(), UpdateState::Available);
        QCOMPARE(svc.releaseNotes(), QStringLiteral("• Corrección de actualizaciones."));
        QCOMPARE(svc.releaseUrl(),
                 QUrl(QStringLiteral(
                     "https://github.com/duardor968/animehub-desktop/releases/tag/v0.5.0")));
    }

    void rollbackDoesNotPoisonInstalledReleaseSeqAndHealthyBootAdvancesIt() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const TestKey key = makeTestKey(0xB5);
        const QString key_file = temp.filePath(QStringLiteral("rel.key"));
        writeFileBytes(key_file, key.seedHex.toLatin1());

        const QString install_dir = temp.filePath(QStringLiteral("install"));
        const QString data_dir = temp.filePath(QStringLiteral("data"));
        writeFileBytes(install_dir + QStringLiteral("/AnimeHub.exe"), QByteArray("exe-v1"));

        HttpTestServer server;
        QVERIFY(server.listen());
        QString tool_out;
        // Pack v1 so install_dir has installed-manifest.json at releaseSeq=4.
        QVERIFY2(
            runUpdateTool(
                {QStringLiteral("pack-win64"), QStringLiteral("--stage"), install_dir,
                 QStringLiteral("--version"), QStringLiteral("0.4.0"),
                 QStringLiteral("--release-seq"), QStringLiteral("4"), QStringLiteral("--out-dir"),
                 temp.filePath(QStringLiteral("out-v1")), QStringLiteral("--base-url"),
                 server.url(QStringLiteral("/dl")).toString(), QStringLiteral("--key-file"),
                 key_file, QStringLiteral("--key-id"), QStringLiteral("release-test"),
                 QStringLiteral("--zstd-level"), QStringLiteral("1")},
                &tool_out),
            qPrintable(tool_out));

        const QString stage_v2 = temp.filePath(QStringLiteral("stage-v2"));
        writeFileBytes(stage_v2 + QStringLiteral("/AnimeHub.exe"), QByteArray("exe-v2"));
        const QString out_v2 = temp.filePath(QStringLiteral("out-v2"));
        QVERIFY2(runUpdateTool({QStringLiteral("pack-win64"), QStringLiteral("--stage"), stage_v2,
                                QStringLiteral("--version"), QStringLiteral("0.5.0"),
                                QStringLiteral("--release-seq"), QStringLiteral("5"),
                                QStringLiteral("--out-dir"), out_v2, QStringLiteral("--base-url"),
                                server.url(QStringLiteral("/dl")).toString(),
                                QStringLiteral("--key-file"), key_file, QStringLiteral("--key-id"),
                                QStringLiteral("release-test"), QStringLiteral("--zstd-level"),
                                QStringLiteral("1")},
                               &tool_out),
                 qPrintable(tool_out));

        const QJsonObject api_resp{
            {QStringLiteral("data"),
             QJsonObject{
                 {QStringLiteral("channel"), QStringLiteral("stable")},
                 {QStringLiteral("paused"), false},
                 {QStringLiteral("manifests"),
                  QJsonObject{{QStringLiteral("win64"),
                               QJsonObject{{QStringLiteral("envelope"),
                                            QJsonDocument::fromJson(
                                                readFileBytes(out_v2 +
                                                              QStringLiteral("/update-win64.json")))
                                                .object()}}}}},
             }},
        };
        server.json("/api/v1/desktop/releases/latest",
                    QJsonDocument(api_resp).toJson(QJsonDocument::Compact));
        server.file("/dl/AnimeHub-0.5.0-win64.ahpack",
                    readFileBytes(out_v2 + QStringLiteral("/AnimeHub-0.5.0-win64.ahpack")));

        InstallContext ctx;
        ctx.installDir = install_dir;
        ctx.dataDir = data_dir;
        ctx.currentVersion = SemVer{0, 4, 0};
        ctx.installMode = InstallMode::WindowsPortable;
        ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
        ctx.keyRing = KeyRing{.keys = {TrustedKey{.id = QStringLiteral("release-test"),
                                                  .publicKey = key.pub,
                                                  .isRecovery = false}}};
        ctx.urlPolicy.allowInsecureLoopback = true;
        ctx.hooks.launchUpdater = [](const QString&, const QStringList&) {
            return std::expected<void, UpdateError>{};
        };

        QNetworkAccessManager network;
        {
            UpdateService svc(network, ctx);
            QSignalSpy ready_spy(&svc, &UpdateService::readyToApply);
            svc.checkNow(false);
            QVERIFY(ready_spy.wait(5'000));
            QVERIFY(svc.applyAndRestart());
            // Backup of update-state.json exists AND persisted seq is STILL 4 (never 5)!
            QVERIFY(QFileInfo::exists(data_dir +
                                      QStringLiteral("/update-state.json.pre-update-0.4.0.bak")));
            const QJsonObject state =
                QJsonDocument::fromJson(
                    readFileBytes(data_dir + QStringLiteral("/update-state.json")))
                    .object();
            QCOMPARE(state.value(QStringLiteral("installedReleaseSeq")).toInteger(-1), 4LL);
        }

        // Simulate rollback back to 0.4.0: background check skips 0.5.0, manual retry SUCCEEDS!
        writeFileBytes(install_dir + QStringLiteral("/.update/rollback.json"),
                       R"({"failedVersion":"0.5.0","restoredVersion":"0.4.0","reason":"crash"})");
        {
            UpdateService after_rollback(network, ctx);
            QVERIFY(after_rollback.failedVersions().contains(QStringLiteral("0.5.0")));

            QSignalSpy bg_spy(&after_rollback, &UpdateService::checkFinished);
            after_rollback.checkNow(false);
            QVERIFY(bg_spy.wait(5'000));
            QCOMPARE(after_rollback.state(), UpdateState::Idle);

            QSignalSpy manual_spy(&after_rollback, &UpdateService::checkFinished);
            after_rollback.checkNow(true);
            QVERIFY(manual_spy.wait(5'000));
            QCOMPARE(after_rollback.state(), UpdateState::Available);
            QCOMPARE(after_rollback.availableVersion(), QStringLiteral("0.5.0"));
        }

        // Once v0.5.0 actually installs (installed-manifest.json at seq=5) and boots healthy,
        // confirmPostUpdateHealthy() persists installedReleaseSeq == 5.
        QVERIFY(QFile::copy(stage_v2 + QStringLiteral("/installed-manifest.json"),
                            install_dir + QStringLiteral("/installed-manifest.json.tmp")));
        QFile::remove(install_dir + QStringLiteral("/installed-manifest.json"));
        QVERIFY(QFile::rename(install_dir + QStringLiteral("/installed-manifest.json.tmp"),
                              install_dir + QStringLiteral("/installed-manifest.json")));
        InstallContext ctx_v2 = ctx;
        ctx_v2.currentVersion = SemVer{0, 5, 0};
        UpdateService healthy_v2(network, ctx_v2);
        healthy_v2.confirmPostUpdateHealthy();
        const QJsonObject final_state =
            QJsonDocument::fromJson(readFileBytes(data_dir + QStringLiteral("/update-state.json")))
                .object();
        QCOMPARE(final_state.value(QStringLiteral("installedReleaseSeq")).toInteger(-1), 5LL);
    }

    void httpStreamAbortReportsFailureDistinctFromEarlyStop() {
        HttpTestServer server;
        QVERIFY(server.listen());
        const QByteArray payload(64 * 1024, 'X');
        server.file("/stream.bin", payload, 4096);
        server.file("/tiny.bin", QByteArray("small-body"));

        UrlPolicy policy;
        policy.allowInsecureLoopback = true;
        QNetworkAccessManager network;
        UpdateHttpRequest req(network, policy);

        // StreamAction::Abort mid-stream MUST report ok == false with errorCode ==
        // "stream_aborted".
        std::optional<HttpFetchResult> abort_result;
        req.start(
            {server.url(QStringLiteral("/stream.bin"))}, std::nullopt,
            [&](HttpFetchResult res) { abort_result = std::move(res); }, {},
            [](int, const QByteArray&) { return StreamAction::Abort; });
        QTRY_VERIFY_WITH_TIMEOUT(abort_result.has_value(), 5'000);
        QVERIFY(!abort_result->ok);
        QCOMPARE(abort_result->errorCode, QStringLiteral("stream_aborted"));

        // StreamAction::Abort on a single-chunk / tail response MUST also report ok == false.
        std::optional<HttpFetchResult> tiny_abort_result;
        req.start(
            {server.url(QStringLiteral("/tiny.bin"))}, std::nullopt,
            [&](HttpFetchResult res) { tiny_abort_result = std::move(res); }, {},
            [](int, const QByteArray&) { return StreamAction::Abort; });
        QTRY_VERIFY_WITH_TIMEOUT(tiny_abort_result.has_value(), 5'000);
        QVERIFY(!tiny_abort_result->ok);
        QCOMPARE(tiny_abort_result->errorCode, QStringLiteral("stream_aborted"));

        // StreamAction::StopEarly MUST report ok == true.
        std::optional<HttpFetchResult> stop_result;
        req.start(
            {server.url(QStringLiteral("/stream.bin"))}, std::nullopt,
            [&](HttpFetchResult res) { stop_result = std::move(res); }, {},
            [](int, const QByteArray&) { return StreamAction::StopEarly; });
        QTRY_VERIFY_WITH_TIMEOUT(stop_result.has_value(), 5'000);
        QVERIFY(stop_result->ok);
    }
};

int main(int argc, char** argv) {
    if (const int stub_exit = maybeRunStubVerifyMode(argc, argv); stub_exit >= 0) {
        return stub_exit;
    }
    QCoreApplication app(argc, argv);
    UpdateServiceTest tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "update_service_test.moc"
