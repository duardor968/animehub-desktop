#include "player.h"

#include "mpv_session.h"
#include "playlist_tracker.h"
#include "util/in_pool.h"
#include "vlc_session.h"

#ifdef Q_OS_WIN
#include "mpc_session.h"
#else
#include "mpris_session.h"
#endif

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUuid>

#include <algorithm>
#include <array>
#include <utility>

namespace animehub::playback {
namespace {

constexpr auto kPotPlayerSampleInterval = std::chrono::seconds(1);
// How long a playback waits for the player before it to close.
constexpr auto kClosingWait = std::chrono::seconds(5);

// AnimeHub's mpv profile, as the build stages it (mpv/ in the sources, ModernZ and thumbfast).
constexpr QLatin1StringView kProfileConfig("mpv.conf");
constexpr QLatin1StringView kProfileInput("input.conf");
constexpr QLatin1StringView kProfileFonts("fonts");
constexpr QLatin1StringView kProfileScript("scripts/animehub");
constexpr std::array kProfileFiles{
    kProfileConfig,
    kProfileInput,
    QLatin1StringView("scripts/animehub/main.lua"),
    QLatin1StringView("scripts/animehub/anime4k.lua"),
    QLatin1StringView("scripts/animehub/thumbfast.lua"),
    QLatin1StringView("scripts/animehub/modernz/main.lua"),
    QLatin1StringView("scripts/animehub/modernz/modernz.lua"),
    QLatin1StringView("scripts/animehub/modernz/modernz-locale.json"),
    QLatin1StringView("fonts/modernz-icons.ttf")};

// "Show · Episodio 3 · 12 min 34 s (1).jpg": the title AnimeHub gives the file, the minute, and a
// number that tells apart the ones of the same second.
QString screenshotName() {
    return QStringLiteral("%{media-title} · %wm min %wS s (%#01n)");
}

// "/seek=hh:mm:ss", as PotPlayer takes a start position.
QString seekOption(qint64 ms) {
    const qint64 total = ms / 1000;
    return QStringLiteral("/seek=%1:%2:%3")
        .arg(total / 3600, 2, 10, QLatin1Char('0'))
        .arg((total % 3600) / 60, 2, 10, QLatin1Char('0'))
        .arg(total % 60, 2, 10, QLatin1Char('0'));
}

// Where a player starts: an update replaces the folder of the bundled one, and a Linux user's own
// mpv setup may save its screenshots here.
QString playerWorkingDirectory() {
    const auto pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    return QFileInfo(pictures).isDir() ? pictures : QDir::homePath();
}

// Detached and without AnimeHub's standard handles: the video outlives AnimeHub and holds nothing
// of it open.
std::optional<qint64> startDetached(const QString& program, const QStringList& arguments,
                                    const QString& working_directory) {
    QProcess player;
    player.setProgram(program);
    player.setArguments(arguments);
    player.setWorkingDirectory(working_directory);
    player.setStandardInputFile(QProcess::nullDevice());
    player.setStandardOutputFile(QProcess::nullDevice());
    player.setStandardErrorFile(QProcess::nullDevice());
    qint64 pid = 0;
    if (!player.startDetached(&pid)) {
        return std::nullopt;
    }
    return pid;
}

std::optional<qint64> startPlayer(const PlayerSettings& settings, const QString& program,
                                  const QStringList& arguments) {
    return settings.startPlayer ? settings.startPlayer(program, arguments)
                                : startDetached(program, arguments, playerWorkingDirectory());
}

QString cannotOpen(platform::PlayerId id) {
    return QStringLiteral("No se pudo abrir %1.").arg(platform::playerName(id));
}

// A new IPC server's name, as mpv takes it and as QLocalSocket does.
struct IpcServer {
    QString option;
    QString socket;
};

IpcServer newIpcServer(const std::optional<platform::PlayerApp>& app) {
    const auto name = QStringLiteral("animehub-mpv-") + QUuid::createUuid().toString(QUuid::Id128);
#ifdef Q_OS_WIN
    Q_UNUSED(app);
    return {.option = QStringLiteral("\\\\.\\pipe\\") + name, .socket = name};
#else
    // A Unix socket in the user's private runtime folder, or in the part of it a Flatpak shares
    // with its sandbox; QLocalSocket takes its full path.
    QDir folder(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation));
    if (app && !app->flatpakId.isEmpty()) {
        const auto shared = folder.filePath(QStringLiteral("app/") + app->flatpakId);
        QDir().mkpath(shared);
        folder.setPath(shared);
    }
    return {.option = folder.filePath(name), .socket = folder.filePath(name)};
#endif
}

#ifndef Q_OS_WIN
// What `app` is started with: `arguments` or, in Flatpak, those inside its sandbox, each of
// `items` handed over as its own desktop entry does ("@@ file @@").
QStringList commandOf(const platform::PlayerApp& app, const QStringList& arguments,
                      const QList<PlaylistItem>& items) {
    if (app.flatpakId.isEmpty()) {
        return arguments;
    }
    QStringList command{QStringLiteral("run"), QStringLiteral("--file-forwarding"), app.flatpakId};
    for (const auto& argument : arguments) {
        if (std::ranges::contains(items, argument, &PlaylistItem::filePath)) {
            command << QStringLiteral("@@") << argument << QStringLiteral("@@");
        } else {
            command << argument;
        }
    }
    return command;
}

// The player's name on the session bus, after "org.mpris.MediaPlayer2.".
QString mprisName(platform::PlayerId id) {
    switch (id) {
    case platform::PlayerId::Vlc:
        return QStringLiteral("vlc");
    case platform::PlayerId::Celluloid:
        return QStringLiteral("io.github.celluloid_player.Celluloid");
    case platform::PlayerId::Haruna:
        return QStringLiteral("haruna");
    case platform::PlayerId::SmPlayer:
        return QStringLiteral("smplayer");
    case platform::PlayerId::Clapper:
        return QStringLiteral("Clapper");
    case platform::PlayerId::Showtime:
        return QStringLiteral("org.gnome.Showtime");
    default:
        return {};
    }
}
#endif

} // namespace

QString screenshotFolder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation))
        .filePath(QStringLiteral("AnimeHub"));
}

Player::Player(library::LibraryRepository& library, std::function<PlayerSettings()> settings,
               std::function<bool(const QString&)> open_with_system, QObject* parent)
    : QObject(parent), library_(library), settings_(std::move(settings)),
      open_with_system_(std::move(open_with_system)) {
    next_timer_.setSingleShot(true);
    next_timer_.setInterval(kClosingWait);
    connect(&next_timer_, &QTimer::timeout, this, &Player::startNext);
}

Player::~Player() {
    if (session_) {
        session_->finish(); // saves where it was; the player goes on
    }
}

bool Player::isTracking() const {
    return session_ != nullptr;
}

PotPlayerControl platformPotPlayer() {
    return {.start =
                [](const QString& program, const QStringList& arguments) {
                    return startDetached(program, arguments, QFileInfo(program).absolutePath());
                },
            .sample = platform::samplePotPlayer,
            .watchExit = platform::watchExit,
            .close =
                [](qint64 pid) {
                    QThreadPool::globalInstance()->start([pid] {
                        static_cast<void>(
                            platform::closePotPlayer(pid, std::chrono::milliseconds{0}));
                    });
                },
            .seek = platform::seekPotPlayer};
}

std::expected<void, QString> Player::play(PlayRequest request) {
    const auto settings = settings_();
    request.isThere = settings.isThere;
    if (!QFileInfo(request.filePath).isFile() ||
        (request.isThere && !request.isThere(request.filePath))) {
        return std::unexpected(QStringLiteral("El archivo ya no está en el disco."));
    }
    next_ = {}; // one that had not started yet
    next_timer_.stop();
    ++plays_;
    closeCurrent();
    if (settings.kind == PlayerKind::Bundled) {
        if (!settings.graphicsAdapter || settings.userMpvConfig) {
            return playWithMpv(request, settings, std::nullopt);
        }
        // Windows takes its time to list the cards.
        startAfter(settings.graphicsAdapter, [this, request, settings](const QString& adapter) {
            return playWithMpv(request, settings, std::nullopt, adapter);
        });
        return {};
    }
    if (settings.kind == PlayerKind::App) {
        if (!settings.app) {
            return std::unexpected(
                QStringLiteral("No se encuentra el reproductor seleccionado. Indica su ejecutable "
                               "en Ajustes › Reproducción."));
        }
        return playWithApp(request, settings, *settings.app);
    }
    if (!settings.systemPlayer) {
        return playWithSystem(request);
    }
    // Linux runs a program for it, that may take its time.
    startAfter([ask = settings.systemPlayer,
                suffix = QFileInfo(request.filePath).suffix()] { return ask(suffix); },
               [this, request, settings](const std::optional<platform::PlayerApp>& app) {
                   // One of those it can follow: as if chosen.
                   return app ? playWithApp(request, settings, *app) : playWithSystem(request);
               });
    return {};
}

template <typename Ask, typename Start> void Player::startAfter(Ask ask, Start start) {
    util::inPool(this, std::move(ask),
                 [this, asked = plays_, start = std::move(start)](const auto& answer) {
                     if (asked != plays_) {
                         return; // another playback since
                     }
                     if (const auto started = start(answer); !started) {
                         emit problem(started.error());
                     }
                 });
}

Player::Started Player::playWithSystem(const PlayRequest& request) {
    if (!open_with_system_ || !open_with_system_(request.filePath)) {
#ifdef Q_OS_WIN
        return std::unexpected(
            QStringLiteral("Windows no tiene una aplicación asociada a este tipo de archivo."));
#else
        return std::unexpected(
            QStringLiteral("El sistema no tiene una aplicación asociada a este tipo de archivo."));
#endif
    }
    // Without a way to follow the system player, opening the file counts as watching it.
    QList<library::EpisodeKey> watched{{.slug = request.slug, .number = request.number}};
    watched += playlistFor(library_, request).first().sharing;
    for (const auto& episode : std::as_const(watched)) {
        if (auto stored = markPlayed(library_, episode); !stored) {
            return std::unexpected(stored.error().message);
        }
        emit progressChanged(episode.slug, episode.number);
    }
    return {};
}

Player::Started Player::playWithApp(const PlayRequest& request, const PlayerSettings& settings,
                                    const platform::PlayerApp& app) {
    if (app.program.isEmpty()) {
        return std::unexpected(
            QStringLiteral("No se encuentra %1. Indica su ejecutable en Ajustes › Reproducción.")
                .arg(platform::playerName(app.id)));
    }
    switch (app.id) {
    case platform::PlayerId::Mpv:
        return playWithMpv(request, settings, app);
    case platform::PlayerId::PotPlayer:
        return playWithPotPlayer(request, settings, app.program);
    case platform::PlayerId::Vlc:
        return playWithVlc(request, settings, app);
#ifdef Q_OS_WIN
    case platform::PlayerId::MpcHc:
    case platform::PlayerId::MpcBe:
        return playWithMpc(request, settings, app);
#else
    // These open in the window they have open, so the one closing goes first.
    case platform::PlayerId::Celluloid:
        return afterClosing(
            [this, request, settings, app] { return playWithCelluloid(request, settings, app); });
    case platform::PlayerId::Haruna:
    case platform::PlayerId::SmPlayer:
    case platform::PlayerId::Clapper:
    case platform::PlayerId::Showtime:
        return afterClosing(
            [this, request, settings, app] { return playWithMpris(request, settings, app); });
#endif
    default:
        return std::unexpected(cannotOpen(app.id)); // of the other system
    }
}

void Player::follow(std::unique_ptr<PlaybackSession> session, const QString& name,
                    std::function<void()> lost) {
    auto* followed = session.get();
    session_ = std::move(session);
    connect(followed, &PlaybackSession::progressChanged, this, &Player::progressChanged);
    connect(followed, &PlaybackSession::gone, this, [this, followed] { drop(followed); });
    connect(followed, &PlaybackSession::unreachable, this,
            [this, followed, name, lost = std::move(lost)] {
                const bool current = session_.get() == followed;
                drop(followed);
                if (!current) {
                    return;
                }
                if (lost) {
                    lost();
                    return;
                }
                emit problem(QStringLiteral("No se puede seguir la reproducción en %1. Marca el "
                                            "episodio como visto al terminarlo.")
                                 .arg(name));
            });
}

void Player::drop(PlaybackSession* session) {
    session->finish();
    session->disconnect(this);
    session->deleteLater(); // often called from its own signal
    if (session_.get() == session) {
        static_cast<void>(session_.release());
        return;
    }
    std::erase_if(closing_, [session](std::unique_ptr<PlaybackSession>& closing) {
        if (closing.get() != session) {
            return false;
        }
        static_cast<void>(closing.release());
        return true;
    });
    if (closing_.empty() && next_) {
        startNext();
    }
}

void Player::closeCurrent() {
    if (!session_) {
        return;
    }
    auto* closing = session_.get();
    closing_.push_back(std::move(session_));
    closing->close();
}

Player::Started Player::afterClosing(std::function<Started()> start) {
    if (closing_.empty()) {
        return start();
    }
    next_ = std::move(start);
    next_timer_.start();
    return {};
}

void Player::startNext() {
    next_timer_.stop();
    // One that did not close by now stays open, on its own.
    const auto next = std::exchange(next_, {});
    while (!closing_.empty()) {
        drop(closing_.back().get());
    }
    if (const auto started = next ? next() : Started{}; !started) {
        emit problem(started.error());
    }
}

Player::Started Player::playWithMpv(const PlayRequest& request, const PlayerSettings& settings,
                                    const std::optional<platform::PlayerApp>& app,
                                    const QString& graphics_adapter) {
    // The user's own mpv, the system's player, keeps the user's own settings.
    auto mpv = settings;
    if (app) {
        mpv.mpvExecutable = app->program;
        mpv.userMpvConfig = true;
        mpv.startMpv = {};
    }
    if (!mpv.startMpv && !(app && mpv.startPlayer) &&
        !QFileInfo(mpv.mpvExecutable).isExecutable()) {
#ifdef Q_OS_WIN
        return std::unexpected(QStringLiteral("No se encuentra el reproductor incluido (mpv)."));
#else
        // Linux uses the system's mpv: the project publishes no Linux build to ship.
        return std::unexpected(QStringLiteral("Para reproducir con mpv, instala el paquete mpv o "
                                              "elige la aplicación predeterminada en Ajustes."));
#endif
    }
    if (!mpv.userMpvConfig) {
        QDir().mkpath(mpv.configDirectory);
    }
    const auto server = newIpcServer(app);
    auto launch = mpvLaunch(library_, request, mpv, server.option, graphics_adapter);
#ifndef Q_OS_WIN
    if (app) {
        launch.arguments = commandOf(*app, launch.arguments, launch.items);
    }
#endif
    std::optional<qint64> pid;
    if (mpv.startMpv) {
        pid = mpv.startMpv(mpv.mpvExecutable, launch.arguments) ? std::optional<qint64>(0)
                                                                : std::nullopt;
    } else if (app) {
        pid = startPlayer(mpv, mpv.mpvExecutable, launch.arguments);
    } else {
        pid = startDetached(mpv.mpvExecutable, launch.arguments, playerWorkingDirectory());
    }
    if (!pid) {
#ifdef Q_OS_WIN
        if (!app) {
            return std::unexpected(
                QStringLiteral("No se pudo abrir el reproductor incluido (mpv)."));
        }
#endif
        return std::unexpected(cannotOpen(platform::PlayerId::Mpv));
    }
    auto session = std::make_unique<MpvSession>(library_, request, std::move(launch.items),
                                                server.socket, std::move(launch.appends), false);
    auto* followed = session.get();
    follow(std::move(session), platform::playerName(platform::PlayerId::Mpv));
    followed->watchProcess(*pid);
    followed->connectToPlayer();
    return {};
}

Player::Started Player::playWithVlc(const PlayRequest& request, const PlayerSettings& settings,
                                    const platform::PlayerApp& app) {
    const auto items = playlistFor(library_, request, settings.episodeLabel);
    const auto control = VlcInterface::create();
    const auto line = vlcCommandLine(app.program, items, control);
    auto arguments = line.arguments();
#ifndef Q_OS_WIN
    arguments = commandOf(app, arguments, items);
#endif
    const auto pid = startPlayer(settings, app.program, arguments);
    if (!pid) {
        return std::unexpected(cannotOpen(app.id));
    }
    auto session = std::make_unique<VlcSession>(library_, request, items, line.files(), control);
    auto* followed = session.get();
    std::function<void()> lost;
#ifndef Q_OS_WIN
    lost = [this, request, items, app] { followOverMpris(request, items, app, 0); };
#endif
    follow(std::move(session), platform::playerName(app.id), std::move(lost));
    followed->watchProcess(*pid);
    return {};
}

#ifdef Q_OS_WIN
Player::Started Player::playWithMpc(const PlayRequest& request, const PlayerSettings& settings,
                                    const platform::PlayerApp& app) {
    auto session = std::make_unique<MpcSession>(
        library_, request, playlistFor(library_, request, settings.episodeLabel));
    const auto pid = startPlayer(settings, app.program, session->commandLine(app.program, request));
    if (!pid) {
        return std::unexpected(cannotOpen(app.id));
    }
    auto* followed = session.get();
    follow(std::move(session), platform::playerName(app.id));
    followed->started(*pid);
    return {};
}
#else
Player::Started Player::playWithCelluloid(const PlayRequest& request,
                                          const PlayerSettings& settings,
                                          const platform::PlayerApp& app) {
    const auto items = playlistFor(library_, request, settings.episodeLabel);
    const auto server = newIpcServer(app);
    QStringList arguments{QStringLiteral("--new-window"),
                          QStringLiteral("--mpv-input-ipc-server=") + server.option};
    if (request.startMs > 0) {
        arguments << QStringLiteral("--mpv-start=") +
                         QString::number(static_cast<double>(request.startMs) / 1000.0, 'f', 1);
    }
    for (const auto& item : items) {
        arguments << item.filePath;
    }
    const auto pid = startPlayer(settings, app.program, commandOf(app, arguments, items));
    if (!pid) {
        return std::unexpected(cannotOpen(app.id));
    }
    auto session = std::make_unique<MpvSession>(library_, request, items, server.socket,
                                                QList<QJsonObject>{}, true);
    auto* followed = session.get();
    // With a window of its own already open, Celluloid opens another one there, without the
    // server.
    follow(std::move(session), platform::playerName(app.id),
           [this, request, items, app] { followOverMpris(request, items, app, 0); });
    followed->watchProcess(*pid);
    followed->connectToPlayer();
    return {};
}

Player::Started Player::playWithMpris(const PlayRequest& request, const PlayerSettings& settings,
                                      const platform::PlayerApp& app) {
    auto items = playlistFor(library_, request, settings.episodeLabel);
    QStringList arguments;
    if (app.id == platform::PlayerId::Showtime) {
        // It has no list, and opens each file in a window.
        items.resize(1);
        arguments << QStringLiteral("--new-window");
    }
    for (const auto& item : std::as_const(items)) {
        arguments << item.filePath;
    }
    const auto pid = startPlayer(settings, app.program, commandOf(app, arguments, items));
    if (!pid) {
        return std::unexpected(cannotOpen(app.id));
    }
    followOverMpris(request, items, app, *pid);
    return {};
}

void Player::followOverMpris(const PlayRequest& request, const QList<PlaylistItem>& items,
                             const platform::PlayerApp& app, qint64 pid) {
    auto session = std::make_unique<MprisSession>(library_, request, items, mprisName(app.id));
    auto* followed = session.get();
    follow(std::move(session), platform::playerName(app.id));
    if (pid > 0) {
        followed->watchProcess(pid);
    }
}
#endif

PotPlayerLaunch potPlayerLaunch(library::LibraryRepository& library, const PlayRequest& request) {
    // Its own process, so the window followed is this playback's.
    QStringList options{QStringLiteral("/new")};
    if (request.startMs > 0) {
        options.append(seekOption(request.startMs));
    }
    CommandLine line({}, options);
    PotPlayerLaunch launch;
    for (const auto& item : playlistFor(library, request)) {
        if (!line.addFile({item.filePath})) {
            break;
        }
        launch.items.append(item);
        if (const auto folder = QFileInfo(item.filePath).absolutePath();
            !launch.folders.contains(folder)) {
            launch.folders.append(folder);
        }
    }
    launch.arguments = line.arguments();
    return launch;
}

MpvLaunch mpvLaunch(library::LibraryRepository& library, const PlayRequest& request,
                    const PlayerSettings& settings, const QString& ipc_server,
                    const QString& graphics_adapter) {
    MpvLaunch launch;
    launch.arguments = {QStringLiteral("--input-ipc-server=") + ipc_server};
    const QDir profile(settings.profileDirectory);
    bool with_profile = !settings.userMpvConfig && !settings.profileDirectory.isEmpty();
    if (with_profile) {
        for (const auto& file : kProfileFiles) {
            if (!QFileInfo(profile.filePath(file)).isFile()) {
                // A broken installation still plays, as plain mpv.
                qWarning("playback: the mpv profile in %s lacks %s",
                         qPrintable(QDir::toNativeSeparators(profile.path())),
                         qUtf8Printable(QString(file)));
                with_profile = false;
                break;
            }
        }
    }
    if (!settings.userMpvConfig) {
        const auto native = [&profile](QLatin1StringView file) {
            return QDir::toNativeSeparators(profile.filePath(file));
        };
        const QDir config(settings.configDirectory);
        const auto writable = [&config](const QString& folder) {
            return QDir::toNativeSeparators(config.filePath(folder));
        };
        const bool profile_as_config = with_profile && settings.profileAsConfigDirectory;
        launch.arguments << QStringLiteral("--config-dir=") +
                                (profile_as_config
                                     ? QDir::toNativeSeparators(profile.path())
                                     : QDir::toNativeSeparators(settings.configDirectory));
        // A window from the start, and mpv quits at the end, so the episode counts as watched;
        // over any profile, as following the playback depends on them.
        launch.arguments << QStringLiteral("--force-window=immediate")
                         << QStringLiteral("--keep-open=no")
                         // With "/": on Windows mpv creates only the last of the missing folders
                         // of a path with "\\".
                         << QStringLiteral("--screenshot-dir=") +
                                QDir::fromNativeSeparators(settings.screenshotDirectory)
                         << QStringLiteral("--screenshot-template=") + screenshotName();
        if (profile_as_config) {
            // mpv loads the profile as its own settings; what it writes goes to the data folder.
            launch.arguments
                << QStringLiteral("--watch-later-dir=") + writable(QStringLiteral("watch_later"))
                << QStringLiteral("--gpu-shader-cache-dir=") + writable(QStringLiteral("cache"))
                << QStringLiteral("--icc-cache-dir=") + writable(QStringLiteral("cache"));
        } else if (with_profile) {
            launch.arguments << QStringLiteral("--include=") + native(kProfileConfig)
                             << QStringLiteral("--input-conf=") + native(kProfileInput)
                             << QStringLiteral("--scripts-append=") + native(kProfileScript)
                             << QStringLiteral("--osd-fonts-dir=") + native(kProfileFonts);
        }
        // Seek-bar thumbnails from this same mpv, not whichever one is on PATH.
        if (with_profile && QFileInfo(settings.mpvExecutable).isAbsolute()) {
            launch.arguments << QStringLiteral("--script-opts-append=thumbfast-mpv_path=") +
                                    QDir::toNativeSeparators(settings.mpvExecutable);
        }
        if (with_profile && !settings.anime4k.isEmpty()) {
            launch.arguments << QStringLiteral("--script-opts-append=animehub-anime4k=") +
                                    settings.anime4k;
            if (!graphics_adapter.isEmpty()) {
                launch.arguments << QStringLiteral("--d3d11-adapter=") + graphics_adapter;
            }
        }
    }

    launch.items = playlistFor(library, request, settings.episodeLabel);
    CommandLine line(settings.mpvExecutable, launch.arguments);
    for (qsizetype i = 0; i < launch.items.size(); ++i) {
        const auto& item = launch.items.at(i);
        QList<std::pair<QString, QString>> options;
        if (item.startMs > 0) {
            options.emplace_back(
                QStringLiteral("start"),
                QString::number(static_cast<double>(item.startMs) / 1000.0, 'f', 1));
        }
        options.emplace_back(QStringLiteral("force-media-title"), item.title);
        if (with_profile && i + 1 < launch.items.size()) {
            const auto& next = launch.items.at(i + 1);
            options.emplace_back(QStringLiteral("script-opts-append"),
                                 QStringLiteral("animehub-next=") +
                                     (next.slug == item.slug
                                          ? labelOf(next.number, settings.episodeLabel)
                                          : next.notice));
        }

        // Its path is absolute, so no file name can be read as an option ("--" cannot end the
        // options here: each file carries its own between "--{" and "--}").
        QStringList file{QStringLiteral("--{")};
        for (const auto& [name, value] : std::as_const(options)) {
            file << QStringLiteral("--") + name + u'=' + value;
        }
        file << item.filePath << QStringLiteral("--}");
        if (line.addFile(file)) {
            continue;
        }
        QJsonObject values;
        for (const auto& [name, value] : std::as_const(options)) {
            values.insert(name, value);
        }
        launch.appends.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("loadfile")},
                                          {QStringLiteral("url"), item.filePath},
                                          {QStringLiteral("flags"), QStringLiteral("append")},
                                          {QStringLiteral("options"), values}});
    }
    launch.arguments = line.arguments();
    return launch;
}

Player::Started Player::playWithPotPlayer(const PlayRequest& request,
                                          const PlayerSettings& settings,
                                          const QString& executable) {
    const auto& control = settings.potPlayer;
    const auto launch = potPlayerLaunch(library_, request);
    const auto pid = control.start ? control.start(executable, launch.arguments) : std::nullopt;
    if (!pid) {
        return std::unexpected(cannotOpen(platform::PlayerId::PotPlayer));
    }
    // Closed only while still followed, so still running: its process is the one AnimeHub started,
    // held by the exit watch until then.
    auto session = std::make_unique<PlaylistTracker>(
        library_, launch.folders, launch.items,
        PlaylistTracker::Window{
            .sample = [sample = control.sample, pid = *pid] { return sample(pid); },
            .close =
                [close = control.close, pid = *pid] {
                    if (close) {
                        close(pid);
                    }
                },
            .goTo =
                [seek = control.seek, pid = *pid](qint64 ms) {
                    if (seek) {
                        seek(pid, ms);
                    }
                }},
        kPotPlayerSampleInterval);
    auto* followed = session.get();
    follow(std::move(session), platform::playerName(platform::PlayerId::PotPlayer));
    if (auto exit = control.watchExit(*pid, [followed] { emit followed->gone(); })) {
        exit.release()->setParent(followed);
    }
    return {};
}

} // namespace animehub::playback
