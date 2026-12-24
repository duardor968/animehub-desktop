#include "player.h"

#include "platform/installed_apps.h"
#include "platform/player_window.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <array>
#include <utility>

namespace animehub::playback {
namespace {

constexpr int kConnectAttempts = 75; // 15 s for mpv to open its pipe
constexpr qint64 kSaveIntervalMs = 5000;
constexpr auto kPotPlayerSampleInterval = std::chrono::seconds(1);

// AnimeHub's mpv profile, as the build stages it (mpv/ in the sources, ModernZ and thumbfast).
constexpr QLatin1StringView kProfileConfig("mpv.conf");
constexpr QLatin1StringView kProfileInput("input.conf");
constexpr QLatin1StringView kProfileFonts("fonts");
constexpr QLatin1StringView kProfileScript("scripts/animehub");
constexpr std::array kProfileFiles{
    kProfileConfig,
    kProfileInput,
    QLatin1StringView("scripts/animehub/main.lua"),
    QLatin1StringView("scripts/animehub/thumbfast.lua"),
    QLatin1StringView("scripts/animehub/modernz/main.lua"),
    QLatin1StringView("scripts/animehub/modernz/modernz.lua"),
    QLatin1StringView("scripts/animehub/modernz/modernz-locale.json"),
    QLatin1StringView("fonts/modernz-icons.ttf")};

// What mpv's command line may take. Windows allows 32,767 characters in all.
constexpr qsizetype kCommandLineBudget = 30'000;

// "Show · Episodio 3 · 12 min 34 s (1).jpg": the title AnimeHub gives the file, the minute, and a
// number that tells apart the ones of the same second.
QString screenshotName() {
    return QStringLiteral("%{media-title} · %wm min %wS s (%#01n)");
}

// The most a command line grows by with `argument`: a space, quotes, and an escape for each quote
// and backslash in it.
qsizetype commandLineCost(const QString& argument) {
    return argument.size() + 3 + argument.count(u'"') + argument.count(u'\\');
}

// "/seek=hh:mm:ss", as PotPlayer takes a start position.
QString seekOption(qint64 ms) {
    const qint64 total = ms / 1000;
    return QStringLiteral("/seek=%1:%2:%3")
        .arg(total / 3600, 2, 10, QLatin1Char('0'))
        .arg((total % 3600) / 60, 2, 10, QLatin1Char('0'))
        .arg(total % 60, 2, 10, QLatin1Char('0'));
}

// A line for mpv's IPC server: `command`, a list or an object with its arguments by name.
QByteArray ipcLine(const QJsonValue& command) {
    return QJsonDocument(QJsonObject{{QStringLiteral("command"), command}})
               .toJson(QJsonDocument::Compact) +
           '\n';
}

QByteArray command(const QJsonArray& arguments) {
    return ipcLine(arguments);
}

// Where mpv starts: an update replaces the folder of its executable, and a Linux user's own setup
// may save its screenshots here.
QString mpvWorkingDirectory() {
    const auto pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    return QFileInfo(pictures).isDir() ? pictures : QDir::homePath();
}

} // namespace

QString screenshotFolder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation))
        .filePath(QStringLiteral("AnimeHub"));
}

bool countsAsWatched(qint64 position_ms, qint64 duration_ms) {
    if (duration_ms <= 0 || position_ms <= 0) {
        return false;
    }
    const qint64 remaining = duration_ms - position_ms;
    return position_ms * 10 >= duration_ms * 9 ||
           (duration_ms > 10 * 60'000 && remaining <= 2 * 60'000);
}

struct Player::Session {
    PlayRequest request;
    QList<PlaylistItem> items;
    QList<QJsonObject> appends; // for mpv's playlist once it answers
    // The item mpv plays, or -1 while it plays a file AnimeHub did not give it.
    qsizetype current = 0;
    QSet<qsizetype> watched; // items marked watched in this session
    QString pipeName;
    QLocalSocket socket;
    QByteArray buffer;
    qint64 positionMs = -1;
    qint64 durationMs = 0;
    qint64 savedPositionMs = -1;
    QDateTime savedAt;
    bool reachedEnd = false;
    bool connected = false;
    int attempts = 0;
};

Player::Player(library::LibraryRepository& library, std::function<PlayerSettings()> settings,
               std::function<bool(const QString&)> open_with_system, QObject* parent)
    : QObject(parent), library_(library), settings_(std::move(settings)),
      open_with_system_(std::move(open_with_system)) {}

Player::~Player() {
    if (session_) {
        save(true);
        endSession(); // detach before the socket's destructor reports a disconnection
    }
    playlist_.reset(); // saves where it was
    playlist_exit_.reset();
}

bool Player::isTracking() const {
    return session_ != nullptr || playlist_ != nullptr;
}

PotPlayerControl platformPotPlayer() {
    return {
        .start = [](const QString& program, const QStringList& arguments) -> std::optional<qint64> {
            // Detached and without AnimeHub's standard handles, as mpv.
            QProcess potplayer;
            potplayer.setProgram(program);
            potplayer.setArguments(arguments);
            potplayer.setWorkingDirectory(QFileInfo(program).absolutePath());
            potplayer.setStandardInputFile(QProcess::nullDevice());
            potplayer.setStandardOutputFile(QProcess::nullDevice());
            potplayer.setStandardErrorFile(QProcess::nullDevice());
            qint64 pid = 0;
            if (!potplayer.startDetached(&pid)) {
                return std::nullopt;
            }
            return pid;
        },
        .sample = platform::samplePotPlayer,
        .watchExit = platform::watchExit,
        .close =
            [](qint64 pid) {
                QThreadPool::globalInstance()->start([pid] {
                    static_cast<void>(platform::closePotPlayer(pid, std::chrono::milliseconds{0}));
                });
            }};
}

std::expected<void, QString> Player::play(const PlayRequest& request) {
    if (!QFileInfo(request.filePath).isFile()) {
        return std::unexpected(QStringLiteral("El archivo ya no está en el disco."));
    }
    closePlaylist();
    const auto settings = settings_();
    if (settings.kind == PlayerKind::Bundled) {
        return playWithMpv(request, settings);
    }
    if (settings.kind == PlayerKind::PotPlayer && !settings.potPlayerExecutable.isEmpty()) {
        return playWithPotPlayer(request, settings, settings.potPlayerExecutable);
    }
    // The system's player for this file is PotPlayer: it is followed as if chosen.
    if (const auto handler = settings.systemApplication
                                 ? settings.systemApplication(QFileInfo(request.filePath).suffix())
                                 : QString();
        platform::isPotPlayer(handler)) {
        return playWithPotPlayer(request, settings, handler);
    }
    if (!open_with_system_ || !open_with_system_(request.filePath)) {
#ifdef Q_OS_WIN
        return std::unexpected(
            QStringLiteral("Windows no tiene una aplicación asociada a este tipo de archivo."));
#else
        return std::unexpected(
            QStringLiteral("El sistema no tiene una aplicación asociada a este tipo de archivo."));
#endif
    }
    // Without a way to follow the system player, opening the episode counts as watching it.
    if (auto recorded = library_.recordPlayback(
            {.slug = request.slug, .number = request.number, .finished = true, .closed = true});
        !recorded) {
        qWarning("playback: %s", qPrintable(recorded.error().message));
    }
    if (auto stored =
            library_.setWatchState(request.slug, request.number, library::WatchState::Watched);
        !stored) {
        return std::unexpected(stored.error().message);
    }
    emit progressChanged(request.slug, request.number);
    return {};
}

std::expected<void, QString> Player::playWithMpv(const PlayRequest& request,
                                                 const PlayerSettings& settings) {
    if (!settings.startMpv && !QFileInfo(settings.mpvExecutable).isExecutable()) {
#ifdef Q_OS_WIN
        return std::unexpected(QStringLiteral("No se encuentra el reproductor incluido (mpv)."));
#else
        // Linux uses the system's mpv: the project publishes no Linux build to ship.
        return std::unexpected(QStringLiteral("Para reproducir con mpv, instala el paquete mpv o "
                                              "elige la aplicación predeterminada en Ajustes."));
#endif
    }
    if (session_) {
        // One followed playback at a time: the previous one closes with its progress saved.
        save(true);
        if (session_->socket.state() == QLocalSocket::ConnectedState) {
            session_->socket.write(command({QStringLiteral("quit")}));
            session_->socket.flush();
        }
        endSession();
    }
    if (!settings.userMpvConfig) {
        QDir().mkpath(settings.configDirectory);
    }
    auto session = std::make_unique<Session>();
    session->request = request;
    const auto name = QStringLiteral("animehub-mpv-") + QUuid::createUuid().toString(QUuid::Id128);
#ifdef Q_OS_WIN
    session->pipeName = name;
    const auto server = QStringLiteral("\\\\.\\pipe\\") + name;
#else
    // A Unix socket in the user's private runtime folder; QLocalSocket takes its full path.
    session->pipeName =
        QDir(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)).filePath(name);
    const auto server = session->pipeName;
#endif
    auto launch = mpvLaunch(library_, request, settings, server);
    session->items = std::move(launch.items);
    session->appends = std::move(launch.appends);
    const auto& arguments = launch.arguments;
    bool started = false;
    if (settings.startMpv) {
        started = settings.startMpv(settings.mpvExecutable, arguments);
    } else {
        // Detached and without AnimeHub's standard handles: the video outlives AnimeHub and holds
        // nothing of it open.
        QProcess mpv;
        mpv.setProgram(settings.mpvExecutable);
        mpv.setArguments(arguments);
        mpv.setWorkingDirectory(mpvWorkingDirectory());
        mpv.setStandardInputFile(QProcess::nullDevice());
        mpv.setStandardOutputFile(QProcess::nullDevice());
        mpv.setStandardErrorFile(QProcess::nullDevice());
        started = mpv.startDetached();
    }
    if (!started) {
#ifdef Q_OS_WIN
        return std::unexpected(QStringLiteral("No se pudo abrir el reproductor incluido (mpv)."));
#else
        return std::unexpected(QStringLiteral("No se pudo abrir mpv."));
#endif
    }
    session_ = std::move(session);
    auto* socket = &session_->socket;
    const auto drain = [this, socket] {
        if (!session_ || &session_->socket != socket) {
            return;
        }
        session_->buffer += socket->readAll();
        qsizetype newline = 0;
        while ((newline = session_->buffer.indexOf('\n')) >= 0) {
            const auto line = session_->buffer.left(newline);
            session_->buffer.remove(0, newline + 1);
            handleMessage(line);
            if (!session_) {
                return;
            }
        }
    };
    connect(socket, &QLocalSocket::readyRead, this, drain);
    connect(socket, &QLocalSocket::connected, this, [this, socket] {
        if (!session_ || &session_->socket != socket) {
            return;
        }
        session_->connected = true;
        // The file first: a position is only ever taken for the file it belongs to.
        socket->write(command({QStringLiteral("observe_property"), 3, QStringLiteral("path")}));
        socket->write(command({QStringLiteral("observe_property"), 1, QStringLiteral("time-pos")}));
        socket->write(command({QStringLiteral("observe_property"), 2, QStringLiteral("duration")}));
        for (const auto& append : std::exchange(session_->appends, {})) {
            socket->write(ipcLine(append));
        }
    });
    connect(socket, &QLocalSocket::disconnected, this, [this, socket, drain] {
        drain();
        if (session_ && &session_->socket == socket) {
            save(true);
            endSession();
        }
    });
    // mpv opens its pipe a moment after starting: keep knocking for a while.
    connect(socket, &QLocalSocket::errorOccurred, this, [this, socket] {
        if (!session_ || &session_->socket != socket || session_->connected) {
            return;
        }
        if (++session_->attempts >= kConnectAttempts) {
            endSession(); // mpv never opened its pipe: it plays, unfollowed
            return;
        }
        QTimer::singleShot(200, this, [this, socket] {
            if (session_ && &session_->socket == socket && !session_->connected) {
                socket->connectToServer(session_->pipeName);
            }
        });
    });
    socket->connectToServer(session_->pipeName);
    return {};
}

QList<PlaylistItem> playlistFor(library::LibraryRepository& library, const PlayRequest& request) {
    QList<PlaylistItem> items{
        {.number = request.number, .filePath = QDir::toNativeSeparators(request.filePath)}};
    if (const auto episodes = library.episodes(request.slug)) {
        auto later = *episodes;
        std::ranges::sort(later, {}, &library::EpisodeRecord::number);
        for (const auto& episode : later) {
            if (episode.number <= request.number || episode.state == library::WatchState::Watched ||
                episode.filePath.isEmpty() || !QFileInfo(episode.filePath).isFile()) {
                continue;
            }
            items.append(
                {.number = episode.number, .filePath = QDir::toNativeSeparators(episode.filePath)});
        }
    }
    return items;
}

PotPlayerLaunch potPlayerLaunch(library::LibraryRepository& library, const PlayRequest& request) {
    PotPlayerLaunch launch;
    QStringList files;
    for (const auto& item : playlistFor(library, request)) {
        files.append(item.filePath);
        if (const auto folder = QFileInfo(item.filePath).absolutePath();
            !launch.folders.contains(folder)) {
            launch.folders.append(folder);
        }
    }
    // Its own process, so the window followed is this playback's.
    launch.arguments = {QStringLiteral("/new")};
    if (request.startMs > 0) {
        launch.arguments.append(seekOption(request.startMs));
    }
    launch.arguments << files;
    return launch;
}

MpvLaunch mpvLaunch(library::LibraryRepository& library, const PlayRequest& request,
                    const PlayerSettings& settings, const QString& ipc_server) {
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
    }

    const auto label = [&settings](double number) {
        return settings.episodeLabel ? settings.episodeLabel(number)
                                     : QStringLiteral("Episodio ") + QString::number(number);
    };
    // "Show · Episodio 3" for the next ones, from the series name the first one's title carries.
    QString series = request.title;
    if (const auto suffix = QStringLiteral(" · ") + label(request.number);
        series.endsWith(suffix)) {
        series.chop(suffix.size());
    }
    launch.items = playlistFor(library, request);
    qsizetype length = commandLineCost(settings.mpvExecutable);
    for (const auto& argument : std::as_const(launch.arguments)) {
        length += commandLineCost(argument);
    }
    for (qsizetype i = 0; i < launch.items.size(); ++i) {
        auto& item = launch.items[i];
        // Absolute, so no file name can be read as an option ("--" cannot end the options
        // here: each file carries its own between "--{" and "--}").
        item.filePath = QDir::toNativeSeparators(QFileInfo(item.filePath).absoluteFilePath());
        QList<std::pair<QString, QString>> options;
        if (i == 0 && request.startMs > 0) {
            options.emplace_back(
                QStringLiteral("start"),
                QString::number(static_cast<double>(request.startMs) / 1000.0, 'f', 1));
        }
        options.emplace_back(QStringLiteral("force-media-title"),
                             i == 0 ? request.title
                                    : series + QStringLiteral(" · ") + label(item.number));
        if (with_profile && i + 1 < launch.items.size()) {
            options.emplace_back(QStringLiteral("script-opts-append"),
                                 QStringLiteral("animehub-next=") +
                                     label(launch.items.at(i + 1).number));
        }

        if (launch.appends.isEmpty()) {
            QStringList file{QStringLiteral("--{")};
            for (const auto& [name, value] : std::as_const(options)) {
                file << QStringLiteral("--") + name + u'=' + value;
            }
            file << item.filePath << QStringLiteral("--}");
            for (const auto& argument : std::as_const(file)) {
                length += commandLineCost(argument);
            }
            if (i == 0 || length <= kCommandLineBudget) {
                launch.arguments << file;
                continue;
            }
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
    return launch;
}

std::expected<void, QString> Player::playWithPotPlayer(const PlayRequest& request,
                                                       const PlayerSettings& settings,
                                                       const QString& executable) {
    const auto& control = settings.potPlayer;
    const auto launch = potPlayerLaunch(library_, request);
    const auto pid = control.start ? control.start(executable, launch.arguments) : std::nullopt;
    if (!pid) {
        return std::unexpected(QStringLiteral("No se pudo abrir PotPlayer."));
    }
    // One followed playback at a time.
    if (session_) {
        save(true);
        endSession();
    }
    playlist_ = std::make_unique<PlaylistTracker>(
        library_, launch.folders, [sample = control.sample, pid = *pid] { return sample(pid); },
        kPotPlayerSampleInterval);
    connect(playlist_.get(), &PlaylistTracker::progressChanged, this, &Player::progressChanged);
    playlist_exit_ = control.watchExit(*pid, [this] { endPlaylist(); });
    playlist_pid_ = *pid;
    playlist_close_ = control.close;
    return {};
}

void Player::closePlaylist() {
    if (!playlist_) {
        return; // none, or it already ended: its exit ended the following
    }
    playlist_->finish();
    // Still followed, so still running: its process is the one AnimeHub started, held by the
    // exit watch until here.
    if (playlist_close_) {
        playlist_close_(playlist_pid_);
    }
    endPlaylist();
}

void Player::endPlaylist() {
    if (!playlist_) {
        return;
    }
    playlist_->finish();
    playlist_pid_ = 0;
    playlist_close_ = {};
    // Often called from the exit watch's own signal: both go once it returns.
    std::shared_ptr<PlaylistTracker> playlist(playlist_.release());
    std::shared_ptr<QObject> exit(playlist_exit_.release());
    QTimer::singleShot(0, QCoreApplication::instance(), [playlist, exit] {});
}

void Player::handleMessage(const QByteArray& line) {
    const auto message = QJsonDocument::fromJson(line).object();
    const auto event = message.value(u"event").toString();
    if (event == u"property-change") {
        const auto name = message.value(u"name").toString();
        const auto value = message.value(u"data");
        if (name == u"path" && value.isString()) {
            followFile(value.toString());
        } else if (!value.isDouble()) {
            return; // between two files, or not known yet
        } else if (name == u"time-pos") {
            session_->positionMs = static_cast<qint64>(value.toDouble() * 1000.0);
            save(false);
        } else if (name == u"duration") {
            session_->durationMs = static_cast<qint64>(value.toDouble() * 1000.0);
        }
    } else if (event == u"end-file" && message.value(u"reason").toString() == u"eof") {
        session_->reachedEnd = true;
        save(true);
    } else if (const auto error = message.value(u"error").toString();
               !error.isEmpty() && error != u"success") {
        qWarning("playback: mpv refused a command: %s", qUtf8Printable(error));
    }
}

void Player::followFile(const QString& path) {
    auto& s = *session_;
    const auto key = [](const QString& file) {
        const auto clean = QDir::cleanPath(QDir::fromNativeSeparators(file));
#ifdef Q_OS_WIN
        return clean.toCaseFolded();
#else
        return clean;
#endif
    };
    const auto played = key(path);
    const auto& items = s.items;
    const auto found = std::ranges::find_if(
        items, [&](const PlaylistItem& item) { return key(item.filePath) == played; });
    const qsizetype index = found == items.cend() ? -1 : found - items.cbegin();
    if (index == s.current) {
        return;
    }
    save(true); // the one it left, where it was
    s.current = index;
    s.positionMs = -1;
    s.savedPositionMs = -1;
    s.savedAt = {};
    s.reachedEnd = false;
    s.durationMs = 0;
    // Asked again: two episodes of the same length can go by without mpv telling it anew.
    if (s.socket.state() == QLocalSocket::ConnectedState) {
        s.socket.write(command({QStringLiteral("unobserve_property"), 2}));
        s.socket.write(
            command({QStringLiteral("observe_property"), 2, QStringLiteral("duration")}));
    }
}

void Player::save(bool final_save) {
    auto& s = *session_;
    if (s.current < 0 || (!s.reachedEnd && s.positionMs < 0)) {
        return;
    }
    const auto number = s.items.at(s.current).number;
    const bool watched = s.reachedEnd || countsAsWatched(s.positionMs, s.durationMs);
    const auto marked = library_.recordPlayback({.slug = s.request.slug,
                                                 .number = number,
                                                 .positionMs = s.positionMs,
                                                 .durationMs = s.durationMs,
                                                 .finished = watched,
                                                 .closed = final_save});
    if (!marked) {
        qWarning("playback: %s", qPrintable(marked.error().message));
    }
    // Watched already, by this playback or because the person said so meanwhile.
    if (s.watched.contains(s.current) || marked.value_or(false)) {
        if (final_save) {
            emit progressChanged(s.request.slug, number); // how long it was watched
        }
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    if (!final_save && s.savedAt.isValid() && s.savedAt.msecsTo(now) < kSaveIntervalMs &&
        s.savedPositionMs >= 0) {
        return;
    }
    s.savedAt = now;
    s.savedPositionMs = s.positionMs;
    const auto stored =
        watched ? library_.setWatchState(s.request.slug, number, library::WatchState::Watched)
                : library_.setWatchState(s.request.slug, number, library::WatchState::Watching,
                                         s.positionMs, s.durationMs);
    if (!stored) {
        qWarning("playback: %s", qPrintable(stored.error().message));
        return;
    }
    if (watched) {
        s.watched.insert(s.current);
    }
    emit progressChanged(s.request.slug, number);
}

void Player::endSession() {
    if (!session_) {
        return;
    }
    // Often called from the socket's own signal: the session dies once that signal returns.
    std::shared_ptr<Session> session(session_.release());
    session->socket.disconnect(this);
    session->socket.abort();
    QTimer::singleShot(0, QCoreApplication::instance(), [session] {});
}

} // namespace animehub::playback
