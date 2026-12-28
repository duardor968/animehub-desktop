#include "ambient_palette.h"
#include "app_controller.h"
#include "backup/backup_service.h"
#include "backup/library_copy.h"
#include "backup/portable.h"
#include "backup/restore.h"
#include "display.h"
#include "focus_path.h"
#include "glyph_provider.h"
#include "input_modality.h"
#include "library_turn.h"
#include "network/proxy_config.h"
#include "platform/autostart.h"
#include "smoke_clock.h"
#include "smoke_driver.h"
#include "smoke_flow.h"
#include "window_rest.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QIcon>
#include <QMessageBox>
#include <QNetworkDiskCache>
#include <QNetworkReply>
#include <QProcess>
#include <QPushButton>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlExtensionPlugin>
#include <QQmlNetworkAccessManagerFactory>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSessionManager>
#include <QStandardPaths>
#include <QStyleHints>
#include <QSystemTrayIcon>
#include <QTcpServer>
#include <QThread>
#include <QTimer>

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>
#ifdef Q_OS_WIN
#include <Windows.h>
#include <crtdbg.h>
#endif

Q_IMPORT_QML_PLUGIN(AnimeHub_ControlsPlugin)

namespace animehub::app::detail {

// Lives on the main thread; Qt's per-object connection lock safely disconnects worker-thread
// QNetworkAccessManager receivers if QQuickPixmapReader destroys them mid-update.
class ProxyUpdateRelay final : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

signals:
    void proxyUpdated(animehub::network::ProxyConfig config, QString password);
};

} // namespace animehub::app::detail

namespace {

// A headless failure must never raise a Windows/CRT dialog on the user's desktop.
// This runs before QApplication because platform and rendering initialization can fail there.
void suppressHeadlessErrorDialogs() {
    qputenv("QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES", "1");
#ifdef Q_OS_WIN
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
    for (const auto report : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(report, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(report, _CRTDBG_FILE_STDERR);
    }
#endif
#endif
    qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& message) {
        const auto text = message.toLocal8Bit();
        std::fprintf(stderr, "%s\n", text.constData());
        std::fflush(stderr);
    });
}

// QML images go through a disk cache: covers and backdrops are immutable, so they load once.
// Only the image loader (off the main thread) gets it; two caches must not write to one folder,
// so the ambient colours read their posters through that same network access. Notices, which
// also come with no window to load images, only read what is there (notice_posters.cpp).
// Failed remote loads are reported back so stale library media URLs can self-heal via the API.
class ImageCacheFactory final : public QQmlNetworkAccessManagerFactory {
public:
    using FailureCallback = std::function<void(const QUrl&)>;

    explicit ImageCacheFactory(QString directory, FailureCallback on_failure = {},
                               animehub::network::ProxyConfig proxy_config = {},
                               QString proxy_password = {})
        : directory_(std::move(directory)), on_failure_(std::move(on_failure)),
          proxy_config_(std::move(proxy_config)), proxy_password_(std::move(proxy_password)) {}

    [[nodiscard]] animehub::app::detail::ProxyUpdateRelay* relay() {
        return &relay_;
    }

    void updateProxy(const animehub::network::ProxyConfig& config, const QString& password) {
        {
            std::scoped_lock lock(mutex_);
            proxy_config_ = config;
            proxy_password_ = password;
        }
        emit relay_.proxyUpdated(config, password);
    }

    QNetworkAccessManager* create(QObject* parent) override {
        auto* network = new QNetworkAccessManager(parent);
        QObject::connect(
            &relay_, &animehub::app::detail::ProxyUpdateRelay::proxyUpdated, network,
            [network](const animehub::network::ProxyConfig& next_config,
                      const QString& next_password) {
                animehub::network::applyProxy(*network, next_config, next_password);
            },
            Qt::QueuedConnection);
        animehub::network::ProxyConfig config;
        QString password;
        {
            std::scoped_lock lock(mutex_);
            config = proxy_config_;
            password = proxy_password_;
        }
        animehub::network::applyProxy(*network, config, password);
        if (QThread::currentThread() != qApp->thread()) {
            auto* cache = new QNetworkDiskCache(network);
            cache->setCacheDirectory(directory_);
            cache->setMaximumCacheSize(768LL * 1024 * 1024);
            network->setCache(cache);
            animehub::app::AmbientPalette::attachImageLoader(network);
        }
        if (on_failure_) {
            QObject::connect(network, &QNetworkAccessManager::finished, network,
                             [callback = on_failure_](QNetworkReply* reply) {
                                 if (!reply || reply->error() == QNetworkReply::NoError ||
                                     reply->error() == QNetworkReply::OperationCanceledError) {
                                     return;
                                 }
                                 const auto url = reply->request().url();
                                 if (url.scheme() == u"http" || url.scheme() == u"https") {
                                     callback(url);
                                 }
                             });
        }
        return network;
    }

private:
    QString directory_;
    FailureCallback on_failure_;
    std::mutex mutex_;
    animehub::network::ProxyConfig proxy_config_;
    QString proxy_password_;
    animehub::app::detail::ProxyUpdateRelay relay_;
};

// Starts AnimeHub again as this one was, once everything declared after it has closed the library.
class RestartAtExit {
public:
    RestartAtExit() = default;
    ~RestartAtExit() {
        if (!wanted)
            return;
        if (!QProcess::startDetached(
                animehub::platform::launcherPath(),
                animehub::backup::restartArguments(QCoreApplication::arguments().sliced(1))))
            qCritical("AnimeHub could not start again");
    }
    RestartAtExit(const RestartAtExit&) = delete;
    RestartAtExit& operator=(const RestartAtExit&) = delete;

    bool wanted = false;
};

// Says why AnimeHub cannot open and, when it is because the library is damaged, offers what there
// is to replace it with. Whether to start again, with that waiting to be restored.
bool offerRescue(const QString& data, const QString& problem) {
    namespace backup = animehub::backup;
    using animehub::app::BackupView;
    QMessageBox box(QMessageBox::Critical, QStringLiteral("AnimeHub"), problem);
    const auto rescue =
        backup::isDamaged(backup::libraryPath(data)) ? backup::findRescue(data) : std::nullopt;
    if (!rescue) {
        box.exec();
        return false;
    }
    box.setInformativeText(BackupView::rescueText(*rescue));
    const auto* restore = box.addButton(rescue->from == backup::Rescue::From::Damaged
                                            ? QStringLiteral("Recuperar biblioteca")
                                            : QStringLiteral("Restaurar copia"),
                                        QMessageBox::AcceptRole);
    box.addButton(QStringLiteral("Cerrar"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != restore)
        return false;
    if (const auto staged = backup::stageRestore(data, rescue->path); !staged) {
        QMessageBox::critical(nullptr, QStringLiteral("AnimeHub"),
                              BackupView::describe(staged.error()));
        return false;
    }
    return true;
}

// The files of the program that draw it are missing or damaged: without a word, it would seem not
// to start.
int cannotShow(bool smoke) {
    const auto problem = QStringLiteral("No se pudo abrir AnimeHub: faltan archivos del programa o "
                                        "están dañados.");
    qCritical("%s", qPrintable(problem));
    if (!smoke) {
        QMessageBox box(QMessageBox::Critical, QStringLiteral("AnimeHub"), problem);
        box.setInformativeText(QStringLiteral(
            "Vuelve a instalar AnimeHub: tu biblioteca y tus descargas se conservan."));
        box.exec();
    }
    return 1;
}

} // namespace

int main(int argc, char* argv[]) {
    std::jthread smokeWatchdog;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--smoke-screenshot" || argument.starts_with("--smoke-screenshot=") ||
            argument.starts_with("--smoke-driver") || argument == "--smoke-hidden-native") {
            suppressHeadlessErrorDialogs();
            // A hidden window has no vsync to pace the threaded render loop: its frames could
            // stall in grabWindow() and its animations stand still between captures. The basic
            // loop renders each grab on this thread, with the animations at the wall clock.
            if (qEnvironmentVariableIsEmpty("QSG_RENDER_LOOP"))
                qputenv("QSG_RENDER_LOOP", "basic");
            // A hang of the main thread. On a loaded PC a Debug build takes half a minute to start.
            animehub::app::smoke::beat();
            smokeWatchdog = std::jthread([](std::stop_token stop) {
                using std::chrono::steady_clock;
                std::mutex mutex;
                std::condition_variable_any wake;
                std::unique_lock lock(mutex);
                while (!stop.stop_requested()) {
                    wake.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
                    const steady_clock::duration beat{animehub::app::smoke::last_beat.load()};
                    if (steady_clock::now().time_since_epoch() - beat > std::chrono::seconds(90)) {
                        // Do not acquire a logger/Qt lock if a rendering thread is stuck.
#ifdef Q_OS_WIN
                        // _Exit() would still unload Qt's DLLs, which can wait for that thread.
                        TerminateProcess(GetCurrentProcess(), 4);
#else
                        std::_Exit(4);
#endif
                    }
                }
            });
            break;
        }
    }
#ifdef Q_OS_WIN
    if (qEnvironmentVariable("QT_QPA_PLATFORM") == u"offscreen" &&
        qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR",
                QDir(qEnvironmentVariable("WINDIR")).filePath(QStringLiteral("Fonts")).toUtf8());
#endif
#if QT_VERSION < QT_VERSION_CHECK(6, 12, 2)
    // Collecting in steps, it empties the popups of a page it is still making (QTBUG-152364): their
    // buttons then do nothing until the app is started again.
    qputenv("QV4_GC_TIMELIMIT", "0");
#endif
    QApplication::setApplicationName(QStringLiteral("AnimeHub"));
    QApplication::setApplicationVersion(animehub::app::AppController::version());
    QApplication::setOrganizationName(QString());
    QApplication app(argc, argv);
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/qt/qml/AnimeHub/assets/animehub.png")));
    QApplication::setQuitOnLastWindowClosed(false); // closing can mean "keep running in the tray"
#ifdef Q_OS_LINUX
    // The desktop finds AnimeHub's name and icon in the desktop entry of this name.
    QGuiApplication::setDesktopFileName(QStringLiteral(ANIMEHUB_APP_ID));
    // Tokens.iconFont: Segoe Fluent Icons is only on Windows.
    QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/uno-fluentui-assets.ttf"));
#endif

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption data_dir(
        QStringLiteral("data-dir"),
        QStringLiteral("Carpeta para la biblioteca, los ajustes y las cachés."),
        QStringLiteral("carpeta"));
    parser.addOption(data_dir);
    const QCommandLineOption api_base(QStringLiteral("api-base-url"),
                                      QStringLiteral("URL base de la API, incluido /api/v1."),
                                      QStringLiteral("url"));
    const QCommandLineOption smoke_image(
        QStringLiteral("smoke-screenshot"),
        QStringLiteral("Captura offscreen y termina; requiere --data-dir."),
        QStringLiteral("archivo"));
    const QCommandLineOption smoke_size(QStringLiteral("smoke-size"),
                                        QStringLiteral("Tamaño de la captura WxH."),
                                        QStringLiteral("tamaño"), QStringLiteral("1280x820"));
    const QCommandLineOption smoke_page(
        QStringLiteral("smoke-page"),
        QStringLiteral("Página: library, catalog, schedule, downloads, settings o linked-devices."),
        QStringLiteral("página"), QStringLiteral("library"));
    const QCommandLineOption smoke_sheet(
        QStringLiteral("smoke-sheet"),
        QStringLiteral("Archivo QML que cubre la ventana en la captura (tests/qml/Pieces.qml)."),
        QStringLiteral("archivo"));
    parser.addOption(smoke_sheet);
    const QCommandLineOption smoke_settings(
        QStringLiteral("smoke-settings-page"),
        QStringLiteral("Categoría de Ajustes: general, playback, library, appearance, downloads, "
                       "network, linked-devices o about."),
        QStringLiteral("categoría"), QStringLiteral("downloads"));
    const QCommandLineOption smoke_view(
        QStringLiteral("smoke-library-view"),
        QStringLiteral("Lista de la biblioteca para la captura: grouped (por franquicia) o flat."),
        QStringLiteral("vista"), QStringLiteral("grouped"));
    const QCommandLineOption smoke_archive(QStringLiteral("smoke-archive"),
                                           QStringLiteral("Capturar el Archivo de la biblioteca."));
    const QCommandLineOption smoke_franchise(
        QStringLiteral("smoke-franchise"), QStringLiteral("Franquicia del perfil que se captura."),
        QStringLiteral("id"));
    const QCommandLineOption smoke_anime(QStringLiteral("smoke-anime"),
                                         QStringLiteral("Anime del perfil que se captura."),
                                         QStringLiteral("slug"));
    const QCommandLineOption profile_transfers(
        QStringLiteral("enable-profile-transfers"),
        QStringLiteral("Permitir transferencias en un perfil de prueba limpio."));
    const QCommandLineOption smoke_hidden_native(
        QStringLiteral("smoke-hidden-native"),
        QStringLiteral("Capturar con una ventana nativa creada siempre oculta; requiere smoke."));
    const QCommandLineOption smoke_flow(
        QStringLiteral("smoke-flow"),
        QStringLiteral("Recorrido Qt: create, archive, settings, "
                       "navigate, catalog, offer, setup, speed o speed-editor."),
        QStringLiteral("caso"));
    parser.addOption(smoke_flow);
    const QCommandLineOption smoke_dialog(
        QStringLiteral("smoke-dialog"),
        QStringLiteral("Diálogo: offer-jdownloader, offer-servers, setup-install, "
                       "setup-local, setup-account, setup-test, setup-test-error o changelog."),
        QStringLiteral("diálogo"));
    parser.addOption(smoke_dialog);
    // Animations end at the hidden window's own pace: a busy machine needs longer.
    const QCommandLineOption smoke_wait(QStringLiteral("smoke-wait"),
                                        QStringLiteral("Milisegundos antes de la captura."),
                                        QStringLiteral("ms"), QStringLiteral("2500"));
    parser.addOption(smoke_wait);
    const QCommandLineOption smoke_unfold(
        QStringLiteral("smoke-unfold"),
        QStringLiteral("Desplegar los episodios de la serie a la vista en Descargas."));
    parser.addOption(smoke_unfold);
    const QCommandLineOption smoke_frames(
        QStringLiteral("smoke-frames"),
        QStringLiteral("Capturas sucesivas, 350 ms entre ellas (archivo-2.png, archivo-3.png…)."),
        QStringLiteral("n"), QStringLiteral("1"));
    parser.addOption(smoke_frames);
    const QCommandLineOption smoke_update_state(
        QStringLiteral("smoke-update-state"),
        QStringLiteral("Estado del actualizador para captura: uptodate, available, downloading, "
                       "ready, error, notify-available, notify-downloading o confirm-restart."),
        QStringLiteral("estado"));
    parser.addOption(smoke_update_state);
#ifndef QT_NO_DEBUG
    const QCommandLineOption smoke_driver(
        QStringLiteral("smoke-driver"),
        QStringLiteral("Puerto local desde el que scripts/smoke.py maneja la ventana oculta."),
        QStringLiteral("puerto"));
    const QCommandLineOption smoke_clock(QStringLiteral("smoke-clock"),
                                         QStringLiteral("Hora fija de la app, en ISO 8601."),
                                         QStringLiteral("hora"));
    const QCommandLineOption smoke_servers(
        QStringLiteral("smoke-servers"),
        QStringLiteral("Servidor local que responde por MEGA y Pixeldrain."),
        QStringLiteral("url"));
    parser.addOptions({smoke_driver, smoke_clock, smoke_servers});
#endif
    const QCommandLineOption smoke_theme(
        QStringLiteral("smoke-theme"),
        QStringLiteral("Tema de la captura, que queda en su perfil: dark, light o system."),
        QStringLiteral("tema"));
    parser.addOption(smoke_theme);
    parser.addOptions({api_base, smoke_image, smoke_size, smoke_page, smoke_settings,
                       profile_transfers, smoke_hidden_native, smoke_view, smoke_archive,
                       smoke_franchise, smoke_anime});
    // How Windows starts it at sign-in: in the tray, without the window.
    const QCommandLineOption tray(QStringLiteral("tray"),
                                  QStringLiteral("Empezar en la bandeja, sin abrir la ventana."));
    parser.addOption(tray);
    const QCommandLineOption quit_opt(
        QStringLiteral("quit"), QStringLiteral("Cerrar la instancia de AnimeHub en ejecución."));
    parser.addOption(quit_opt);
    const QCommandLineOption post_update_verify(
        QStringLiteral("post-update-verify"),
        QStringLiteral("Confirmar el arranque tras una actualización."), QStringLiteral("token"));
    parser.addOption(post_update_verify);
    // How the system starts it as the browser comes back from signing in (platform/link_scheme.h).
    const QCommandLineOption sign_in(
        QStringLiteral("sign-in"),
        QStringLiteral("Terminar el inicio de sesión que espera AnimeHub."),
        QStringLiteral("dirección"));
    parser.addOption(sign_in);
    // How Windows starts it when a notice is clicked while it is closed.
    const QCommandLineOption notification(
        QStringLiteral("notification"),
        QStringLiteral("Abrir lo que pide el aviso que se acaba de pulsar."));
    parser.addOption(notification);
    // COM adds this one by itself, in a form the parser would reject.
    auto arguments = QCoreApplication::arguments();
    arguments.removeIf([](const QString& argument) {
        return argument.compare(u"-Embedding", Qt::CaseInsensitive) == 0;
    });
    parser.process(arguments);
#ifndef QT_NO_DEBUG
    const auto driverPort = parser.value(smoke_driver).toUShort();
    if (parser.isSet(smoke_driver) &&
        (driverPort == 0 || parser.isSet(smoke_image) || !parser.isSet(smoke_hidden_native)))
        return 2;
    const bool driven = driverPort != 0;
#else
    constexpr bool driven = false;
#endif
    const bool smoke = parser.isSet(smoke_image) || driven;
    const bool smokeHidden = parser.isSet(smoke_hidden_native);
    if (parser.isSet(smoke_flow) &&
        (!smokeHidden ||
         !QStringList{QStringLiteral("create"), QStringLiteral("archive"),
                      QStringLiteral("settings"), QStringLiteral("navigate"),
                      QStringLiteral("catalog"), QStringLiteral("offer"), QStringLiteral("setup"),
                      QStringLiteral("speed"), QStringLiteral("speed-editor")}
              .contains(parser.value(smoke_flow))))
        return 2;
    if (smokeHidden && (!smoke || !parser.isSet(data_dir) ||
                        (QGuiApplication::platformName() != u"windows" &&
                         QGuiApplication::platformName() != u"xcb"))) {
        qCritical("Smoke nativo oculto requiere captura, perfil y plataforma windows o xcb");
        return 2;
    }
    if (parser.isSet(data_dir) && !QDir::isAbsolutePath(parser.value(data_dir))) {
        qCritical("--data-dir debe ser absoluto");
        return 2;
    }
    if (smoke && (!parser.isSet(data_dir) ||
                  (!smokeHidden && QGuiApplication::platformName() != u"offscreen"))) {
        qCritical("Smoke requiere --data-dir y QT_QPA_PLATFORM=offscreen");
        return 2;
    }
    const auto sizeMatch = QRegularExpression(QStringLiteral("^([0-9]{3,4})x([0-9]{3,4})$"))
                               .match(parser.value(smoke_size));
    const QStringList smokePages{QStringLiteral("library"),       QStringLiteral("library-grid"),
                                 QStringLiteral("catalog"),       QStringLiteral("schedule"),
                                 QStringLiteral("downloads"),     QStringLiteral("settings"),
                                 QStringLiteral("linked-devices")};
    if (smoke && (!sizeMatch.hasMatch() || !smokePages.contains(parser.value(smoke_page))))
        return 2;
    const QStringList smokeSettings{QStringLiteral("general"),        QStringLiteral("playback"),
                                    QStringLiteral("library"),        QStringLiteral("storage"),
                                    QStringLiteral("appearance"),     QStringLiteral("downloads"),
                                    QStringLiteral("network"),        QStringLiteral("anilist"),
                                    QStringLiteral("linked-devices"), QStringLiteral("about")};
    if (parser.isSet(smoke_settings) && (!smoke || parser.value(smoke_page) != u"settings" ||
                                         !smokeSettings.contains(parser.value(smoke_settings))))
        return 2;
    const QStringList smokeDialogs{
        QStringLiteral("offer-jdownloader"), QStringLiteral("offer-servers"),
        QStringLiteral("setup-install"),     QStringLiteral("setup-local"),
        QStringLiteral("setup-account"),     QStringLiteral("setup-test"),
        QStringLiteral("setup-test-error"),  QStringLiteral("changelog")};
    if (parser.isSet(smoke_dialog) &&
        (!smoke || !smokeDialogs.contains(parser.value(smoke_dialog))))
        return 2;
    const QStringList smokeUpdateStates{QStringLiteral("uptodate"),
                                        QStringLiteral("available"),
                                        QStringLiteral("downloading"),
                                        QStringLiteral("ready"),
                                        QStringLiteral("error"),
                                        QStringLiteral("notify-available"),
                                        QStringLiteral("notify-downloading"),
                                        QStringLiteral("confirm-restart")};
    if (parser.isSet(smoke_update_state) &&
        (!smoke || !smokeUpdateStates.contains(parser.value(smoke_update_state))))
        return 2;
    const QStringList smokeThemes{QStringLiteral("dark"), QStringLiteral("light"),
                                  QStringLiteral("system")};
    if (parser.isSet(smoke_theme) && (!smoke || !smokeThemes.contains(parser.value(smoke_theme))))
        return 2;
    if ((parser.isSet(quit_opt) && smoke) || (parser.isSet(smoke_sheet) && !smoke))
        return 2;
    bool waitValid = false;
    const int smokeWait = parser.value(smoke_wait).toInt(&waitValid);
    if ((parser.isSet(smoke_wait) || parser.isSet(smoke_unfold)) && !smoke)
        return 2;
    if (!waitValid || smokeWait < 500 || smokeWait > 12000)
        return 2;
    bool framesValid = false;
    const int smokeFrames = parser.value(smoke_frames).toInt(&framesValid);
    if (!framesValid || smokeFrames < 1 || smokeFrames > 6 ||
        (parser.isSet(smoke_frames) && !smoke))
        return 2;
    const QStringList smokeViews{QStringLiteral("grouped"), QStringLiteral("flat")};
    const bool librarySmokeOptions = parser.isSet(smoke_view) || parser.isSet(smoke_archive) ||
                                     parser.isSet(smoke_franchise) || parser.isSet(smoke_anime);
    bool franchiseIdValid = false;
    const qint64 smokeFranchiseId = parser.value(smoke_franchise).toLongLong(&franchiseIdValid);
    if ((librarySmokeOptions && (!smoke || !parser.value(smoke_page).startsWith(u"library"))) ||
        !smokeViews.contains(parser.value(smoke_view)) ||
        (parser.isSet(smoke_franchise) && (!franchiseIdValid || smokeFranchiseId <= 0)) ||
        (parser.isSet(smoke_anime) && parser.value(smoke_anime).trimmed().isEmpty()) ||
        (parser.isSet(smoke_franchise) && parser.isSet(smoke_anime)))
        return 2;
    if (smoke && !driven) {
        const auto logPath = parser.value(smoke_image) + QStringLiteral(".log");
        QDir().mkpath(QFileInfo(logPath).absolutePath());
        app.setProperty("smokeLogPath", logPath);
        qInstallMessageHandler([](QtMsgType type, const QMessageLogContext&, const QString& text) {
            QFile log(QCoreApplication::instance()->property("smokeLogPath").toString());
            if (log.open(QIODevice::WriteOnly | QIODevice::Append))
                log.write(QByteArray::number(type) + ": " + text.toUtf8() + '\n');
        });
    }
    // Before anything that may take long: a slow computer is no reason to go back to the version
    // before. From here on nobody goes back: what fails has to say so.
    if (parser.isSet(post_update_verify))
        animehub::update::UpdateService::signalHealthy(parser.value(post_update_verify));
    // A notice's button may need no window: the click it was started for says.
    const bool from_notice = parser.isSet(notification) && !smoke;
    const bool hidden =
        (parser.isSet(tray) || from_notice) && QSystemTrayIcon::isSystemTrayAvailable();

    animehub::app::AppPaths paths;
    paths.data = parser.isSet(data_dir)
                     ? QDir(parser.value(data_dir)).absolutePath()
                     : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    // A test profile stays one beside a `portable` marker.
    const auto portable = parser.isSet(data_dir)
                              ? std::nullopt
                              : animehub::backup::findPortable(animehub::platform::launcherPath());
    if (portable) {
        paths.portable = true;
        paths.data = portable->data;
    }
    paths.engines =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("engines"));
    paths.downloads = QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation))
                          .filePath(QStringLiteral("AnimeHub"));
    if (portable)
        paths.downloads = QDir(paths.data).filePath(QStringLiteral("downloads"));
    paths.isolated = parser.isSet(data_dir);
    const QFileInfo defaultProfile(
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    const QFileInfo selectedProfile(paths.data);
    const auto defaultCanonical = defaultProfile.canonicalFilePath();
    const auto selectedCanonical = selectedProfile.canonicalFilePath();
    if (paths.isolated &&
        (QDir(paths.data) == QDir(defaultProfile.absoluteFilePath()) ||
         (!defaultCanonical.isEmpty() && !selectedCanonical.isEmpty() &&
          defaultCanonical.compare(selectedCanonical, Qt::CaseInsensitive) == 0))) {
        qCritical("El perfil explícito no puede ser la biblioteca predeterminada");
        return 2;
    }
    if (paths.isolated && !selectedCanonical.isEmpty())
        paths.data = selectedCanonical;
    RestartAtExit restart; // outlives the lock, and the controller, which has the library open
    animehub::platform::FileLock library(animehub::app::lockPath(paths.data));
    if (parser.isSet(quit_opt)) {
        animehub::app::StartRequest quitting{.data = paths.data,
                                             .message = animehub::app::kQuitMessage};
        (void)animehub::app::takeLibrary(library, quitting);
        return 0;
    }
    if (portable && !portable->writable) {
        const auto problem =
            QStringLiteral("AnimeHub está en modo portable, pero no puede escribir en %1.\n\nMueve "
                           "su carpeta a un sitio en el que puedas escribir, o quita de ella el "
                           "archivo «portable» para usar la biblioteca de este equipo.")
                .arg(QDir::toNativeSeparators(paths.data));
        qCritical("%s", qPrintable(problem));
        QMessageBox::critical(nullptr, QStringLiteral("AnimeHub"), problem);
        return 1;
    }
    paths.smoke = smoke;
    paths.fromNotice = from_notice;
    paths.detectJDownloader = parser.value(smoke_dialog) != u"setup-install";
    paths.transfers = (!smoke || driven) && (!paths.isolated || parser.isSet(profile_transfers));
#ifndef QT_NO_DEBUG
    if (parser.isSet(smoke_clock)) {
        const auto now = QDateTime::fromString(parser.value(smoke_clock), Qt::ISODate);
        if (!smoke || !now.isValid() || !animehub::app::smoke::stopClock(now)) {
            qCritical("--smoke-clock: hora no válida o reloj que no se pudo fijar");
            return 2;
        }
    }
    if (parser.isSet(smoke_servers)) {
        if (!driven)
            return 2;
        paths.testServers = QUrl(parser.value(smoke_servers));
        paths.testTrash = QDir(paths.data).filePath(QStringLiteral("trash"));
    }
#endif
    if (paths.isolated)
        paths.downloads = QDir(paths.data).filePath(QStringLiteral("downloads"));
    if (parser.isSet(api_base)) {
        paths.apiBase = QUrl(parser.value(api_base));
        if (!paths.apiBase.isValid() || paths.apiBase.host().isEmpty() ||
            (paths.apiBase.scheme() != u"http" && paths.apiBase.scheme() != u"https"))
            return 2;
    }

    const bool shows = (!hidden || from_notice) && !smoke;
    animehub::app::StartRequest start{
        .data = paths.data,
        .installFolder = paths.isolated ? QString() : QCoreApplication::applicationDirPath(),
        .message = parser.isSet(sign_in)
                       ? animehub::app::kSignInMessage + parser.value(sign_in).toUtf8() + '\n'
                   : shows ? animehub::app::kShowMessage
                           : QByteArray(),
        .updated = parser.isSet(post_update_verify) && !smoke,
        .asks = shows};
    const bool made = QDir().mkpath(paths.data);
    switch (animehub::app::takeLibrary(library, start)) {
    case animehub::app::Turn::Mine:
        break;
    case animehub::app::Turn::Elsewhere:
        return smoke ? 6 : 0;
    case animehub::app::Turn::Again:
        restart.wanted = true;
        return 0;
    case animehub::app::Turn::Failed: {
        const auto problem = QStringLiteral("No se pudo abrir la biblioteca: ") +
                             animehub::app::display::storageError(
                                 made ? library.error() : QStringLiteral("permission denied"));
        qCritical("%s", qPrintable(problem));
        if (!smoke)
            QMessageBox::critical(nullptr, QStringLiteral("AnimeHub"), problem);
        return 1;
    }
    }
    paths.updated = start.updated;

    QQuickStyle::setStyle(QStringLiteral("AnimeHub.Controls"));

    if (!smoke || driven)
        paths.restore = animehub::backup::applyPendingRestore(paths.data);
    if (portable) {
        if (const auto moved = animehub::backup::followPortable(*portable); !moved) {
            paths.staleFiles = true;
            qWarning("portable folder: %s", qPrintable(moved.error().detail));
        }
        paths.account = animehub::backup::portableId(paths.data);
    }

    animehub::app::AppController controller(paths);
    if (!controller.ready()) {
        if (smoke) {
            qCritical("%s", qPrintable(controller.problem()));
            return 1;
        }
        restart.wanted = offerRescue(paths.data, controller.problem());
        return 1;
    }
    controller.listenForOtherInstances(paths.data);
    // Windows Restart Manager (Inno Setup) and OS logout request a direct clean quit without
    // showing CloseDialog or hiding to the tray.
    QObject::connect(
        &app, &QGuiApplication::commitDataRequest, &controller,
        [&controller](QSessionManager&) { controller.quit(); }, Qt::DirectConnection);

    animehub::app::AmbientPalette::configure(
        QDir(paths.data).filePath(QStringLiteral("cache/ambient-colors.json")));

    // Declared before the engine so it outlives it.
    ImageCacheFactory images(
        QDir(paths.data).filePath(QStringLiteral("cache/images")),
        [&controller](const QUrl& url) {
            QMetaObject::invokeMethod(
                &controller, [&controller, url] { controller.reportBrokenMediaUrl(url); },
                Qt::QueuedConnection);
        },
        controller.proxy()->currentConfig(), controller.proxy()->currentPassword());
    QObject::connect(controller.proxy(), &animehub::app::ProxyView::proxyApplied, images.relay(),
                     [&images](const animehub::network::ProxyConfig& config,
                               const QString& password) { images.updateProxy(config, password); });
    QQmlApplicationEngine engine;
    engine.setNetworkAccessManagerFactory(&images);
    engine.addImageProvider(QStringLiteral("glyph"), new animehub::app::GlyphProvider);
    engine.addImageProvider(QStringLiteral("wash"), new animehub::app::WashProvider);
    engine.setInitialProperties({{QStringLiteral("app"), QVariant::fromValue(&controller)},
                                 {QStringLiteral("smokeHidden"), smokeHidden},
                                 {QStringLiteral("visible"), !hidden && !smokeHidden}});
    auto* tokens = engine.singletonInstance<QObject*>("AnimeHub.Controls", "Tokens");
    if (!tokens)
        return cannotShow(smoke);
    // The theme, for the controls and for what the system draws: the title bar, its dialogs.
    using Theme = animehub::app::AppSettings::Theme;
    auto* settings = controller.settings();
    if (parser.isSet(smoke_theme)) {
        const auto name = parser.value(smoke_theme);
        settings->setTheme(name == u"light"    ? Theme::Light
                           : name == u"system" ? Theme::System
                                               : Theme::Dark);
    }
    const auto wearTheme = [settings, tokens] {
        const auto theme = settings->theme();
        const auto scheme = theme == Theme::Light    ? Qt::ColorScheme::Light
                            : theme == Theme::System ? Qt::ColorScheme::Unknown
                                                     : Qt::ColorScheme::Dark;
        QGuiApplication::styleHints()->setColorScheme(scheme);
        tokens->setProperty("scheme", QVariant::fromValue(scheme));
    };
    wearTheme();
    QObject::connect(settings, &animehub::app::AppSettings::themeChanged, tokens, wearTheme);
    engine.loadFromModule("AnimeHub", "Main");
    if (engine.rootObjects().isEmpty())
        return cannotShow(smoke);
    // Ensure InputModality installs its event filter immediately before the first interaction.
    const auto* modality = engine.singletonInstance<animehub::app::InputModality*>(
        QStringLiteral("AnimeHub"), QStringLiteral("InputModality"));
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (!window || !modality)
        return cannotShow(smoke);
    new animehub::app::FocusPath(window, modality, tokens->property("topBarHeight").toReal());
    if (!smoke)
        new animehub::app::WindowRest(window, [&controller] { return controller.playing(); });
    if (smoke || !window->isVisible()) {
        controller.start();
    } else {
        // The window's first frame goes first: the queue, the network (which may look for a proxy)
        // and the tray wait for it. A window that shows none, minimized, starts them anyway.
        auto* due = new QTimer(&controller);
        due->setSingleShot(true);
        QObject::connect(due, &QTimer::timeout, &controller, [&controller, due] {
            due->deleteLater();
            controller.start();
        });
        QObject::connect(
            window, &QQuickWindow::frameSwapped, due, [due] { due->start(0); },
            Qt::SingleShotConnection);
        due->start(std::chrono::seconds(2));
    }
    if (smoke) {
        QMetaObject::invokeMethod(window, "makeDialogs");
        if (!smokeHidden)
            window->setVisibility(QWindow::Windowed);
        window->resize(sizeMatch.captured(1).toInt(), sizeMatch.captured(2).toInt());
        if (smokeHidden) {
            if (window->isVisible())
                return 7;
            // Without a limit of its own, Windows cuts a window to the size of the desktop.
            window->setMaximumSize(window->size());
            window->create(); // Creates a hidden window; never calls show or activates it.
            // X11 announces a window's size when it is mapped, and this one never is: without
            // it, the content and the dialogs keep the size they were declared with.
            QResizeEvent sized(window->size(), QSize());
            QCoreApplication::sendEvent(window, &sized);
        }
        auto* heartbeat = new QTimer(&app);
        QObject::connect(heartbeat, &QTimer::timeout, &app, [] { animehub::app::smoke::beat(); });
        heartbeat->start(1000);
#ifndef QT_NO_DEBUG
        if (driven) {
            const animehub::app::smoke::Driver driver(window, &controller.network(),
                                                      controller.downloads(), controller.updater(),
                                                      driverPort);
            const int code = QApplication::exec();
            restart.wanted = controller.restarting();
            return code;
        }
#endif
        const auto pageName = parser.value(smoke_page);
        const int pageIndex = pageName == u"downloads"  ? 3
                              : pageName == u"schedule" ? 2
                              : pageName == u"catalog"  ? 1
                                                        : 0;
        const auto updateStateName = parser.value(smoke_update_state);
        if (!updateStateName.isEmpty()) {
            controller.updater()->previewState(updateStateName);
        }
        QMetaObject::invokeMethod(window, "showPage", Q_ARG(QVariant, QVariant(pageIndex)));
        if (parser.isSet(smoke_sheet)) {
            QQmlComponent component(
                &engine,
                QUrl::fromLocalFile(QFileInfo(parser.value(smoke_sheet)).absoluteFilePath()));
            auto* sheet = qobject_cast<QQuickItem*>(component.createWithInitialProperties(
                {{QStringLiteral("app"), QVariant::fromValue(&controller)},
                 {QStringLiteral("parent"), QVariant::fromValue(window->contentItem())},
                 {QStringLiteral("z"), 100},
                 {QStringLiteral("width"), window->width()},
                 {QStringLiteral("height"), window->height()}}));
            if (!sheet) {
                qCritical("%s", qPrintable(component.errorString()));
                return 5;
            }
            sheet->QObject::setParent(window);
        }
        if (parser.value(smoke_page).startsWith(u"library")) {
            if (parser.isSet(smoke_view))
                controller.library()->setGrouped(parser.value(smoke_view) == u"grouped");
            controller.library()->setArchivedOnly(parser.isSet(smoke_archive));
            auto* page = window->findChild<QObject*>(QStringLiteral("libraryPage"));
            if (!page)
                return 5;
            if (parser.value(smoke_page) == u"library-grid") {
                page->setProperty("showGrid", true);
            } else if (parser.isSet(smoke_franchise)) {
                page->setProperty("selected", QString());
                page->setProperty("selectedGroup", smokeFranchiseId);
                controller.library()->openFranchise(smokeFranchiseId);
                if (controller.library()->franchise().isEmpty())
                    return 5;
            } else if (parser.isSet(smoke_anime)) {
                if (!controller.library()->contains(parser.value(smoke_anime)))
                    return 5;
                QMetaObject::invokeMethod(page, "select",
                                          Q_ARG(QVariant, parser.value(smoke_anime)),
                                          Q_ARG(QVariant, false));
            }
        }
        // Ajustes on one of its categories; linked-devices is Ajustes on that category.
        if (parser.value(smoke_page) == u"settings" ||
            parser.value(smoke_page) == u"linked-devices") {
            auto* dialog = window->findChild<QObject*>(QStringLiteral("settingsDialog"));
            if (!dialog)
                return 5;
            // Popup.Item: a window of its own would show on screen.
            const auto popupType = dialog->property("popupType");
            if (smokeHidden && (!popupType.isValid() || popupType.toInt() != 0))
                return 5;
            const auto category = parser.value(smoke_page) == u"linked-devices"
                                      ? QStringLiteral("linked-devices")
                                      : parser.value(smoke_settings);
            QVariant opened;
            if (!QMetaObject::invokeMethod(dialog, "openAt", Q_RETURN_ARG(QVariant, opened),
                                           Q_ARG(QVariant, category)) ||
                !opened.toBool())
                return 5;
        }
        // The series on view unfolded into its episodes, once the queue is on the page.
        if (parser.isSet(smoke_unfold)) {
            QTimer::singleShot(1000, &app, [window, &controller] {
                if (auto* page = window->findChild<QObject*>(QStringLiteral("downloadsPage")))
                    QMetaObject::invokeMethod(
                        page, "toggle", Q_ARG(QVariant, controller.downloads()->headerSlug()));
            });
        }
        // JDownloader's offer and setup, without a download or a connection behind them,
        // opened once the page has settled (--smoke-wait).
        const auto dialogName = parser.value(smoke_dialog);
        auto* setup = window->findChild<QObject*>(QStringLiteral("jdSetup"));
        auto* offer = window->findChild<QObject*>(QStringLiteral("downloadOffer"));
        auto* changelog = window->findChild<QObject*>(QStringLiteral("changelogDialog"));
        if (!dialogName.isEmpty() && (!setup || !offer || !changelog))
            return 5;
        // "setup-test" shows the test running: its local API is a port that takes the
        // connection and never answers. "setup-test-error" uses the profile's, a closed port.
        auto* silent = new QTcpServer(&app);
        if (dialogName == u"setup-test") {
            if (!silent->listen(QHostAddress::LocalHost))
                return 5;
            controller.settings()->setJdEndpoint(
                QStringLiteral("http://127.0.0.1:%1").arg(silent->serverPort()));
        }
        auto* dialog = dialogName.isEmpty()               ? nullptr
                       : dialogName == u"changelog"       ? changelog
                       : dialogName.startsWith(u"offer-") ? offer
                                                          : setup;
        if (updateStateName == u"confirm-restart") {
            auto* restartDialog =
                window->findChild<QObject*>(QStringLiteral("updateRestartDialog"));
            if (!restartDialog)
                return 5;
            if (!dialog)
                dialog = restartDialog;
            QTimer::singleShot(
                300, &app, [&controller] { controller.updater()->requestRestartConfirmation(); });
        }
        QTimer::singleShot(smokeWait, &app, [&controller, setup, changelog, dialogName] {
            if (dialogName == u"changelog") {
                QMetaObject::invokeMethod(changelog, "open");
            } else if (dialogName.startsWith(u"offer-")) {
                using animehub::api::Provider;
                controller.downloads()->previewOffer(
                    dialogName == u"offer-servers"
                        ? animehub::app::DownloadsView::Offer::Servers
                        : animehub::app::DownloadsView::Offer::JDownloader,
                    QStringLiteral("Tougen Anki: Nikko Kegon no Taki-hen"), 5,
                    {Provider::OneFichier, Provider::Mp4Upload});
            } else if (dialogName.startsWith(u"setup-")) {
                const int step = dialogName == u"setup-install"         ? 0
                                 : dialogName.startsWith(u"setup-test") ? 2
                                                                        : 1;
                QMetaObject::invokeMethod(setup, "begin", Q_ARG(QVariant, step),
                                          Q_ARG(QVariant, dialogName == u"setup-account"));
            }
        });
        // A hidden window has no regular render loop. Render a few frames so asynchronous
        // images and the product's own fade-in transitions settle before the evidence frame.
        auto* warmup = new QTimer(&app);
        warmup->setInterval(100);
        QObject::connect(warmup, &QTimer::timeout, window, [window, smokeHidden] {
            if (smokeHidden && window->isVisible()) {
                QCoreApplication::exit(7);
                return;
            }
            window->grabWindow();
        });
        if (!parser.isSet(smoke_flow)) // a flow draws its own frames, when it waits
            warmup->start();
        const auto capture = [window, warmup, smokeHidden, file = parser.value(smoke_image),
                              frames = smokeFrames, &app](int code) {
            warmup->stop();
            if (auto* grid = window->findChild<QObject*>(QStringLiteral("franchiseWorks"))) {
                qInfo("Smoke franchise grid: height=%.1f contentY=%.1f originY=%.1f",
                      grid->property("height").toDouble(), grid->property("contentY").toDouble(),
                      grid->property("originY").toDouble());
                if (auto* header = grid->property("headerItem").value<QObject*>())
                    qInfo("Smoke franchise header: y=%.1f height=%.1f",
                          header->property("y").toDouble(), header->property("height").toDouble());
            }
            if (smokeHidden && window->isVisible()) {
                QCoreApplication::exit(7);
                return;
            }
            QDir().mkpath(QFileInfo(file).absolutePath());
            // Successive frames show what moves; the warm-up keeps frames coming between them.
            auto* shot = new QTimer(&app);
            shot->setInterval(350);
            auto taken = std::make_shared<int>(0);
            const auto take = [window, warmup, shot, taken, file, frames, code] {
                warmup->stop();
                const QFileInfo info(file);
                const auto path =
                    *taken == 0 ? file
                                : info.absolutePath() + u'/' + info.completeBaseName() + u'-' +
                                      QString::number(*taken + 1) + u'.' + info.suffix();
                const auto image = window->grabWindow();
                if (image.isNull() || !image.save(path)) {
                    qCritical("Smoke: captura vacía o no guardada");
                    QCoreApplication::exit(3);
                    return;
                }
                qInfo("Smoke: %dx%d guardada", image.width(), image.height());
                if (++*taken >= frames) {
                    shot->stop();
                    QCoreApplication::exit(code);
                    return;
                }
                warmup->start();
            };
            QObject::connect(shot, &QTimer::timeout, window, take);
            take();
            if (*taken < frames)
                shot->start();
        };
        // The capture shows where the flow ended, also when it failed.
        if (parser.isSet(smoke_flow)) {
            QTimer::singleShot(
                0, &app, [window, &controller, capture, flow = parser.value(smoke_flow)] {
                    bool passed = false;
                    {
                        animehub::app::smoke::Stage stage(window, &controller.network());
                        passed = animehub::app::runSmokeFlow(stage, controller.library(), flow,
                                                             controller.downloads());
                        stage.settle();
                    }
                    capture(passed ? 0 : 8);
                });
        } else if (dialog) {
            // Not at a fixed time: once the dialog is open, its transition over, and the state
            // it is captured in reached.
            auto* ready = new QTimer(&app);
            ready->setInterval(100);
            auto openedFor = std::make_shared<int>(0);
            QObject::connect(ready, &QTimer::timeout, &app,
                             [ready, dialog, openedFor, capture, &controller, dialogName] {
                                 const auto* jd = controller.jdownloader();
                                 const bool state = dialogName == u"setup-test" ? jd->testing()
                                                    : dialogName == u"setup-test-error"
                                                        ? !jd->testProblem().isEmpty()
                                                        : true;
                                 *openedFor = dialog->property("opened").toBool() && state
                                                  ? *openedFor + 1
                                                  : 0;
                                 if (*openedFor < 5) // half a second open and settled
                                     return;
                                 ready->stop();
                                 capture(0);
                             });
            ready->start();
        } else {
            QTimer::singleShot(smokeWait, &app, [capture] { capture(0); });
        }
        // A flow waits for what it needs, each wait with its own limit.
        if (!parser.isSet(smoke_flow))
            QTimer::singleShot(25000, &app, [] { QCoreApplication::exit(4); });
    }
    const int code = QApplication::exec();
    restart.wanted = controller.restarting();
    return code;
}

#include "main.moc"
