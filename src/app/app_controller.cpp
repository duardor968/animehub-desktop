#include "app_controller.h"

#include "display.h"
#include "library/work_folders.h"
#include "network/proxy_config.h"
#include "platform/installed_apps.h"
#include "platform/trash.h"
#include "shell.h"
#include "util/file_names.h"

#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMenu>
#include <QProcess>
#include <QSysInfo>
#include <QTimer>

#ifdef Q_OS_LINUX
#include <QStandardPaths>
#endif

namespace animehub::app {
namespace {

// The engines: shipped next to the executable on Windows; on Linux, the system's, as neither
// aria2 nor mpv publishes Linux builds.
QString aria2Executable(const QString& engines) {
#ifdef Q_OS_WIN
    return QDir(engines).filePath(QStringLiteral("aria2/aria2c.exe"));
#else
    Q_UNUSED(engines);
    return QStringLiteral("aria2c"); // QProcess looks it up on PATH at every start
#endif
}

QString mpvExecutable(const QString& engines) {
#ifdef Q_OS_WIN
    return QDir(engines).filePath(QStringLiteral("mpv/mpv.exe"));
#else
    Q_UNUSED(engines);
    return QStandardPaths::findExecutable(QStringLiteral("mpv"));
#endif
}

QString instanceName(const QString& data_directory) {
    const auto key = QDir::cleanPath(QDir(data_directory).absolutePath()).toLower().toUtf8();
    return QStringLiteral("animehub-") +
           QString::fromLatin1(
               QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(16));
}

const QIcon& appIcon() {
    static const QIcon kIcon(QStringLiteral(":/qt/qml/AnimeHub/assets/animehub.png"));
    return kIcon;
}

QString homepageString() {
#ifdef ANIMEHUB_HOMEPAGE_URL
    return QStringLiteral(ANIMEHUB_HOMEPAGE_URL);
#else
    return QStringLiteral("https://github.com/duardor968/animehub-desktop");
#endif
}

update::UpdateMode toCoreUpdateMode(AppSettings::UpdateMode mode) {
    switch (mode) {
    case AppSettings::UpdateMode::Auto:
        return update::UpdateMode::Auto;
    case AppSettings::UpdateMode::NotifyOnly:
        return update::UpdateMode::NotifyOnly;
    case AppSettings::UpdateMode::Manual:
        return update::UpdateMode::Manual;
    }
    return update::UpdateMode::Auto;
}

} // namespace

QString AppController::version() {
    return QStringLiteral(ANIMEHUB_VERSION);
}

QString AppController::qtVersion() {
    return QString::fromLatin1(qVersion());
}

QString AppController::platformLabel() {
#if defined(Q_OS_WIN)
    const auto os = QStringLiteral("Windows");
#elif defined(Q_OS_LINUX)
    const auto os = QStringLiteral("Linux");
#elif defined(Q_OS_MACOS)
    const auto os = QStringLiteral("macOS");
#else
    const auto os = QSysInfo::kernelType();
#endif
    const auto cpu = QSysInfo::buildCpuArchitecture();
    if (cpu == u"x86_64") {
        return os + QStringLiteral(" x64");
    }
    if (cpu == u"arm64") {
        return os + QStringLiteral(" ARM64");
    }
    return cpu.isEmpty() ? os : os + QLatin1Char(' ') + cpu;
}

QString AppController::aria2Version() {
#ifdef ANIMEHUB_ARIA2_VERSION
    return QStringLiteral(ANIMEHUB_ARIA2_VERSION);
#else
    return {};
#endif
}

QString AppController::mpvVersion() {
#ifdef ANIMEHUB_MPV_VERSION
    return QStringLiteral(ANIMEHUB_MPV_VERSION);
#else
    return {};
#endif
}

QString AppController::sqliteVersion() const {
    return sqlite_version_.isEmpty() ? QStringLiteral("3") : sqlite_version_;
}

QUrl AppController::homepageUrl() {
    return QUrl(homepageString());
}

QUrl AppController::releasesUrl() {
    return QUrl(homepageString() + QStringLiteral("/releases/tag/v") + version());
}

QUrl AppController::issuesUrl() {
    return QUrl(homepageString() + QStringLiteral("/issues"));
}

AppController::AppController(AppPaths paths, QObject* parent)
    : QObject(parent), paths_(std::move(paths)) {
    QDir().mkpath(paths_.data);
    const QString settings_path = QDir(paths_.data).filePath(QStringLiteral("settings.ini"));
    const QString db_path = QDir(paths_.data).filePath(QStringLiteral("library.sqlite3"));
    // Settings alone are no earlier version's: every one of them left a library too.
    const bool existing_profile = QFileInfo::exists(db_path);
    settings_ = std::make_unique<AppSettings>(settings_path, paths_.downloads);
    settings_->setIsolated(paths_.isolated);
    auto database = storage::Database::open(db_path);
    if (!database) {
        qWarning("database open: %s", qPrintable(database.error().message));
        problem_ = QStringLiteral("No se pudo abrir la biblioteca: ") +
                   display::storageError(database.error().message);
        return;
    }
    database_ = std::move(*database);
    if (auto ver = database_->run(QStringLiteral("SELECT sqlite_version()")); ver && ver->next()) {
        sqlite_version_ = ver->value(0).toString().trimmed();
    }
    library_repository_ = std::make_unique<library::LibraryRepository>(*database_);
    download_repository_ = std::make_unique<downloads::DownloadRepository>(*database_);
    if (paths_.isolated && paths_.transfers) {
        const auto tasks = download_repository_->all();
        const auto root = QDir::cleanPath(QDir(paths_.data).absolutePath()) + u'/';
        if (!tasks || std::ranges::any_of(*tasks, [&root](const downloads::Task& task) {
                return !QDir::cleanPath(QFileInfo(task.targetPath).absoluteFilePath())
                            .startsWith(root, Qt::CaseInsensitive);
            })) {
            problem_ = QStringLiteral("El perfil de prueba contiene destinos externos. Usa un "
                                      "perfil limpio para habilitar transferencias.");
            return;
        }
    }

    api::ApiClient::Options api_options;
    api_options.cacheDirectory = QDir(paths_.data).filePath(QStringLiteral("cache/api"));
    api_options.userAgent = "AnimeHub-Desktop/" + version().toLatin1();
    if (const auto base = qEnvironmentVariable("ANIMEHUB_API_URL"); !base.isEmpty()) {
        api_options.baseUrl = QUrl(base);
    }
    if (!paths_.apiBase.isEmpty())
        api_options.baseUrl = paths_.apiBase;
    proxy_view_ =
        std::make_unique<ProxyView>(*settings_, paths_.data, paths_.isolated, api_options.baseUrl);
    network::applyProxy(network_, proxy_view_->currentConfig(), proxy_view_->currentPassword());
    api_ = std::make_unique<api::ApiClient>(network_, api_options);
    library_ = std::make_unique<library::LibraryService>(
        *library_repository_, *api_, nullptr,
        [this](const QString& path) -> std::optional<QString> {
            if (paths_.isolated)
                return std::nullopt;
            return platform::moveToTrash(path);
        },
        [this](const QString& source, const QString& destination) {
            return !paths_.isolated && platform::restoreFromTrash(source, destination);
        });
    last_include_spinoffs_ = settings_->includeSpinOffs();
    last_include_alternatives_ = settings_->includeAlternatives();
    library_->setRelationPolicy({.includeSpinOffs = last_include_spinoffs_,
                                 .includeAlternatives = last_include_alternatives_});

    aria2_ =
        std::make_unique<downloads::Aria2>(aria2Executable(paths_.engines), api_options.userAgent);
    aria2_->setProxy(proxy_view_->currentConfig(), proxy_view_->currentPassword());
    connect(proxy_view_.get(), &ProxyView::proxyApplied, this,
            [this](const network::ProxyConfig& config, const QString& password) {
                network::applyProxy(network_, config, password);
                aria2_->setProxy(config, password);
            });
    const auto applyLimit = [this] {
        aria2_->setSpeedLimit(
            settings_->nativeLimitEnabled() ? settings_->nativeLimitKBps() * 1000LL : 0);
    };
    applyLimit();
    connect(settings_.get(), &AppSettings::speedLimitChanged, this, applyLimit);
    connect(aria2_.get(), &downloads::Aria2::speedLimitFailed, this, [this](const QString& error) {
        qWarning("aria2 speed limit: %s", qPrintable(error));
        emit message(display::speedLimitError(error), true);
    });
    connect(aria2_.get(), &downloads::Aria2::proxyFailed, this, [this](const QString& error) {
        qWarning("aria2 proxy: %s", qPrintable(error));
        emit message(QStringLiteral("No se pudo aplicar el proxy en aria2."), true);
    });
    mega_ = std::make_unique<downloads::mega::Api>(network_);
    pixeldrain_ = std::make_unique<downloads::pixeldrain::Api>(network_);
    myjd_ = std::make_unique<downloads::myjd::Client>(network_);
    // One saved account per data folder, so test profiles never touch the real one.
    const auto credential = QStringLiteral("AnimeHub/MyJDownloader/") + instanceName(paths_.data);
    jdownloader_view_ = std::make_unique<JDownloaderView>(
        *settings_, *myjd_, credential,
        JDownloaderView::System{
            .findExecutable =
                [this] {
                    return paths_.detectJDownloader ? platform::jdownloaderExecutable() : QString();
                },
            // A test or smoke profile never starts the user's JDownloader nor their browser.
            .start =
                [this](const QString& program) {
                    return !paths_.isolated && !paths_.smoke &&
                           QProcess::startDetached(program, {});
                },
            .openUrl =
                [this](const QUrl& url) {
                    if (!paths_.isolated && !paths_.smoke)
                        QDesktopServices::openUrl(url);
                }});
    downloads_ = std::make_unique<downloads::DownloadManager>(
        downloads::DownloadManager::Services{
            *api_, *aria2_, *mega_, *pixeldrain_, *download_repository_, *library_repository_,
            myjd_.get(),
            // JDownloader opens in the tray ("-minimize") only when a hand-over finds it closed.
            [this] {
                if (paths_.isolated || paths_.smoke)
                    return false; // a test or smoke profile never starts the user's JDownloader
                auto executable = settings_->jdExecutable();
                if (!QFileInfo(executable).isFile())
                    executable = platform::jdownloaderExecutable();
                return !executable.isEmpty() &&
                       QProcess::startDetached(executable, {QStringLiteral("-minimize")},
                                               QFileInfo(executable).absolutePath());
            }},
        [this] { return settings_->downloads(); });
    connect(downloads_.get(), &downloads::DownloadManager::saveFailed, this, [this] {
        emit message(QStringLiteral("No se pudo guardar la cola de descargas."), true);
    });
    last_max_concurrent_ = settings_->maxConcurrent();
    connect(settings_.get(), &AppSettings::maxConcurrentChanged, this, [this] {
        const int next_concurrent = settings_->maxConcurrent();
        if (next_concurrent != last_max_concurrent_) {
            last_max_concurrent_ = next_concurrent;
            downloads_->reconcileConcurrency();
        }
    });
    remote_service_ = std::make_unique<remote::RemoteService>(
        network_, api_options.baseUrl, paths_.data,
        [this](const QString& slug, std::function<void(remote::Readiness)> done) {
            // A profile without transfers would accept requests it can never queue.
            if (!paths_.transfers) {
                done(remote::Readiness::Never);
                return;
            }
            remote::rememberAnime(*api_, *library_, slug, this, std::move(done));
        },
        [this](const remote::Submission& submission) {
            if (!paths_.transfers)
                return false;
            auto fixed = settings_->downloads();
            fixed.audio = submission.profile.audio == u"dub" ? api::Audio::Dub : api::Audio::Sub;
            fixed.directory = submission.profile.destination;
            fixed.engine = submission.profile.engine == u"direct"
                               ? downloads::DownloadEngine::Native
                           : submission.profile.connection == u"cloud"
                               ? downloads::DownloadEngine::JDownloaderCloud
                               : downloads::DownloadEngine::JDownloaderLocal;
            if (fixed.engine == downloads::DownloadEngine::JDownloaderLocal)
                fixed.jdEndpoint = QUrl(submission.profile.connection);
            fixed.jdDeviceId = submission.profile.device;
            // The request was accepted once its anime was saved (rememberAnime): its title
            // names the files, and the library can record them. Sent from the web, it joins the
            // library once queued, as "Descargar" on its page does; a refused one leaves it out.
            const auto anime = library_repository_->anime(submission.animeSlug);
            if (!anime || !*anime)
                return false;
            if (!downloads_->enqueueMany(submission.animeSlug, submission.episodes, (*anime)->title,
                                         downloads::TaskOrigin::Manual, submission.requestId,
                                         fixed))
                return false;
            return (*anime)->inLibrary || library_->add(**anime).has_value();
        });
    if (paths_.isolated)
        remote_service_->keepCredentialsInProfile();
    remote_view_ = std::make_unique<RemoteView>(*remote_service_);
    publishRemoteProfiles();
    // What the remote profile is made of: the engine, its connection, the folder and the audio.
    for (const auto signal :
         {&AppSettings::downloadDirectoryChanged, &AppSettings::dubbedChanged,
          &AppSettings::jdownloaderChanged, &AppSettings::jdownloaderDeviceChanged}) {
        connect(settings_.get(), signal, this, &AppController::publishRemoteProfiles);
    }
    player_ = std::make_unique<playback::Player>(
        *library_repository_,
        [this] {
            return playback::PlayerSettings{
                .kind = settings_->playerKind(),
                .mpvExecutable = mpvExecutable(paths_.engines),
                .configDirectory = QDir(paths_.data).filePath(QStringLiteral("mpv")),
                // Shipped next to the executable, so an update of the app updates it.
                .profileDirectory = QDir(paths_.engines).filePath(QStringLiteral("mpv-profile")),
#ifdef Q_OS_LINUX
                // The system's mpv may be 0.37 (Ubuntu 24.04). Only it may keep its user's setup;
                // the bundled one is AnimeHub's.
                .profileAsConfigDirectory = true,
                .userMpvConfig = settings_->userMpvConfig(),
#endif
                .episodeLabel = display::episode,
                .potPlayerExecutable = platform::potPlayerExecutable(),
                .potPlayer = playback::platformPotPlayer(),
                .systemApplication = platform::defaultApplication};
        },
        [this](const QString& path) {
            return !paths_.isolated && !paths_.smoke && shell::open(path);
        });
    connect(player_.get(), &playback::Player::progressChanged, library_.get(),
            &library::LibraryService::announce);

    const Services::Shell anime_shell{.open =
                                          [this](const QString& path) {
                                              if (!paths_.isolated && !paths_.smoke) {
                                                  shell::open(path);
                                              }
                                          },
                                      .reveal =
                                          [this](const QString& path) {
                                              if (!paths_.isolated && !paths_.smoke) {
                                                  shell::reveal(path);
                                              }
                                          },
                                      .openUrl =
                                          [this](const QUrl& url) {
                                              if (!paths_.isolated && !paths_.smoke) {
                                                  QDesktopServices::openUrl(url);
                                              }
                                          }};
    library_model_ = std::make_unique<LibraryModel>(*library_, *downloads_, *api_);
    const Services services{*api_,      *library_,   *downloads_,         *player_,
                            *settings_, anime_shell, library_model_.get()};
    catalog_view_ = std::make_unique<CatalogView>(*api_, *library_model_);
    downloads_view_ = std::make_unique<DownloadsView>(
        *downloads_, *library_, *player_, *settings_, nullptr,
        DownloadsView::Shell{.open =
                                 [this](const QString& path) {
                                     if (!paths_.isolated && !paths_.smoke) {
                                         shell::open(path);
                                     }
                                 },
                             .reveal =
                                 [this](const QString& path) {
                                     if (!paths_.isolated && !paths_.smoke) {
                                         shell::reveal(path);
                                     }
                                 }});
    connect(downloads_view_.get(), &DownloadsView::windowShownChanged, this,
            [this] { library_model_->setWindowShown(downloads_view_->windowShown()); });
    connect(jdownloader_view_.get(), &JDownloaderView::connectionReady, downloads_view_.get(),
            &DownloadsView::retryWithJdownloader);
    library_anime_ = std::make_unique<AnimeView>(services);
    catalog_anime_ = std::make_unique<AnimeView>(services);

    update::InstallContext update_ctx;
    update_ctx.installDir = QCoreApplication::applicationDirPath();
    update_ctx.dataDir = paths_.data;
#ifdef Q_OS_LINUX
    const auto appimage_env = qEnvironmentVariable("APPIMAGE");
    update_ctx.executablePath =
        !appimage_env.isEmpty() ? appimage_env : QCoreApplication::applicationFilePath();
#else
    const QString appimage_env;
    update_ctx.executablePath = QCoreApplication::applicationFilePath();
#endif
    update_ctx.currentVersion = update::SemVer::parse(version()).value_or(update::SemVer{0, 6, 0});
    update_ctx.installMode = update::UpdateService::detectInstallMode(
        update_ctx.installDir, update_ctx.executablePath, appimage_env);
    update_ctx.apiBaseUrl = api_options.baseUrl;
    update_ctx.isolatedProfile = paths_.isolated || paths_.smoke;
    update_ctx.existingProfile = existing_profile;
    update_ctx.hooks.requestAppQuit = [this] { quit(); };

    update_service_ = std::make_unique<update::UpdateService>(network_, std::move(update_ctx));
    update_service_->setUpdateMode(toCoreUpdateMode(settings_->updateMode()));
    update_view_ = std::make_unique<UpdateView>(
        *update_service_, *settings_,
        [this](const QUrl& url) {
            if (!paths_.isolated && !paths_.smoke) {
                QDesktopServices::openUrl(url);
            }
        },
        [this] { return downloads_view_ ? downloads_view_->activeTaskCount() : 0; });
    connect(downloads_view_.get(), &DownloadsView::barChanged, update_view_.get(),
            &UpdateView::notifyActiveDownloadsChanged);
    connect(settings_.get(), &AppSettings::updateModeChanged, this, [this] {
        const auto prev_mode = update_service_->updateMode();
        const auto next_mode = toCoreUpdateMode(settings_->updateMode());
        update_service_->setUpdateMode(next_mode);
        if (prev_mode == update::UpdateMode::Manual && next_mode != update::UpdateMode::Manual &&
            !paths_.isolated && !paths_.smoke) {
            update_service_->startBackgroundChecks();
        }
    });
    connect(settings_.get(), &AppSettings::relationPolicyChanged, this, [this] {
        const bool next_spinoffs = settings_->includeSpinOffs();
        const bool next_alternatives = settings_->includeAlternatives();
        if (next_spinoffs != last_include_spinoffs_ ||
            next_alternatives != last_include_alternatives_) {
            const bool expanded = (next_spinoffs && !last_include_spinoffs_) ||
                                  (next_alternatives && !last_include_alternatives_);
            last_include_spinoffs_ = next_spinoffs;
            last_include_alternatives_ = next_alternatives;
            library_->setRelationPolicy(
                {.includeSpinOffs = next_spinoffs, .includeAlternatives = next_alternatives});
            if (expanded && !paths_.smoke && paths_.transfers) {
                library_->rescanForNewRelations();
            }
        }
    });

    setupNotices();
    connect(library_.get(), &library::LibraryService::newEpisodes, this,
            &AppController::notifyNewEpisodes);
    connect(library_.get(), &library::LibraryService::newFranchiseMembers, notices_.get(),
            &Notices::animeAdded);
    connect(downloads_.get(), &downloads::DownloadManager::taskCompleted, this, [this](qint64 id) {
        if (const auto task = downloads_->task(id)) {
            library_->announce(task->slug);
            notices_->downloadCompleted(*task);
        }
    });
    connect(downloads_.get(), &downloads::DownloadManager::taskFailed, this, [this](qint64 id) {
        if (const auto task = downloads_->task(id)) {
            notices_->downloadFailed(*task);
        }
    });
    for (const auto signal :
         {&downloads::DownloadManager::taskChanged, &downloads::DownloadManager::taskRemoved}) {
        connect(downloads_.get(), signal, notices_.get(), &Notices::downloadsChanged);
    }
    for (const auto signal : {&downloads::DownloadManager::queueStateChanged,
                              &downloads::DownloadManager::scheduleStateChanged}) {
        connect(downloads_.get(), signal, notices_.get(), &Notices::downloadsChanged);
    }
    connect(update_service_.get(), &update::UpdateService::stateChanged, this,
            &AppController::notifyUpdate);
#ifdef Q_OS_LINUX
    // Without the system's aria2, MEGA, Pixeldrain and transfer.it downloads wait in the queue
    // until it is installed.
    connect(downloads_.get(), &downloads::DownloadManager::taskAdded, this, [this](qint64 id) {
        const auto task = downloads_->task(id);
        if (task && task->engine == downloads::DownloadEngine::Native &&
            QStandardPaths::findExecutable(QStringLiteral("aria2c")).isEmpty()) {
            emit message(
                QStringLiteral(
                    "Instala el paquete aria2 para descargar de MEGA, Pixeldrain y transfer.it."),
                true);
        }
    });
#endif
}

AppController::~AppController() {
    if (tray_) {
        tray_->hide();
    }
}

void AppController::start() {
    if (!ready()) {
        return;
    }
    if (!paths_.smoke) {
        api::ResponseCache::pruneAsync(QDir(paths_.data).filePath(QStringLiteral("cache/api")),
                                       std::chrono::hours(24 * 30));
    }
    if (!paths_.smoke && paths_.transfers) {
        // Before the queue starts: folders named by slug take their work's title. A test profile
        // only renames inside itself.
        const auto directory = settings_->downloadDirectory();
        if (!paths_.isolated || util::isInside(directory, paths_.data)) {
            const auto renamed = library::migrateWorkFolders(*database_, directory);
            if (!renamed)
                qWarning("work folders: %s", qPrintable(renamed.error().message));
            else
                for (const auto& skip : renamed->skipped)
                    qWarning("work folder %s kept: %s", qPrintable(skip.folder),
                             qPrintable(skip.reason));
        }
        library_->verifyFilesAsync();
        library_->startWatching(std::chrono::milliseconds(2000));
    }
    downloads_->setQueueRunning(settings_->queueRunning());
    connect(downloads_.get(), &downloads::DownloadManager::queueStateChanged, this,
            [this] { settings_->setQueueRunning(downloads_->queueRunning()); });
    downloads_->start(paths_.transfers);
    if (!paths_.smoke)
        jdownloader_view_->start();
    library_model_->start();
    // Also in a capture: a profile with its own device credential shows Dispositivos vinculados
    // as the API has it; one without stays off the network.
    remote_service_->start();
    if (!paths_.smoke) {
        setupTray();
        // A file, as the system reads it: its settings and lists show it beside the name.
        const auto icon = QDir(paths_.data).filePath(QStringLiteral("notification-icon.png"));
        if (!QFile::exists(icon) &&
            QFile::copy(QStringLiteral(":/qt/qml/AnimeHub/assets/animehub.png"), icon)) {
            // A resource is read-only and its copy would be too.
            QFile::setPermissions(icon, QFile::ReadOwner | QFile::WriteOwner);
        }
        notifier_ = platform::systemNotifier({.icon = icon, .isolated = paths_.isolated});
        if (tray_) {
            tray_notifier_ = std::make_unique<TrayNotifier>(*tray_, appIcon());
        }
        for (platform::Notifier* notifier :
             {notifier_.get(), static_cast<platform::Notifier*>(tray_notifier_.get())}) {
            if (notifier) {
                connect(notifier, &platform::Notifier::activated, this, &AppController::openNotice);
            }
        }
        connect(qApp, &QGuiApplication::applicationStateChanged, this,
                &AppController::withdrawSeen);
        connect(settings_.get(), &AppSettings::notificationsChanged, this, [this] {
            if (tray_notifier_ && !settings_->notifications()) {
                tray_notifier_->clear();
            }
        });
        if (paths_.fromNotice) {
            // Windows says what was clicked right after the start. Without it, the window.
            QTimer::singleShot(std::chrono::seconds(10), this, [this] {
                if (!notice_opened_) {
                    emit showRequested();
                }
            });
        }
    }
    if (!paths_.smoke && !paths_.isolated && update_service_) {
        update_service_->consumePendingEnginesOnStartup();
        if (settings_->updateMode() != AppSettings::UpdateMode::Manual) {
            update_service_->startBackgroundChecks();
        }
    }
    if (!paths_.smoke && update_service_) {
        if (!paths_.postUpdateVerifyToken.isEmpty()) {
            update_service_->confirmPostUpdateHealthy(paths_.postUpdateVerifyToken);
        }
        if (update_service_->lastAppliedVersion() == version()) {
            const QString applied = version();
            update_service_->acknowledgeLastAppliedVersion();
            QMetaObject::invokeMethod(
                this, [this, applied] { emit postUpdateReady(applied); }, Qt::QueuedConnection);
        }
        if (!update_service_->lastRollbackVersion().isEmpty()) {
            const QString failed = update_service_->lastRollbackVersion();
            update_service_->acknowledgeRollback();
            QMetaObject::invokeMethod(
                this,
                [this, failed] {
                    emit message(QStringLiteral("No se pudo iniciar la versión %1; se restauró %2")
                                     .arg(failed, version()),
                                 true);
                },
                Qt::QueuedConnection);
        }
    }
}

void AppController::publishRemoteProfiles() {
    const auto config = settings_->downloads();
    const bool jd = config.engine != downloads::DownloadEngine::Native;
    const QString connection = !jd ? QString()
                               : config.engine == downloads::DownloadEngine::JDownloaderCloud
                                   ? QStringLiteral("cloud")
                                   : config.jdEndpoint.toString();
    const QString device = jd ? config.jdDeviceId : QString();
    const auto audio =
        config.audio == api::Audio::Dub ? QStringLiteral("dub") : QStringLiteral("sub");
    // As Ajustes names the engines. The label is part of the identity: a new one is a new
    // revision, which the API takes in place of the old.
    const auto label = jd ? QStringLiteral("JDownloader") : QStringLiteral("AnimeHub");
    const QJsonArray identity{jd, config.directory, connection, device, audio, label};
    const auto fingerprint =
        QCryptographicHash::hash(QJsonDocument(identity).toJson(QJsonDocument::Compact),
                                 QCryptographicHash::Sha256)
            .toHex();
    const int revision = settings_->remoteProfileRevision(fingerprint);
    remote_service_->setProfiles(revision,
                                 {{QStringLiteral("default"), label,
                                   jd ? QStringLiteral("jdownloader") : QStringLiteral("direct"),
                                   config.directory, connection, device, true, audio}});
}

bool AppController::handOffToRunningInstance(const QString& data_directory, bool show) {
    QLocalSocket socket;
    socket.connectToServer(instanceName(data_directory));
    if (!socket.waitForConnected(500)) {
        return false;
    }
    if (show) {
        socket.write("show\n");
        socket.waitForBytesWritten(500);
    }
    return true;
}

bool AppController::handOffQuitToRunningInstance(const QString& data_directory) {
    QLocalSocket socket;
    socket.connectToServer(instanceName(data_directory));
    if (!socket.waitForConnected(500)) {
        return false;
    }
    socket.write("quit\n");
    socket.waitForBytesWritten(500);
    socket.waitForDisconnected(1000);
    return true;
}

void AppController::listenForOtherInstances(const QString& data_directory) {
    const auto name = instanceName(data_directory);
    QLocalServer::removeServer(name); // a crashed instance may have left its name behind
    instance_server_.setSocketOptions(QLocalServer::UserAccessOption);
    if (!instance_server_.listen(name)) {
        return;
    }
    // Another start says "show"; `--quit` says "quit"; a tray start only checks this one is here.
    connect(&instance_server_, &QLocalServer::newConnection, this, [this] {
        while (auto* socket = instance_server_.nextPendingConnection()) {
            const auto read = [this, socket] {
                const auto payload = socket->readAll();
                if (payload.contains("quit")) {
                    quit();
                } else if (payload.contains("show")) {
                    emit showRequested();
                }
            };
            connect(socket, &QLocalSocket::readyRead, this, read);
            // A start that wrote and quit at once may only be read as it goes.
            connect(socket, &QLocalSocket::disconnected, this, read);
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        }
    });
}

void AppController::setupTray() {
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        return;
    }
    tray_menu_ = std::make_unique<QMenu>();
    tray_menu_->setDefaultAction(tray_menu_->addAction(QStringLiteral("Abrir AnimeHub"), this,
                                                       &AppController::showRequested));
    // Matches the Downloads page's queue switch: pausing stops active normal transfers and
    // prevents new normal starts while keeping forced downloads running, persisted in settings.
    const bool initially_running = downloads_view_->queueRunning();
    auto* pause = tray_menu_->addAction(initially_running ? QStringLiteral("Pausar cola")
                                                          : QStringLiteral("Reanudar cola"));
    pause->setEnabled(paths_.transfers);
    connect(pause, &QAction::triggered, this, [this] {
        if (downloads_view_->queueRunning()) {
            downloads_view_->pauseQueue();
        } else {
            downloads_view_->toggleQueueRunning();
        }
    });
    auto* update_action = tray_menu_->addAction(QString());
    update_action->setVisible(false);
    connect(update_action, &QAction::triggered, this, &AppController::applyUpdate);
    connect(tray_menu_.get(), &QMenu::aboutToShow, this, [this, pause, update_action] {
        const bool running = downloads_view_->queueRunning();
        pause->setText(running ? QStringLiteral("Pausar cola") : QStringLiteral("Reanudar cola"));
        pause->setEnabled(paths_.transfers);
        const bool ready = update_service_ && update_service_->isReadyToApply() &&
                           !update_service_->availableVersion().isEmpty();
        update_action->setVisible(ready);
        if (ready) {
            update_action->setText(
                QStringLiteral("Actualizar a %1").arg(update_service_->availableVersion()));
        }
    });
    tray_menu_->addSeparator();
    tray_menu_->addAction(QStringLiteral("Salir"), this, &AppController::quit);

    tray_ = std::make_unique<QSystemTrayIcon>(appIcon());
    tray_->setToolTip(QStringLiteral("AnimeHub"));
    tray_->setContextMenu(tray_menu_.get());
    connect(tray_.get(), &QSystemTrayIcon::activated, this,
            [this](QSystemTrayIcon::ActivationReason reason) {
                if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
                    emit showRequested();
                }
            });
    tray_->show();
}

void AppController::setupNotices() {
    const QDir cache(QDir(paths_.data).filePath(QStringLiteral("cache")));
    posters_ = std::make_unique<NoticePosters>(network_, cache.filePath(QStringLiteral("images")),
                                               cache.filePath(QStringLiteral("notices")));
    const auto downloading = [this](const QString& slug) {
        using downloads::TaskState;
        const bool starts = downloads_->queueRunning() && downloads_->scheduleAllowsNormal();
        return std::ranges::any_of(downloads_->tasks(), [&](const downloads::Task& task) {
            return task.slug == slug &&
                   (task.state == TaskState::Resolving || task.state == TaskState::Downloading ||
                    task.state == TaskState::Verifying ||
                    (task.state == TaskState::Queued && (starts || task.forced)));
        });
    };
    notices_ = std::make_unique<Notices>(Notices::Sources{
        .library = *library_repository_,
        .downloading = downloading,
        .screen =
            [this] {
                return Notices::Screen{.active = QGuiApplication::applicationState() ==
                                                 Qt::ApplicationActive,
                                       .place = place_};
            },
        .poster =
            [this](const QUrl& url, std::function<void(const QString&)> done) {
                posters_->fetch(url, std::move(done));
            },
        .show =
            [this](const platform::Notice& notice) {
                if (settings_->notifications()) {
                    show(notice);
                }
            }});
}

void AppController::show(const platform::Notice& notice) {
    if (quitting_ || (notifier_ && notifier_->show(notice))) {
        return;
    }
    if (tray_notifier_) {
        tray_notifier_->show(notice);
    }
}

void AppController::setPlace(const QString& place) {
    if (place_ == place) {
        return;
    }
    place_ = place;
    emit placeChanged();
    withdrawSeen();
}

void AppController::withdrawSeen() {
    if (!notifier_ || QGuiApplication::applicationState() != Qt::ApplicationActive) {
        return;
    }
    for (const auto& tag : Notices::toldBy(place_)) {
        notifier_->withdraw(tag);
    }
}

void AppController::notifyNewEpisodes(const QString& slug, const QList<double>& numbers) {
    const auto entry = library_repository_->entry(slug);
    if (!entry || !*entry || numbers.isEmpty()) {
        return;
    }
    const auto& anime = **entry;
    bool automatic = anime.autoDownload;
    if (anime.autoDownload) {
        for (const auto number : numbers) {
            if (const auto queued = downloads_->enqueue(slug, number, anime.title,
                                                        downloads::TaskOrigin::Automatic);
                !queued) {
                qWarning("auto download: %s", qPrintable(queued.error()));
                automatic = false; // the notice offers to download them instead
            }
        }
    }
    if (anime.notify) {
        notices_->episodesOut(slug, numbers, automatic);
    }
}

// Once for each version: it stays ready, or available, over every later start.
void AppController::notifyUpdate() {
    using update::UpdateState;
    const auto state = update_service_->state();
    const auto version = update_service_->availableVersion();
    if (version.isEmpty() || (state != UpdateState::Ready && state != UpdateState::Available)) {
        return;
    }
    const auto mode = settings_->updateMode();
    const bool ready = state == UpdateState::Ready;
    const bool by_hand = update_service_->requiresManualUpdate();
    // An available one goes on by itself, unless it needs the person.
    if (!ready && (mode == AppSettings::UpdateMode::Manual ||
                   (mode == AppSettings::UpdateMode::Auto && !by_hand &&
                    !update_service_->isMajorUpdate()))) {
        return;
    }
    const auto key = QStringLiteral("notifiedUpdate");
    const auto told = version + (ready ? QStringLiteral("/ready") : QStringLiteral("/available"));
    if (settings_->value(key).toString() == told) {
        return;
    }
    settings_->setValue(key, told);
    if (ready) {
        notices_->updateReady(
            version, mode == AppSettings::UpdateMode::Auto && !update_service_->isMajorUpdate() &&
                         update_service_->lastCheckSource() == update::CheckSource::Api);
    } else {
        notices_->updateAvailable(version, by_hand || update_service_->isMajorUpdate());
    }
}

void AppController::applyUpdate() {
    if (!update_service_->isReadyToApply()) {
        return;
    }
    if (downloads_view_->activeTaskCount() > 0) {
        emit showRequested();
        update_view_->requestRestartConfirmation();
    } else {
        update_view_->applyAndRestart();
    }
}

void AppController::openNotice(const QString& text) {
    using Kind = NoticeTarget::Kind;
    if (quitting_) {
        return;
    }
    notice_opened_ = true;
    const auto target = NoticeTarget::parse(text).value_or(NoticeTarget{});
    const auto open_page = [this](int page) {
        emit showRequested();
        emit pageRequested(page);
    };
    const auto open_anime = [this](const QString& slug) {
        emit showRequested();
        emit animeRequested(slug);
    };
    const auto open_about = [this] {
        emit showRequested();
        emit update_view_->openAboutRequested();
    };
    switch (target.kind) {
    case Kind::Window:
        emit showRequested();
        return;
    case Kind::Anime:
        open_anime(target.items.first().slug);
        return;
    case Kind::Library:
        open_page(0);
        return;
    case Kind::Downloads:
        open_page(3);
        return;
    case Kind::About:
        open_about();
        return;
    case Kind::Play:
        playFromNotice(target.items.first().slug, target.items.first().numbers.first());
        return;
    case Kind::Download:
        downloadFromNotice(target.items);
        return;
    case Kind::Reveal: {
        const auto& item = target.items.first();
        const auto episode = library_repository_->episode(item.slug, item.numbers.first());
        if (!episode || !*episode || !QFile::exists((*episode)->filePath)) {
            open_anime(item.slug); // the file is gone: its page says what there is
        } else if (!paths_.isolated) {
            shell::reveal((*episode)->filePath);
        }
        return;
    }
    case Kind::Folder:
        openDownloadFolder();
        return;
    case Kind::Retry:
        for (const auto& item : target.items) {
            downloads_->retryFailed(item.slug);
        }
        return;
    case Kind::ApplyUpdate:
        // Closed since, AnimeHub has to look for it again.
        if (update_service_->isReadyToApply()) {
            applyUpdate();
        } else {
            open_about();
        }
        return;
    case Kind::DownloadUpdate:
        if (update_service_->state() == update::UpdateState::Available) {
            update_view_->downloadNow();
        } else {
            open_about();
        }
        return;
    }
}

void AppController::playFromNotice(const QString& slug, double number) {
    const auto entry = library_repository_->entry(slug);
    const auto episode = library_repository_->episode(slug, number);
    QString problem;
    if (entry && *entry && episode && *episode && !(*episode)->filePath.isEmpty()) {
        const auto started = play(**entry, **episode);
        if (started) {
            return;
        }
        problem = display::storageError(started.error());
    }
    emit showRequested();
    emit animeRequested(slug);
    if (!problem.isEmpty()) {
        emit message(problem, true);
    }
}

void AppController::downloadFromNotice(const QList<NoticeTarget::Episodes>& items) {
    bool started = true;
    QString problem;
    for (const auto& item : items) {
        const auto anime = library_repository_->anime(item.slug);
        if (!anime || !*anime) {
            continue; // no longer known
        }
        // The notice may be days old: what is on disk since then stays as it is.
        QList<double> missing;
        for (const auto number : item.numbers) {
            const auto episode = library_repository_->episode(item.slug, number);
            if (!episode || !*episode || (*episode)->filePath.isEmpty()) {
                missing.append(number);
            }
        }
        if (missing.isEmpty()) {
            continue;
        }
        const auto queued = downloads_->enqueueMany(item.slug, missing, (*anime)->title,
                                                    downloads::TaskOrigin::Manual);
        if (queued) {
            started = started && queued->started;
        } else {
            problem = display::storageError(queued.error());
        }
    }
    if (started && problem.isEmpty()) {
        return; // the next notice says it is downloaded
    }
    // Held by the queue or refused: Descargas shows why.
    emit showRequested();
    emit pageRequested(3);
    if (!problem.isEmpty()) {
        emit message(problem, true);
    }
}

void AppController::openLibraryAnime(const QString& slug) {
    library_anime_->open(slug);
}

void AppController::openCatalogAnime(const QString& slug) {
    catalog_anime_->open(slug, catalog_view_->hint(slug));
}

void AppController::continueWatching(const QString& slug) {
    const auto entry = library_repository_->entry(slug);
    if (!entry || !*entry || !(*entry)->resumeNumber) {
        return;
    }
    const auto& anime = **entry;
    const auto number = *anime.resumeNumber;
    const auto episode = library_repository_->episode(slug, number);
    if (episode && *episode && !(*episode)->filePath.isEmpty()) {
        if (const auto started = play(anime, **episode); !started) {
            emit message(display::storageError(started.error()), true);
        }
        return;
    }
    if (const auto queued =
            downloads_->enqueue(slug, number, anime.title, downloads::TaskOrigin::Manual);
        !queued) {
        emit message(display::storageError(queued.error()), true);
    }
}

std::expected<void, QString> AppController::play(const library::LibraryEntry& anime,
                                                 const library::EpisodeRecord& episode) {
    const bool single =
        anime.episodeCount.value_or(0) == 1 || (!anime.episodeCount && anime.knownEpisodes == 1 &&
                                                anime.status == api::AnimeStatus::Finished);
    auto started = player_->play(
        {.slug = anime.slug,
         .number = episode.number,
         .filePath = episode.filePath,
         .title = single ? anime.title
                         : anime.title + QStringLiteral(" · ") + display::episode(episode.number),
         .startMs = episode.state == library::WatchState::Watching ? episode.positionMs : 0});
    if (!started && !QFile::exists(episode.filePath) &&
        library_repository_->clearEpisodeFile(anime.slug, episode.number)) {
        library_->announce(anime.slug);
    }
    return started;
}

void AppController::requestClose() {
    switch (settings_->closeAction()) {
    case AppSettings::CloseAction::Ask:
        if (tray_) {
            emit closeDecisionNeeded();
            return;
        }
        quit();
        return;
    case AppSettings::CloseAction::Tray:
        hideToTray();
        return;
    case AppSettings::CloseAction::Quit:
        quit();
        return;
    }
}

void AppController::closeTo(AppSettings::CloseAction action, bool remember) {
    if (remember) {
        settings_->setCloseAction(action);
    }
    if (action == AppSettings::CloseAction::Tray) {
        hideToTray();
    } else {
        quit();
    }
}

void AppController::hideToTray() {
    if (!tray_) {
        quit();
        return;
    }
    emit hideRequested();
    // Once the choice is saved the dialog no longer says where the window went: a notice does,
    // the first time.
    if (settings_->closeAction() == AppSettings::CloseAction::Tray &&
        !settings_->trayNoticeShown()) {
        settings_->setTrayNoticeShown();
        show({.tag = QStringLiteral("tray"),
              .title = QStringLiteral("AnimeHub sigue en la bandeja"),
              .text = QStringLiteral("Puedes cambiarlo en Ajustes"),
              .target = NoticeTarget{}.text()});
    }
}

void AppController::quit() {
    if (quitting_) {
        return;
    }
    quitting_ = true;
    emit quittingChanged();
    instance_server_.close();
    emit hideRequested();
    if (notices_) {
        notices_->clear();
    }
    if (tray_notifier_) {
        tray_notifier_->clear();
    }
    if (tray_) {
        tray_->hide();
    }
    if (!ready()) {
        QCoreApplication::quit();
        return;
    }
    downloads_->shutdown([this] {
        if (update_service_) {
            update_service_->applyOnQuitIfReady();
        }
        QCoreApplication::quit();
    });
}

void AppController::openDownloadFolder() {
    if (paths_.isolated || paths_.smoke) {
        return;
    }
    const auto folder = settings_->downloadDirectory();
    QDir().mkpath(folder);
    shell::open(folder);
}

void AppController::openDataDirectory() {
    if (paths_.isolated || paths_.smoke) {
        return;
    }
    QDir().mkpath(paths_.data);
    shell::open(paths_.data);
}

QString AppController::diagnosticsText() const {
    QStringList lines;
    lines.append(QStringLiteral("AnimeHub Desktop %1 (%2)").arg(version(), platformLabel()));
    lines.append(QStringLiteral("Qt %1").arg(qtVersion()));
    const auto aria2 = aria2Version();
    lines.append(
        QStringLiteral("aria2 %1").arg(aria2.isEmpty() ? QStringLiteral("system") : aria2));
    const auto mpv = mpvVersion();
    lines.append(QStringLiteral("mpv %1").arg(mpv.isEmpty() ? QStringLiteral("system") : mpv));
    lines.append(QStringLiteral("SQLite %1").arg(sqliteVersion()));
    if (proxy_view_) {
        lines.append(QStringLiteral("Proxy: %1")
                         .arg(network::redactedSummary(proxy_view_->currentConfig())));
    }
    lines.append(QStringLiteral("OS: %1").arg(QSysInfo::prettyProductName()));
    return lines.join(QLatin1Char('\n'));
}

void AppController::copyToClipboard(const QString& text) {
    if (auto* clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(text);
    }
}

void AppController::openUrl(const QUrl& url) {
    if (!paths_.isolated && !paths_.smoke) {
        QDesktopServices::openUrl(url);
    }
}

void AppController::reportBrokenMediaUrl(const QUrl& url) {
    if (library_) {
        library_->repairMediaUrl(url);
    }
}

void AppController::tintTitleBar(QWindow* window, const QColor& background, const QColor& text) {
    shell::tintTitleBar(window, background, text);
}

QString AppController::localPath(const QUrl& url) const {
    return QDir::toNativeSeparators(url.toLocalFile());
}

} // namespace animehub::app
