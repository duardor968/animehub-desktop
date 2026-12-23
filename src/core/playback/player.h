#ifndef ANIMEHUB_CORE_PLAYBACK_PLAYER_H
#define ANIMEHUB_CORE_PLAYBACK_PLAYER_H

#include "library/library_repository.h"
#include "playlist_tracker.h"

#include <QDateTime>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <expected>
#include <functional>
#include <memory>

namespace animehub::playback {

enum class PlayerKind { Bundled, PotPlayer, System };

// How a followed PotPlayer is started, looked at and closed: the system's
// (platformPotPlayer()) in the app, fakes in tests.
struct PotPlayerControl {
    // Its process id, or none when it could not start.
    std::function<std::optional<qint64>(const QString& program, const QStringList& arguments)>
        start;
    std::function<std::optional<platform::PlayerWindowSample>(qint64 pid)> sample;
    std::function<std::unique_ptr<QObject>(qint64 pid, std::function<void()> exited)> watchExit;
    // Only ever for a process `start` returned and still running.
    std::function<void(qint64 pid)> close;
};
[[nodiscard]] PotPlayerControl platformPotPlayer();

// Pictures/AnimeHub, the user's.
[[nodiscard]] QString screenshotFolder();

struct PlayerSettings {
    PlayerKind kind = PlayerKind::Bundled;
    QString mpvExecutable;   // the bundled mpv
    QString configDirectory; // mpv's own settings, separate from any user mpv setup
    // AnimeHub's mpv profile, shipped read-only with the app (see mpvLaunch); empty, none.
    QString profileDirectory;
    // The profile is mpv's own settings folder (Linux: the system's mpv), so mpv reads nothing
    // else; without it, the profile goes over configDirectory.
    bool profileAsConfigDirectory = false;
    // Linux: the system's mpv keeps the user's own ~/.config/mpv, and gets only the IPC server,
    // the start position, the titles and the playlist.
    bool userMpvConfig = false;
    // "Episodio 12,5" for an episode number, as the app shows it.
    std::function<QString(double number)> episodeLabel;
    // Where mpv saves the screenshots, unless it keeps the user's own setup.
    QString screenshotDirectory = screenshotFolder();
    // Optional launcher override for mpv (used in tests to inject a deterministic IPC peer);
    // unset, Player runs `mpvExecutable` detached via QProcess.
    std::function<bool(const QString& program, const QStringList& arguments)> startMpv;
    QString potPlayerExecutable;
    PotPlayerControl potPlayer;
    // The program the system opens a file type with (".mp4" -> its executable); unset, the
    // system's player is only ever opened, never followed.
    std::function<QString(const QString& suffix)> systemApplication;
};

struct PlayRequest {
    QString slug;
    double number = 0;
    QString filePath;
    QString title; // shown in the player's window
    qint64 startMs = 0;
};

// One file of a playlist handed to an external player.
struct PlaylistItem {
    double number = 0;
    QString filePath; // native separators, as the player gets it
};

// What an external player plays for `request`: the episode and then the next ones on disk not
// watched yet, in order, which it goes on to by itself.
[[nodiscard]] QList<PlaylistItem> playlistFor(library::LibraryRepository& library,
                                              const PlayRequest& request);

// How PotPlayer is started for `request`: in its own process ("/new"), at the start position,
// with playlistFor(request). `folders` holds where those files are, for following its window.
struct PotPlayerLaunch {
    QStringList arguments;
    QStringList folders;
};
[[nodiscard]] PotPlayerLaunch potPlayerLaunch(library::LibraryRepository& library,
                                              const PlayRequest& request);

// How mpv is started for `request`, reporting to the IPC server `ipc_server`: with
// playlistFor(request), each file with its own title and the first one at the start position.
//
// AnimeHub's profile (settings.profileDirectory) is read straight from the app's folder, so an
// update of the app updates it, and AnimeHub never writes a file mpv reads. mpv writes in
// settings.configDirectory (<data>/mpv). Pointed at that folder (the bundled mpv), mpv also
// loads what is in it, then the profile on top: its mpv.conf over the options it sets, its
// input.conf, its script (the controls this mpv can run, the place of each episode while mpv is
// open and the next-episode notice, told each file's next episode) and the controls' icon font.
// With settings.profileAsConfigDirectory, the profile is mpv's settings folder itself, and only
// watch-later and caches go to <data>/mpv. Keys of one's own come with settings.userMpvConfig
// (Linux): the user's own mpv, without any of this.
//
// A command line takes only so much (Windows, 32,767 characters): the episodes past that go to mpv
// by IPC, as `appends`, once it answers. If it never does, it plays the ones it was started with.
struct MpvLaunch {
    QStringList arguments;
    QList<QJsonObject> appends;
    QList<PlaylistItem> items; // all of them, in order
};
[[nodiscard]] MpvLaunch mpvLaunch(library::LibraryRepository& library, const PlayRequest& request,
                                  const PlayerSettings& settings, const QString& ipc_server);

// Whether a stop at `position` of `duration` counts as watched: the last 10 %, or the last two
// minutes of an episode longer than ten (ending and preview).
[[nodiscard]] bool countsAsWatched(qint64 position_ms, qint64 duration_ms);

// Plays downloaded episodes outside AnimeHub. mpv and PotPlayer (chosen, or the system's player
// for the file) get the episode and the next unwatched ones on disk as their list. mpv reports
// the file it plays and its position over IPC, so each episode's progress and "watched" are
// exact; PotPlayer's window is followed while it goes through them. Any other system player only
// marks the episode watched when it opens. Closing AnimeHub never stops a video.
class Player final : public QObject {
    Q_OBJECT

public:
    // `open_with_system` hands a file to the operating system's default application.
    Player(library::LibraryRepository& library, std::function<PlayerSettings()> settings,
           std::function<bool(const QString&)> open_with_system, QObject* parent = nullptr);
    ~Player() override;

    std::expected<void, QString> play(const PlayRequest& request);
    [[nodiscard]] bool isTracking() const;

signals:
    // The library state of this episode changed (progress, watched).
    void progressChanged(const QString& slug, double number);

private:
    struct Session;

    std::expected<void, QString> playWithMpv(const PlayRequest& request,
                                             const PlayerSettings& settings);
    std::expected<void, QString> playWithPotPlayer(const PlayRequest& request,
                                                   const PlayerSettings& settings,
                                                   const QString& executable);
    // Stops following the previous playback, its progress saved; the player stays open.
    void endPlaylist();
    // A new playback replaces the PotPlayer AnimeHub started: where it was is saved, then it
    // closes as when its window is closed.
    void closePlaylist();
    void handleMessage(const QByteArray& line);
    // mpv went on to `path`: the item it left is saved, and positions go to the one it plays.
    void followFile(const QString& path);
    void save(bool final_save);
    void endSession();

    library::LibraryRepository& library_;
    std::function<PlayerSettings()> settings_;
    std::function<bool(const QString&)> open_with_system_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<PlaylistTracker> playlist_;
    std::unique_ptr<QObject> playlist_exit_;
    qint64 playlist_pid_ = 0;
    std::function<void(qint64)> playlist_close_;
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_PLAYER_H
