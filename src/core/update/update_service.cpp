#include "update_service.h"

#include "backup/backup_archive.h"
#include "platform/file_use.h"
#include "release_notes.h"
#include "util/file_names.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <array>
#include <filesystem>

#ifdef Q_OS_WIN
#include "platform/native_path_win.h"

#include <tlhelp32.h>
#include <wtsapi32.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace animehub::update {
namespace {

constexpr int kKeepPreUpdateBackups = 3;

// The updater, and the copy of it that runs from the work folder, so that it can change itself too.
const auto kHelper = QStringLiteral("AnimeHubUpdater.exe");
const auto kRunningHelper = QStringLiteral("AnimeHubUpdater-run.exe");
// Another copy, that waits for that one to end and opens AnimeHub.
const auto kOpener = QStringLiteral("AnimeHubOpener.exe");
// Set for what is started once a start has had an update put or ended: that is tried once.
constexpr auto kResumed = "ANIMEHUB_UPDATE_RESUMED";
bool left_for_later = false;

QString workFolder(const QString& install_dir) {
    return QDir(install_dir).filePath(QStringLiteral(".update"));
}

QString planPath(const QString& install_dir) {
    return QDir(workFolder(install_dir)).filePath(QStringLiteral("plan.json"));
}

QString stagingFolder(const QString& install_dir) {
    return QDir(workFolder(install_dir)).filePath(QStringLiteral("staging"));
}

// The signed manifest of what is there, the last thing to arrive: with it, the package is whole.
QString waitingPath(const QString& install_dir) {
    return QDir(stagingFolder(install_dir)).filePath(QStringLiteral("signed-manifest.json"));
}

bool isPlain(const std::filesystem::path& path, std::filesystem::file_type type) {
    std::error_code error;
    return std::filesystem::symlink_status(path, error).type() == type;
}

// Of a link it takes away the link, and not what is where it leads.
void removeFolder(const QString& path) {
    std::error_code error;
    std::filesystem::remove_all(QFileInfo(path).filesystemFilePath(), error);
}

// What waits, only if it is exactly what the signed manifest says: every file whole by its hash at
// this moment, and nothing else in the folder. A link or a junction is something else, wherever it
// leads.
std::expected<QList<UpdatePlanFile>, UpdateError>
wholeStaging(const QString& install_dir, const QList<UpdateFileEntry>& entries) {
    const auto refused = [](const QString& why) {
        return std::unexpected(UpdateError{QStringLiteral("waiting"), why});
    };
    const QDir staging(stagingFolder(install_dir));
    QHash<QString, UpdatePlanFile> files;
    for (const auto& entry : entries) {
        auto members = entry.members;
        if (entry.kind != QLatin1StringView("solid-tar")) {
            members = {{.path = entry.path, .size = entry.size, .sha256 = entry.sha256}};
        }
        for (const auto& member : members) {
            files.insert(member.path, {.relativePath = member.path,
                                       .stagedPath = staging.filePath(member.path),
                                       .sha256 = member.sha256,
                                       .size = member.size});
        }
    }
    QSet<QString> known{staging.relativeFilePath(waitingPath(install_dir))};
    for (auto file = files.keyBegin(); file != files.keyEnd(); ++file) {
        for (auto path = *file; path != u"."; path = QFileInfo(path).path()) {
            known.insert(path);
        }
    }
    namespace fs = std::filesystem;
    const auto root = QFileInfo(staging.path()).filesystemFilePath();
    std::error_code error;
    if (!isPlain(root, fs::file_type::directory)) {
        return refused(QStringLiteral("its folder is a link"));
    }
    for (fs::recursive_directory_iterator entry(root, error), end; !error && entry != end;
         entry.increment(error)) {
        const auto path = staging.relativeFilePath(QFileInfo(entry->path()).filePath());
        const bool file =
            files.contains(path) || path == QFileInfo(waitingPath(install_dir)).fileName();
        if (!known.contains(path) ||
            !isPlain(entry->path(), file ? fs::file_type::regular : fs::file_type::directory)) {
            return refused(QStringLiteral("'%1' is not of it").arg(path));
        }
    }
    if (error) {
        return refused(QString::fromStdString(error.message()));
    }
    for (const auto& file : files) {
        if (const auto hash = computeFileSha256(file.stagedPath); !hash || *hash != file.sha256) {
            return refused(QStringLiteral("'%1' is not whole").arg(file.relativePath));
        }
    }
    return files.values();
}

// What was installed here, if it is one of `versions`: an installer without the pack of updates
// leaves the manifest of the one before.
std::optional<InstalledManifest> installedManifest(const QString& install_dir,
                                                   const QStringList& versions) {
    auto manifest = loadInstalledManifest(
        QDir(install_dir).filePath(QStringLiteral("installed-manifest.json")));
    return manifest && versions.contains(manifest->version) ? std::move(manifest) : std::nullopt;
}

// Of the updater there, as it was installed with one of `versions`. Without a manifest that says
// it, as it is: that its copy is whole, at least.
QByteArray updaterHash(const QString& install_dir, const QStringList& versions) {
    const auto installed = installedManifest(install_dir, versions);
    const auto hash = installed ? installed->files.value(kHelper).sha256 : QByteArray();
    return hash.isEmpty()
               ? computeFileSha256(QDir(install_dir).filePath(kHelper)).value_or(QByteArray())
               : hash;
}

// Puts a copy of `updater` where it runs from, so that it can change itself too. Only a copy with
// that hash, once it is whole: what was there stays until then, and for good if it has it already.
bool readyUpdater(const QString& install_dir, const QString& updater, const QByteArray& sha256) {
    const auto running = QDir(workFolder(install_dir)).filePath(kRunningHelper);
    if (const auto hash = computeFileSha256(running); hash && *hash == sha256) {
        return true;
    }
    const auto copy = running + QStringLiteral(".tmp");
    QFile::remove(copy);
    if (QFile::copy(updater, copy)) {
        if (const auto hash = computeFileSha256(copy);
            hash && *hash == sha256 && backup::replaceFile(copy, running)) {
            return true;
        }
    }
    QFile::remove(copy);
    return false;
}

// Whether an updater has the folder, of whichever account. Those before 1.0 say nothing.
bool isFolderTaken(const QString& install_dir) {
    return platform::isFileInUse(
        QDir(workFolder(install_dir)).filePath(QStringLiteral("updater.lock")));
}

QJsonObject readPlan(const QString& install_dir) {
    QFile file(planPath(install_dir));
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object()
                                          : QJsonObject();
}

// Where the updater puts the files it changes until the new version says it is well.
QString asideFolder(const QString& install_dir) {
    return QDir(workFolder(install_dir)).filePath(QStringLiteral("backup"));
}

// Has the disk keep what was written to `path`, which SQLite does not for a copy: named as the good
// one before that, a power cut could leave it empty.
bool flushToDisk(const QString& path) {
#ifdef Q_OS_WIN
    const HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(platform::nativePath(path).utf16()),
                                    GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool flushed = file != INVALID_HANDLE_VALUE && FlushFileBuffers(file) != FALSE;
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
#else
    const int file = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC);
    const bool flushed = file >= 0 && ::fsync(file) == 0;
    if (file >= 0) {
        ::close(file);
    }
#endif
    return flushed;
}

// Stopped halfway, by a full disk or a power cut, what was at `backup_path` is still there.
std::expected<void, UpdateError> defaultSnapshotDatabase(const QString& db_path,
                                                         const QString& backup_path) {
    if (!QFileInfo::exists(db_path)) {
        return {};
    }
    const QString partial = backup_path + QStringLiteral(".tmp");
    QFile::remove(partial); // left by one that was cut short; VACUUM INTO wants no file there
    const QString conn_name =
        QStringLiteral("animehub-update-backup-") + QUuid::createUuid().toString(QUuid::Id128);
    std::expected<void, UpdateError> result{};
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn_name);
        db.setDatabaseName(db_path);
        db.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=5000"));
        if (!db.open()) {
            result = std::unexpected(
                UpdateError{QStringLiteral("db_open"), db.lastError().text().trimmed()});
        } else {
            QSqlQuery q(db);
            if (!q.prepare(QStringLiteral("VACUUM INTO ?"))) {
                result = std::unexpected(
                    UpdateError{QStringLiteral("db_vacuum"), q.lastError().text().trimmed()});
            } else {
                q.addBindValue(partial);
                if (!q.exec()) {
                    result = std::unexpected(
                        UpdateError{QStringLiteral("db_vacuum"), q.lastError().text().trimmed()});
                }
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(conn_name);
    if (result && (!flushToDisk(partial) || !backup::replaceFile(partial, backup_path))) {
        result = std::unexpected(
            UpdateError{QStringLiteral("db_backup"),
                        QStringLiteral("Could not back up the library before update")});
    }
    if (!result) {
        QFile::remove(partial); // a full disk needs its room
    }
    return result;
}

// What was at `path` stays until all of it is on the disk.
bool writeWhole(const QString& path, const QByteArray& content) {
    QSaveFile whole(path);
    return whole.open(QIODevice::WriteOnly) && whole.write(content) == content.size() &&
           whole.commit();
}

// The same for a small file.
bool copyWhole(const QString& path, const QString& copy) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const auto content = file.readAll();
    return file.error() == QFileDevice::NoError && writeWhole(copy, content);
}

std::expected<void, UpdateError> defaultLaunchUpdater(const QString& helper_path,
                                                      const QStringList& args) {
    qint64 pid = 0;
    if (!QProcess::startDetached(helper_path, args, QFileInfo(helper_path).absolutePath(), &pid)) {
        return std::unexpected(
            UpdateError{QStringLiteral("launch_helper"),
                        QStringLiteral("Could not launch updater helper '%1'").arg(helper_path)});
    }
    return {};
}

#ifdef Q_OS_WIN
// Whether `matches` takes one of the processes of that name, given its id and its path.
template <class Matches> bool anyProcess(const QString& name, Matches matches) {
    if (name.isEmpty()) {
        return false;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }
    struct SnapGuard {
        HANDLE h;
        ~SnapGuard() {
            CloseHandle(h);
        }
    } guard{snap};

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snap, &entry)) {
        return false;
    }
    do {
        if (QString::fromWCharArray(entry.szExeFile).compare(name, Qt::CaseInsensitive) != 0) {
            continue;
        }
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (proc == nullptr) {
            continue;
        }
        std::array<wchar_t, 32768> path_buf{};
        auto size = static_cast<DWORD>(path_buf.size());
        const bool ok = QueryFullProcessImageNameW(proc, 0, path_buf.data(), &size) != FALSE;
        CloseHandle(proc);
        if (ok && matches(entry.th32ProcessID,
                          QDir::toNativeSeparators(QString::fromWCharArray(path_buf.data())))) {
            return true;
        }
    } while (Process32NextW(snap, &entry));
    return false;
}

// Whether `matches` takes one of the AnimeHub that the updater moved aside while they ran.
template <class Matches> bool anyEarlierCopy(const QString& install_dir, Matches matches) {
    const auto aside = QFileInfo(asideFolder(install_dir)).canonicalFilePath();
    return !aside.isEmpty() &&
           anyProcess(QStringLiteral("AnimeHub.exe"), [&](DWORD process, const QString& running) {
               return util::isInside(running, aside) && matches(process);
           });
}

bool showsWindow(DWORD process) {
    struct Search {
        DWORD process;
        bool found = false;
    } search{process};
    EnumWindows(
        [](HWND window, LPARAM data) -> BOOL {
            auto* search = reinterpret_cast<Search*>(data);
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            search->found = owner == search->process && IsWindowVisible(window) != FALSE;
            return !search->found;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}
#endif

QUrl resolveApiEndpoint(const QUrl& base, const QString& relative_path, const QString& channel) {
    QUrl base_dir = base;
    if (!base_dir.path().endsWith(QLatin1Char('/'))) {
        base_dir.setPath(base_dir.path() + QLatin1Char('/'));
    }
    QUrl url = base_dir.resolved(QUrl(relative_path));
    url.setQuery(QStringLiteral("channel=") +
                 QString::fromLatin1(QUrl::toPercentEncoding(channel)));
    return url;
}

} // namespace

InstallMode UpdateService::detectInstallMode(const QString& install_dir,
                                             const QString& executable_path,
                                             const QString& appimage_env) {
#ifdef Q_OS_WIN
    Q_UNUSED(appimage_env);
    if (QFileInfo::exists(QDir(install_dir).filePath(QStringLiteral("unins000.exe")))) {
        return InstallMode::WindowsInstalled;
    }
    if (!executable_path.isEmpty() && QFileInfo::exists(executable_path)) {
        return InstallMode::WindowsPortable;
    }
    return InstallMode::Unsupported;
#else
    Q_UNUSED(install_dir);
    if (!appimage_env.isEmpty() && QFileInfo::exists(appimage_env)) {
        return InstallMode::LinuxAppImage;
    }
    const QString cleaned = QDir::cleanPath(executable_path);
    if (cleaned.startsWith(QLatin1StringView("/opt/animehub/"))) {
        return InstallMode::LinuxDeb;
    }
    return InstallMode::Unsupported;
#endif
}

QString UpdateService::platformIdForMode(InstallMode mode) {
    switch (mode) {
    case InstallMode::WindowsInstalled:
    case InstallMode::WindowsPortable:
        return QStringLiteral("win64");
    case InstallMode::LinuxAppImage:
    case InstallMode::LinuxDeb:
        return QStringLiteral("linux-x64");
    case InstallMode::Unsupported:
        break;
    }
#ifdef Q_OS_WIN
    return QStringLiteral("win64");
#else
    return QStringLiteral("linux-x64");
#endif
}

QUrl UpdateService::defaultGitHubFallbackUrl(const QString& platform) {
    return QUrl(QStringLiteral("https://github.com/duardor968/animehub-desktop/releases/latest/"
                               "download/update-%1.json")
                    .arg(platform));
}

bool UpdateService::isExecutableRunningAtPath(const QString& exe_path) {
    if (exe_path.isEmpty()) {
        return false;
    }
#ifdef Q_OS_WIN
    const QFileInfo target_fi(exe_path);
    const QString target_canonical = QDir::toNativeSeparators(
        target_fi.canonicalFilePath().isEmpty() ? target_fi.absoluteFilePath()
                                                : target_fi.canonicalFilePath());
    return anyProcess(target_fi.fileName(), [&](DWORD, const QString& running) {
        return running.compare(target_canonical, Qt::CaseInsensitive) == 0;
    });
#else
    return false;
#endif
}

bool UpdateService::isEarlierCopyRunning(const QString& install_dir) {
#ifdef Q_OS_WIN
    return anyEarlierCopy(install_dir, [](DWORD) { return true; });
#else
    Q_UNUSED(install_dir);
    return false;
#endif
}

bool UpdateService::isEarlierCopyStarting(const QString& install_dir) {
#ifdef Q_OS_WIN
    return anyEarlierCopy(install_dir, [](DWORD process) { return !showsWindow(process); });
#else
    Q_UNUSED(install_dir);
    return false;
#endif
}

bool UpdateService::isEarlierCopy(const QString& install_dir, qint64 process) {
#ifdef Q_OS_WIN
    return anyEarlierCopy(install_dir,
                          [process](DWORD running) { return qint64{running} == process; });
#else
    Q_UNUSED(install_dir);
    Q_UNUSED(process);
    return false;
#endif
}

void UpdateService::removeEarlierCopy(const QString& install_dir) {
    QFile::remove(QDir(workFolder(install_dir)).filePath(kOpener));
    auto plan = readPlan(install_dir);
    // With the new version whole and open, the library is of it from now on: the updater, that had
    // still to go back, would put one that cannot open it.
    const auto mine = QCoreApplication::applicationVersion();
    if (plan.value(QStringLiteral("newVersion")) == mine &&
        installedManifest(install_dir, {mine})) {
        QFile::remove(planPath(install_dir));
        plan = {};
    }
    if (plan.isEmpty()) {
        removeFolder(asideFolder(install_dir));
        return;
    }
    for (const auto& copy : {QStringLiteral("dbBackupPath"), QStringLiteral("settingsBackupPath"),
                             QStringLiteral("stateBackupPath")}) {
        plan.remove(copy);
    }
    if (!writeWhole(planPath(install_dir), QJsonDocument(plan).toJson())) {
        QFile::remove(planPath(install_dir));
    }
}

std::optional<UpdateService::RunningUpdate>
UpdateService::runningUpdate(const QString& install_dir) {
#ifdef Q_OS_WIN
    const auto plan = readPlan(install_dir);
    if (plan.isEmpty()) {
        return std::nullopt;
    }
    // A plan alone is of an update that was cut short.
    const auto folder = QFileInfo(install_dir).canonicalFilePath();
    const auto here = [&](DWORD, const QString& running) {
        return util::isInside(running, folder);
    };
    if (!isFolderTaken(install_dir) && !anyProcess(kRunningHelper, here) &&
        !anyProcess(kHelper, here)) {
        return std::nullopt;
    }
    return RunningUpdate{.newVersion = plan.value(QStringLiteral("newVersion")).toString(),
                         .verifyToken = plan.value(QStringLiteral("verifyToken")).toString()};
#else
    Q_UNUSED(install_dir);
    return std::nullopt;
#endif
}

std::optional<QString> UpdateService::resumeUpdate(const QString& install_dir, bool tray) {
#ifdef Q_OS_WIN
    const auto plan = readPlan(install_dir);
    const auto version = plan.value(QStringLiteral("newVersion")).toString();
    const auto old = plan.value(QStringLiteral("oldVersion")).toString();
    if (const auto mine = QCoreApplication::applicationVersion(); version != mine && old != mine) {
        // Whoever installed this AnimeHub has done with it since.
        QFile::remove(planPath(install_dir));
        return std::nullopt;
    }
    if (qEnvironmentVariableIsSet(kResumed)) {
        return std::nullopt;
    }
    // The one of the new version, wherever the cut left it: those before 1.0 cannot end it. When
    // that one is lost, the one that began, if it is as it was installed.
    const auto in_place = QDir(install_dir).filePath(kHelper);
    QByteArray hash;
    for (const auto& file : plan.value(QStringLiteral("filesToInstall")).toArray()) {
        if (file[QStringLiteral("relativePath")] == kHelper) {
            hash = file[QStringLiteral("sha256")].toString().toLatin1();
        }
    }
    if (!readyUpdater(install_dir, QDir(stagingFolder(install_dir)).filePath(kHelper), hash) &&
        !readyUpdater(install_dir, in_place, hash) &&
        !readyUpdater(install_dir, in_place, updaterHash(install_dir, {old, version}))) {
        return std::nullopt;
    }
    const QDir work(workFolder(install_dir));
    QStringList order{QStringLiteral("--apply"), planPath(install_dir), QStringLiteral("--resume")};
    if (tray) {
        order << QStringLiteral("--tray");
    }
    qputenv(kResumed, "1");
    if (!QProcess::startDetached(work.filePath(kRunningHelper), order, work.path())) {
        qunsetenv(kResumed);
        return std::nullopt;
    }
    return version;
#else
    Q_UNUSED(install_dir);
    Q_UNUSED(tray);
    return std::nullopt;
#endif
}

void UpdateService::openOnceUpdated(const QString& install_dir, const QString& new_version,
                                    const QStringList& arguments, bool quiet) {
#ifdef Q_OS_WIN
    using namespace std::chrono_literals;
    const QDir work(workFolder(install_dir));
    const auto opener = work.filePath(kOpener);
    const auto helper = qEnvironmentVariableIsSet(kResumed)
                            ? work.filePath(kRunningHelper) // the one that ends that update
                            : QDir(install_dir).filePath(kHelper);
    QStringList order{QStringLiteral("--open-once-updated"), new_version};
    if (quiet) {
        order << QStringLiteral("--quiet");
    }
    order << QStringLiteral("--") << arguments;
    // One that waits already gives way: this one tells from the start again when it takes long.
    const auto replace = [folder = QFileInfo(work.path()).canonicalFilePath()](
                             DWORD process, const QString& running) {
        if (util::isInside(running, folder)) {
            platform::endProcess(process);
        }
        return false;
    };
    // An antivirus may hold it for a moment. Not for long: the updater insists for 3 s on a file
    // that this AnimeHub has loaded.
    const QDeadlineTimer limit(1500ms);
    while (true) {
        (void)anyProcess(kOpener, replace);
        QFile::remove(opener);
        if (QFile::copy(helper, opener) && QProcess::startDetached(opener, order, work.path())) {
            return;
        }
        if (limit.hasExpired()) {
            break;
        }
        QThread::sleep(50ms);
    }
    if (!quiet) {
        // Of the system, and not of this AnimeHub, that has to end.
        std::wstring title = L"AnimeHub";
        std::wstring text = L"AnimeHub se está actualizando.\n\nVuelve a abrirlo en un momento.";
        const auto bytes = [](const std::wstring& string) {
            return static_cast<DWORD>(string.size() * sizeof(wchar_t));
        };
        DWORD answer = 0;
        WTSSendMessageW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, title.data(), bytes(title),
                        text.data(), bytes(text), MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND, 0,
                        &answer, FALSE);
    }
#else
    Q_UNUSED(install_dir);
    Q_UNUSED(new_version);
    Q_UNUSED(arguments);
    Q_UNUSED(quiet);
#endif
}

bool UpdateService::signalHealthy(const QString& verify_token) {
#ifdef Q_OS_WIN
    const auto name =
        (QStringLiteral("Local\\AnimeHubUpdateHealthy_") + verify_token).toStdWString();
    const HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str());
    if (event == nullptr) {
        return false;
    }
    const bool told = SetEvent(event) != FALSE;
    CloseHandle(event);
    return told;
#else
    Q_UNUSED(verify_token);
    return false;
#endif
}

UpdateService::UpdateService(QNetworkAccessManager& network, InstallContext context,
                             QObject* parent)
    : QObject(parent), network_(network), context_(std::move(context)),
      check_request_(new UpdateHttpRequest(network_, context_.urlPolicy, this)),
      ahpack_downloader_(new AhpackDownloader(network_, context_.urlPolicy, this)),
      zsync_downloader_(new ZsyncDownloader(network_, context_.urlPolicy, this)),
      initial_timer_(new QTimer(this)), periodic_timer_(new QTimer(this)) {
    if (!context_.githubFallbackUrl.isValid()) {
        context_.githubFallbackUrl = defaultGitHubFallbackUrl(platformId());
    }
    if (context_.updaterHelperPath.isEmpty() && !context_.installDir.isEmpty()) {
        context_.updaterHelperPath = QDir(context_.installDir).filePath(kHelper);
    }

    initial_timer_->setSingleShot(true);
    connect(initial_timer_, &QTimer::timeout, this, [this] {
        checkNow(false);
        if (periodic_timer_->interval() > 0) {
            periodic_timer_->start();
        }
    });
    connect(periodic_timer_, &QTimer::timeout, this, [this] { checkNow(false); });

    connect(ahpack_downloader_, &AhpackDownloader::progressChanged, this,
            [this](qint64 done, qint64 total, qint64 speed) {
                downloaded_bytes_ = done;
                total_bytes_ = total;
                speed_bytes_per_sec_ = speed;
                emit progressChanged(done, total, speed);
                emit changed();
            });
    connect(ahpack_downloader_, &AhpackDownloader::finished, this,
            [this](bool ok, const QList<UpdatePlanFile>& staged, const QString& err) {
                if (!ok) {
                    error_message_ = err;
                    setState(UpdateState::Error);
                    emit errorOccurred(err);
                    return;
                }
                setState(UpdateState::Verifying);
                staged_files_ = staged;
                if (!available_manifest_ || !current_diff_) {
                    error_message_ = QStringLiteral("Update manifest disappeared during download");
                    setState(UpdateState::Error);
                    emit errorOccurred(error_message_);
                    return;
                }
                if (!preparePlan()) {
                    return;
                }
                if (!available_envelope_.isEmpty() &&
                    !writeWhole(waitingPath(context_.installDir), available_envelope_)) {
                    qWarning("update: the package will not be kept for the next start");
                }
                downloaded_bytes_ = total_bytes_;
                setState(UpdateState::Ready);
                emit readyToApply(available_manifest_->version.toString());
            });

    connect(zsync_downloader_, &ZsyncDownloader::progressChanged, this,
            [this](qint64 done, qint64 total, qint64 speed) {
                downloaded_bytes_ = done;
                total_bytes_ = total;
                speed_bytes_per_sec_ = speed;
                emit progressChanged(done, total, speed);
                emit changed();
            });
    connect(zsync_downloader_, &ZsyncDownloader::finished, this,
            [this](bool ok, const QString& path, bool /*used_delta*/, const QString& err) {
                if (!ok) {
                    error_message_ = err;
                    setState(UpdateState::Error);
                    emit errorOccurred(err);
                    return;
                }
                staged_appimage_path_ = path;
                downloaded_bytes_ = total_bytes_;
                setState(UpdateState::Ready);
                if (available_manifest_) {
                    emit readyToApply(available_manifest_->version.toString());
                }
            });

    loadPersistentState();
    ingestRollbackMarkerIfPresent();
}

UpdateService::~UpdateService() {
    stopBackgroundChecks();
    cancelDownload();
}

// What the updater has to do with what is in the staging folder.
bool UpdateService::preparePlan() {
    const QString staged_manifest_path =
        QDir(updateWorkDir()).filePath(QStringLiteral("installed-manifest.new.json"));
    const QString staging_dir = stagingFolder(context_.installDir);
    if (auto written = writeInstalledManifestForTarget(staged_manifest_path, *available_manifest_,
                                                       context_.installDir, staging_dir);
        !written) {
        error_message_ = written.error().message;
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }
    UpdatePlan plan;
    plan.protocol = kUpdaterProtocolVersion;
    plan.installDir = context_.installDir;
    plan.dataDir = context_.dataDir;
    plan.stagingDir = staging_dir;
    plan.backupDir = asideFolder(context_.installDir);
    plan.pendingEnginesDir = QDir(updateWorkDir()).filePath(QStringLiteral("pending-engines"));
    plan.oldVersion = context_.currentVersion.toString();
    plan.newVersion = available_manifest_->version.toString();
    plan.newReleaseSeq = available_manifest_->releaseSeq;
    plan.installedMode = context_.installMode == InstallMode::WindowsInstalled;
    plan.verifyToken = QUuid::createUuid().toString(QUuid::Id128);
    plan.newInstalledManifestPath = staged_manifest_path;
    plan.filesToInstall = staged_files_;
    plan.filesToDelete = current_diff_->filesToDelete;
    prepared_plan_ = std::move(plan);
    return true;
}

void UpdateService::setUpdateMode(UpdateMode mode) {
    if (update_mode_ == mode) {
        return;
    }
    update_mode_ = mode;
    if (update_mode_ == UpdateMode::Manual) {
        stopBackgroundChecks();
    }
    emit changed();
}

bool UpdateService::isMajorUpdate() const {
    return available_manifest_ && isMajor(*available_manifest_);
}

bool UpdateService::isMajor(const UpdateManifest& manifest) const {
    return manifest.isMajor || manifest.version.isMajorJumpFrom(context_.currentVersion);
}

bool UpdateService::needsInstaller(const UpdateManifest& manifest) const {
    return manifest.minUpdaterProtocol > kUpdaterProtocolVersion ||
           manifest.requiresFullInstaller || context_.installMode == InstallMode::LinuxDeb ||
           context_.installMode == InstallMode::Unsupported;
}

void UpdateService::startBackgroundChecks(std::chrono::milliseconds initial_delay,
                                          std::chrono::milliseconds interval) {
    stopBackgroundChecks();
    if (context_.isolatedProfile || update_mode_ == UpdateMode::Manual ||
        context_.installMode == InstallMode::Unsupported) {
        return;
    }
    periodic_timer_->setInterval(static_cast<int>(interval.count()));
    initial_timer_->start(static_cast<int>(initial_delay.count()));
}

void UpdateService::stopBackgroundChecks() {
    initial_timer_->stop();
    periodic_timer_->stop();
}

void UpdateService::checkNow(bool user_triggered) {
    if (isBusy()) {
        return;
    }
    user_triggered_check_ = user_triggered;
    error_message_.clear();
    paused_ = false;
    min_supported_violated_ = false;
    requires_manual_update_ = false;
    setState(UpdateState::Checking);
    fetchApiRelease(user_triggered);
}

void UpdateService::downloadNow() {
    if (!available_manifest_ || requires_manual_update_) {
        return;
    }
    if (state_ == UpdateState::Downloading || state_ == UpdateState::Verifying ||
        state_ == UpdateState::Applying) {
        return;
    }
    error_message_.clear();
    downloaded_bytes_ = 0;
    speed_bytes_per_sec_ = 0;
    prepared_plan_.reset();
    prepared_plan_path_.clear();

    if (context_.installMode == InstallMode::WindowsInstalled ||
        context_.installMode == InstallMode::WindowsPortable) {
        if (!current_diff_) {
            auto diff = computeAhpackDiff(context_.installDir, *available_manifest_);
            if (!diff) {
                error_message_ = diff.error().message;
                setState(UpdateState::Error);
                emit errorOccurred(error_message_);
                return;
            }
            current_diff_ = std::move(*diff);
        }
        total_bytes_ = current_diff_->downloadBytes;
        const QString staging_dir = stagingFolder(context_.installDir);
        removeFolder(staging_dir);
        setState(UpdateState::Downloading);
        ahpack_downloader_->start(*available_manifest_, *current_diff_, staging_dir);
        return;
    }

    if (context_.installMode == InstallMode::LinuxAppImage) {
        if (!available_manifest_->appimage || !available_manifest_->appimage->isValid()) {
            error_message_ = QStringLiteral("Release manifest has no valid AppImage artifact");
            setState(UpdateState::Error);
            emit errorOccurred(error_message_);
            return;
        }
        total_bytes_ = available_manifest_->appimage->size;
        const QFileInfo exe_fi(context_.executablePath);
        const QString staged_path =
            QDir(exe_fi.absolutePath())
                .filePath(QStringLiteral(".animehub-update-%1.AppImage.new")
                              .arg(available_manifest_->version.toString()));
        setState(UpdateState::Downloading);
        zsync_downloader_->start(*available_manifest_->appimage, context_.executablePath,
                                 staged_path);
        return;
    }

    requires_manual_update_ = true;
    emit changed();
}

void UpdateService::cancelDownload() {
    if (check_request_) {
        check_request_->cancel();
    }
    if (ahpack_downloader_) {
        ahpack_downloader_->cancel();
    }
    if (zsync_downloader_) {
        zsync_downloader_->cancel();
    }
    if (state_ == UpdateState::Downloading || state_ == UpdateState::Verifying) {
        downloaded_bytes_ = 0;
        speed_bytes_per_sec_ = 0;
        setState(available_manifest_ ? UpdateState::Available : UpdateState::Idle);
    }
}

bool UpdateService::applyAndRestart(const QStringList& relaunch_args) {
    return applyPreparedUpdate(relaunch_args, true);
}

void UpdateService::leaveForLater() {
    left_for_later = true;
}

bool UpdateService::applyOnQuitIfReady(const QStringList& relaunch_args) {
    if (state_ != UpdateState::Ready || !available_manifest_) {
        return false;
    }
    // An AppImage has no updater to cut short: the file is changed here.
    if (left_for_later && context_.installMode != InstallMode::LinuxAppImage) {
        return false;
    }
    // Silent auto-apply on quit is forbidden on major jumps, non-Auto modes, isolated profiles,
    // and whenever metadata came from GitHub fallback instead of the API control plane.
    if (context_.isolatedProfile || update_mode_ != UpdateMode::Auto || isMajorUpdate() ||
        last_check_source_ != CheckSource::Api) {
        return false;
    }
    return applyPreparedUpdate(relaunch_args, false);
}

bool UpdateService::isWaiting(const QString& install_dir) {
    return QFileInfo::exists(waitingPath(install_dir));
}

std::optional<QString> UpdateService::putWaiting(const QString& install_dir,
                                                 const QString& data_dir,
                                                 const QStringList& relaunch_args) {
    InstallContext context;
    context.installDir = install_dir;
    context.dataDir = data_dir;
    context.executablePath = QCoreApplication::applicationFilePath();
    context.currentVersion =
        SemVer::parse(QCoreApplication::applicationVersion()).value_or(SemVer{});
    context.installMode = detectInstallMode(install_dir, context.executablePath);
    context.existingProfile = true;
    QNetworkAccessManager network;
    return UpdateService(network, std::move(context)).applyWaiting(relaunch_args);
}

std::optional<QString> UpdateService::applyWaiting(const QStringList& relaunch_args) {
    QFile file(waitingPath(context_.installDir));
    if (qEnvironmentVariableIsSet(kResumed) || !file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const auto envelope = file.readAll();
    file.close();
    if (const auto put = applyWaiting(envelope, relaunch_args); !put) {
        qWarning("update: what was ready is not put: %s", qPrintable(put.error().message));
        // The next check asks for it again, and no other start stops at it. In a folder that is
        // a link, it is somebody else's.
        if (isPlain(QFileInfo(updateWorkDir()).filesystemFilePath(),
                    std::filesystem::file_type::directory)) {
            removeFolder(stagingFolder(context_.installDir));
        }
        return std::nullopt;
    }
    return available_manifest_->version.toString();
}

std::expected<void, UpdateError> UpdateService::applyWaiting(const QByteArray& envelope,
                                                             const QStringList& relaunch_args) {
    const auto refused = [](const QString& why) {
        return std::unexpected(UpdateError{QStringLiteral("waiting"), why});
    };
    auto manifest = verifyAndParseManifestEnvelope(envelope, context_.keyRing, revoked_key_ids_,
                                                   platformId(), context_.urlPolicy);
    if (!manifest) {
        return std::unexpected(manifest.error());
    }
    const auto newer =
        checkUpgradeEligibility(*manifest, context_.currentVersion, effectiveInstalledReleaseSeq());
    if (!newer) {
        return std::unexpected(newer.error());
    }
    if (!*newer || failed_versions_.contains(manifest->version.toString())) {
        return refused(QStringLiteral("it is not newer, or failed before"));
    }
    if (needsInstaller(*manifest) || isMajor(*manifest)) {
        return refused(QStringLiteral("it is for the person to decide"));
    }
    auto diff = computeAhpackDiff(context_.installDir, *manifest);
    if (!diff) {
        return std::unexpected(diff.error());
    }
    if (!isPlain(QFileInfo(updateWorkDir()).filesystemFilePath(),
                 std::filesystem::file_type::directory)) {
        return refused(QStringLiteral("its folder is a link"));
    }
    auto files = wholeStaging(context_.installDir, diff->entriesToDownload);
    if (!files) {
        return std::unexpected(files.error());
    }
    staged_files_ = std::move(*files);
    available_manifest_ = std::move(*manifest);
    current_diff_ = std::move(*diff);
    if (!preparePlan()) {
        return refused(error_message_);
    }
    setState(UpdateState::Ready);
    qputenv(kResumed, "1");
    if (!applyPreparedUpdate(relaunch_args, true)) {
        qunsetenv(kResumed);
        return refused(error_message_);
    }
    return {};
}

bool UpdateService::consumePendingEnginesOnStartup() {
    const QString pending_dir = QDir(updateWorkDir()).filePath(QStringLiteral("pending-engines"));
    // Those of an update that has still to end, or to go back, are of another version than this.
    const auto open = readPlan(context_.installDir).value(QStringLiteral("newVersion")).toString();
    if (!QDir(pending_dir).exists() ||
        (!open.isEmpty() && open != context_.currentVersion.toString())) {
        return false;
    }
    const QString mpv_exe =
        QDir(context_.installDir).filePath(QStringLiteral("engines/mpv/mpv.exe"));
    const bool mpv_running = context_.hooks.isMpvRunning ? context_.hooks.isMpvRunning(mpv_exe)
                                                         : isExecutableRunningAtPath(mpv_exe);
    if (mpv_running) {
        return false;
    }

    bool all_ok = true;
    bool moved_any = false;
    QDirIterator it(pending_dir, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString src = it.next();
        const QString rel = QDir(pending_dir).relativeFilePath(src);
        if (!isSafeRelativeUpdatePath(rel)) {
            continue;
        }
        const QString dst = QDir(context_.installDir).filePath(rel);
        QDir().mkpath(QFileInfo(dst).absolutePath());
        const QString bak = dst + QStringLiteral(".bak");
        const bool had_dst = QFileInfo::exists(dst);
        if (had_dst) {
            if (QFileInfo::exists(bak)) {
                QFile::remove(bak);
            }
            if (!QFile::rename(dst, bak)) {
                all_ok = false;
                continue;
            }
        }
        bool replaced = QFile::rename(src, dst);
        if (!replaced) {
            // Cross-volume fallback: copy into place, then remove source.
            if (QFile::copy(src, dst)) {
                QFile::remove(src);
                replaced = true;
            } else {
                QFile::remove(dst);
            }
        }
        if (replaced) {
            if (had_dst) {
                QFile::remove(bak);
            }
            moved_any = true;
        } else {
            if (had_dst) {
                QFile::rename(bak, dst);
            }
            all_ok = false;
        }
    }
    if (all_ok) {
        QDir(pending_dir).removeRecursively();
    }
    return moved_any && all_ok;
}

void UpdateService::confirmPostUpdateHealthy() {
    last_applied_version_ = context_.currentVersion.toString();
    // Advance persisted anti-downgrade floor ONLY once the new version has booted healthy.
    const std::uint64_t verified_seq = std::max(
        effectiveInstalledReleaseSeq(),
        pending_release_version_ == context_.currentVersion.toString() ? pending_release_seq_
                                                                       : std::uint64_t{0});
    if (verified_seq > persisted_release_seq_) {
        persisted_release_seq_ = verified_seq;
    }
    pending_release_seq_ = 0;
    pending_release_version_.clear();
    // Clean up Linux AppImage `.prev` backup once the new version booted cleanly.
    if (context_.installMode == InstallMode::LinuxAppImage && !context_.executablePath.isEmpty()) {
        QFile::remove(context_.executablePath + QStringLiteral(".prev"));
    }
    // From here on the library changes: there is no going back, even if the updater was ended.
    QFile::remove(planPath(context_.installDir));
    // Remove temporary helper copy if left behind.
    QFile::remove(QDir(updateWorkDir()).filePath(kRunningHelper));
    if (!isEarlierCopyRunning(context_.installDir)) {
        removeEarlierCopy(context_.installDir);
    }
    savePersistentState();
    emit changed();
}

void UpdateService::ingestRollbackMarkerIfPresent() {
    const QString marker_path = QDir(updateWorkDir()).filePath(QStringLiteral("rollback.json"));
    QFile file(marker_path);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    const QJsonObject obj = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    const QString failed_ver = obj.value(QStringLiteral("failedVersion")).toString().trimmed();
    const QString reason = obj.value(QStringLiteral("reason")).toString().trimmed();
    QFile::remove(marker_path);

    if (!failed_ver.isEmpty()) {
        failed_versions_.insert(failed_ver);
        last_rollback_version_ = failed_ver;
        last_rollback_reason_ = reason;
        pending_release_seq_ = 0;
        pending_release_version_.clear();
        savePersistentState();
        emit changed();
    }
}

void UpdateService::acknowledgeLastAppliedVersion() {
    if (last_applied_version_.isEmpty()) {
        return;
    }
    last_applied_version_.clear();
    savePersistentState();
    emit changed();
}

void UpdateService::acknowledgeRollback() {
    if (last_rollback_version_.isEmpty() && last_rollback_reason_.isEmpty()) {
        return;
    }
    last_rollback_version_.clear();
    last_rollback_reason_.clear();
    savePersistentState();
    emit changed();
}

void UpdateService::markReleaseNotesSeen(const QString& up_to_version) {
    const QString raw_target =
        up_to_version.trimmed().isEmpty() ? currentVersion() : up_to_version.trimmed();
    const auto parsed_target = SemVer::parse(raw_target);
    if (!parsed_target || !parsed_target->isValid()) {
        return;
    }
    if (const auto existing = SemVer::parse(last_seen_release_version_);
        existing && existing->isValid() && *parsed_target <= *existing) {
        return;
    }
    last_seen_release_version_ = parsed_target->toString();
    savePersistentState();
    emit releaseNotesStateChanged();
    emit changed();
}

void UpdateService::setState(UpdateState next) {
    if (state_ == next) {
        return;
    }
    state_ = next;
    emit stateChanged(state_);
    emit changed();
}

void UpdateService::loadPersistentState() {
    const QString state_path = stateFilePath();
    const bool state_file_existed = !state_path.isEmpty() && QFileInfo::exists(state_path);
    if (state_file_existed) {
        QFile file(state_path);
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
            for (const QJsonValue& v : root.value(QStringLiteral("revokedKeyIds")).toArray()) {
                const QString id = v.toString().trimmed();
                if (!id.isEmpty()) {
                    revoked_key_ids_.insert(id);
                }
            }
            for (const QJsonValue& v : root.value(QStringLiteral("failedVersions")).toArray()) {
                const QString ver = v.toString().trimmed();
                if (!ver.isEmpty()) {
                    failed_versions_.insert(ver);
                }
            }
            persisted_release_seq_ = static_cast<std::uint64_t>(std::max<qint64>(
                0, root.value(QStringLiteral("installedReleaseSeq")).toInteger(0)));
            pending_release_seq_ = static_cast<std::uint64_t>(
                std::max<qint64>(0, root.value(QStringLiteral("pendingReleaseSeq")).toInteger(0)));
            pending_release_version_ =
                root.value(QStringLiteral("pendingReleaseVersion")).toString();
            if (pending_release_seq_ > 0 &&
                pending_release_version_ == context_.currentVersion.toString()) {
                persisted_release_seq_ = std::max(persisted_release_seq_, pending_release_seq_);
                pending_release_seq_ = 0;
                pending_release_version_.clear();
            }
            last_applied_version_ = root.value(QStringLiteral("lastAppliedVersion")).toString();
            last_seen_release_version_ =
                root.value(QStringLiteral("lastSeenReleaseVersion")).toString().trimmed();
            last_rollback_version_ = root.value(QStringLiteral("lastRollbackVersion")).toString();
            last_rollback_reason_ = root.value(QStringLiteral("lastRollbackReason")).toString();
            last_checked_at_ms_ = root.value(QStringLiteral("lastCheckedAtMs")).toInteger(0);
        }
    }

    if (context_.currentVersion.isValid()) {
        const bool existing_profile = context_.existingProfile || state_file_existed;
        const auto parsed_stored = SemVer::parse(last_seen_release_version_);
        const bool has_valid_stored = parsed_stored.has_value() && parsed_stored->isValid();
        QList<ReleaseNoteEntry> entries;
        if (!has_valid_stored && existing_profile) {
            entries = context_.releaseNotesResourcePath.isEmpty()
                          ? loadBundledReleaseNotes()
                          : loadBundledReleaseNotes(context_.releaseNotesResourcePath);
        }
        const QString normalized =
            normalizeInitialLastSeen(last_seen_release_version_, context_.currentVersion.toString(),
                                     existing_profile, entries);
        if (normalized != last_seen_release_version_) {
            last_seen_release_version_ = normalized;
            if (!context_.dataDir.isEmpty()) {
                savePersistentState();
            }
        }
    }
}

void UpdateService::savePersistentState() {
    if (context_.dataDir.isEmpty()) {
        return;
    }
    QDir().mkpath(context_.dataDir);
    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), 1);

    QJsonArray revoked;
    QStringList revoked_list = revoked_key_ids_.values();
    revoked_list.sort();
    for (const QString& id : revoked_list) {
        revoked.append(id);
    }
    root.insert(QStringLiteral("revokedKeyIds"), revoked);

    QJsonArray failed;
    QStringList failed_list = failed_versions_.values();
    failed_list.sort();
    for (const QString& ver : failed_list) {
        failed.append(ver);
    }
    root.insert(QStringLiteral("failedVersions"), failed);

    root.insert(QStringLiteral("installedReleaseSeq"),
                static_cast<qint64>(effectiveInstalledReleaseSeq()));
    if (pending_release_seq_ > 0 && !pending_release_version_.isEmpty()) {
        root.insert(QStringLiteral("pendingReleaseSeq"), static_cast<qint64>(pending_release_seq_));
        root.insert(QStringLiteral("pendingReleaseVersion"), pending_release_version_);
    }
    root.insert(QStringLiteral("lastAppliedVersion"), last_applied_version_);
    root.insert(QStringLiteral("lastSeenReleaseVersion"), last_seen_release_version_);
    root.insert(QStringLiteral("lastRollbackVersion"), last_rollback_version_);
    root.insert(QStringLiteral("lastRollbackReason"), last_rollback_reason_);
    root.insert(QStringLiteral("lastCheckedAtMs"), last_checked_at_ms_);

    QSaveFile out(stateFilePath());
    if (out.open(QIODevice::WriteOnly)) {
        out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        out.commit();
    }
}

std::uint64_t UpdateService::effectiveInstalledReleaseSeq() const {
    std::uint64_t seq = persisted_release_seq_;
    if (!context_.installDir.isEmpty()) {
        if (const auto installed =
                installedManifest(context_.installDir, {context_.currentVersion.toString()})) {
            seq = std::max(seq, installed->releaseSeq);
        }
    }
    return seq;
}

void UpdateService::fetchApiRelease(bool user_triggered) {
    if (!context_.apiBaseUrl.isValid()) {
        fetchGitHubFallback(user_triggered);
        return;
    }
    const QUrl endpoint = resolveApiEndpoint(
        context_.apiBaseUrl, QStringLiteral("desktop/releases/latest"), context_.channel);
    check_request_->start({endpoint}, std::nullopt, [this, user_triggered](HttpFetchResult res) {
        if (!res.ok) {
            fetchGitHubFallback(user_triggered);
            return;
        }
        auto parsed = parseApiReleaseResponse(res.body, platformId(), context_.urlPolicy);
        if (!parsed) {
            fetchGitHubFallback(user_triggered);
            return;
        }
        if (parsed->paused) {
            paused_ = true;
            QFile::remove(waitingPath(context_.installDir));
            last_check_source_ = CheckSource::Api;
            available_manifest_.reset();
            current_diff_.reset();
            last_checked_at_ms_ = QDateTime::currentMSecsSinceEpoch();
            savePersistentState();
            UpdateCheckResult out;
            out.paused = true;
            out.source = CheckSource::Api;
            out.minSupportedVersion = parsed->minSupportedVersion;
            if (parsed->minSupportedVersion &&
                context_.currentVersion < *parsed->minSupportedVersion) {
                min_supported_violated_ = true;
                out.minSupportedViolated = true;
            }
            setState(UpdateState::Idle);
            finishCheck(std::move(out));
            return;
        }
        ApiReleaseFallback fallback{
            .extraMirrors = std::move(parsed->extraAssetUrls),
            .minSupported = parsed->minSupportedVersion,
            .notes = std::move(parsed->notes),
            .releaseUrl = std::move(parsed->releaseUrl),
        };
        if (!parsed->inlineEnvelopeJson.isEmpty()) {
            processVerifiedEnvelope(parsed->inlineEnvelopeJson, CheckSource::Api, fallback,
                                    user_triggered);
            return;
        }
        fetchManifestFromUrls(parsed->manifestUrls, CheckSource::Api, std::move(fallback),
                              user_triggered);
    });
}

void UpdateService::fetchManifestFromUrls(QList<QUrl> urls, CheckSource source,
                                          ApiReleaseFallback fallback, bool user_triggered) {
    check_request_->start(
        std::move(urls), std::nullopt,
        [this, source, fallback = std::move(fallback), user_triggered](HttpFetchResult res) {
            if (!res.ok) {
                if (source == CheckSource::Api) {
                    fetchGitHubFallback(user_triggered);
                    return;
                }
                error_message_ = res.errorMessage;
                setState(user_triggered ? UpdateState::Error : UpdateState::Idle);
                UpdateCheckResult out;
                out.source = source;
                out.errorMessage = res.errorMessage;
                if (user_triggered) {
                    emit errorOccurred(error_message_);
                }
                finishCheck(std::move(out));
                return;
            }
            processVerifiedEnvelope(res.body, source, fallback, user_triggered);
        });
}

void UpdateService::fetchGitHubFallback(bool user_triggered) {
    if (!context_.githubFallbackUrl.isValid()) {
        error_message_ = QStringLiteral("No fallback release URL configured");
        setState(user_triggered ? UpdateState::Error : UpdateState::Idle);
        UpdateCheckResult out;
        out.errorMessage = error_message_;
        if (user_triggered) {
            emit errorOccurred(error_message_);
        }
        finishCheck(std::move(out));
        return;
    }
    fetchManifestFromUrls({context_.githubFallbackUrl}, CheckSource::GitHubFallback, {},
                          user_triggered);
}

void UpdateService::processVerifiedEnvelope(const QByteArray& envelope_json, CheckSource source,
                                            const ApiReleaseFallback& fallback,
                                            bool user_triggered) {
    last_check_source_ = source;
    last_checked_at_ms_ = QDateTime::currentMSecsSinceEpoch();

    auto verified = verifyAndParseManifestEnvelope(
        envelope_json, context_.keyRing, revoked_key_ids_, platformId(), context_.urlPolicy);
    if (!verified) {
        error_message_ = verified.error().message;
        savePersistentState();
        setState(user_triggered ? UpdateState::Error : UpdateState::Idle);
        UpdateCheckResult out;
        out.source = source;
        out.errorMessage = error_message_;
        if (user_triggered) {
            emit errorOccurred(error_message_);
        }
        finishCheck(std::move(out));
        return;
    }

    UpdateManifest manifest = std::move(*verified);
    if (manifest.verifiedByRecoveryKey && !manifest.revokedKeyIds.isEmpty()) {
        for (const QString& id : manifest.revokedKeyIds) {
            revoked_key_ids_.insert(id);
        }
    }
    if (manifest.notes.trimmed().isEmpty() && !fallback.notes.trimmed().isEmpty()) {
        manifest.notes = fallback.notes;
    }
    if (!manifest.releaseUrl.isValid() && fallback.releaseUrl.isValid() &&
        isAllowedUpdateUrl(fallback.releaseUrl, context_.urlPolicy)) {
        manifest.releaseUrl = fallback.releaseUrl;
    }
    if (!fallback.extraMirrors.isEmpty()) {
        mergeExtraMirrorUrls(manifest, fallback.extraMirrors, context_.urlPolicy);
    }

    UpdateCheckResult out;
    out.source = source;
    out.minSupportedVersion = fallback.minSupported;
    if (fallback.minSupported && context_.currentVersion < *fallback.minSupported) {
        min_supported_violated_ = true;
        out.minSupportedViolated = true;
    }

    auto eligible =
        checkUpgradeEligibility(manifest, context_.currentVersion, effectiveInstalledReleaseSeq());
    if (!eligible) {
        error_message_ = eligible.error().message;
        savePersistentState();
        setState(user_triggered ? UpdateState::Error : UpdateState::Idle);
        out.errorMessage = error_message_;
        if (user_triggered) {
            emit errorOccurred(error_message_);
        }
        finishCheck(std::move(out));
        return;
    }
    if (!*eligible) {
        available_manifest_.reset();
        current_diff_.reset();
        savePersistentState();
        setState(UpdateState::Idle);
        finishCheck(std::move(out));
        return;
    }

    // Anti-loop guard: never silently retry a version that already triggered a rollback.
    const QString ver_str = manifest.version.toString();
    if (!user_triggered && failed_versions_.contains(ver_str)) {
        out.skippedFailedVersion = true;
        savePersistentState();
        setState(UpdateState::Idle);
        finishCheck(std::move(out));
        return;
    }

    const bool manual_only = needsInstaller(manifest);
    requires_manual_update_ = manual_only;

    qint64 est_bytes = 0;
    if (!manual_only && (context_.installMode == InstallMode::WindowsInstalled ||
                         context_.installMode == InstallMode::WindowsPortable)) {
        auto diff = computeAhpackDiff(context_.installDir, manifest);
        if (!diff) {
            error_message_ = diff.error().message;
            savePersistentState();
            setState(user_triggered ? UpdateState::Error : UpdateState::Idle);
            out.errorMessage = error_message_;
            if (user_triggered) {
                emit errorOccurred(error_message_);
            }
            finishCheck(std::move(out));
            return;
        }
        est_bytes = diff->downloadBytes;
        current_diff_ = std::move(*diff);
    } else if (!manual_only && context_.installMode == InstallMode::LinuxAppImage &&
               manifest.appimage) {
        est_bytes = manifest.appimage->size;
    }

    available_manifest_ = manifest;
    // GitHub's says nothing of a release that was stopped: what comes from it is put by hand.
    available_envelope_ = source == CheckSource::Api ? envelope_json : QByteArray();
    total_bytes_ = est_bytes;
    downloaded_bytes_ = 0;
    speed_bytes_per_sec_ = 0;
    savePersistentState();

    out.updateAvailable = true;
    out.requiresManualUpdate = manual_only;
    out.manifest = manifest;
    out.estimatedDownloadBytes = est_bytes;

    setState(UpdateState::Available);
    finishCheck(out);

    // Silent background download ONLY in Auto mode, non-major, API source (never GitHub fallback),
    // and non-isolated profile.
    if (!user_triggered && !manual_only && !context_.isolatedProfile &&
        update_mode_ == UpdateMode::Auto && !isMajorUpdate() && source == CheckSource::Api) {
        downloadNow();
    }
}

void UpdateService::finishCheck(UpdateCheckResult result) {
    emit checkFinished(result);
    emit changed();
}

std::expected<void, UpdateError>
UpdateService::createPreUpdateSnapshots(QString& out_db_backup, QString& out_settings_backup,
                                        QString& out_state_backup) {
    if (context_.dataDir.isEmpty()) {
        return {};
    }
    const QString old_ver = context_.currentVersion.toString();
    const QString db_path = QDir(context_.dataDir).filePath(QStringLiteral("library.sqlite3"));
    if (QFileInfo::exists(db_path)) {
        const QString db_bak =
            QDir(context_.dataDir)
                .filePath(QStringLiteral("library.sqlite3.pre-update-%1.bak").arg(old_ver));
        auto snap = context_.hooks.snapshotDatabase
                        ? context_.hooks.snapshotDatabase(db_path, db_bak)
                        : defaultSnapshotDatabase(db_path, db_bak);
        if (!snap) {
            return snap;
        }
        out_db_backup = db_bak;
        pruneOldBackups(QStringLiteral("library.sqlite3.pre-update-*.bak"), kKeepPreUpdateBackups);
    }

    const QString settings_path = QDir(context_.dataDir).filePath(QStringLiteral("settings.ini"));
    if (QFileInfo::exists(settings_path)) {
        const QString settings_bak =
            QDir(context_.dataDir)
                .filePath(QStringLiteral("settings.ini.pre-update-%1.bak").arg(old_ver));
        if (!copyWhole(settings_path, settings_bak)) {
            return std::unexpected(
                UpdateError{QStringLiteral("settings_backup"),
                            QStringLiteral("Could not back up settings.ini before update")});
        }
        out_settings_backup = settings_bak;
        pruneOldBackups(QStringLiteral("settings.ini.pre-update-*.bak"), kKeepPreUpdateBackups);
    }

    const QString state_path = stateFilePath();
    if (QFileInfo::exists(state_path)) {
        const QString state_bak =
            QDir(context_.dataDir)
                .filePath(QStringLiteral("update-state.json.pre-update-%1.bak").arg(old_ver));
        if (!copyWhole(state_path, state_bak)) {
            return std::unexpected(
                UpdateError{QStringLiteral("state_backup"),
                            QStringLiteral("Could not back up update-state.json before update")});
        }
        out_state_backup = state_bak;
        pruneOldBackups(QStringLiteral("update-state.json.pre-update-*.bak"),
                        kKeepPreUpdateBackups);
    }
    return {};
}

void UpdateService::pruneOldBackups(const QString& pattern, int keep_count) const {
    QDir dir(context_.dataDir);
    const QFileInfoList files =
        dir.entryInfoList({pattern}, QDir::Files, QDir::Time); // newest first
    for (qsizetype i = keep_count; i < files.size(); ++i) {
        QFile::remove(files[i].absoluteFilePath());
    }
}

std::expected<QString, UpdateError> UpdateService::writePlanJson(const UpdatePlan& plan) const {
    QJsonObject root;
    root.insert(QStringLiteral("protocol"), plan.protocol);
    root.insert(QStringLiteral("installDir"), plan.installDir);
    root.insert(QStringLiteral("dataDir"), plan.dataDir);
    root.insert(QStringLiteral("stagingDir"), plan.stagingDir);
    root.insert(QStringLiteral("backupDir"), plan.backupDir);
    root.insert(QStringLiteral("pendingEnginesDir"), plan.pendingEnginesDir);
    root.insert(QStringLiteral("oldVersion"), plan.oldVersion);
    root.insert(QStringLiteral("newVersion"), plan.newVersion);
    root.insert(QStringLiteral("newReleaseSeq"), static_cast<qint64>(plan.newReleaseSeq));
    root.insert(QStringLiteral("installedMode"), plan.installedMode);
    root.insert(QStringLiteral("parentPid"), plan.parentPid);
    root.insert(QStringLiteral("verifyToken"), plan.verifyToken);
    root.insert(QStringLiteral("dbPath"), plan.dbPath);
    root.insert(QStringLiteral("dbBackupPath"), plan.dbBackupPath);
    root.insert(QStringLiteral("settingsPath"), plan.settingsPath);
    root.insert(QStringLiteral("settingsBackupPath"), plan.settingsBackupPath);
    root.insert(QStringLiteral("statePath"), plan.statePath);
    root.insert(QStringLiteral("stateBackupPath"), plan.stateBackupPath);
    root.insert(QStringLiteral("newInstalledManifestPath"), plan.newInstalledManifestPath);

    QJsonArray args;
    for (const QString& a : plan.relaunchArgs) {
        args.append(a);
    }
    root.insert(QStringLiteral("relaunchArgs"), args);

    QJsonArray install_arr;
    for (const auto& f : plan.filesToInstall) {
        QJsonObject obj;
        obj.insert(QStringLiteral("relativePath"), f.relativePath);
        obj.insert(QStringLiteral("stagedPath"), f.stagedPath);
        obj.insert(QStringLiteral("sha256"), QString::fromLatin1(f.sha256));
        obj.insert(QStringLiteral("size"), f.size);
        obj.insert(QStringLiteral("executable"), f.executable);
        install_arr.append(obj);
    }
    root.insert(QStringLiteral("filesToInstall"), install_arr);

    QJsonArray del_arr;
    for (const QString& p : plan.filesToDelete) {
        del_arr.append(p);
    }
    root.insert(QStringLiteral("filesToDelete"), del_arr);

    const QString plan_path = planPath(context_.installDir);
    QDir().mkpath(updateWorkDir());
    QFile::remove(QDir(updateWorkDir()).filePath(QStringLiteral("journal.json"))); // of another one
    QSaveFile out(plan_path);
    if (!out.open(QIODevice::WriteOnly)) {
        return std::unexpected(
            UpdateError{QStringLiteral("plan_write"),
                        QStringLiteral("Could not open '%1' for writing").arg(plan_path)});
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (out.write(bytes) != bytes.size() || !out.commit()) {
        return std::unexpected(UpdateError{
            QStringLiteral("plan_write"), QStringLiteral("Failed committing '%1'").arg(plan_path)});
    }
    return plan_path;
}

bool UpdateService::applyPreparedUpdate(const QStringList& relaunch_args,
                                        bool launch_restarted_app) {
    if (state_ != UpdateState::Ready || !available_manifest_) {
        return false;
    }

    if (context_.installMode == InstallMode::LinuxAppImage) {
        return applyLinuxAppImageUpdate(relaunch_args, launch_restarted_app);
    }

    if (!prepared_plan_) {
        return false;
    }
    if (isFolderTaken(context_.installDir)) { // its plan is not to be lost
        error_message_ = QStringLiteral("Another update of this folder has not ended");
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }

    setState(UpdateState::Applying);

    QString db_bak;
    QString settings_bak;
    QString state_bak;
    if (auto snapped = createPreUpdateSnapshots(db_bak, settings_bak, state_bak); !snapped) {
        error_message_ = snapped.error().message;
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }

    prepared_plan_->parentPid = context_.hooks.currentPid ? context_.hooks.currentPid()
                                                          : QCoreApplication::applicationPid();
    prepared_plan_->relaunchArgs = relaunch_args;
    prepared_plan_->dbPath = QDir(context_.dataDir).filePath(QStringLiteral("library.sqlite3"));
    prepared_plan_->dbBackupPath = db_bak;
    prepared_plan_->settingsPath = QDir(context_.dataDir).filePath(QStringLiteral("settings.ini"));
    prepared_plan_->settingsBackupPath = settings_bak;
    prepared_plan_->statePath = stateFilePath();
    prepared_plan_->stateBackupPath = state_bak;

    QString helper_to_run = context_.updaterHelperPath;
    if (QFileInfo::exists(helper_to_run)) {
        if (!readyUpdater(context_.installDir, helper_to_run,
                          updaterHash(context_.installDir, {context_.currentVersion.toString()}))) {
            error_message_ = QStringLiteral("The updater is not as it was installed");
            setState(UpdateState::Error);
            emit errorOccurred(error_message_);
            return false;
        }
        helper_to_run = QDir(updateWorkDir()).filePath(kRunningHelper);
    }

    auto plan_path = writePlanJson(*prepared_plan_);
    if (!plan_path) {
        error_message_ = plan_path.error().message;
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }
    prepared_plan_path_ = *plan_path;

    QStringList helper_args{QStringLiteral("--apply"), *plan_path};
    if (!launch_restarted_app) {
        helper_args.append(QStringLiteral("--no-relaunch"));
    }

    auto launched = context_.hooks.launchUpdater
                        ? context_.hooks.launchUpdater(helper_to_run, helper_args)
                        : defaultLaunchUpdater(helper_to_run, helper_args);
    if (!launched) {
        QFile::remove(*plan_path); // the next start would go on with it
        error_message_ = launched.error().message;
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }

    // Do NOT advance persisted_release_seq_ before the updater finishes and the new version
    // boots healthy: rolling back must never poison installedReleaseSeq with downgrade_seq.
    if (launch_restarted_app && context_.hooks.requestAppQuit) {
        context_.hooks.requestAppQuit();
    }
    return true;
}

bool UpdateService::applyLinuxAppImageUpdate(const QStringList& relaunch_args, bool relaunch) {
    if (staged_appimage_path_.isEmpty() || !QFileInfo::exists(staged_appimage_path_) ||
        context_.executablePath.isEmpty()) {
        error_message_ = QStringLiteral("Staged AppImage is missing");
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }
    setState(UpdateState::Applying);

    QString db_bak;
    QString settings_bak;
    QString state_bak;
    if (auto snapped = createPreUpdateSnapshots(db_bak, settings_bak, state_bak); !snapped) {
        error_message_ = snapped.error().message;
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }

    // Re-verify SHA-256 of staged AppImage right before atomic rename.
    if (available_manifest_->appimage) {
        const auto sha = computeFileSha256(staged_appimage_path_);
        if (!sha || *sha != available_manifest_->appimage->sha256) {
            error_message_ = QStringLiteral("Staged AppImage failed final SHA-256 verification");
            setState(UpdateState::Error);
            emit errorOccurred(error_message_);
            return false;
        }
    }

#ifndef Q_OS_WIN
    ::chmod(staged_appimage_path_.toLocal8Bit().constData(), 0755);
#endif

    const QString prev_path = context_.executablePath + QStringLiteral(".prev");
    QFile::remove(prev_path);
    if (!QFile::rename(context_.executablePath, prev_path)) {
        error_message_ = QStringLiteral("Could not move current AppImage aside for atomic swap");
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }
    if (!QFile::rename(staged_appimage_path_, context_.executablePath)) {
        // Atomic rollback of the rename itself.
        QFile::rename(prev_path, context_.executablePath);
        error_message_ = QStringLiteral("Could not rename staged AppImage into place");
        setState(UpdateState::Error);
        emit errorOccurred(error_message_);
        return false;
    }

    // Record pending seq only; persisted_release_seq_ advances once the new version actually boots
    // healthy (confirmPostUpdateHealthy / matching version on next boot).
    pending_release_seq_ = available_manifest_->releaseSeq;
    pending_release_version_ = available_manifest_->version.toString();
    if (!relaunch) {
        last_applied_version_ = available_manifest_->version.toString();
    }
    savePersistentState();

    if (relaunch) {
        QStringList args{QStringLiteral("--post-update-verify"),
                         QUuid::createUuid().toString(QUuid::Id128)};
        args.append(relaunch_args);
        auto launched = context_.hooks.launchUpdater
                            ? context_.hooks.launchUpdater(context_.executablePath, args)
                            : defaultLaunchUpdater(context_.executablePath, args);
        if (!launched) {
            // Rollback immediately if new AppImage fails to spawn without poisoning releaseSeq.
            QFile::remove(context_.executablePath);
            QFile::rename(prev_path, context_.executablePath);
            pending_release_seq_ = 0;
            pending_release_version_.clear();
            failed_versions_.insert(available_manifest_->version.toString());
            savePersistentState();
            error_message_ = launched.error().message;
            setState(UpdateState::Error);
            emit errorOccurred(error_message_);
            return false;
        }
        if (context_.hooks.requestAppQuit) {
            context_.hooks.requestAppQuit();
        }
    }
    return true;
}

QString UpdateService::updateWorkDir() const {
    return workFolder(context_.installDir);
}

QString UpdateService::stateFilePath() const {
    return QDir(context_.dataDir).filePath(QStringLiteral("update-state.json"));
}

QString UpdateService::platformId() const {
    return platformIdForMode(context_.installMode);
}

} // namespace animehub::update
