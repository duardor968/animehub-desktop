#ifndef ANIMEHUB_CORE_PLAYBACK_PLAYER_H
#define ANIMEHUB_CORE_PLAYBACK_PLAYER_H

#include "library/library_repository.h"
#include "platform/installed_apps.h"
#include "platform/player_window.h"
#include "playback_session.h"
#include "playlist.h"

#include <QJsonObject>
#include <QObject>
#include <QTimer>

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace animehub::playback {

// mpv, the one AnimeHub brings or depends on; another player of this computer; or whatever the
// system opens the file with.
enum class PlayerKind { Bundled, App, System };

// Starts a program that outlives AnimeHub and holds nothing of it open. Its process id, or none
// when it could not start.
using PlayerStart =
    std::function<std::optional<qint64>(const QString& program, const QStringList& arguments)>;

// How a followed PotPlayer is started, looked at and closed: the system's
// (platformPotPlayer()) in the app, fakes in tests.
struct PotPlayerControl {
    PlayerStart start;
    // Runs off this thread, and may end after the Player: it owns what it uses.
    std::function<std::optional<platform::PlayerWindowSample>(qint64 pid)> sample;
    std::function<std::unique_ptr<QObject>(qint64 pid, std::function<void()> exited)> watchExit;
    // Only ever for a process `start` returned and still running.
    std::function<void(qint64 pid)> close;
    std::function<void(qint64 pid, qint64 ms)> seek;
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
    // The profile's Anime4K preset, as its anime4k.lua names them ("fast", "quality"); any other,
    // none.
    QString anime4k;
    // With that preset, tells the graphics card mpv is to use (platform::fastestGraphicsAdapter);
    // unset, or nothing told, the one mpv takes by itself. Runs off this thread as a playback in
    // AnimeHub's mpv starts, and may end after the Player.
    std::function<QString()> graphicsAdapter;
    EpisodeLabel episodeLabel;
    // Where mpv saves the screenshots, unless it keeps the user's own setup.
    QString screenshotDirectory = screenshotFolder();
    // Optional launcher override for mpv (used in tests to inject a deterministic IPC peer);
    // unset, Player runs `mpvExecutable` detached via QProcess.
    std::function<bool(const QString& program, const QStringList& arguments)> startMpv;
    // With PlayerKind::App, the player chosen.
    std::optional<platform::PlayerApp> app;
    // The player the system opens a file type with ("mp4"), when AnimeHub can follow it; unset,
    // the system's player is only ever opened, never followed. Runs off this thread, and may end
    // after the Player: it owns what it uses.
    std::function<std::optional<platform::PlayerApp>(const QString& suffix)> systemPlayer;
    PotPlayerControl potPlayer;
    // Starts any other player; unset, for real.
    PlayerStart startPlayer;
};

// How PotPlayer is started for `request`: in its own process ("/new"), at the start position,
// with those of playlistFor(request) that fit in a command line. `folders` holds where those files
// are, for following its window.
struct PotPlayerLaunch {
    QStringList arguments;
    QStringList folders;
    QList<PlaylistItem> items;
};
[[nodiscard]] PotPlayerLaunch potPlayerLaunch(library::LibraryRepository& library,
                                              const PlayRequest& request);

// How mpv is started for `request`, reporting to the IPC server `ipc_server`: with
// playlistFor(request), each file with its own title and at its start position.
//
// AnimeHub's profile (settings.profileDirectory) is read straight from the app's folder, so an
// update of the app updates it, and AnimeHub never writes a file mpv reads. mpv writes in
// settings.configDirectory (<data>/mpv). Pointed at that folder (the bundled mpv), mpv also
// loads what is in it, then the profile on top: its mpv.conf over the options it sets, its
// input.conf, its script (the controls this mpv can run, the Anime4K preset it is told, the place
// of each episode while mpv is open and the next-episode notice, told each file's next episode,
// with its work when it is another one's) and the controls' icon font.
// With settings.profileAsConfigDirectory, the profile is mpv's settings folder itself, and only
// watch-later and caches go to <data>/mpv. Keys of one's own come with settings.userMpvConfig
// (Linux): the user's own mpv, without any of this.
//
// `graphics_adapter` is the card settings.graphicsAdapter told.
//
// A command line takes only so much (Windows, 32,767 characters): the episodes past that go to mpv
// by IPC, as `appends`, once it answers. If it never does, it plays the ones it was started with.
struct MpvLaunch {
    QStringList arguments;
    QList<QJsonObject> appends;
    QList<PlaylistItem> items; // all of them, in order
};
[[nodiscard]] MpvLaunch mpvLaunch(library::LibraryRepository& library, const PlayRequest& request,
                                  const PlayerSettings& settings, const QString& ipc_server,
                                  const QString& graphics_adapter = {});

// Plays downloaded episodes outside AnimeHub: in mpv, in another player of this computer or in the
// system's for the file. One AnimeHub can follow gets the episode and the next unwatched ones on
// disk as its list, and each episode's progress and "watched" are kept while it goes through them
// (PlaybackSession). Any other system player only marks the episode watched when it opens.
//
// One player at a time: a new playback closes the one AnimeHub had started. Closing AnimeHub never
// stops a video; opened again, it does not follow that one any more.
class Player final : public QObject {
    Q_OBJECT

public:
    // `open_with_system` hands a file to the operating system's default application.
    Player(library::LibraryRepository& library, std::function<PlayerSettings()> settings,
           std::function<bool(const QString&)> open_with_system, QObject* parent = nullptr);
    ~Player() override;

    // What fails after it returned is told by `problem`.
    std::expected<void, QString> play(const PlayRequest& request);
    [[nodiscard]] bool isTracking() const;

signals:
    // The library state of this episode changed (progress, watched).
    void progressChanged(const QString& slug, double number);
    // What plays in the player followed, when it changes: it starts, pauses, goes on, is another
    // episode or ends (empty slug, as for a file that is not the library's). A player that is
    // only opened says nothing.
    void playbackChanged(const QString& slug, double number, bool paused);
    // The player opened, and its playback cannot be followed; or it could not open, once the
    // system said which one or which graphics card, or the previous one closed. Said to the
    // person.
    void problem(const QString& message);

private:
    using Started = std::expected<void, QString>;

    Started playWithMpv(const PlayRequest& request, const PlayerSettings& settings,
                        const std::optional<platform::PlayerApp>& app,
                        const QString& graphics_adapter = {});
    Started playWithPotPlayer(const PlayRequest& request, const PlayerSettings& settings,
                              const QString& executable);
    // Opens it with whatever the system has for it, and nothing more is known of it.
    Started playWithSystem(const PlayRequest& request);
    Started playWithApp(const PlayRequest& request, const PlayerSettings& settings,
                        const platform::PlayerApp& app);
    Started playWithVlc(const PlayRequest& request, const PlayerSettings& settings,
                        const platform::PlayerApp& app);
#ifdef Q_OS_WIN
    Started playWithMpc(const PlayRequest& request, const PlayerSettings& settings,
                        const platform::PlayerApp& app);
#else
    Started playWithCelluloid(const PlayRequest& request, const PlayerSettings& settings,
                              const platform::PlayerApp& app);
    Started playWithMpris(const PlayRequest& request, const PlayerSettings& settings,
                          const platform::PlayerApp& app);
    // `pid` 0: it was already started, and another way to follow it failed.
    void followOverMpris(const PlayRequest& request, const QList<PlaylistItem>& items,
                         const platform::PlayerApp& app, qint64 pid);
#endif
    // Starts with what `ask` answers off this thread, unless another playback came meanwhile.
    template <typename Ask, typename Start> void startAfter(Ask ask, Start start);
    // Follows `session`, of `app`, until its player closes or cannot be followed. `lost`, when
    // given, looks for another way to follow it first.
    void follow(std::unique_ptr<PlaybackSession> session, const QString& name,
                std::function<void()> lost = {});
    // The session is over: its player closed, or goes on by itself.
    void drop(PlaybackSession* session);
    // The player followed closes, its progress saved.
    void closeCurrent();
    // Starts it once the players closing are gone, or after a few seconds.
    Started afterClosing(std::function<Started()> start);
    void startNext();

    library::LibraryRepository& library_;
    std::function<PlayerSettings()> settings_;
    std::function<bool(const QString&)> open_with_system_;
    quint64 plays_ = 0; // tells the last one from those still asking the system
    std::unique_ptr<PlaybackSession> session_;
    // The ones asked to close, and what waits for them.
    std::vector<std::unique_ptr<PlaybackSession>> closing_;
    std::function<Started()> next_;
    QTimer next_timer_;
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_PLAYER_H
