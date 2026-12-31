#include "http_test_server.h"
#include "monocypher-ed25519.h"
#include "platform/file_use.h"
#include "update/ahpack.h"
#include "update/update_service.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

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
        const auto line = QCoreApplication::arguments().sliced(1).join(u'|').toUtf8() + '\n';
#ifdef Q_OS_WIN
        // Multiple late presses and the opener can land at once: FILE_APPEND_DATA appends
        // atomically without clobbering another process's line.
        const auto path =
            QDir::toNativeSeparators(folder.filePath(QStringLiteral("opened.txt"))).toStdWString();
        HANDLE opened = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 30 && opened == INVALID_HANDLE_VALUE; ++attempt) {
            opened = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (opened == INVALID_HANDLE_VALUE) {
                Sleep(20);
            }
        }
        if (opened == INVALID_HANDLE_VALUE) {
            return 1;
        }
        DWORD written = 0;
        const bool ok = WriteFile(opened, line.constData(), static_cast<DWORD>(line.size()),
                                  &written, nullptr) != FALSE &&
                        written == static_cast<DWORD>(line.size());
        CloseHandle(opened);
        if (!ok) {
            return 1;
        }
#endif
#ifndef Q_OS_WIN
        QFile opened(folder.filePath(QStringLiteral("opened.txt")));
        if (!opened.open(QIODevice::Append)) {
            return 1;
        }
        opened.write(line);
        opened.close();
#endif
        std::fputs("opened\n", stdout);
        std::fflush(stdout);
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
    if (behavior == "late") { // well, on a computer that is slow
        QThread::sleep(std::chrono::seconds(17));
    }
    if (behavior == "slow") {
        QThread::sleep(std::chrono::seconds(3));
        return 0;
    }
    if (behavior == "stay") {
        std::fputs("here\n", stdout);
        std::fflush(stdout);
        QFile input;
        if (input.open(stdin, QIODevice::ReadOnly)) {
            input.readAll(); // until the test closes it
        }
        return 0;
    }
    writeFileBytes(QDir(app.applicationDirPath()).filePath(QStringLiteral("verified.txt")),
                   QCoreApplication::arguments().sliced(3).join(u'|').toUtf8() + '\n');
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

// A folder with 0.4.0, and 0.5.0 published for it, as an AppImage or as a folder.
class Published {
public:
    explicit Published(const QStringList& more = {}, bool appimage = false) {
        const TestKey key = makeTestKey(0x35);
        const auto key_file = path(QStringLiteral("rel.key"));
        const auto stage = path(QStringLiteral("stage"));
        const auto out = path(QStringLiteral("out"));
        writeFileBytes(key_file, key.seedHex.toLatin1());
        writeFileBytes(path(QStringLiteral("install/AnimeHub.exe")), "exe-v1");
        writeFileBytes(path(QStringLiteral("install/qml/One.qml")), "one-v1");
        writeFileBytes(path(QStringLiteral("AnimeHub.AppImage")), "appimage-v1");
        writeFileBytes(stage + QStringLiteral("/AnimeHub.exe"), "exe-v2");
        writeFileBytes(stage + QStringLiteral("/qml/One.qml"), "one-v2");
        writeFileBytes(stage + QStringLiteral("/qml/Two.qml"), "two-v2");
        const auto image = out + QStringLiteral("/AnimeHub-0.5.0.AppImage");
        writeFileBytes(image, "appimage-v2");
        const auto kind = appimage ? QStringLiteral("linux-x64") : QStringLiteral("win64");
        auto order =
            appimage
                ? QStringList{QStringLiteral("sign-linux"), QStringLiteral("--appimage"), image}
                : QStringList{QStringLiteral("pack-win64"), QStringLiteral("--stage"), stage,
                              QStringLiteral("--zstd-level"), QStringLiteral("1")};
        order << QStringLiteral("--version") << QStringLiteral("0.5.0")
              << QStringLiteral("--release-seq") << QStringLiteral("5")
              << QStringLiteral("--out-dir") << out << QStringLiteral("--base-url");
        QString said;
        ready_ = server.listen() &&
                 runUpdateTool(order +
                                   QStringList{server.url(QStringLiteral("/dl")).toString(),
                                               QStringLiteral("--key-file"), key_file,
                                               QStringLiteral("--key-id"),
                                               QStringLiteral("release-test")} +
                                   more,
                               &said);
        if (!ready_) {
            qWarning("%s", qPrintable(said));
        }
        const auto envelope = QJsonDocument::fromJson(
            readFileBytes(out + QStringLiteral("/update-%1.json").arg(kind)));
        const QJsonObject release{
            {QStringLiteral("channel"), QStringLiteral("stable")},
            {QStringLiteral("paused"), false},
            {QStringLiteral("manifests"),
             QJsonObject{{kind, QJsonObject{{QStringLiteral("envelope"), envelope.object()}}}}}};
        server.json(kRelease, QJsonDocument(release).toJson());
        server.file(kPack, readFileBytes(out + QStringLiteral("/AnimeHub-0.5.0-win64.ahpack")));
        server.file("/dl/AnimeHub-0.5.0.AppImage", readFileBytes(image));
        context.installDir = path(QStringLiteral("install"));
        context.dataDir = path(QStringLiteral("data"));
        context.currentVersion = SemVer{0, 4, 0};
        context.installMode = appimage ? InstallMode::LinuxAppImage : InstallMode::WindowsPortable;
        context.executablePath = path(QStringLiteral("AnimeHub.AppImage"));
        context.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
        context.keyRing = KeyRing{.keys = {TrustedKey{.id = QStringLiteral("release-test"),
                                                      .publicKey = key.pub,
                                                      .isRecovery = false}}};
        context.urlPolicy.allowInsecureLoopback = true;
    }
    [[nodiscard]] QString path(const QString& name) const {
        return temp_.filePath(name);
    }
    // The AnimeHub of the folder, that has asked for nothing yet.
    UpdateService& open() {
        service = std::make_unique<UpdateService>(network_, context);
        return *service;
    }
    // The same, with the new version downloaded.
    bool start() {
        const QSignalSpy ready(&open(), &UpdateService::readyToApply);
        const QSignalSpy checked(service.get(), &UpdateService::checkFinished);
        service->checkNow(false);
        if (!ready_ || !QTest::qWaitFor([&checked] { return !checked.isEmpty(); })) {
            return false;
        }
        if (service->state() == UpdateState::Available) {
            service->downloadNow(); // one that is not downloaded by itself
        }
        return QTest::qWaitFor([&ready] { return !ready.isEmpty(); });
    }

    static inline const QByteArray kRelease = "/api/v1/desktop/releases/latest";
    static inline const QByteArray kPack = "/dl/AnimeHub-0.5.0-win64.ahpack";
    HttpTestServer server;
    InstallContext context;
    std::unique_ptr<UpdateService> service;

private:
    QTemporaryDir temp_;
    QNetworkAccessManager network_;
    bool ready_ = false;
};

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

// An update from 1.0.0 to 1.0.1 with its files ready, and as far on as a cut left it.
class CutUpdate {
public:
    explicit CutUpdate(const QByteArray& behavior = "healthy") {
        const auto self = QCoreApplication::applicationFilePath();
        const auto program = QStringLiteral("AnimeHub.exe");
        for (const auto& name : files()) {
            writeFileBytes(path(name), "old " + name.toUtf8());
            writeFileBytes(staged(name), "new " + name.toUtf8());
        }
        writeFileBytes(path(QStringLiteral("same.txt")), "same");
        writeFileBytes(staged(QStringLiteral("same.txt")), "same");
        writeFileBytes(path(QStringLiteral("stub-behavior.txt")), "stay");
        writeFileBytes(staged(QStringLiteral("stub-behavior.txt")), behavior);
        writeFileBytes(staged(QStringLiteral("qml/added.txt")), "new added.txt");
        writeFileBytes(staged(QStringLiteral("added.dll")), "new added.dll");
        writeFileBytes(path(QStringLiteral("obsolete.txt")), "old obsolete.txt");
        ready_ = QFile::copy(self, path(program)) && QFile::copy(self, staged(program));
        for (const auto& name : allFiles() + QStringList(QStringLiteral("obsolete.txt"))) {
            if (QFileInfo::exists(path(name))) {
                addTo(old_, name, path(name));
            }
        }
        plan_ = {{QStringLiteral("installDir"), native({})},
                 {QStringLiteral("backupDir"), native(QStringLiteral(".update/backup"))},
                 {QStringLiteral("stagingDir"), native(QStringLiteral(".update/staging"))},
                 {QStringLiteral("pendingEnginesDir"),
                  native(QStringLiteral(".update/pending-engines"))},
                 {QStringLiteral("oldVersion"), QStringLiteral("1.0.0")},
                 {QStringLiteral("newVersion"), QStringLiteral("1.0.1")},
                 {QStringLiteral("verifyToken"), QStringLiteral("cut-update")},
                 // Waited for, an update that goes on would take 15 s more.
                 {QStringLiteral("parentPid"), QCoreApplication::applicationPid()},
                 {QStringLiteral("relaunchArgs"), QJsonArray{QStringLiteral("--sign-in")}},
                 {QStringLiteral("newInstalledManifestPath"), native(kNewManifest)},
                 {QStringLiteral("filesToDelete"), QJsonArray{QStringLiteral("obsolete.txt")}}};
        for (const auto& name : allFiles()) {
            put(name);
        }
        writeManifest(kManifest, "old");
    }

    // One more file, that is in the staging folder, for the plan and the manifest.
    void put(const QString& name) {
        const auto hash = addTo(new_, name, staged(name));
        files_.append(QJsonObject{
            {QStringLiteral("relativePath"), name},
            {QStringLiteral("stagedPath"), native(QStringLiteral(".update/staging/") + name)},
            {QStringLiteral("sha256"), hash}});
        writePlan({{QStringLiteral("filesToInstall"), files_}});
        writeManifest(kNewManifest, "new");
    }
    // From then on the plan is as it was written in `folder`: this one is that one moved, or a
    // copy.
    void cameFrom(const QString& folder) {
        const auto written = [](const QString& path) {
            return QDir::toNativeSeparators(path).replace(u'\\', QStringLiteral("\\\\")).toUtf8();
        };
        auto text = readFileBytes(path(kPlan));
        text.replace(written(QDir::cleanPath(path())), written(QDir::cleanPath(folder)));
        writeFileBytes(path(kPlan), text);
    }
    // The updater of the new version, in the staging folder, and the one of before in its place.
    void putUpdater(const QByteArray& before = {}) {
        const auto name = QStringLiteral("AnimeHubUpdater.exe");
        const auto updater = QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE);
        if (before.isEmpty()) {
            ready_ = QFile::copy(updater, path(name)) && ready_;
        } else {
            writeFileBytes(path(name), before);
        }
        ready_ = QFile::copy(updater, staged(name)) && ready_;
        addTo(old_, name, path(name));
        writeManifest(kManifest, "old");
        put(name);
    }
    // As a cut leaves it among the files: the updater in the place of AnimeHub, and one file
    // changed. `linked`: on a disk where a file has more than one name.
    void cutAmongTheFiles(bool linked = true) {
        writeJournal("applying");
        const auto program = QStringLiteral("AnimeHub.exe");
        move(program, QStringLiteral(".update/backup/") + program);
        const auto updater = QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE);
        const auto stand_in = aside(QStringLiteral(".stand-in"));
        ready_ =
            QFile::copy(updater, stand_in) &&
            (linked ? CreateHardLinkW(native(program).toStdWString().c_str(),
                                      QDir::toNativeSeparators(stand_in).toStdWString().c_str(),
                                      nullptr) != FALSE
                    : QFile::copy(updater, path(program))) &&
            ready_;
        replace(files().first());
    }
    [[nodiscard]] bool isStandInThere() const {
        return readFileBytes(path(QStringLiteral("AnimeHub.exe"))) ==
               readFileBytes(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE));
    }
    [[nodiscard]] QByteArray manifest(const QByteArray& version) const {
        const bool old = version == "old";
        return QJsonDocument(QJsonObject{{QStringLiteral("schemaVersion"), 1},
                                         {QStringLiteral("version"),
                                          old ? QStringLiteral("1.0.0") : QStringLiteral("1.0.1")},
                                         {QStringLiteral("files"), old ? old_ : new_}})
            .toJson();
    }

    [[nodiscard]] bool isReady() const {
        return ready_;
    }
    [[nodiscard]] QString path(const QString& name = {}) const {
        return temp_.filePath(QStringLiteral("install/") + name);
    }
    [[nodiscard]] QString staged(const QString& name) const {
        return path(QStringLiteral(".update/staging/") + name);
    }
    [[nodiscard]] QString aside(const QString& name) const {
        return path(QStringLiteral(".update/backup/") + name);
    }
    [[nodiscard]] static QStringList files() {
        return {QStringLiteral("one.dll"), QStringLiteral("two.txt"),
                QStringLiteral("platforms/plugin.dll"), QStringLiteral("three.txt")};
    }
    void writePlan(const QJsonObject& changes = {}) {
        for (auto change = changes.begin(); change != changes.end(); ++change) {
            plan_.insert(change.key(), change.value());
        }
        writeFileBytes(path(kPlan), QJsonDocument(plan_).toJson());
    }
    void writeJournal(const QByteArray& state) const {
        writeFileBytes(path(QStringLiteral(".update/journal.json")),
                       R"({"state":")" + state + R"(","oldVersion":"1.0.0","newVersion":"1.0.1"})");
    }
    // One step of the updater, done; both names are of this folder.
    void move(const QString& from, const QString& to) {
        const QFileInfo target(path(to));
        QFile::remove(target.filePath());
        ready_ =
            QDir().mkpath(target.path()) && QFile::rename(path(from), target.filePath()) && ready_;
    }
    void replace(const QString& name) {
        move(name, QStringLiteral(".update/backup/") + name);
        move(QStringLiteral(".update/staging/") + name, name);
    }
    void replaceAll() {
        for (const auto& name : allFiles()) {
            if (QFileInfo::exists(path(name))) {
                replace(name);
            } else {
                move(QStringLiteral(".update/staging/") + name, name);
            }
        }
        move(QStringLiteral("obsolete.txt"), QStringLiteral(".update/backup/obsolete.txt"));
        move(kManifest, QStringLiteral(".update/backup/") + kManifest);
        move(kNewManifest, kManifest);
    }

    // Whether every file is of that version, and none is there that it does not have.
    [[nodiscard]] bool isWhole(const QByteArray& version) const {
        const bool old = version == "old";
        QStringList wrong;
        const auto check = [&](const QString& name, const QByteArray& content) {
            if (readFileBytes(path(name)) != content) {
                wrong << name;
            }
        };
        for (const auto& name : files()) {
            check(name, version + ' ' + name.toUtf8());
        }
        check(QStringLiteral("same.txt"), "same");
        check(QStringLiteral("qml/added.txt"), old ? QByteArray() : QByteArray("new added.txt"));
        check(QStringLiteral("added.dll"), old ? QByteArray() : QByteArray("new added.dll"));
        check(QStringLiteral("obsolete.txt"), old ? QByteArray("old obsolete.txt") : QByteArray());
        check(kManifest, manifest(version));
        if (!QFileInfo::exists(path(QStringLiteral("AnimeHub.exe"))) || isStandInThere()) {
            wrong << QStringLiteral("AnimeHub.exe");
        }
        if (QFileInfo::exists(path(QStringLiteral("qml"))) == old) {
            wrong << QStringLiteral("qml");
        }
        if (!wrong.isEmpty()) {
            qWarning("not %s: %s", version.constData(), qPrintable(wrong.join(u", ")));
        }
        return wrong.isEmpty();
    }
    // Nothing is left for the next start to end.
    [[nodiscard]] bool isClosed() const {
        const auto left = QDir(path(QStringLiteral(".update")))
                              .entryList({QStringLiteral("plan.json"), QStringLiteral("journal.*"),
                                          QStringLiteral("backup"), QStringLiteral("staging")},
                                         QDir::AllEntries);
        if (!left.isEmpty()) {
            qWarning("left: %s", qPrintable(left.join(u", ")));
        }
        return left.isEmpty();
    }
    [[nodiscard]] QByteArray opened() const {
        return readFileBytes(path(QStringLiteral("opened.txt")));
    }
    // With what the updater opened the new version.
    [[nodiscard]] QByteArray verified() const {
        return readFileBytes(path(QStringLiteral("verified.txt")));
    }
    [[nodiscard]] QString reason() const {
        return QJsonDocument::fromJson(readFileBytes(path(QStringLiteral(".update/rollback.json"))))
            .object()
            .value(QStringLiteral("reason"))
            .toString();
    }
    void start(QProcess& updater, const QStringList& options = {QStringLiteral("--resume")}) const {
        updater.start(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE),
                      QStringList{QStringLiteral("--apply"), path(kPlan),
                                  QStringLiteral("--health-timeout-ms"), QStringLiteral("1500")} +
                          options);
        QVERIFY(updater.waitForStarted());
    }
    // With what code it ends.
    [[nodiscard]] int apply(const QStringList& options = {QStringLiteral("--resume")}) const {
        QProcess updater;
        start(updater, options);
        return updater.waitForFinished(12'000) ? updater.exitCode() : -1;
    }

    static inline const auto kPlan = QStringLiteral(".update/plan.json");
    static inline const auto kLock = QStringLiteral(".update/updater.lock"); // of the updater
    static inline const auto kManifest = QStringLiteral("installed-manifest.json");
    static inline const auto kNewManifest = QStringLiteral(".update/installed-manifest.new.json");

private:
    [[nodiscard]] static QStringList allFiles() {
        return QStringList(QStringLiteral("AnimeHub.exe")) + files() +
               QStringList{QStringLiteral("same.txt"), QStringLiteral("added.dll"),
                           QStringLiteral("qml/added.txt"), QStringLiteral("stub-behavior.txt")};
    }
    [[nodiscard]] QString native(const QString& name) const {
        return QDir::toNativeSeparators(QDir::cleanPath(path(name)));
    }
    QString addTo(QJsonObject& files, const QString& name, const QString& from) {
        QFile file(from);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        ready_ = file.open(QIODevice::ReadOnly) && hash.addData(&file) && ready_;
        const auto text = QString::fromLatin1(hash.result().toHex());
        files.insert(name, QJsonObject{{QStringLiteral("size"), file.size()},
                                       {QStringLiteral("sha256"), text}});
        return text;
    }
    void writeManifest(const QString& name, const QByteArray& version) const {
        writeFileBytes(path(name), manifest(version));
    }

    QTemporaryDir temp_;
    QJsonObject plan_;
    QJsonArray files_;
    QJsonObject old_; // the files of each version
    QJsonObject new_;
    bool ready_ = false;
};

// What gets a name in a folder, in its order.
class FolderWatch {
public:
    explicit FolderWatch(const QString& path)
        : folder_(CreateFileW(
              QDir::toNativeSeparators(path).toStdWString().c_str(), FILE_LIST_DIRECTORY,
              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr)) {
        waiting_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ready_ = listen();
    }
    ~FolderWatch() {
        CancelIo(folder_);
        DWORD size = 0;
        GetOverlappedResult(folder_, &waiting_, &size, TRUE);
        CloseHandle(waiting_.hEvent);
        CloseHandle(folder_);
    }
    FolderWatch(const FolderWatch&) = delete;
    FolderWatch& operator=(const FolderWatch&) = delete;

    [[nodiscard]] bool isReady() const {
        return ready_;
    }
    QStringList arrived() {
        QStringList names;
        while (ready_ && WaitForSingleObject(waiting_.hEvent, 500) == WAIT_OBJECT_0) {
            DWORD size = 0;
            ready_ = GetOverlappedResult(folder_, &waiting_, &size, FALSE) != FALSE && size > 0;
            for (DWORD at = 0; ready_;) {
                FILE_NOTIFY_INFORMATION change{};
                const auto* from = reinterpret_cast<const char*>(changes_.data()) + at;
                std::memcpy(&change, from, offsetof(FILE_NOTIFY_INFORMATION, FileName));
                const auto name = QDir::fromNativeSeparators(QString::fromUtf16(
                    reinterpret_cast<const char16_t*>(from +
                                                      offsetof(FILE_NOTIFY_INFORMATION, FileName)),
                    static_cast<qsizetype>(change.FileNameLength / sizeof(wchar_t))));
                if (change.Action == FILE_ACTION_RENAMED_NEW_NAME ||
                    change.Action == FILE_ACTION_ADDED) {
                    names << name;
                }
                if (change.NextEntryOffset == 0) {
                    break;
                }
                at += change.NextEntryOffset;
            }
            ResetEvent(waiting_.hEvent);
            ready_ = ready_ && listen();
        }
        return names;
    }

private:
    bool listen() {
        return ReadDirectoryChangesW(
                   folder_, changes_.data(), static_cast<DWORD>(changes_.size() * sizeof(DWORD)),
                   TRUE, FILE_NOTIFY_CHANGE_FILE_NAME, nullptr, &waiting_, nullptr) != FALSE;
    }

    HANDLE folder_;
    OVERLAPPED waiting_{};
    std::array<DWORD, 4096> changes_{};
    bool ready_ = false;
};

// Keeps a file as another program would, so that nobody can write, move or remove it.
class Held {
public:
    explicit Held(const QString& path, DWORD shares = FILE_SHARE_READ)
        : file_(CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), GENERIC_READ,
                            shares, nullptr, OPEN_ALWAYS, 0, nullptr)) {}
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

// An update that is over but for its updater, that still has the folder, and the one that the first
// press left waiting to open AnimeHub.
class UpdateThatEnds {
public:
    explicit UpdateThatEnds(CutUpdate& update) : update_(update) {}

    // Ends the update for real, with that code.
    [[nodiscard]] bool begins(int code) {
        update_.cutAmongTheFiles();
        if (!update_.isReady() || update_.apply() != code || !update_.isClosed()) {
            return false;
        }
        updater_.emplace(update_.path(CutUpdate::kLock), 0);
        return updater_->is() &&
               QFile::copy(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE),
                           update_.path(QStringLiteral(".update/AnimeHubUpdater-run.exe"))) &&
               QFile::copy(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE), update_.path(kOpener));
    }
    // One more press, that began while the updater stood in for AnimeHub: whoever waited gives way.
    [[nodiscard]] bool press(const QStringList& arguments) {
        const auto program = QStringLiteral("AnimeHub.exe");
        const auto kept = QStringLiteral(".update/kept.exe");
        first_.start(update_.path(kOpener),
                     QStringList{QStringLiteral("--open-once-updated"), QStringLiteral("1.0.1"),
                                 QStringLiteral("--")} +
                         arguments);
        if (!first_.waitForStarted()) {
            return false;
        }
        update_.move(program, kept);
        QProcess late;
        if (!QFile::copy(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE), update_.path(program))) {
            return false;
        }
        late.start(update_.path(program), arguments);
        const bool left =
            late.waitForFinished(20'000) && late.exitCode() == 0 && first_.waitForFinished(5'000);
        update_.move(kept, program);
        return left && update_.isReady() && isAnyoneWaiting();
    }
    [[nodiscard]] bool isAnyoneWaiting() const {
        return UpdateService::isExecutableRunningAtPath(update_.path(kOpener));
    }
    [[nodiscard]] bool isAnyoneOpen() const {
        return UpdateService::isExecutableRunningAtPath(
            update_.path(QStringLiteral("AnimeHub.exe")));
    }
    void letEnd() {
        updater_.reset();
    }

private:
    static inline const auto kOpener = QStringLiteral(".update/AnimeHubOpener.exe");
    CutUpdate& update_;
    std::optional<Held> updater_;
    QProcess first_;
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
        // The updater defers it.
        writeFileBytes(install_dir + QStringLiteral("/.update/pending-engines/engines/mpv/mpv.exe"),
                       "mpv-v2");

        // Still running -> consumePendingEnginesOnStartup() leaves it alone.
        QVERIFY(!svc.consumePendingEnginesOnStartup());
        QCOMPARE(readFileBytes(install_dir + QStringLiteral("/engines/mpv/mpv.exe")),
                 QByteArray("mpv-v1"));

        // Once mpv exits, not before the version it is of is the one that starts.
        mpv_running = false;
        QVERIFY(!svc.consumePendingEnginesOnStartup());
        QCOMPARE(readFileBytes(install_dir + QStringLiteral("/engines/mpv/mpv.exe")),
                 QByteArray("mpv-v1"));
        ctx.currentVersion = SemVer{0, 5, 0};
        QVERIFY(UpdateService(network, ctx).consumePendingEnginesOnStartup());
        writeFileBytes(install_dir + QStringLiteral("/.update/pending-engines/engines/mpv/mpv.exe"),
                       "mpv-v2");
        QVERIFY(QFile::remove(install_dir + QStringLiteral("/.update/plan.json")));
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
            QVERIFY(QFile::copy(updater_exe, install_dir + QStringLiteral("/AnimeHubUpdater.exe")));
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
            QVERIFY(QFile::copy(updater_exe, stage_v2 + QStringLiteral("/AnimeHubUpdater.exe")));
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
                 QJsonObject {
                     { QStringLiteral("win64"),
                       QJsonObject {
                           { QStringLiteral("envelope"),
                             QJsonDocument::fromJson(
                                 readFileBytes(out_v2 + QStringLiteral("/update-win64.json")))
                                 .object() }
                       } }
                 }},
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
            ctx.currentVersion = SemVer{0, 4, 0};
            ctx.installMode = InstallMode::WindowsPortable;
            ctx.apiBaseUrl = server.url(QStringLiteral("/api/v1/"));
            ctx.keyRing = KeyRing{.keys = {
                TrustedKey {
                    .id = QStringLiteral("release-test"),
                    .publicKey = key.pub,
                    .isRecovery = false
                }
            }};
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
        QTest::addColumn<bool>("quiet");
        QTest::addColumn<QByteArrayList>("opened");
        const auto updated = QStringLiteral("0.5.0");
        const auto back = QStringLiteral("0.4.0");
        const QByteArray asked = "--sign-in|animehub://a b\"c#d=e|";
        QTest::newRow("updated") << updated << 0 << false << QByteArrayList{asked};
        // That one tells the other, which has the lock of the library.
        QTest::newRow("updated, and open") << updated << -1 << false << QByteArrayList{{}, asked};
        // What it is called with may be unknown to the version before.
        QTest::newRow("gone back") << back << 0 << false << QByteArrayList{{}};
        // By now it listens: opened again, it shows the window that it may not have.
        QTest::newRow("gone back, and open") << back << -1 << false << QByteArrayList{{}, {}};
        QTest::newRow("gone back, and closing") << back << 1'500 << false << QByteArrayList{{}, {}};
        QTest::newRow("gone back, with the computer")
            << back << 0 << true << QByteArrayList{"--tray"};
        QTest::newRow("gone back, with the computer, and open")
            << back << -1 << true << QByteArrayList{{}};
    }
    void whoWaitsForAnUpdateOpensAnimeHub() {
        QFETCH(QString, installed);
        QFETCH(int, open);
        QFETCH(bool, quiet);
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
            opener, QStringList(quiet ? 1 : 0, QStringLiteral("--quiet")),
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
        // Past both limits at once, as after the computer slept.
        start({QStringLiteral("--tell-after-ms"), QStringLiteral("0"),
               QStringLiteral("--give-up-after-ms"), QStringLiteral("0")});
        QCOMPARE(desktop.message(5'000, true), text);
        QVERIFY(opener.waitForFinished(5'000));
        QCOMPARE(opener.exitCode(), 11);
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
        // With nobody at the screen.
        QVERIFY(QFile::remove(folder.path(QStringLiteral(".update/AnimeHubOpener.exe"))));
        folder.startOpener(opener, {QStringLiteral("--quiet")}, {});
        QCOMPARE(desktop.message(4'000, true), QString());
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
        QTest::newRow("before the program")
            << QStringLiteral("install/obsolete.txt") << before << QByteArray("theme=dark\n");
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
            // In the place of the one that has to come back.
            QTRY_VERIFY(QFileInfo::exists(
                back.path(QStringLiteral("install/.update/backup/obsolete.txt"))));
            file = std::make_unique<Held>(back.path(held));
        }
        QVERIFY(file->is());
        QVERIFY(!updater.waitForFinished(3'000)); // 1.5 s for the new version, and 3 s for a file
        updater.kill();
        QVERIFY(updater.waitForFinished());
        file->letGo();
        const auto obsolete = back.path(QStringLiteral("install/obsolete.txt"));
        QCOMPARE(readFileBytes(obsolete), QByteArray());
        QCOMPARE(readSampleSqliteMarker(back.library()), library);
        QCOMPARE(readFileBytes(back.settings()), settings);
        QCOMPARE(readSampleSqliteMarker(back.library() + QStringLiteral(".bak")),
                 QStringLiteral("before"));
        // The next one goes back to the end, and nothing of the cut stays.
        back.start(updater);
        QVERIFY(updater.waitForFinished(20'000));
        QCOMPARE(updater.exitCode(), 10);
        QCOMPARE(readSampleSqliteMarker(back.library()), QStringLiteral("before"));
        QCOMPARE(readFileBytes(back.settings()), QByteArray("theme=dark\n"));
        QCOMPARE(readFileBytes(obsolete), QByteArray("remove-me"));
        QVERIFY(!QFileInfo::exists(back.path(QStringLiteral("install/.update/plan.json"))));
        QVERIFY(!QFileInfo::exists(back.library() + QStringLiteral(".restoring")));
    }

    void halfACopyGoesWithTheUpdateThatEndsWell() {
        WayBack back("healthy");
        QVERIFY(back.isReady());
        writeFileBytes(back.library() + QStringLiteral(".restoring"), "half");
        QProcess updater;
        back.start(updater);
        QVERIFY(updater.waitForFinished(20'000));
        QCOMPARE(updater.exitCode(), 0);
        QCOMPARE(readSampleSqliteMarker(back.library()), QStringLiteral("new"));
        QVERIFY(!QFileInfo::exists(back.library() + QStringLiteral(".restoring")));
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

    // Ended at any moment, the next start ends it, or takes it back if it cannot.
    void anUpdateThatWasCutShortIsEnded_data() {
        QTest::addColumn<int>("moment");
        QTest::addColumn<int>("code");
        QTest::addColumn<QString>("reason");
        QTest::newRow("before it began") << 0 << 0 << QString();
        QTest::newRow("before the first file") << 1 << 0 << QString();
        QTest::newRow("between two files") << 2 << 0 << QString();
        QTest::newRow("with a file missing, by one before 1.0") << 3 << 0 << QString();
        QTest::newRow("with a file missing, that was in use") << 4 << 0 << QString();
        QTest::newRow("with all of them in place") << 5 << 0 << QString();
        QTest::newRow("with a new file lost")
            << 6 << 3 << QStringLiteral("staged_missing:three.txt");
        QTest::newRow("with a new file damaged")
            << 7 << 4 << QStringLiteral("staged_damaged:three.txt");
        QTest::newRow("as it went back") << 8 << 10 << QStringLiteral("cut_short");
        QTest::newRow("once it had gone back") << 9 << 10 << QStringLiteral("cut_short");
        // What did not change is not of the new version, whatever was lost of it.
        QTest::newRow("before the first file, with new files lost")
            << 10 << 3 << QStringLiteral("staged_missing:three.txt");
        QTest::newRow("as it went back without room") << 11 << 10 << QStringLiteral("cut_short");
    }
    void anUpdateThatWasCutShortIsEnded() {
        QFETCH(int, moment);
        QFETCH(int, code);
        QFETCH(QString, reason);
        CutUpdate update;
        const auto one = CutUpdate::files().first();
        const auto two = CutUpdate::files().at(1);
        const auto plugin = CutUpdate::files().at(2);
        const auto three = CutUpdate::files().last();
        const auto in = [](const char* folder, const QString& name) {
            return QStringLiteral(".update/%1/%2").arg(QLatin1StringView(folder), name);
        };
        if (moment == 10) {
            QVERIFY(QFile::remove(update.staged(three)));
            QVERIFY(QFile::remove(update.staged(QStringLiteral("same.txt"))));
        } else if (moment >= 8) {
            update.replaceAll();
            for (const auto& name :
                 {QStringLiteral("AnimeHub.exe"), QStringLiteral("same.txt"), one}) {
                QVERIFY(QFile::remove(update.path(name)));
                QVERIFY(QFile::copy(update.aside(name), update.path(name)));
            }
            update.writeJournal("going-back");
        }
        if (moment > 0 && (moment < 8 || moment == 10)) {
            update.writeJournal(moment == 3 ? "verifying" : "applying");
        }
        if (moment >= 2 && moment < 8) {
            update.replace(one);
            update.replace(QStringLiteral("same.txt"));
            update.move(in("staging", QStringLiteral("qml/added.txt")),
                        QStringLiteral("qml/added.txt"));
        }
        if (moment == 3) {
            update.move(two, in("backup", two));
        } else if (moment == 4) {
            update.move(two, in("backup/running", two));
        } else if (moment == 5) {
            for (const auto& name : {two, plugin, three, QStringLiteral("AnimeHub.exe"),
                                     QStringLiteral("stub-behavior.txt")}) {
                update.replace(name);
            }
            update.move(in("staging", QStringLiteral("added.dll")), QStringLiteral("added.dll"));
        } else if (moment == 6) {
            QVERIFY(QFile::remove(update.staged(three)));
        } else if (moment == 11) {
            QVERIFY(QFile::remove(update.aside(QStringLiteral("same.txt"))));
        } else if (moment == 7) {
            writeFileBytes(update.staged(three), "half");
        } else if (moment == 9) {
            for (const auto& name : {two, plugin, three, QStringLiteral("stub-behavior.txt"),
                                     QStringLiteral("obsolete.txt"), CutUpdate::kManifest}) {
                QFile::remove(update.path(name));
                QVERIFY(QFile::copy(update.aside(name), update.path(name)));
            }
            QVERIFY(QFile::remove(update.path(QStringLiteral("added.dll"))));
            QVERIFY(QFile::remove(update.path(QStringLiteral("qml/added.txt"))));
            QVERIFY(QDir().rmdir(update.path(QStringLiteral("qml"))));
        }
        QVERIFY(update.isReady());
        QCOMPARE(update.apply(), code);
        QVERIFY(update.isWhole(code == 0 ? "new" : "old"));
        QVERIFY(update.isClosed());
        QCOMPARE(update.reason(), reason);
        // With a window, whatever the one that began it was to do. Taken back, whoever had it ended
        // opens it.
        QCOMPARE(update.verified(), code == 0 ? QByteArray("\n") : QByteArray());
        QVERIFY(update.opened().isEmpty());
    }

    // Cut at any moment, what the person opens is whole: AnimeHub, or while its files change, the
    // one that ends the update. The same as it goes back.
    void whatThePersonOpensIsWholeAllAlong_data() {
        QTest::addColumn<QByteArray>("behavior");
        QTest::addColumn<int>("code");
        QTest::addColumn<bool>("other_name");
        QTest::newRow("forward") << QByteArray("healthy") << 0 << true;
        QTest::newRow("and back") << QByteArray("hand-over") << 10 << true;
        // As on an exFAT disk, where a file has only one.
        QTest::newRow("forward, by a copy") << QByteArray("healthy") << 0 << false;
        QTest::newRow("and back, by a copy") << QByteArray("hand-over") << 10 << false;
    }
    void whatThePersonOpensIsWholeAllAlong() {
        QFETCH(QByteArray, behavior);
        QFETCH(int, code);
        QFETCH(bool, other_name);
        CutUpdate update(behavior);
        update.writePlan({{QStringLiteral("parentPid"), 0}});
        const QTemporaryDir names;
        if (!other_name) { // Windows gives a file 1024 names, and no more
            const auto native = [](const QString& path) {
                return QDir::toNativeSeparators(path).toStdWString();
            };
            const auto from = native(update.path(QStringLiteral("AnimeHub.exe")));
            int given = 1;
            while (given <= 1024 &&
                   CreateHardLinkW(native(names.filePath(QString::number(given))).c_str(),
                                   from.c_str(), nullptr) != FALSE) {
                ++given;
            }
            QCOMPARE(given, 1024);
        }
        FolderWatch folder(update.path());
        QVERIFY(update.isReady() && folder.isReady());
        QCOMPARE(update.apply({}), code);
        const auto arrived = folder.arrived();
        const auto in_place = arrived.filter(QRegularExpression(QStringLiteral("^(?!\\.update/)")));
        const auto program = QStringLiteral("AnimeHub.exe");
        QStringList changed = CutUpdate::files() + QStringList{QStringLiteral("same.txt")};
        auto forward = changed;
        forward << QStringLiteral("added.dll") << QStringLiteral("qml/added.txt")
                << QStringLiteral("stub-behavior.txt") << CutUpdate::kManifest << program;
        forward.prepend(program);
        changed << QStringLiteral("stub-behavior.txt") << CutUpdate::kManifest << program;
        changed = QStringList{program, QStringLiteral("obsolete.txt")} + changed;
        QCOMPARE(in_place.filter(QRegularExpression(QStringLiteral("^(?!opened|verified)"))),
                 code == 0 ? forward : forward + changed);
        // The files of before have another name by then: each one changes in one step.
        const auto began = arrived.indexOf(in_place.first());
        for (const auto& name : CutUpdate::files() + QStringList(program)) {
            const auto kept = arrived.indexOf(QStringLiteral(".update/backup/") + name);
            QVERIFY2(kept >= 0 && kept < began, qPrintable(name));
        }
        // That of AnimeHub.exe too, before what stands in for it is ready. A copy gets it once it
        // is whole.
        const auto kept = arrived.indexOf(QStringLiteral(".update/backup/") + program);
        QVERIFY(kept < arrived.indexOf(QStringLiteral(".update/backup/.stand-in")));
        QCOMPARE(arrived.value(kept - 1) == u".update/backup/.again", !other_name);
        QVERIFY(update.isWhole(code == 0 ? "new" : "old"));
        // Nobody has asked for anything else since: it opens as it was going to.
        QTRY_COMPARE(update.opened(), code == 0 ? QByteArray() : QByteArray("--sign-in\n"));
        QCOMPARE(update.verified(), code == 0 ? QByteArray("--sign-in\n") : QByteArray());
    }

    // Whoever opens AnimeHub after a cut among its files has the update ended, or taken back, and
    // then AnimeHub, as it was opened.
    void whatStandsInForAnimeHubEndsTheUpdate_data() {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<QByteArray>("behavior");
        QTest::addColumn<int>("times");
        QTest::addColumn<QByteArray>("opened");
        const QStringList with{QStringLiteral("--sign-in"), QStringLiteral("a \"b\" c")};
        const QStringList tray(QStringLiteral("--tray"));
        const QByteArray healthy = "healthy";
        const QByteArray fails = "hand-over";
        QTest::newRow("by hand") << with << healthy << 1 << QByteArray("--sign-in|a \"b\" c\n");
        for (const int times : {2, 5, 10}) {
            QTest::addRow("pressed %d times", times)
                << with << healthy << times << QByteArray("--sign-in|a \"b\" c\n");
            QTest::addRow("pressed %d times, and goes back", times)
                << with << fails << times << QByteArray("\n");
        }
        QTest::newRow("with the computer") << tray << healthy << 1 << QByteArray("--tray\n");
        QTest::newRow("by a notice")
            << QStringList{QStringLiteral("--notification"), QStringLiteral("-Embedding")}
            << healthy << 1 << QByteArray("\n");
        QTest::newRow("by hand, and goes back") << with << fails << 1 << QByteArray("\n");
        QTest::newRow("with the computer, and goes back")
            << tray << fails << 1 << QByteArray("--tray\n");
    }
    void whatStandsInForAnimeHubEndsTheUpdate() {
        QFETCH(QStringList, arguments);
        QFETCH(QByteArray, behavior);
        QFETCH(int, times);
        QFETCH(QByteArray, opened);
        CutUpdate update(behavior);
        update.cutAmongTheFiles();
        QVERIFY(update.isReady());
        std::vector<std::unique_ptr<QProcess>> pressed;
        for (int i = 0; i < times; ++i) {
            auto& program = *pressed.emplace_back(std::make_unique<QProcess>());
            program.start(update.path(QStringLiteral("AnimeHub.exe")), arguments);
            QVERIFY(program.waitForStarted());
        }
        int direct = 0;
        for (const auto& program : pressed) {
            QVERIFY(program->waitForFinished(20'000)); // the updater needs its place
            QCOMPARE(program->exitCode(), 0);
            // Only a press that started after AnimeHub was back in place runs this stub directly;
            // the stand-in spawns updater/opener without inheriting stdout.
            const auto out = program->readAllStandardOutput().trimmed();
            QVERIFY2(out.isEmpty() || out == "opened", out.constData());
            if (out == "opened") {
                ++direct;
            }
        }
        QVERIFY(direct < times);
        QVERIFY(opened.endsWith('\n'));
        auto expected = QByteArrayList(direct, arguments.join(u'|').toUtf8()) << opened.chopped(1);
        std::ranges::sort(expected);
        const auto lines = [&update] {
            const auto raw = update.opened();
            if (raw.isEmpty() || !raw.endsWith('\n')) {
                return QByteArrayList{};
            }
            auto all = raw.chopped(1).split('\n');
            std::ranges::sort(all);
            return all;
        };
        QTRY_COMPARE_WITH_TIMEOUT(lines(), expected, 20'000);
        // Nobody else is on the way to open it.
        QTRY_VERIFY_WITH_TIMEOUT(!UpdateService::isExecutableRunningAtPath(
                                     update.path(QStringLiteral(".update/AnimeHubOpener.exe"))),
                                 20'000);
        QTRY_VERIFY_WITH_TIMEOUT(!animehub::platform::isFileInUse(update.path(CutUpdate::kLock)),
                                 20'000);
        // And who has just been opened has said so.
        QTRY_VERIFY_WITH_TIMEOUT(
            !UpdateService::isExecutableRunningAtPath(update.path(QStringLiteral("AnimeHub.exe"))),
            20'000);
        QCOMPARE(lines(), expected);
        UpdateService::removeEarlierCopy(update.path()); // what one that was ending had in use
        QVERIFY(update.isClosed());
        QVERIFY(update.isWhole(behavior == "healthy" ? "new" : "old"));
        const bool hidden = arguments.contains(QStringLiteral("--tray"));
        QCOMPARE(update.verified(), behavior != "healthy" ? QByteArray()
                                    : hidden              ? QByteArray("--tray\n")
                                                          : QByteArray("\n"));
    }

    // Whoever has the folder is the only one that changes it, the plan too, even if it is of
    // another account and nobody sees its process.
    void aFolderHasOneUpdater() {
        CutUpdate update;
        update.cutAmongTheFiles();
        const auto plan = readFileBytes(update.path(CutUpdate::kPlan));
        Held other(update.path(CutUpdate::kLock), 0);
        QVERIFY(update.isReady() && other.is());
        QCOMPARE(update.apply(), 13);
        QVERIFY(update.isStandInThere());
        QCOMPARE(readFileBytes(update.path(CutUpdate::kPlan)), plan);
        QVERIFY(UpdateService::runningUpdate(update.path()));
        // One that is pressed meanwhile starts no other, and waits for that one.
        const auto running = update.path(QStringLiteral(".update/AnimeHubUpdater-run.exe"));
        QVERIFY(QFile::copy(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE), running));
        FolderWatch folder(update.path());
        QProcess pressed;
        pressed.start(update.path(QStringLiteral("AnimeHub.exe")), QStringList());
        QVERIFY(pressed.waitForFinished(5'000));
        QCOMPARE(pressed.exitCode(), 0);
        QCOMPARE(folder.arrived().filter(QStringLiteral("AnimeHubUpdater-run.exe")), QStringList());
        QVERIFY(UpdateService::isExecutableRunningAtPath(
            update.path(QStringLiteral(".update/AnimeHubOpener.exe"))));
        QVERIFY(update.opened().isEmpty());
        other.letGo(); // ended without having done it: what is opened does it
        QTRY_COMPARE_WITH_TIMEOUT(update.opened(), QByteArray("\n"), 20'000);
        QVERIFY(update.isWhole("new"));
        QVERIFY(!UpdateService::runningUpdate(update.path()));
    }

    // The one that is late, when the first has already done it all.
    void whoIsPressedLateLeavesItToTheFirst_data() {
        QTest::addColumn<bool>("ended");
        QTest::addColumn<bool>("linked");
        QTest::addColumn<bool>("there");
        QTest::newRow("still at it") << false << true << true;
        QTest::newRow("with the update ended") << true << true << true;
        QTest::newRow("moved aside, with the update ended") << true << false << true;
        QTest::newRow("without the program") << true << false << false;
    }
    void whoIsPressedLateLeavesItToTheFirst() {
        QFETCH(bool, ended);
        QFETCH(bool, linked);
        QFETCH(bool, there);
        CutUpdate update;
        update.cutAmongTheFiles(linked);
        Held first(update.path(QStringLiteral(".update/stand-in.lock")), 0);
        QVERIFY(update.isReady() && first.is());
        QProcess late;
        UnseenDesktop desktop(late);
        const auto program = QStringLiteral("AnimeHub.exe");
        late.start(update.path(program), QStringList());
        QVERIFY(late.waitForStarted());
        if (ended) {
            if (!linked) {
                update.move(program, QStringLiteral(".update/backup/running/") + program);
            }
            const auto native = [](const QString& path) {
                return QDir::toNativeSeparators(path).toStdWString();
            };
            QVERIFY(!there || MoveFileExW(native(update.staged(program)).c_str(),
                                          native(update.path(program)).c_str(),
                                          MOVEFILE_REPLACE_EXISTING) != FALSE);
            QVERIFY(QFile::remove(update.path(CutUpdate::kPlan)) && update.isReady());
            first.letGo();
        }
        QCOMPARE(desktop.message(4'000, true).isEmpty(), there);
        QVERIFY(late.waitForFinished(5'000));
        QCOMPARE(late.exitCode(), there ? 0 : 12);
        QVERIFY(!QFileInfo::exists(update.path(QStringLiteral(".update/AnimeHubOpener.exe"))));
        QVERIFY(update.opened().isEmpty());
    }

    // Pressed as the updater ends: its plan has gone, and AnimeHub is the new one or the one of
    // before. It opens as the first press was to open it.
    void whoIsPressedAsTheUpdateEndsOpensItAsTheFirst_data() {
        QTest::addColumn<QByteArray>("behavior");
        QTest::addColumn<QByteArray>("note"); // of what went back, instead of the one there is
        QTest::addColumn<bool>("held");       // so that nobody can read it
        QTest::addColumn<bool>("manifest");
        QTest::addColumn<QByteArray>("opened");
        const QByteArray healthy = "healthy";
        const QByteArray fails = "hand-over";
        const QByteArray other = R"({"failedVersion":"1.0.0-rc","restoredVersion":"1.0.0"})";
        const QByteArray same = R"({"failedVersion":"1.0.1","restoredVersion":"1.0.0"})";
        const QByteArray with = "--sign-in|a \"b\" c\n";
        QTest::newRow("forward") << healthy << QByteArray() << false << true << with;
        QTest::newRow("forward, another went back") << healthy << other << false << true << with;
        QTest::newRow("forward, it went back once") << healthy << same << false << true << with;
        QTest::newRow("forward, a damaged note")
            << healthy << other.first(20) << false << true << with;
        QTest::newRow("forward, a note of nothing")
            << healthy << QByteArray("[]") << false << true << with;
        QTest::newRow("forward, a held note") << healthy << other << true << true << with;
        QTest::newRow("and back") << fails << QByteArray() << false << true << QByteArray("\n");
        QTest::newRow("and back, with the note of another")
            << fails << other << false << true << QByteArray("\n");
        QTest::newRow("and back, without a manifest")
            << fails << QByteArray() << false << false << QByteArray("\n");
        QTest::newRow("and back, without a manifest, a damaged note")
            << fails << other.first(20) << false << false << QByteArray("\n");
        QTest::newRow("and back, without a manifest, a note of nothing")
            << fails << QByteArray("[]") << false << false << QByteArray("\n");
        QTest::newRow("and back, without a manifest, a held note")
            << fails << QByteArray() << true << false << QByteArray("\n");
        QTest::newRow("and back, without a manifest, an empty failed version")
            << fails << QByteArray(R"({"failedVersion":"","restoredVersion":"1.0.0"})") << false
            << false << QByteArray("\n");
    }
    void whoIsPressedAsTheUpdateEndsOpensItAsTheFirst() {
        QFETCH(QByteArray, behavior);
        QFETCH(QByteArray, note);
        QFETCH(bool, held);
        QFETCH(bool, manifest);
        QFETCH(QByteArray, opened);
        const auto rollback = QStringLiteral(".update/rollback.json");
        const auto aside = QStringLiteral(".update/kept.json");
        CutUpdate update(behavior);
        UpdateThatEnds ends(update);
        QVERIFY(ends.begins(behavior == "healthy" ? 0 : 10));
        QCOMPARE(QFileInfo::exists(update.path(rollback)), behavior != "healthy");
        if (!note.isEmpty()) {
            writeFileBytes(update.path(rollback), note);
        }
        std::optional<Held> unread;
        if (held) {
            unread.emplace(update.path(rollback), 0);
            QVERIFY(unread->is());
        }
        if (!manifest) {
            update.move(CutUpdate::kManifest, aside);
        }
        const QStringList with{QStringLiteral("--sign-in"), QStringLiteral("a \"b\" c")};
        QVERIFY(ends.press(with));
        QVERIFY(update.opened().isEmpty());
        ends.letEnd();
        QTRY_COMPARE_WITH_TIMEOUT(update.opened(), opened, 20'000);
        QTRY_VERIFY_WITH_TIMEOUT(!ends.isAnyoneWaiting(), 20'000);
        QTRY_VERIFY_WITH_TIMEOUT(!ends.isAnyoneOpen(), 20'000);
        QCOMPARE(update.opened(), opened);
        if (!manifest) {
            update.move(aside, CutUpdate::kManifest);
        }
        QVERIFY(update.isClosed());
        QVERIFY(update.isWhole(behavior == "healthy" ? "new" : "old"));
    }

    // Two of the version before, opened at once, may not know of each other: with one open already,
    // nobody at the screen waits for another.
    void whoIsPressedAsItGoesBackOpensNoSecondOne() {
        CutUpdate update("hand-over");
        UpdateThatEnds ends(update);
        QVERIFY(ends.begins(10));
        const auto stays = update.path(QStringLiteral("stay-open"));
        writeFileBytes(stays, "");
        QVERIFY(ends.press({QStringLiteral("--tray")}));
        QProcess open;
        open.start(update.path(QStringLiteral("AnimeHub.exe")), QStringList());
        QVERIFY(open.waitForStarted());
        QTRY_COMPARE_WITH_TIMEOUT(update.opened(), QByteArray("\n"), 20'000);
        ends.letEnd();
        QTRY_VERIFY_WITH_TIMEOUT(!ends.isAnyoneWaiting(), 20'000);
        QVERIFY(open.state() == QProcess::Running);
        QVERIFY(QFile::remove(stays));
        QVERIFY(open.waitForFinished(5'000));
        QTRY_VERIFY_WITH_TIMEOUT(!ends.isAnyoneOpen(),
                                 20'000); // a second one would have written how by now
        QCOMPARE(update.opened(), QByteArray("\n"));
        QVERIFY(update.isWhole("old"));
    }

    // One that has said something and waits to be read runs from the place that AnimeHub needs.
    void whoRunsInThePlaceOfAnimeHubStopsNothing_data() {
        QTest::addColumn<QByteArray>("behavior");
        QTest::addColumn<int>("code");
        QTest::addColumn<bool>("linked");
        for (const bool linked : {true, false}) {
            const auto* where = linked ? "" : ", moved aside";
            QTest::addRow("forward%s", where) << QByteArray("healthy") << 0 << linked;
            QTest::addRow("and back%s", where) << QByteArray("hand-over") << 10 << linked;
        }
    }
    void whoRunsInThePlaceOfAnimeHubStopsNothing() {
        QFETCH(QByteArray, behavior);
        QFETCH(int, code);
        QFETCH(bool, linked);
        CutUpdate update(behavior);
        update.cutAmongTheFiles(linked);
        QVERIFY(update.isReady());
        QProcess says;
        UnseenDesktop desktop(says);
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("ANIMEHUB_UPDATE_RESUMED"), QStringLiteral("1"));
        says.setProcessEnvironment(environment);
        says.start(update.path(QStringLiteral("AnimeHub.exe")), QStringList());
        QVERIFY(!desktop.message(5'000, false).isEmpty());
        QProcess updater;
        update.start(updater);
        QVERIFY(updater.waitForFinished(30'000));
        QCOMPARE(updater.exitCode(), code);
        QVERIFY(update.isWhole(code == 0 ? "new" : "old"));
        QVERIFY(!QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QVERIFY(says.state() == QProcess::Running);
        QVERIFY(!desktop.message(1'000, true).isEmpty());
        QVERIFY(says.waitForFinished(5'000));
    }

    // What is there already is not put again: without room for another copy, it is the only one.
    void whatStandsInAlreadyStays() {
        CutUpdate update;
        update.cutAmongTheFiles();
        const auto one = QStringLiteral(".stand-in");
        QVERIFY(update.isReady() && QFile::remove(update.aside(one)));
        FolderWatch folder(update.path());
        QVERIFY(folder.isReady());
        QCOMPARE(update.apply(), 0);
        const auto arrived = folder.arrived();
        QCOMPARE(arrived.count(QStringLiteral("AnimeHub.exe")), 1);
        QCOMPARE(arrived.filter(one), QStringList());
        QVERIFY(update.isWhole("new"));
    }

    // A drive changes its letter, and a folder its name or is copied: whoever is opened there ends
    // the update there, and what is where it began is not touched.
    void aFolderThatIsSomewhereElseIsEndedThere_data() {
        QTest::addColumn<QByteArray>("behavior");
        QTest::addColumn<bool>("there");
        QTest::newRow("moved") << QByteArray("healthy") << false;
        QTest::newRow("moved, and goes back") << QByteArray("hand-over") << false;
        QTest::newRow("a copy") << QByteArray("healthy") << true;
        QTest::newRow("a copy, and goes back") << QByteArray("hand-over") << true;
    }
    void aFolderThatIsSomewhereElseIsEndedThere() {
        QFETCH(QByteArray, behavior);
        QFETCH(bool, there);
        namespace fs = std::filesystem;
        CutUpdate update(behavior);
        // With its library inside, as a portable one: this new version changes it and ends.
        const QList<std::pair<QString, QString>> data{
            {QStringLiteral("dbPath"), QStringLiteral("dbBackupPath")},
            {QStringLiteral("settingsPath"), QStringLiteral("settingsBackupPath")},
            { QStringLiteral("statePath"),
              QStringLiteral("stateBackupPath") }};
        QJsonObject paths;
        for (const auto& [file, copy] : data) {
            const auto name = QStringLiteral("data/") + file;
            writeFileBytes(update.path(name), "after");
            writeFileBytes(update.path(name + QStringLiteral(".bak")), "before");
            paths.insert(file, QDir::toNativeSeparators(update.path(name)));
            paths.insert(copy,
                         QDir::toNativeSeparators(update.path(name + QStringLiteral(".bak"))));
        }
        update.writePlan(paths);
        // A file of the player, that was open, waits for the next start.
        const auto player = QStringLiteral("engines/mpv/player.txt");
        const auto waiting = QStringLiteral(".update/pending-engines/") + player;
        writeFileBytes(update.path(player), "old");
        writeFileBytes(update.staged(player), "new");
        update.put(player);
        update.move(QStringLiteral(".update/staging/") + player, waiting);
        update.cutAmongTheFiles();
        QVERIFY(update.isReady());
        const QTemporaryDir temp;
        const auto before = temp.filePath(QStringLiteral("before"));
        update.cameFrom(before);
        const auto content = [&before] {
            QMap<QString, QByteArray> files;
            for (QDirIterator file(before, QDir::Files | QDir::Hidden,
                                   QDirIterator::Subdirectories);
                 file.hasNext();) {
                const auto path = file.next();
                files.insert(path, readFileBytes(path));
            }
            return files;
        };
        if (there) {
            fs::copy(QFileInfo(update.path()).filesystemFilePath(),
                     QFileInfo(before).filesystemFilePath(), fs::copy_options::recursive);
        }
        const auto as_it_was = content();
        QCOMPARE(!as_it_was.isEmpty(), there);
        QProcess pressed;
        UnseenDesktop desktop(pressed);
        pressed.start(update.path(QStringLiteral("AnimeHub.exe")), QStringList());
        QVERIFY(pressed.waitForFinished(5'000));
        QTRY_COMPARE_WITH_TIMEOUT(update.opened(), QByteArray("\n"), 20'000);
        QVERIFY(update.isWhole(behavior == "healthy" ? "new" : "old"));
        QVERIFY(update.isClosed());
        for (const auto& [file, copy] : data) {
            QCOMPARE(readFileBytes(update.path(QStringLiteral("data/") + file)),
                     behavior == "healthy" ? QByteArray("after") : QByteArray("before"));
        }
        QCOMPARE(readFileBytes(update.path(player)), QByteArray("old"));
        QCOMPARE(readFileBytes(update.path(waiting)),
                 behavior == "healthy" ? QByteArray("new") : QByteArray());
        QCOMPARE(content(), as_it_was);
    }

    // 15 s were few for a new version that starts with the computer.
    void aNewVersionThatIsSlowIsWaitedFor() {
        const CutUpdate update("late");
        QVERIFY(update.isReady());
        QProcess updater;
        updater.start(
            QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE),
            {QStringLiteral("--apply"), update.path(CutUpdate::kPlan), QStringLiteral("--resume")});
        QVERIFY(updater.waitForFinished(40'000));
        QCOMPARE(updater.exitCode(), 0);
        QVERIFY(update.isWhole("new"));
        QVERIFY(update.isClosed());
    }

    // Done, and somebody keeps the plan for a while: the next start has only to take it away.
    void aPlanThatIsDoneIsNotDoneAgain_data() {
        whatWaitsForThePlayerIsOfTheUpdate_data();
    }
    void aPlanThatIsDoneIsNotDoneAgain() {
        QFETCH(QByteArray, behavior);
        QFETCH(int, code);
        const CutUpdate update(behavior);
        QVERIFY(update.isReady());
        {
            const Held plan(update.path(CutUpdate::kPlan));
            QVERIFY(plan.is());
            QCOMPARE(update.apply(), code);
        }
        const auto version = code == 0 ? QByteArray("new") : QByteArray("old");
        const auto reason = update.reason();
        QVERIFY(QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QVERIFY(update.isWhole(version));
        QCOMPARE(update.apply(), 0);
        QCOMPARE(update.reason(), reason);
        QVERIFY(update.isWhole(version));
        QVERIFY(update.isClosed());
    }

    // Without room for a copy of what stands in, or without it, the one that began the update.
    void whoeverBeganTheUpdateEndsIt() {
        CutUpdate update;
        update.cutAmongTheFiles();
        QVERIFY(update.isReady() && QFile::remove(update.aside(QStringLiteral(".stand-in"))));
        QVERIFY(QFile::copy(QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE),
                            update.path(QStringLiteral(".update/AnimeHubUpdater-run.exe"))));
        QProcess pressed;
        pressed.start(update.path(QStringLiteral("AnimeHub.exe")), QStringList());
        QVERIFY(pressed.waitForFinished(2'500)); // it does not insist on what is not there
        QTRY_COMPARE_WITH_TIMEOUT(update.opened(), QByteArray("\n"), 20'000);
        QVERIFY(update.isWhole("new"));
    }

    // The packages to try, and those of before 1.0, have no manifest: which files are new is
    // written down before the first one changes.
    void aFolderWithoutAManifestGoesBackWhole_data() {
        QTest::addColumn<QByteArray>("manifest");
        QTest::newRow("without it") << QByteArray();
        QTest::newRow("with one that cannot be read") << QByteArray("{");
        // As an installer without the pack of updates left it.
        QTest::newRow("with that of another version")
            << QByteArray(R"({"version":"0.7.1","files":{"added.dll":{},"qml/added.txt":{}}})");
    }
    void aFolderWithoutAManifestGoesBackWhole() {
        QFETCH(QByteArray, manifest);
        CutUpdate update("hand-over");
        update.writePlan({{QStringLiteral("parentPid"), 0}});
        const auto path = update.path(CutUpdate::kManifest);
        QVERIFY(update.isReady() && QFile::remove(path));
        if (!manifest.isEmpty()) {
            writeFileBytes(path, manifest);
        }
        QCOMPARE(update.apply({}), 10);
        QCOMPARE(readFileBytes(path), manifest);
        writeFileBytes(path, update.manifest("old")); // the rest is as it was
        QVERIFY(update.isWhole("old"));
        QVERIFY(update.isClosed());
    }

    // What it cannot do it says, once.
    void whatStandsInForAnimeHubSaysWhatItCannotDo_data() {
        QTest::addColumn<QString>("why");
        for (const auto* why : {"no update", "tried already", "with the computer", "to quit",
                                "a file that is held"}) {
            QTest::newRow(why) << QString::fromLatin1(why);
        }
    }
    void whatStandsInForAnimeHubSaysWhatItCannotDo() {
        QFETCH(QString, why);
        const auto text =
            QStringLiteral("No se pudo abrir AnimeHub: faltan archivos del programa o están "
                           "dañados.\n\nVuelve a instalar AnimeHub: tu biblioteca y tus "
                           "descargas se conservan.");
        CutUpdate update;
        update.cutAmongTheFiles();
        QVERIFY(update.isReady());
        QProcess program;
        UnseenDesktop desktop(program);
        QStringList arguments;
        std::unique_ptr<Held> held;
        if (why == u"a file that is held") {
            held = std::make_unique<Held>(update.path(CutUpdate::files().first()));
            QVERIFY(held->is());
        } else if (why == u"to quit") {
            arguments << QStringLiteral("--quit");
        } else if (why == u"no update") {
            QVERIFY(QFile::remove(update.path(CutUpdate::kPlan)));
        } else {
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert(QStringLiteral("ANIMEHUB_UPDATE_RESUMED"), QStringLiteral("1"));
            program.setProcessEnvironment(environment);
            if (why == u"with the computer") {
                arguments << QStringLiteral("--tray");
            }
        }
        program.start(update.path(QStringLiteral("AnimeHub.exe")), arguments);
        QVERIFY(program.waitForStarted());
        const bool says = why != u"with the computer" && why != u"to quit";
        QCOMPARE(desktop.message(held ? 60'000 : 3'000, true), says ? text : QString());
        QVERIFY(program.waitForFinished(5'000));
        QCOMPARE(program.exitCode(), held || why == u"to quit" ? 0 : 12);
        QCOMPARE(desktop.message(2'000, true), QString());
        QCOMPARE(QFileInfo::exists(update.path(CutUpdate::kPlan)), why != u"no update");
        QVERIFY(update.isStandInThere());
        QVERIFY(update.opened().isEmpty());
        if (held) { // let go, the next time does it
            held.reset();
            program.start(update.path(QStringLiteral("AnimeHub.exe")), QStringList());
            QTRY_COMPARE_WITH_TIMEOUT(update.opened(), QByteArray("\n"), 20'000);
            UpdateService::removeEarlierCopy(update.path());
            QVERIFY(update.isClosed());
            QVERIFY(update.isWhole("old"));
        }
    }

    // As an antivirus does with a new file: while it does not let go, the one of before is there.
    void aNewFileThatIsHeldIsWaitedFor_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("lets_go");
        QTest::newRow("a file") << QStringLiteral("three.txt") << true;
        QTest::newRow("a file, for good") << QStringLiteral("three.txt") << false;
        QTest::newRow("AnimeHub.exe") << QStringLiteral("AnimeHub.exe") << true;
        QTest::newRow("AnimeHub.exe, for good") << QStringLiteral("AnimeHub.exe") << false;
    }
    void aNewFileThatIsHeldIsWaitedFor() {
        QFETCH(QString, name);
        QFETCH(bool, lets_go);
        const CutUpdate update;
        QVERIFY(update.isReady());
        Held file(update.staged(name), FILE_SHARE_READ | FILE_SHARE_WRITE);
        QVERIFY(file.is());
        FolderWatch folder(update.path());
        QProcess updater;
        update.start(updater);
        // Everything before it has changed: it is this one that is waited for.
        const auto last =
            name == u"three.txt" ? QStringLiteral("platforms/plugin.dll") : CutUpdate::kManifest;
        const auto before = readFileBytes(update.path(last));
        QTRY_VERIFY(readFileBytes(update.path(last)) != before);
        QVERIFY(update.isStandInThere());
        QVERIFY(!updater.waitForFinished(800));
        QVERIFY(QFileInfo::exists(update.path(name)));
        if (lets_go) {
            file.letGo();
        }
        QVERIFY(updater.waitForFinished(20'000));
        QCOMPARE(updater.exitCode(), lets_go ? 0 : 6);
        // Moved aside, to see if that is what it takes, it comes back at once. AnimeHub.exe is not.
        const auto arrived = folder.arrived();
        const auto moved = arrived.indexOf(QStringLiteral(".update/backup/running/") + name);
        QCOMPARE(moved >= 0, !lets_go && name == u"three.txt");
        QVERIFY(moved < 0 || arrived.value(moved + 1) == name);
        QVERIFY(update.isWhole(lets_go ? "new" : "old"));
        QVERIFY(!QFileInfo::exists(update.path(CutUpdate::kPlan)));
    }

    // The files of a player that is open wait for the next start, and go back with the rest.
    void whatWaitsForThePlayerIsOfTheUpdate_data() {
        QTest::addColumn<QByteArray>("behavior");
        QTest::addColumn<int>("code");
        QTest::newRow("forward") << QByteArray("healthy") << 0;
        QTest::newRow("and back") << QByteArray("hand-over") << 10;
    }
    void whatWaitsForThePlayerIsOfTheUpdate() {
        QFETCH(QByteArray, behavior);
        QFETCH(int, code);
        CutUpdate update(behavior);
        const auto name = QStringLiteral("engines/mpv/player.txt");
        const auto pending = QStringLiteral(".update/pending-engines/engines/mpv/");
        writeFileBytes(update.path(name), "old");
        writeFileBytes(update.staged(name), "new");
        writeFileBytes(update.path(pending + QStringLiteral("before.txt")), "of an update before");
        update.put(name);
        update.writePlan({{QStringLiteral("parentPid"), 0}});
        writeFileBytes(update.path(QStringLiteral("engines/mpv/stub-behavior.txt")), "stay");
        const auto program = update.path(QStringLiteral("engines/mpv/mpv.exe"));
        QVERIFY(update.isReady() && QFile::copy(QCoreApplication::applicationFilePath(), program));
        QProcess player;
        player.start(program, {QStringLiteral("--post-update-verify"), QStringLiteral("player")});
        QVERIFY(player.waitForReadyRead());
        QCOMPARE(update.apply({}), code);
        QCOMPARE(readFileBytes(update.path(name)), QByteArray("old"));
        QCOMPARE(readFileBytes(update.path(pending + QStringLiteral("player.txt"))),
                 code == 0 ? QByteArray("new") : QByteArray());
        QVERIFY(!QFileInfo::exists(update.path(pending + QStringLiteral("before.txt"))));
        player.closeWriteChannel();
        QVERIFY(player.waitForFinished());
    }

    // Cut before the first of its files changes, an AnimeHub that is open is still the one there.
    void whatDidNotChangeStaysWhereItIs() {
        const CutUpdate update;
        update.writeJournal("applying");
        const auto program = QStringLiteral("AnimeHub.exe");
        QVERIFY(QDir().mkpath(update.aside({})));
        QVERIFY(
            CreateHardLinkW(QDir::toNativeSeparators(update.aside(program)).toStdWString().c_str(),
                            QDir::toNativeSeparators(update.path(program)).toStdWString().c_str(),
                            nullptr) != FALSE);
        QVERIFY(QFile::remove(update.staged(CutUpdate::files().last())));
        QVERIFY(update.isReady());
        QProcess running;
        running.start(update.path(program),
                      {QStringLiteral("--post-update-verify"), QStringLiteral("other")});
        QVERIFY(running.waitForReadyRead());
        FolderWatch folder(update.path());
        QCOMPARE(update.apply(), 3);
        QCOMPARE(folder.arrived().filter(program), QStringList());
        QVERIFY(update.isWhole("old"));
        QVERIFY(update.isClosed());
        QVERIFY(!UpdateService::isEarlierCopyRunning(update.path()));
        running.closeWriteChannel();
        QVERIFY(running.waitForFinished());
    }

    // The journal of another update says nothing of this one.
    void anotherUpdateIsNotTakenForTheOneCutShort() {
        CutUpdate update;
        QVERIFY(QFile::remove(update.staged(CutUpdate::files().last())));
        update.writeJournal("going-back");
        update.writePlan({{ QStringLiteral("newVersion"), QStringLiteral("1.0.2") }});
        writeFileBytes(update.aside(CutUpdate::files().first()), "of another");
        QVERIFY(update.isReady());
        QCOMPARE(update.apply(), 3);
        QVERIFY(update.isWhole("old"));
        QVERIFY(update.isClosed());
    }

    // Before the first file changes: from there on there is little that a cut can hurt.
    void whatIsHeldIsNoticedBeforeAnythingChanges_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("code");
        QTest::addColumn<QString>("reason");
        QTest::newRow("a file that changes")
            << QStringLiteral("three.txt") << 5 << QStringLiteral("backup_move_failed:three.txt");
        QTest::newRow("a file that goes") << QStringLiteral("obsolete.txt") << 7
                                          << QStringLiteral("delete_move_failed:obsolete.txt");
        QTest::newRow("what an update before left") << QStringLiteral(".update/backup/three.txt")
                                                    << 5 << QStringLiteral("backup_not_ready");
    }
    void whatIsHeldIsNoticedBeforeAnythingChanges() {
        QFETCH(QString, name);
        QFETCH(int, code);
        QFETCH(QString, reason);
        CutUpdate update;
        update.writePlan({{QStringLiteral("parentPid"), 0}});
        QVERIFY(QDir().mkpath(QFileInfo(update.path(name)).path()));
        {
            const Held file(update.path(name));
            QVERIFY(file.is());
            QProcess updater;
            update.start(updater, {});
            QVERIFY(!updater.waitForFinished(1'500)); // it insists for 3 s
            QVERIFY(!QFileInfo::exists(update.path(QStringLiteral(".update/journal.json"))));
            QVERIFY(update.isWhole("old"));
            QVERIFY(updater.waitForFinished(12'000));
            QCOMPARE(updater.exitCode(), code);
        }
        QCOMPARE(update.reason(), reason);
        QVERIFY(update.isWhole("old"));
        QVERIFY(!QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QTRY_COMPARE(update.opened(), QByteArray("--sign-in\n"));
    }

    // One of another profile, that the update does not wait for.
    void anAnimeHubThatRunsFromTheFolderIsMovedAside() {
        CutUpdate update;
        QVERIFY(update.isReady());
        QProcess running;
        running.start(update.path(QStringLiteral("AnimeHub.exe")),
                      {QStringLiteral("--post-update-verify"), QStringLiteral("other")});
        QVERIFY(running.waitForReadyRead()); // it has read what to do
        QCOMPARE(update.apply(), 0);
        QVERIFY(update.isWhole("new"));
        QVERIFY(running.state() == QProcess::Running);
        QVERIFY(UpdateService::isEarlierCopy(update.path(), running.processId()));
        QVERIFY(QFileInfo::exists(update.aside(QStringLiteral("running/AnimeHub.exe"))));
        running.closeWriteChannel();
        QVERIFY(running.waitForFinished());
        UpdateService::removeEarlierCopy(update.path());
        QVERIFY(update.isClosed());
    }

    void theWayBackMovesAsideTheNewOneThatRuns() {
        CutUpdate update("stay");
        update.replaceAll();
        update.writeJournal("going-back");
        QVERIFY(update.isReady());
        QProcess running;
        running.start(update.path(QStringLiteral("AnimeHub.exe")),
                      {QStringLiteral("--post-update-verify"), QStringLiteral("other")});
        QVERIFY(running.waitForReadyRead());
        // The one that it changes for is of the same bytes: that it is the other is told by a mark.
        QFile old(update.aside(QStringLiteral("AnimeHub.exe")));
        QVERIFY(old.open(QIODevice::Append) && old.write("old") == 3);
        old.close();
        QCOMPARE(update.apply(), 10);
        QVERIFY(update.isWhole("old"));
        QVERIFY(readFileBytes(update.path(QStringLiteral("AnimeHub.exe"))).endsWith("old"));
        QVERIFY(!QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QVERIFY(running.state() == QProcess::Running);
        QVERIFY(UpdateService::isEarlierCopy(update.path(), running.processId()));
        // Not over the one of before, that a cut would lose.
        QVERIFY(QFileInfo::exists(update.aside(QStringLiteral(".new/AnimeHub.exe"))));
        running.closeWriteChannel();
        QVERIFY(running.waitForFinished());
        UpdateService::removeEarlierCopy(update.path());
        QVERIFY(update.isClosed());
    }

    // What a cut left there, that somebody still has, is neither in the way nor written over.
    void whatACutLeftIsNotInTheWay() {
        CutUpdate update("stay");
        const auto program = QStringLiteral("AnimeHub.exe");
        const auto taken = QStringLiteral(".new/") + program;
        update.replaceAll();
        update.writeJournal("going-back");
        QVERIFY(update.isReady() && QDir().mkpath(update.aside(QStringLiteral(".new"))));
        QVERIFY(QFile::copy(update.path(program), update.aside(taken)));
        writeFileBytes(update.aside(QStringLiteral(".new/stub-behavior.txt")), "stay");
        QFile old(update.aside(program)); // the same bytes until now: a mark tells it
        QVERIFY(old.open(QIODevice::Append) && old.write("old") == 3);
        old.close();
        std::array<QProcess, 2> running;
        for (int i = 0; i < 2; ++i) {
            running.at(i).start(i == 0 ? update.aside(taken) : update.path(program),
                                {QStringLiteral("--post-update-verify"), QStringLiteral("other")});
            QVERIFY(running.at(i).waitForReadyRead());
        }
        // Another name of a file that is nobody's to change.
        writeFileBytes(update.path(QStringLiteral("other.txt")), "other");
        QVERIFY(CreateHardLinkW(QDir::toNativeSeparators(update.aside(QStringLiteral(".again")))
                                    .toStdWString()
                                    .c_str(),
                                QDir::toNativeSeparators(update.path(QStringLiteral("other.txt")))
                                    .toStdWString()
                                    .c_str(),
                                nullptr) != FALSE);
        const Held again(update.aside(QStringLiteral(".again")),
                         FILE_SHARE_READ | FILE_SHARE_WRITE);
        QVERIFY(again.is());
        QElapsedTimer took;
        took.start();
        QCOMPARE(update.apply(), 10);
        QVERIFY2(took.elapsed() < 3'000, qPrintable(QString::number(took.elapsed())));
        QVERIFY(update.isWhole("old"));
        QVERIFY(readFileBytes(update.path(program)).endsWith("old"));
        QCOMPARE(readFileBytes(update.path(QStringLiteral("other.txt"))), QByteArray("other"));
        for (auto& process : running) {
            QVERIFY(process.state() == QProcess::Running);
            QVERIFY(UpdateService::isEarlierCopy(update.path(), process.processId()));
            process.closeWriteChannel();
            QVERIFY(process.waitForFinished());
        }
    }

    void whatCannotGoBackYetIsLeftForTheNextStart_data() {
        QTest::addColumn<QString>("held");
        QTest::newRow("a file of before") << CutUpdate::files().at(1);
        QTest::newRow("a new one") << QStringLiteral("added.dll");
        QTest::newRow("the new manifest") << CutUpdate::kManifest;
    }
    void whatCannotGoBackYetIsLeftForTheNextStart() {
        QFETCH(QString, held);
        CutUpdate update("slow");
        QVERIFY(update.isReady());
        const bool no_manifest = held == CutUpdate::kManifest;
        if (no_manifest) {
            QVERIFY(QFile::remove(update.path(held)));
        }
        const auto two = CutUpdate::files().at(1);
        QProcess updater;
        update.start(updater);
        QTRY_COMPARE(readFileBytes(update.path(CutUpdate::kManifest)), update.manifest("new"));
        {
            const Held file(update.path(held)); // as the new version starts
            QVERIFY(file.is());
            QVERIFY(updater.waitForFinished(20'000));
        }
        QCOMPARE(updater.exitCode(), 10);
        QCOMPARE(update.reason(), QStringLiteral("startup_timeout"));
        QCOMPARE(readFileBytes(update.path(two)), (held == two ? "new " : "old ") + two.toUtf8());
        QVERIFY(QFileInfo::exists(update.path(held)));
        QVERIFY(QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QCOMPARE(readFileBytes(update.aside(two)), "old " + two.toUtf8());
        // All that it needs to begin again stays, also what is back already.
        const auto one = CutUpdate::files().first();
        QCOMPARE(readFileBytes(update.aside(one)), "old " + one.toUtf8());
        QCOMPARE(readFileBytes(update.path(one)), "old " + one.toUtf8());
        QVERIFY(update.isStandInThere()); // AnimeHub would open with files of both
        QCOMPARE(update.apply(), 10);
        if (no_manifest) {
            QVERIFY(!QFileInfo::exists(update.path(held)));
            writeFileBytes(update.path(held), update.manifest("old")); // the rest is as it was
        }
        QVERIFY(update.isWhole("old"));
        QVERIFY(update.isClosed());
    }

    // Every start would come back to it. Of one that was cut among its files it is all there is to
    // end it with, and it may be read the next time.
    void aPlanThatCannotBeReadGoes() {
        const CutUpdate update;
        writeFileBytes(update.path(CutUpdate::kPlan), "{");
        update.writeJournal("applying");
        QCOMPARE(update.apply(), 2);
        QVERIFY(QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QVERIFY(QFile::remove(update.path(QStringLiteral(".update/journal.json"))));
        QCOMPARE(update.apply(), 2);
        QVERIFY(!QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QVERIFY(update.isWhole("old"));
    }

    void theNextStartHasTheUpdateEnded() {
        const auto version = QCoreApplication::applicationVersion();
        const auto back = qScopeGuard([&version] {
            QCoreApplication::setApplicationVersion(version);
            qunsetenv("ANIMEHUB_UPDATE_RESUMED");
        });
        QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));
        const auto running = QStringLiteral(".update/AnimeHubUpdater-run.exe");
        CutUpdate update;
        // The version before cannot end it: the updater of the new one has still to be put there.
        update.putUpdater("one before 1.0");
        update.writeJournal("applying");
        update.replace(CutUpdate::files().first());
        writeFileBytes(update.path(running), "its copy");
        QVERIFY(update.isReady());
        QCOMPARE(UpdateService::resumeUpdate(update.path(), false),
                 std::optional(QStringLiteral("1.0.1")));
        QTRY_VERIFY(!QFileInfo::exists(update.path(CutUpdate::kPlan)));
        QTRY_VERIFY(update.isClosed());
        QVERIFY(update.isWhole("new"));

        // Its own, by the version that it ends in, with the updater of the folder; and hidden.
        for (const bool replaced : {false, true}) {
            CutUpdate other;
            const auto helper = QStringLiteral("AnimeHubUpdater.exe");
            other.putUpdater(replaced ? QByteArray("one before 1.0") : QByteArray());
            if (replaced) {
                other.writeJournal("applying");
                other.replace(helper);
            } else {
                writeFileBytes(other.staged(helper), "damaged");
            }
            QVERIFY(QFile::remove(other.staged(CutUpdate::files().last())));
            QVERIFY(other.isReady());
            QCoreApplication::setApplicationVersion(QStringLiteral("1.0.1"));
            // Tried once: what is opened after it does not go round in circles.
            qputenv("ANIMEHUB_UPDATE_RESUMED", "1");
            QCOMPARE(UpdateService::resumeUpdate(other.path(), true), std::nullopt);
            QVERIFY(QFileInfo::exists(other.path(CutUpdate::kPlan)));
            qunsetenv("ANIMEHUB_UPDATE_RESUMED");
            QCOMPARE(UpdateService::resumeUpdate(other.path(), true),
                     std::optional(QStringLiteral("1.0.1")));
            QTRY_VERIFY(!QFileInfo::exists(other.path(CutUpdate::kPlan)));
            QTRY_VERIFY(other.isClosed());
            QVERIFY(other.isWhole("old"));
        }

        // Without a program that does it, whole, AnimeHub opens as it is, and the next start tries
        // again. The one there was stays.
        CutUpdate without;
        without.putUpdater();
        for (const auto& name : {without.path(QStringLiteral("AnimeHubUpdater.exe")),
                                 without.staged(QStringLiteral("AnimeHubUpdater.exe"))}) {
            auto content = readFileBytes(name);
            content[content.size() / 2] = static_cast<char>(content.at(content.size() / 2) ^ 1);
            writeFileBytes(name, content);
        }
        writeFileBytes(without.path(running), "its copy");
        qunsetenv("ANIMEHUB_UPDATE_RESUMED");
        for (const auto* there : {"new", "old"}) { // cut before the manifest, or after it
            writeFileBytes(without.path(CutUpdate::kManifest), without.manifest(there));
            QCOMPARE(UpdateService::resumeUpdate(without.path(), false), std::nullopt);
        }
        QVERIFY(!qEnvironmentVariableIsSet("ANIMEHUB_UPDATE_RESUMED"));
        QVERIFY(QFileInfo::exists(without.path(CutUpdate::kPlan)));
        QCOMPARE(readFileBytes(without.path(running)), QByteArray("its copy"));
        QVERIFY(!QFileInfo::exists(without.path(running) + QStringLiteral(".tmp")));

        // Whole there already, it takes no room and no other.
        const auto real = QStringLiteral(ANIMEHUB_UPDATER_EXECUTABLE);
        QVERIFY(QFile::remove(without.path(running)) && QFile::copy(real, without.path(running)));
        QCOMPARE(UpdateService::resumeUpdate(without.path(), false),
                 std::optional(QStringLiteral("1.0.1")));
        QTRY_VERIFY(!QFileInfo::exists(without.path(CutUpdate::kPlan)));
        qunsetenv("ANIMEHUB_UPDATE_RESUMED");

        // In a folder without a manifest, whose updater does not change: the one that is there.
        // When it does not begin, the next one tries.
        for (const bool begins : {false, true}) {
            const CutUpdate no_manifest;
            const auto helper = no_manifest.path(QStringLiteral("AnimeHubUpdater.exe"));
            QVERIFY(QFile::remove(no_manifest.path(CutUpdate::kManifest)));
            QVERIFY(QFile::copy(real, helper));
            if (!begins) {
                writeFileBytes(helper, "of no program");
            }
            QCOMPARE(UpdateService::resumeUpdate(no_manifest.path(), false),
                     begins ? std::optional(QStringLiteral("1.0.1")) : std::nullopt);
            QCOMPARE(qEnvironmentVariableIsSet("ANIMEHUB_UPDATE_RESUMED"), begins);
            QCOMPARE(QFileInfo::exists(no_manifest.path(running)), true);
            if (begins) {
                QTRY_VERIFY(!QFileInfo::exists(no_manifest.path(CutUpdate::kPlan)));
                QTRY_VERIFY(!animehub::platform::isFileInUse(no_manifest.path(CutUpdate::kLock)));
                QVERIFY(no_manifest.isWhole("new"));
            }
        }
        qunsetenv("ANIMEHUB_UPDATE_RESUMED");

        // In a folder that has been moved since, too.
        CutUpdate moved;
        moved.putUpdater();
        moved.cameFrom(without.path());
        QVERIFY(moved.isReady());
        QCOMPARE(UpdateService::resumeUpdate(moved.path(), false),
                 std::optional(QStringLiteral("1.0.1")));
        QTRY_VERIFY(!QFileInfo::exists(moved.path(CutUpdate::kPlan)));
        QTRY_VERIFY(moved.isClosed());
        QVERIFY(moved.isWhole("new"));
        qunsetenv("ANIMEHUB_UPDATE_RESUMED");

        // An update of another version is not taken up.
        CutUpdate stale;
        stale.putUpdater();
        stale.writePlan({{QStringLiteral("oldVersion"), QStringLiteral("0.9.0")},
                         { QStringLiteral("newVersion"),
                           QStringLiteral("0.9.1") }});
        QVERIFY(stale.isReady());
        QCOMPARE(UpdateService::resumeUpdate(stale.path(), false), std::nullopt);
        QVERIFY(!QFileInfo::exists(stale.path(CutUpdate::kPlan)));
    }
#endif

    // The files of before are the only ones there are until the update that was cut short ends. The
    // library is another thing: an AnimeHub uses it from now on, and no copy goes over it.
    void theProgramOfBeforeStaysUntilTheUpdateEnds() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto install = temp.filePath(QStringLiteral("install"));
        const auto plan = install + QStringLiteral("/.update/plan.json");
        const auto kept = install + QStringLiteral("/.update/backup/one.dll");
        writeFileBytes(kept, "old");
        writeFileBytes(plan, R"({"newVersion":"1.0.1","dbPath":"a","dbBackupPath":"b",)"
                             R"("settingsBackupPath":"c","stateBackupPath":"d"})");
        UpdateService::removeEarlierCopy(install);
        QCOMPARE(readFileBytes(kept), QByteArray("old"));
        QCOMPARE(QJsonDocument::fromJson(readFileBytes(plan)).object(),
                 (QJsonObject{{QStringLiteral("newVersion"), QStringLiteral("1.0.1")},
                              {QStringLiteral("dbPath"), QStringLiteral("a")}}));
#ifndef Q_OS_WIN
        // With the disk full, better no plan than one that puts an old library over this one.
        writeFileBytes(
            plan, QJsonDocument(QJsonObject{{QStringLiteral("newVersion"), QStringLiteral("1.0.1")},
                                            {QStringLiteral("dbBackupPath"), QStringLiteral("b")},
                                            { QStringLiteral("filesToDelete"),
                                              QString(200'000, u'x') }})
                      .toJson());
        rlimit before{};
        QCOMPARE(::getrlimit(RLIMIT_FSIZE, &before), 0);
        const auto ignored = std::signal(SIGXFSZ, SIG_IGN);
        const rlimit full{.rlim_cur = 100'000, .rlim_max = before.rlim_max};
        QCOMPARE(::setrlimit(RLIMIT_FSIZE, &full), 0);
        UpdateService::removeEarlierCopy(install);
        QCOMPARE(::setrlimit(RLIMIT_FSIZE, &before), 0);
        std::signal(SIGXFSZ, ignored);
        QVERIFY(!QFileInfo::exists(plan));
        writeFileBytes(plan, "{}");
#endif
        QVERIFY(QFile::remove(plan));
        UpdateService::removeEarlierCopy(install);
        QVERIFY(!QFileInfo::exists(QFileInfo(kept).path()));
    }

    // The new version is open, and the library is of it from now on: the updater, that could not go
    // back yet, would put the one before, which cannot open that library.
    void theNewVersionThatIsOpenedEndsItsUpdate() {
        const auto version = QCoreApplication::applicationVersion();
        const auto back =
            qScopeGuard([&version] { QCoreApplication::setApplicationVersion(version); });
        QCoreApplication::setApplicationVersion(QStringLiteral("1.0.1"));
        const QTemporaryDir temp;
        const auto install = temp.filePath(QStringLiteral("install"));
        const auto plan = install + QStringLiteral("/.update/plan.json");
        const auto kept = install + QStringLiteral("/.update/backup/one.dll");
        writeFileBytes(plan, R"({"oldVersion":"1.0.0","newVersion":"1.0.1"})");
        writeFileBytes(kept, "old");
        // Among the files, as those before 1.0 leave it, that is still to be ended.
        writeFileBytes(install + QStringLiteral("/installed-manifest.json"),
                       R"({"schemaVersion":1,"version":"1.0.0","files":{}})");
        UpdateService::removeEarlierCopy(install);
        QVERIFY(QFileInfo::exists(plan) && QFileInfo::exists(kept));
        writeFileBytes(install + QStringLiteral("/installed-manifest.json"),
                       R"({"schemaVersion":1,"version":"1.0.1","files":{}})");
        UpdateService::removeEarlierCopy(install);
        QVERIFY(!QFileInfo::exists(plan));
        QVERIFY(!QFileInfo::exists(kept));
    }

    void whatIsReadyIsAppliedOnClosing() {
        Published published;
        const auto plan = published.path(QStringLiteral("install/.update/plan.json"));
        const auto journal = published.path(QStringLiteral("install/.update/journal.json"));
        bool possible = false;
        int launched = 0;
        published.context.hooks.launchUpdater =
            [&](const QString&, const QStringList&) -> std::expected<void, UpdateError> {
            if (!possible) {
                return std::unexpected(UpdateError{QStringLiteral("launch"), {}});
            }
            ++launched;
            return {};
        };
        QVERIFY(QDir().mkpath(published.path(QStringLiteral("data"))));
        QVERIFY(published.start());
        published.service->setUpdateMode(UpdateMode::Auto);
        // One that does not begin is not ended at the next start: the library goes on meanwhile.
        QVERIFY(!published.service->applyOnQuitIfReady());
        QVERIFY(!QFileInfo::exists(plan));
        possible = true;
        // What was downloaded before, of whichever version, goes with the new download.
        const auto stale = published.path(QStringLiteral("install/.update/staging/qml/Zero.qml"));
        writeFileBytes(stale, "of another");
        QVERIFY(published.start());
        QVERIFY(!QFileInfo::exists(stale));
        // An updater has the folder, and that is its plan.
        QFile updater(published.path(QStringLiteral("install/.update/updater.lock")));
        QVERIFY(updater.open(QIODevice::ReadWrite));
        writeFileBytes(plan, "of that one");
        QVERIFY(!published.service->applyOnQuitIfReady());
        QCOMPARE(readFileBytes(plan), QByteArray("of that one"));
        updater.close();
        QVERIFY(published.start());
        writeFileBytes(journal, "of one before");
        QVERIFY(published.service->applyOnQuitIfReady());
        QCOMPARE(launched, 1);
        QVERIFY(QFileInfo::exists(plan));
        QVERIFY(!QFileInfo::exists(journal));

        // The new version says it is well: there is no going back, even if the updater was ended.
        const auto kept = published.path(QStringLiteral("install/.update/backup/one.dll"));
        writeFileBytes(kept, "old");
        published.service->confirmPostUpdateHealthy();
        QVERIFY(!QFileInfo::exists(plan));
        QVERIFY(!QFileInfo::exists(QFileInfo(kept).path()));

        // The computer closes: the updater would be cut short. From here on in the whole process.
        QVERIFY(published.start());
        UpdateService::leaveForLater();
        QVERIFY(!published.service->applyOnQuitIfReady());
        QCOMPARE(launched, 1);
        QVERIFY(!QFileInfo::exists(plan));

        // An AppImage is one file, changed here.
        Published image({}, true);
        QVERIFY(QDir().mkpath(image.path(QStringLiteral("data"))));
        QVERIFY(image.start());
        QVERIFY(image.service->applyOnQuitIfReady());
        QCOMPARE(readFileBytes(image.context.executablePath), QByteArray("appimage-v2"));
    }

    // Downloaded before the computer closed, it is put at the next start, without asking anybody.
    void whatWasReadyIsPutAtTheNextStart_data() {
        QTest::addColumn<QByteArray>("manifest");
        QTest::newRow("without a manifest") << QByteArray();
        // As an installer without the pack of updates left it: it knows neither this updater nor
        // which release this is.
        const QJsonObject record{{QStringLiteral("size"), 7},
                                 {QStringLiteral("sha256"), QString(64, u'a')}};
        QTest::newRow("with that of another version")
            << QJsonDocument(
                   QJsonObject{{QStringLiteral("schemaVersion"), 1},
                               {QStringLiteral("version"), QStringLiteral("0.3.0")},
                               {QStringLiteral("releaseSeq"), 9},
                               {QStringLiteral("files"),
                                QJsonObject{{QStringLiteral("AnimeHubUpdater.exe"), record}}}})
                   .toJson();
    }
    void whatWasReadyIsPutAtTheNextStart() {
        QFETCH(QByteArray, manifest);
        const auto again = qScopeGuard([] { qunsetenv("ANIMEHUB_UPDATE_RESUMED"); });
        Published published;
        const auto data = published.path(QStringLiteral("data"));
        QVERIFY(QDir().mkpath(data));
        QVERIFY(
            createSampleSqliteDb(data + QStringLiteral("/library.sqlite3"), QStringLiteral("old")));
        QVERIFY(published.start());
        const auto requests = published.server.requests().size();
        QStringList asked;
        const auto updater = published.path(QStringLiteral("install/AnimeHubUpdater.exe"));
        writeFileBytes(updater, "updater");
        if (!manifest.isEmpty()) {
            writeFileBytes(published.path(QStringLiteral("install/installed-manifest.json")),
                           manifest);
        }
        const auto half =
            published.path(QStringLiteral("install/.update/AnimeHubUpdater-run.exe.tmp"));
        writeFileBytes(half, "of a copy that was cut short");
        QVERIFY(UpdateService::isWaiting(published.context.installDir));
        published.context.hooks.launchUpdater =
            [&](const QString& helper,
                const QStringList& args) -> std::expected<void, UpdateError> {
            asked = args;
            // Another file: it changes the one of the folder too.
            return helper != updater && readFileBytes(helper) == "updater"
                       ? std::expected<void, UpdateError>{}
                       : std::unexpected(UpdateError{QStringLiteral("launch"), {}});
        };
        const auto plan = published.path(QStringLiteral("install/.update/plan.json"));
        QCOMPARE(published.open().applyWaiting({QStringLiteral("--tray")}),
                 std::optional(QStringLiteral("0.5.0")));
        QCOMPARE(asked, (QStringList{QStringLiteral("--apply"), plan}));
        const auto written = QJsonDocument::fromJson(readFileBytes(plan)).object();
        QCOMPARE(written.value(QStringLiteral("relaunchArgs")).toArray(),
                 QJsonArray{QStringLiteral("--tray")});
        QCOMPARE(written.value(QStringLiteral("oldVersion")).toString(), QStringLiteral("0.4.0"));
        QStringList files;
        for (const auto& file : written.value(QStringLiteral("filesToInstall")).toArray()) {
            files << file.toObject().value(QStringLiteral("relativePath")).toString();
            QVERIFY(
                QFileInfo::exists(file.toObject().value(QStringLiteral("stagedPath")).toString()));
        }
        files.sort();
        QCOMPARE(files, (QStringList{QStringLiteral("AnimeHub.exe"), QStringLiteral("qml/One.qml"),
                                     QStringLiteral("qml/Two.qml")}));
        QCOMPARE(readSampleSqliteMarker(written.value(QStringLiteral("dbBackupPath")).toString()),
                 QStringLiteral("old"));
        QCOMPARE(published.server.requests().size(), requests);
        QVERIFY(!QFileInfo::exists(half));
        // What this start opens does not try again, and keeps it for one that may.
        asked.clear();
        QCOMPARE(published.open().applyWaiting(), std::nullopt);
        QVERIFY(asked.isEmpty());
        qunsetenv("ANIMEHUB_UPDATE_RESUMED");
        QCOMPARE(published.open().applyWaiting(), std::optional(QStringLiteral("0.5.0")));
        QVERIFY(!asked.isEmpty());
    }

    // This start opens as it is and leaves nothing for the next ones: the check asks for it again.
    void whatCannotBePutIsAskedForAgain_data() {
        QTest::addColumn<QString>("why");
        for (const auto* why : {"a byte of a file",
                                "a byte of the manifest",
                                "half of it",
                                "installed already",
                                "failed before",
                                "stopped",
                                "a major one",
                                "a folder that is not written",
                                "no room",
                                "no updater",
                                "a revoked key",
                                "before the one installed",
                                "one more file",
                                "one more folder",
                                "a folder that leads out",
                                "in a folder that leads out",
                                "the work folder leads out",
                                "with the installer",
                                "a damaged updater",
#ifndef Q_OS_WIN // where it takes a privilege
                                "a file that leads out"
#endif
             }) {
            QTest::newRow(why) << QString::fromLatin1(why);
        }
    }
    void whatCannotBePutIsAskedForAgain() {
        QFETCH(QString, why);
        const auto again = qScopeGuard([] { qunsetenv("ANIMEHUB_UPDATE_RESUMED"); });
        Published published(why == u"a major one" ? QStringList(QStringLiteral("--is-major"))
                                                  : QStringList());
        const auto data = published.path(QStringLiteral("data"));
        QVERIFY(QDir().mkpath(data));
        QVERIFY(
            createSampleSqliteDb(data + QStringLiteral("/library.sqlite3"), QStringLiteral("old")));
        int launched = 0;
        published.context.hooks.launchUpdater =
            [&](const QString&, const QStringList&) -> std::expected<void, UpdateError> {
            ++launched;
            return std::unexpected(UpdateError{QStringLiteral("launch"), {}});
        };
        QVERIFY(published.start());
        const auto work = published.path(QStringLiteral("install/.update/"));
        const auto staging = work + QStringLiteral("staging/");
        // The same folder, in another place.
        const auto outside = published.path(QStringLiteral("outside"));
        const auto leadOut = [&outside](const QString& folder) {
            QVERIFY(QDir().rename(folder, outside));
#ifdef Q_OS_WIN
            QCOMPARE(QProcess::execute(QStringLiteral("cmd.exe"),
                                       {QStringLiteral("/c"), QStringLiteral("mklink"),
                                        QStringLiteral("/J"), QDir::toNativeSeparators(folder),
                                        QDir::toNativeSeparators(outside)}),
                     0);
#else
            QVERIFY(QFile::link(outside, folder));
#endif
        };
        const auto change = [&staging](const QString& name) {
            auto content = readFileBytes(staging + name);
            QVERIFY(!content.isEmpty());
            content[content.size() / 2] = static_cast<char>(content.at(content.size() / 2) ^ 1);
            writeFileBytes(staging + name, content);
        };
        if (why == u"a byte of a file") {
            change(QStringLiteral("qml/Two.qml"));
        } else if (why == u"a byte of the manifest") {
            change(QStringLiteral("signed-manifest.json"));
        } else if (why == u"half of it") {
            QVERIFY(QFile::remove(staging + QStringLiteral("AnimeHub.exe")));
        } else if (why == u"installed already") {
            published.context.currentVersion = SemVer{0, 5, 0};
        } else if (why == u"failed before") {
            writeFileBytes(work + QStringLiteral("rollback.json"), R"({"failedVersion":"0.5.0"})");
        } else if (why == u"stopped") {
            published.server.json(Published::kRelease, R"({"channel":"stable","paused":true})");
            const QSignalSpy checked(published.service.get(), &UpdateService::checkFinished);
            published.service->checkNow(false);
            QTRY_VERIFY(!checked.isEmpty());
            QVERIFY(published.service->isPaused());
        } else if (why == u"a folder that is not written") {
            const auto manifest = work + QStringLiteral("installed-manifest.new.json");
            QVERIFY(QFile::remove(manifest) && QDir().mkpath(manifest + QStringLiteral("/x")));
        } else if (why == u"a revoked key" || why == u"before the one installed") {
            writeFileBytes(data + QStringLiteral("/update-state.json"),
                           why == u"a revoked key"
                               ? R"({"schemaVersion":1,"revokedKeyIds":["release-test"]})"
                               : R"({"schemaVersion":1,"installedReleaseSeq":9})");
        } else if (why == u"one more file") {
            writeFileBytes(staging + QStringLiteral("qml/Three.qml"), "of nobody");
        } else if (why == u"one more folder") {
            QVERIFY(QDir().mkpath(staging + QStringLiteral("more")));
        } else if (why == u"a folder that leads out") {
            leadOut(staging + QStringLiteral("qml"));
        } else if (why == u"in a folder that leads out") {
            leadOut(QDir::cleanPath(staging));
        } else if (why == u"the work folder leads out") {
            leadOut(QDir::cleanPath(work));
        } else if (why == u"a file that leads out") {
            const auto file = staging + QStringLiteral("AnimeHub.exe");
            QVERIFY(QDir().mkpath(outside) &&
                    QFile::rename(file, outside + QStringLiteral("/AnimeHub.exe")) &&
                    QFile::link(outside + QStringLiteral("/AnimeHub.exe"), file));
        } else if (why == u"with the installer") {
            const Published other({QStringLiteral("--requires-full-installer")});
            writeFileBytes(staging + QStringLiteral("signed-manifest.json"),
                           readFileBytes(other.path(QStringLiteral("out/update-win64.json"))));
        } else if (why == u"a damaged updater") {
            const auto name = QStringLiteral("AnimeHubUpdater.exe");
            writeFileBytes(published.path(QStringLiteral("install/") + name), "damaged");
            writeFileBytes(published.path(QStringLiteral("install/installed-manifest.json")),
                           R"({"schemaVersion":1,"version":"0.4.0","files":{")" + name.toUtf8() +
                               R"(":{"size":7,"sha256":")" + QByteArray(64, 'a') + R"("}}})");
        } else if (why == u"no room") {
            published.context.hooks.snapshotDatabase =
                [](const QString&, const QString&) -> std::expected<void, UpdateError> {
                return std::unexpected(UpdateError{QStringLiteral("db"), {}});
            };
        }
        const auto there = QDir(outside).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
        QCOMPARE(there.isEmpty(), !why.contains(u"leads out"));
        QCOMPARE(published.open().applyWaiting(), std::nullopt);
        QCOMPARE(launched, why == u"no updater" ? 1 : 0);
        QCOMPARE(UpdateService::isWaiting(published.context.installDir),
                 why == u"the work folder leads out");
        QVERIFY(!QFileInfo::exists(work + QStringLiteral("AnimeHubUpdater-run.exe.tmp")));
        QVERIFY(!qEnvironmentVariableIsSet("ANIMEHUB_UPDATE_RESUMED"));
        const bool leads_out = why == u"the work folder leads out"; // what is there is not ours
        QCOMPARE(QFileInfo::exists(staging), leads_out || why == u"stopped");
        QCOMPARE(QFileInfo::exists(staging + QStringLiteral("signed-manifest.json")), leads_out);
        QVERIFY(!QFileInfo::exists(work + QStringLiteral("plan.json")));
        QCOMPARE(QDir(outside).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), there);
        launched = 0;
        QCOMPARE(published.open().applyWaiting(), std::nullopt);
        QCOMPARE(launched, 0);
    }

    // GitHub's says nothing of a release that was stopped: what comes from it is put by hand.
    void whatComesFromGitHubDoesNotWait() {
        Published published;
        published.context.githubFallbackUrl =
            published.server.url(QStringLiteral("/github/update-win64.json"));
        published.server.json(
            "/github/update-win64.json",
            readFileBytes(published.path(QStringLiteral("out/update-win64.json"))));
        published.server.json(Published::kRelease, "{}", 503);
        QVERIFY(published.start());
        const auto staging = published.path(QStringLiteral("install/.update/staging/"));
        QVERIFY(QFileInfo::exists(staging + QStringLiteral("AnimeHub.exe")));
        QVERIFY(!QFileInfo::exists(staging + QStringLiteral("signed-manifest.json")));
    }

    // What was kept before an earlier update stays until the new copy is whole.
    void aCopyThatFailsLeavesTheOneThereWas_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("library") << QStringLiteral("library.sqlite3");
        QTest::newRow("settings") << QStringLiteral("settings.ini");
        QTest::newRow("state") << QStringLiteral("update-state.json");
    }
    void aCopyThatFailsLeavesTheOneThereWas() {
        QFETCH(QString, name);
        Published published;
        // The one that will not fit is much larger than the rest.
        const auto data = published.path(QStringLiteral("data"));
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

        published.context.hooks.launchUpdater = [](const QString&, const QStringList&) {
            return std::expected<void, UpdateError>{};
        };
        QVERIFY(published.start());
        auto& service = *published.service;
        QSignalSpy ready(&service, &UpdateService::readyToApply);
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
        // With what UpdateView knows to say: «No se pudo crear la copia de seguridad previa».
        QVERIFY(QFile::remove(kept));
        QVERIFY(QDir().mkpath(kept + QStringLiteral("/in the way")));
        QVERIFY(!service.applyAndRestart());
        QVERIFY2(service.errorMessage().startsWith(QStringLiteral("Could not back up")),
                 qPrintable(service.errorMessage()));
        QVERIFY(QDir(kept).removeRecursively());
        service.downloadNow();
        QVERIFY(ready.wait(5'000));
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
