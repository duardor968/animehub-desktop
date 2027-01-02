#include "app_controller.h"

#include "display.h"
#include "library/work_folders.h"
#include "library_turn.h"
#include "network/proxy_config.h"
#include "notice_actions.h"
#include "platform/autostart.h"
#include "platform/credentials.h"
#include "platform/graphics_adapter.h"
#include "platform/installed_apps.h"
#include "platform/link_scheme.h"
#include "platform/trash.h"
#include "shell.h"
#include "util/file_names.h"

#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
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

// What names the accounts of this library in the system's store.
QString accountOf(const AppPaths& paths) {
    return paths.account.isEmpty() ? instanceName(paths.data) : paths.account;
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

const auto kAniListNotice = QStringLiteral("anilist");

// AnimeHub's public identifier on AniList: the build's, or the one a test gives.
QString aniListClientId() {
    const auto given = qEnvironmentVariable("ANIMEHUB_ANILIST_CLIENT_ID").trimmed();
    return given.isEmpty() ? QStringLiteral(ANIMEHUB_ANILIST_CLIENT_ID) : given;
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
    settings_->setPortable(paths_.portable);
    if (!paths_.smoke && QGuiApplication::platformName() != u"offscreen") {
        settings_->setPlayerExecutablePicker(
            [](platform::PlayerId id, const QString& initial_directory) {
                const auto title =
                    QStringLiteral("Elegir ejecutable de %1").arg(platform::playerName(id));
#ifdef Q_OS_WIN
                const auto filter = QStringLiteral("Aplicaciones (*.exe)");
#else
                const auto filter = QStringLiteral("Todos los archivos (*)");
#endif
                return QFileDialog::getOpenFileName(nullptr, title, initial_directory, filter);
            });
    }
#ifndef QT_NO_DEBUG
    if (paths_.smoke) {
        // Ajustes looks the same whatever this computer has.
        using platform::PlayerApp;
        using platform::PlayerId;
        settings_->setPlayerSource(
            {.installed =
                 [] {
#ifdef Q_OS_WIN
                     return QList<PlayerApp>{
                         {.id = PlayerId::PotPlayer,
                          .program = QStringLiteral(
                              "C:/Program Files/DAUM/PotPlayer/PotPlayerMini64.exe")},
                         {.id = PlayerId::Vlc,
                          .program = QStringLiteral("C:/Program Files/VideoLAN/VLC/vlc.exe")}};
#else
                     return QList<PlayerApp>{
                         {.id = PlayerId::Vlc, .program = QStringLiteral("/usr/bin/vlc")},
                         {.id = PlayerId::Showtime,
                          .program = QStringLiteral("/usr/bin/showtime")}};
#endif
                 },
             .byDefault =
                 [] {
                     return std::optional(PlayerApp{
                         .id = PlayerId::Vlc,
#ifdef Q_OS_WIN
                         .program = QStringLiteral("C:/Program Files/VideoLAN/VLC/vlc.exe")
#else
                         .program = QStringLiteral("/usr/bin/vlc")
#endif
                     });
                 },
             .pickExecutable = {}});
    }
#endif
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
    if (const auto forgotten = library_repository_->forgetFalseStartsOnce(); !forgotten) {
        qWarning("library: %s", qPrintable(forgotten.error().message));
    }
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
        std::make_unique<ProxyView>(*settings_, paths_.data, paths_.isolated, api_options.baseUrl,
                                    ProxyView::Dependencies{}, nullptr, paths_.account);
    network::applyProxy(network_, proxy_view_->currentConfig(), proxy_view_->currentPassword());
    api_ = std::make_unique<api::ApiClient>(network_, api_options);
    // By value: the storage cleanup calls them on a worker.
    library::LibraryService::MoveToTrash move_to_trash =
        [isolated = paths_.isolated](
            const QString& path, qint64 beside) -> std::expected<QString, platform::TrashProblem> {
        if (isolated)
            return std::unexpected(platform::TrashProblem::Refused);
        return platform::moveToTrash(path, beside);
    };
    library::LibraryService::RestoreFromTrash restore_from_trash =
        [isolated = paths_.isolated](const QString& source, const QString& destination) {
            return !isolated && platform::restoreFromTrash(source, destination);
        };
#ifndef QT_NO_DEBUG
    if (!paths_.testTrash.isEmpty()) {
        move_to_trash = [trash = paths_.testTrash](
                            const QString& path,
                            qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
            const auto moved = QDir(trash).filePath(QFileInfo(path).fileName());
            if (!QDir().mkpath(trash) || !QFile::rename(path, moved))
                return std::unexpected(platform::TrashProblem::Refused);
            return moved;
        };
        restore_from_trash = [](const QString& source, const QString& destination) {
            return QFile::rename(source, destination);
        };
    }
#endif
    library_ = std::make_unique<library::LibraryService>(*library_repository_, *api_, nullptr,
                                                         std::move(move_to_trash),
                                                         std::move(restore_from_trash));
    library_->setDownloadDirectory([this] { return settings_->downloadDirectory(); });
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
#ifndef QT_NO_DEBUG
    if (!paths_.testServers.isEmpty()) {
        mega_ = std::make_unique<downloads::mega::Api>(
            network_, nullptr, paths_.testServers.resolved(QUrl(QStringLiteral("mega"))));
        pixeldrain_ = std::make_unique<downloads::pixeldrain::Api>(
            network_, nullptr, paths_.testServers.resolved(QUrl(QStringLiteral("pixeldrain/"))));
    }
#endif
    myjd_ = std::make_unique<downloads::myjd::Client>(network_);
    // One saved account per data folder, so test profiles never touch the real one.
    const auto credential = QStringLiteral("AnimeHub/MyJDownloader/") + accountOf(paths_);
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
    library_->setWhereabouts(
        downloads::whereabouts([this]() -> downloads::KnownDisks& { return downloads_->disks(); }));
    connect(settings_.get(), &AppSettings::downloadDirectoryChosen, this, [this] {
        const auto folder = settings_->downloadDirectory();
        library_->ask({.who = this,
                       .what = QStringLiteral("chosen folder"),
                       .paths = {.folders = {folder}},
                       .act = [this, folder] { downloads_->useDisk(folder, true); },
                       .asked = true});
    });
    connect(&downloads_->disks().requests(), &library::DiskRequests::awaited, this,
            &AppController::diskAwaited);
    auto& undos = library_->undos();
    connect(&undos, &library::WaitingUndos::delayed, this, &AppController::undoDelayed);
    connect(&undos, &library::WaitingUndos::lastChanged, this, &AppController::undoWaitingChanged);
    connect(&undos, &library::WaitingUndos::undone, this, &AppController::undone);
    connect(&downloads_->disks(), &downloads::KnownDisks::changed, &undos,
            &library::WaitingUndos::lookAgain);
    // After what who wanted the file says, which is the same: with the way out.
    connect(
        library_.get(), &library::LibraryService::replaced, this,
        [this](const QString& file) {
            emit diskOffered(display::absence(library::FileState::Replaced), file);
        },
        Qt::QueuedConnection);
    connect(downloads_.get(), &downloads::DownloadManager::saveFailed, this, [this] {
        emit message(QStringLiteral("No se pudo guardar la cola de descargas."), true);
    });
    connect(downloads_.get(), &downloads::DownloadManager::jdCancelDeferred, this, [this] {
        emit message(QStringLiteral("Se cancelará también en JDownloader al reconectar"), false);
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
            return (*anime)->inLibrary ? library_->follow(submission.animeSlug).has_value()
                                       : library_->add(**anime).has_value();
        });
    if (paths_.isolated)
        remote_service_->keepCredentialsInProfile();
    else if (!paths_.account.isEmpty())
        remote_service_->keepCredentialsAs(paths_.account);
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
            auto choice = settings_->playerChoice();
            const auto anime4k = settings_->anime4k();
            return playback::PlayerSettings{
                .kind = choice.kind,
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
                .anime4k = anime4k,
                // Many times the work of a plain playback: too much for the card of a laptop's
                // screen, when it has a better one.
                .graphicsAdapter = anime4k == u"off" ? nullptr : platform::fastestGraphicsAdapter,
                .episodeLabel = display::episode,
                .app = std::move(choice.app),
                .systemPlayer = platform::defaultPlayer,
                .potPlayer = playback::platformPotPlayer(),
                .isThere = [ask = library_->asker()](const QString& file) {
                    return library::isThere(ask(file));
                }};
        },
        [this](const QString& path) {
            return !paths_.isolated && !paths_.smoke && shell::open(path);
        });
    connect(player_.get(), &playback::Player::progressChanged, library_.get(),
            &library::LibraryService::announce);
    connect(player_.get(), &playback::Player::problem, this,
            [this](const QString& text) { emit message(text, true); });
    setupAniList(api_options.userAgent);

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
    keep_ahead_ = std::make_unique<downloads::KeepAhead>(downloads::KeepAhead::Services{
        *database_, *library_, *downloads_, [this] { return settings_->downloads(); }});
    const Services services{*api_,      *library_,   *downloads_,          *player_,
                            *settings_, anime_shell, library_model_.get(), keep_ahead_.get()};
    held_sizes_ = std::make_unique<downloads::HeldSizes>(*downloads_, *api_, *mega_, *pixeldrain_);
    later_view_ = std::make_unique<LaterView>(*downloads_, *library_, *settings_, *held_sizes_);
    for (const auto signal :
         {&AppSettings::enqueueStartsQueueChanged, &AppSettings::laterStartChanged}) {
        connect(settings_.get(), signal, downloads_.get(),
                &downloads::DownloadManager::addingChanged);
    }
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
    connect(downloads_view_.get(), &DownloadsView::barChanged, this,
            &AppController::updateActivity);
    connect(downloads_view_.get(), &DownloadsView::speedChanged, this,
            &AppController::updateActivity);
    downloads_view_->setKeepAhead(*keep_ahead_);
    // The server every page depends on, asked for next to nothing: whether it answers is enough.
    downloads_view_->setConnectionProbe([this](const std::function<void(bool)>& answer) {
        api_->changes(QDateTime::currentDateTimeUtc().toString(Qt::ISODate), downloads_view_.get(),
                      [answer](const api::Result<api::AnimeChanges>& result) {
                          answer(result || !result.error().offline());
                      });
    });
    connect(jdownloader_view_.get(), &JDownloaderView::connectionReady, downloads_view_.get(),
            &DownloadsView::retryWithJdownloader);
    connect(jdownloader_view_.get(), &JDownloaderView::connectionReady, downloads_.get(),
            &downloads::DownloadManager::retryPendingJdCancels);
    connect(jdownloader_view_.get(), &JDownloaderView::remoteConnected, downloads_.get(),
            &downloads::DownloadManager::retryPendingJdCancels);
    for (const auto signal :
         {&AppSettings::jdownloaderChanged, &AppSettings::jdownloaderDeviceChanged}) {
        connect(settings_.get(), signal, downloads_.get(),
                &downloads::DownloadManager::retryPendingJdCancels);
    }
    library_anime_ = std::make_unique<AnimeView>(services);
    catalog_anime_ = std::make_unique<AnimeView>(services);
    up_next_view_ = std::make_unique<UpNextView>(*library_, *downloads_, *player_);
    history_view_ = std::make_unique<HistoryView>(*library_);
    stats_view_ = std::make_unique<StatsView>(*library_);
    year_view_ = std::make_unique<YearView>(
        *library_, QDir(paths_.data).filePath(QStringLiteral("cache/images")),
        [](const QImage& image) { QGuiApplication::clipboard()->setImage(image); });
    search_view_ = std::make_unique<SearchView>(
        *api_, *library_model_, [this] { return downloads_view_->queueActionText(); },
        [this] { return anilist_view_->available(); }, [this] { return catalog_view_->genres(); });
    // The pages are the window's; these are done here.
    connect(search_view_.get(), &SearchView::actionRequested, this, [this](const QString& id) {
        if (id == u"queue.toggle") {
            downloads_view_->toggleQueueRunning();
        } else if (id == u"downloads.folder") {
            openDownloadFolder();
        }
    });
    // What only the clock moves on the pages waits while nobody sees them.
    const auto follow_window = [this] {
        const bool shown = downloads_view_->windowShown();
        library_model_->setWindowShown(shown);
        catalog_view_->setWindowShown(shown);
        for (auto* day : {&history_view_->day(), &stats_view_->day(), &year_view_->day(),
                          &library_anime_->history()->day(), &catalog_anime_->history()->day()}) {
            day->setWindowShown(shown);
        }
    };
    connect(downloads_view_.get(), &DownloadsView::windowShownChanged, this, follow_window);
    follow_window();
    storage_view_ = std::make_unique<StorageView>(
        *library_, *library_model_, *downloads_, [this] { return settings_->downloadDirectory(); });
    // Whoever changes it: Ajustes, the search of the episodes or taking that back.
    connect(settings_.get(), &AppSettings::downloadDirectoryChanged, storage_view_.get(),
            &StorageView::readDisk);

    backup_service_ = std::make_unique<backup::BackupService>(paths_.data);
    backup_view_ = std::make_unique<BackupView>(*backup_service_, *library_, *api_, *settings_,
                                                paths_.portable ? paths_.data : QString());
    connect(backup_view_.get(), &BackupView::message, this, &AppController::message);
    // The library says nothing of these.
    for (const auto signal :
         {&downloads::DownloadManager::taskAdded, &downloads::DownloadManager::taskRemoved})
        connect(downloads_.get(), signal, backup_view_.get(), &BackupView::reviewLink);
    connect(up_next_view_.get(), &UpNextView::rowsInserted, backup_view_.get(),
            &BackupView::reviewLink);
    connect(up_next_view_.get(), &UpNextView::rowsRemoved, backup_view_.get(),
            &BackupView::reviewLink);
    connect(up_next_view_.get(), &UpNextView::rowsMoved, backup_view_.get(),
            &BackupView::reviewLink);
    connect(keep_ahead_.get(), &downloads::KeepAhead::ruleChanged, backup_view_.get(),
            &BackupView::reviewLink);
    if (anilist_)
        connect(anilist_.get(), &integrations::anilist::Service::changed, backup_view_.get(),
                &BackupView::reviewLink);
    connect(backup_view_.get(), &BackupView::restartNeeded, this, [this] {
        restarting_ = true;
        quit();
    });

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
            library_->arrived(task->slug, task->targetPath);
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
        if (task && task->inQueue() && task->engine == downloads::DownloadEngine::Native &&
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
    // A test profile only touches the download folder when it is inside itself.
    const auto directory = settings_->downloadDirectory();
    const bool tidies = !paths_.smoke && paths_.transfers &&
                        (!paths_.isolated || util::isInside(directory, paths_.data));
    if (!paths_.smoke && paths_.transfers) {
        // Before the queue starts: folders named by slug take their work's title.
        if (tidies) {
            const auto renamed = library::migrateWorkFolders(*database_, directory);
            if (!renamed)
                qWarning("work folders: %s", qPrintable(renamed.error().message));
            else
                for (const auto& skip : renamed->skipped)
                    qWarning("work folder %s kept: %s", qPrintable(skip.folder),
                             qPrintable(skip.reason));
        }
        // Knows the files as they were left, before the library looks for them again.
        keep_ahead_->start(!paths_.staleFiles,
                           paths_.restore.state == backup::RestoreOutcome::State::Restored);
        if (!paths_.staleFiles) {
            backup_view_->refreshFiles();
        }
        library_->startWatching(std::chrono::milliseconds(2000));
    } else {
        keep_ahead_->start(false);
    }
    if (paths_.transfers && !paths_.staleFiles) {
        // Once the disks are known, and whenever one comes or goes. What came back is linked again
        // first: the files are looked for as the library has them when it is asked.
        connect(&downloads_->disks(), &downloads::KnownDisks::changed, this,
                [this, first = true]() mutable {
                    if (!std::exchange(first, false)) {
                        backup_view_->refreshFiles();
                    }
                    library_->verifyFilesAsync();
                });
        connect(&downloads_->disks(), &downloads::KnownDisks::left, library_.get(),
                &library::LibraryService::verifyFilesAsync);
    }
    downloads_->setQueueRunning(settings_->queueRunning());
    connect(downloads_.get(), &downloads::DownloadManager::queueStateChanged, this,
            [this] { settings_->setQueueRunning(downloads_->queueRunning()); });
    downloads_->start(paths_.transfers);
    if (tidies) {
        downloads_->sweepLeftovers();
    }
    if (!paths_.smoke)
        jdownloader_view_->start();
    library_model_->start();
    // Also in a capture: a profile with its own device credential shows Dispositivos vinculados
    // as the API has it; one without stays off the network.
    remote_service_->start();
    if (!paths_.smoke) {
        setupTray();
        if (tray_) {
            tray_notifier_ = std::make_unique<TrayNotifier>(*tray_, appIcon());
            connect(tray_notifier_.get(), &platform::Notifier::activated, this,
                    &AppController::openNotice);
        }
        useNotifier();
        connect(settings_.get(), &AppSettings::notificationsChanged, this,
                &AppController::useNotifier);
        connect(qApp, &QGuiApplication::applicationStateChanged, this,
                &AppController::withdrawSeen);
        if (paths_.fromNotice) {
            // Windows says what was clicked right after the start. Without it, the window.
            QTimer::singleShot(std::chrono::seconds(10), this, [this] {
                if (!notice_opened_) {
                    emit showRequested();
                }
            });
        }
    }
    if (!paths_.smoke && !paths_.isolated) {
        // Left by a sign-in that was cut with AnimeHub.
        platform::releaseLinkScheme(platform::launcherPath());
    }
    if (!paths_.smoke) {
        if (anilist_) {
            anilist_->setEnabled(settings_->aniListSync());
        }
        settings_->followStartEntry();
        backup_service_->startAutomatic();
    }
    QMetaObject::invokeMethod(
        this, [this] { backup_view_->announce(paths_.restore); }, Qt::QueuedConnection);
    if (!paths_.smoke && !paths_.isolated && update_service_) {
        update_service_->consumePendingEnginesOnStartup();
        if (settings_->updateMode() != AppSettings::UpdateMode::Manual) {
            update_service_->startBackgroundChecks();
        }
    }
    if (!paths_.smoke && update_service_) {
        if (paths_.updated) {
            update_service_->confirmPostUpdateHealthy();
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

void AppController::setupAniList(const QByteArray& user_agent) {
    namespace anilist = integrations::anilist;
    if (const auto id = aniListClientId(); !id.isEmpty()) {
        anilist::Service::Options options;
        options.signIn.clientId = id;
        // A test profile opens no browser: nobody has to come back.
        if (!paths_.isolated && !paths_.smoke) {
            options.signIn.claim = [] {
                return platform::claimLinkScheme(platform::launcherPath());
            };
            options.signIn.release = [] { platform::releaseLinkScheme(platform::launcherPath()); };
        }
        options.client.userAgent = user_agent;
        // A stand-in for AniList, for tests.
        if (const auto stand_in = qEnvironmentVariable("ANIMEHUB_ANILIST_URL");
            !stand_in.isEmpty()) {
            options.client.endpoint = QUrl(stand_in);
            options.signIn.authorize = QUrl(stand_in).resolved(QUrl(QStringLiteral("/authorize")));
        }
        // One session per library, as with MyJDownloader.
        const auto target = QStringLiteral("AnimeHub/AniList/") + accountOf(paths_);
        anilist::Service::Store store{
            .read =
                [target] {
                    const auto saved = platform::readCredential(target);
                    return saved ? saved->secret : QByteArray();
                },
            .save =
                [target](const QByteArray& token) {
                    return platform::storeCredential(
                        target, {.user = QStringLiteral("AniList"), .secret = token});
                },
            .remove = [target] { platform::removeCredential(target); }};
        // A smoke walk leaves nothing in the system's store: its session lasts what it does.
        if (paths_.smoke) {
            const auto session = std::make_shared<QByteArray>();
            store = {.read = [session] { return *session; },
                     .save =
                         [session](const QByteArray& token) {
                             *session = token;
                             return true;
                         },
                     .remove = [session] { session->clear(); }};
        }
        anilist_ = std::make_unique<anilist::Service>(*library_, *database_, network_,
                                                      std::move(store), std::move(options));
    }
    anilist_view_ = std::make_unique<AniListView>(*settings_, anilist_.get(),
                                                  [this](const QUrl& url) { openUrl(url); });
    connect(anilist_view_.get(), &AniListView::sessionExpired, this,
            [this](const QString& title, const QString& text) {
                // In the tray, the window's own notice would go by unseen.
                if (downloads_view_->windowShown()) {
                    emit message(title + QStringLiteral(". ") + text, true);
                } else if (settings_->notifications()) {
                    show({.tag = kAniListNotice,
                          .title = title,
                          .text = text,
                          .target = NoticeTarget{}.text()});
                }
            });
    if (anilist_) {
        connect(anilist_.get(), &anilist::Service::signedIn, this,
                [this] { withdraw(kAniListNotice); });
    }
}

void AppController::finishSignIn(const QString& address) {
    emit showRequested();
    if (anilist_) {
        anilist_->returned(address);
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

bool AppController::playing() const {
    return player_ && player_->isTracking();
}

void AppController::listenForOtherInstances(const QString& data_directory) {
    const auto name = instanceName(data_directory);
    QLocalServer::removeServer(name); // a crashed instance may have left its name behind
    instance_server_.setSocketOptions(QLocalServer::UserAccessOption);
    if (!instance_server_.listen(name)) {
        return;
    }
    // Another start says "show"; `--quit` says "quit"; a tray start only checks this one is here;
    // the one the system starts as the browser comes back brings the address, up to its line end.
    connect(&instance_server_, &QLocalServer::newConnection, this, [this] {
        while (auto* socket = instance_server_.nextPendingConnection()) {
            const auto read = [this, socket] {
                if (socket->peek(kSignInMessage.size()) == kSignInMessage) {
                    if (socket->canReadLine()) {
                        finishSignIn(QString::fromUtf8(
                            socket->readLine().sliced(kSignInMessage.size()).trimmed()));
                    }
                    return;
                }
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
    // The queue's button of the Downloads page and the bar, with the same name.
    auto* queue = tray_menu_->addAction(downloads_view_->queueActionText(), downloads_view_.get(),
                                        &DownloadsView::toggleQueueRunning);
    queue->setEnabled(paths_.transfers);
    // Also while the menu is open: some desktops keep a copy of it.
    connect(downloads_view_.get(), &DownloadsView::controlsChanged, queue,
            [this, queue] { queue->setText(downloads_view_->queueActionText()); });
    auto* update_action = tray_menu_->addAction(QString());
    update_action->setVisible(false);
    connect(update_action, &QAction::triggered, this, &AppController::applyUpdate);
    connect(tray_menu_.get(), &QMenu::aboutToShow, this, [this, update_action] {
        const bool ready = update_service_ && update_service_->isReadyToApply() &&
                           !update_service_->availableVersion().isEmpty();
        update_action->setVisible(ready);
        if (ready) {
            update_action->setText(
                QStringLiteral("Actualizar a %1").arg(update_service_->availableVersion()));
        }
    });
    tray_menu_->addSeparator();
    tray_menu_->addAction(QStringLiteral("Salir"), this, &AppController::requestQuit);

    tray_ = std::make_unique<QSystemTrayIcon>(appIcon());
    const auto say = [this] {
        const auto name = QStringLiteral("AnimeHub");
        tray_->setToolTip(activity_.isEmpty() ? name : name + QLatin1Char('\n') + activity_);
    };
    say();
    connect(this, &AppController::activityChanged, tray_.get(), say);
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
        .later = [this] { return !settings_->enqueueStartsQueue(); },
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
            },
        .wanted =
            [this] {
                return Notices::Wanted{.episodes = settings_->notifyEpisodes(),
                                       .downloads = settings_->notifyDownloads()};
            }});
}

// AnimeHub is known to the system's notifications only while the person wants them.
void AppController::useNotifier() {
    // A file, as the system reads it: its settings and lists show it beside the name.
    const auto icon = QDir(paths_.data).filePath(QStringLiteral("notification-icon.png"));
    const platform::NotifierSetup setup{
        .icon = icon, .isolated = paths_.isolated, .portable = paths_.portable};
    if (!settings_->notifications()) {
        notifier_.reset();
        platform::forgetSystemNotifier(setup);
        if (tray_notifier_) {
            tray_notifier_->clear();
        }
        return;
    }
    if (!QFile::exists(icon) &&
        QFile::copy(QStringLiteral(":/qt/qml/AnimeHub/assets/animehub.png"), icon)) {
        // A resource is read-only and its copy would be too.
        QFile::setPermissions(icon, QFile::ReadOwner | QFile::WriteOwner);
    }
    notifier_ = platform::systemNotifier(setup);
    if (notifier_) {
        connect(notifier_.get(), &platform::Notifier::activated, this, &AppController::openNotice);
    }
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
    if (QGuiApplication::applicationState() != Qt::ApplicationActive) {
        return;
    }
    for (const auto& tag : notices_->toldBy(place_)) {
        withdraw(tag);
    }
}

void AppController::withdraw(const QString& tag) {
    if (notifier_) {
        notifier_->withdraw(tag);
    }
    if (tray_notifier_) {
        tray_notifier_->withdraw(tag);
    }
}

void AppController::notifyNewEpisodes(const QString& slug, const QList<double>& numbers) {
    const auto entry = library_repository_->entry(slug);
    if (!entry || !*entry || !(*entry)->autoDownload) {
        tellNewEpisodes(slug, numbers);
        return;
    }
    library_->ask({.who = this, // adding asks for the folder of the downloads
                   .line = QStringLiteral("download"),
                   .paths = {.folders = {settings_->downloadDirectory()}},
                   .act = [this, slug, numbers] { tellNewEpisodes(slug, numbers); }});
}

void AppController::tellNewEpisodes(const QString& slug, const QList<double>& numbers) {
    const auto entry = library_repository_->entry(slug);
    if (!entry || !*entry || numbers.isEmpty()) {
        return;
    }
    const auto& anime = **entry;
    if (!anime.followed()) {
        return; // it stopped being followed while it refreshed
    }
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

bool AppController::applyUpdate() {
    if (!update_service_->isReadyToApply()) {
        return false;
    }
    if (downloads_view_->activeTaskCount() > 0) {
        emit showRequested();
        update_view_->requestRestartConfirmation();
    } else {
        update_view_->applyAndRestart();
    }
    return true;
}

void AppController::openNotice(const QString& target) {
    if (quitting_) {
        return;
    }
    notice_opened_ = true;
    QStringList files;
    for (const auto& slug : NoticeActions::worksOf(target)) {
        files += library_repository_->filesOf(slug).value_or(QStringList());
    }
    library_->ask({.who = this,
                   .paths = {.files = files, .folders = {settings_->downloadDirectory()}},
                   .stands = [this] { return !quitting_; },
                   .act = [this, target] { runNotice(target); },
                   .asked = true});
}

void AppController::runNotice(const QString& target) {
    const auto open_page = [this](int page) {
        emit showRequested();
        emit pageRequested(page);
    };
    NoticeActions(
        {.library = *library_repository_,
         .downloads = *downloads_,
         .requests = *downloads_view_->requests(),
         .showWindow = [this] { emit showRequested(); },
         .showAnime =
             [this](const QString& slug) {
                 emit showRequested();
                 emit animeRequested(slug);
             },
         .showLibrary = [open_page] { open_page(0); },
         .showDownloads = [open_page] { open_page(3); },
         .showUpdates =
             [this] {
                 emit showRequested();
                 emit update_view_->openAboutRequested();
             },
         .say = [this](const QString& text, bool problem) { emit message(text, problem); },
         .play = [this](const library::LibraryEntry& anime,
                        const library::EpisodeRecord& episode) { return play(anime, episode); },
         .follow = [this](const QString& slug) { follow(slug); },
         .reveal =
             [this](const QString& file) {
                 if (!paths_.isolated) {
                     shell::reveal(file);
                 }
             },
         .openFolder = [this] { return showDownloadFolder(); },
         .applyUpdate = [this] { return applyUpdate(); },
         .downloadUpdate =
             [this] {
                 if (update_service_->state() != update::UpdateState::Available) {
                     return false;
                 }
                 update_view_->downloadNow();
                 return true;
             },
         .missed = [this](const QString& file) { return library_->missed(file); }})
        .run(target);
}

void AppController::openLibraryAnime(const QString& slug) {
    library_anime_->open(slug);
}

void AppController::openCatalogAnime(const QString& slug) {
    // What the card it was opened from says of it: one of the catalog, of the search or of Horario.
    auto hint = catalog_view_->hint(slug);
    if (hint.slug.isEmpty()) {
        hint = search_view_->hint(slug);
    }
    if (hint.slug.isEmpty()) {
        hint = library_model_->hint(slug);
    }
    catalog_anime_->open(slug, hint);
}

void AppController::continueWatching(const QString& slug) {
    const auto entry = library_repository_->entry(slug);
    if (!entry || !*entry || !(*entry)->resumeNumber) {
        return;
    }
    const auto& anime = **entry;
    const auto number = *anime.resumeNumber;
    const auto episode = library_repository_->episode(slug, number);
    if (episode && *episode && library_repository_->hasFile(**episode)) {
        library_->ask({.who = player_.get(), // AnimeView::play
                       .what = QStringLiteral("play"),
                       .paths = {.files = {(*episode)->filePath}},
                       .stands = [self = QPointer(this)] { return !self.isNull(); },
                       .act =
                           [this, anime, episode = **episode] {
                               if (const auto started = play(anime, episode); !started) {
                                   emit message(display::storageError(started.error()), true);
                               }
                           },
                       .asked = true});
        return;
    }
    library_model_->bring(anime);
}

void AppController::follow(const QString& slug) {
    if (const auto followed = library_->follow(slug); !followed) {
        qWarning("library change: %s", qPrintable(followed.error().message));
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
         .startMs = episode.positionMs});
    if (!started) {
        return std::unexpected(
            display::notPlayed(library_->missed(episode.filePath), started.error()));
    }
    follow(anime.slug);
    return started;
}

void AppController::requestClose() {
    switch (settings_->closeAction()) {
    case AppSettings::CloseAction::Ask:
        if (tray_) {
            emit closeDecisionNeeded();
            return;
        }
        requestQuit();
        return;
    case AppSettings::CloseAction::Tray:
        hideToTray();
        return;
    case AppSettings::CloseAction::Quit:
        requestQuit();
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
        quit(); // the question it answers already said what goes on
    }
}

void AppController::hideToTray() {
    if (!tray_) {
        requestQuit();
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

void AppController::updateActivity() {
    // The bar's own figures, without the title of the anime.
    const int count = downloads_view_->activeTaskCount();
    QStringList parts;
    if (downloads_view_->disconnected()) {
        parts = {downloads_view_->barText()};
    } else if (count > 0) {
        parts = {count == 1 ? QStringLiteral("Descargando 1 episodio")
                            : QStringLiteral("Descargando %1 episodios").arg(display::count(count)),
                 downloads_view_->barSpeedText(), downloads_view_->barPercent()};
        parts.removeAll(QString());
    }
    const auto text = parts.join(QStringLiteral(" · "));
    if (activity_ != text) {
        activity_ = text;
        emit activityChanged();
    }
}

QString AppController::quitNote() const {
    const int count = downloads_view_ ? downloads_view_->activeTaskCount() : 0;
    if (count == 0) {
        return {};
    }
    return count == 1
               ? QStringLiteral("Si sales, la descarga en curso continuará al volver a abrir "
                                "AnimeHub.")
               : QStringLiteral("Si sales, las %1 descargas en curso continuarán al volver a abrir "
                                "AnimeHub.")
                     .arg(display::count(count));
}

void AppController::requestQuit() {
    if (quitting_ || quitNote().isEmpty()) {
        quit();
        return;
    }
    emit showRequested();
    emit quitDecisionNeeded();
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
        // The updater replaces the files AnimeHub would be starting from.
        if (update_service_ && !restarting_) {
            update_service_->applyOnQuitIfReady();
        }
        QCoreApplication::quit();
    });
}

void AppController::changeDownloadFolder(const QString& folder) {
    const auto before = settings_->downloadDirectory();
    settings_->setDownloadDirectory(folder);
    if (settings_->downloadDirectory() == before) {
        return;
    }
    if (const auto left = storage_view_->leftIn(before); !left.isEmpty()) {
        emit message(left, false);
    }
}

void AppController::openDownloadFolder() {
    library_->ask({.who = this,
                   .what = QStringLiteral("show"),
                   .paths = {.folders = {settings_->downloadDirectory()}},
                   .act =
                       [this] {
                           if (const auto why = showDownloadFolder(); !why.isEmpty()) {
                               emit message(why, true);
                           }
                       },
                   .asked = true});
}

QString AppController::undoWaiting() const {
    const auto last = library_->undos().last();
    return last ? display::undoWaits(last->why, last->text, last->count) : QString();
}

void AppController::tryUndoWaiting() {
    library_->undos().tryLast();
}

void AppController::giveUpUndoWaiting() {
    library_->undos().giveUpLast();
}

QString AppController::showDownloadFolder() {
    const auto folder = settings_->downloadDirectory();
    auto& disks = downloads_->disks();
    disks.lookAgain();
    if (const auto state = disks.folder(folder); library::isAway(state)) {
        return display::absence(state); // and nothing is made in what has its place
    }
    if (paths_.isolated || paths_.smoke) {
        return {}; // a test opens nothing outside itself
    }
    return QDir().mkpath(folder) && shell::open(folder)
               ? QString()
               : QStringLiteral("La carpeta de descargas no está disponible.");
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
