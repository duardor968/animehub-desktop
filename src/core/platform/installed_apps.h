#ifndef ANIMEHUB_CORE_PLATFORM_INSTALLED_APPS_H
#define ANIMEHUB_CORE_PLATFORM_INSTALLED_APPS_H

#include <QList>
#include <QString>

#include <optional>

// Where the optional programs AnimeHub works with are installed.
namespace animehub::platform {

// JDownloader 2's launcher: on Windows from its installer's entry, on Linux ~/jd2/JDownloader2.
// Empty when it is not installed.
[[nodiscard]] QString jdownloaderExecutable();

// The video players AnimeHub can follow. PotPlayer and the MPCs are Windows programs; the ones
// from Celluloid on, Linux ones.
enum class PlayerId {
    Mpv,
    PotPlayer,
    Vlc,
    MpcHc,
    MpcBe,
    Celluloid,
    Haruna,
    SmPlayer,
    Clapper,
    Showtime
};

// One of them on this computer.
struct PlayerApp {
    PlayerId id = PlayerId::Mpv;
    QString program;   // its executable, or the flatpak command
    QString flatpakId; // of a Flatpak one ("org.videolan.VLC"), empty in the others

    friend bool operator==(const PlayerApp&, const PlayerApp&) = default;
};

// What the settings store ("vlc"), its PlayerId if known, and the name people know it by ("VLC").
[[nodiscard]] QString playerKey(PlayerId id);
[[nodiscard]] std::optional<PlayerId> playerFromKey(const QString& key);
[[nodiscard]] QString playerName(PlayerId id);

// The external players AnimeHub supports on this platform, in display order.
[[nodiscard]] QList<PlayerId> supportedPlayers();

// Which player an existing runnable executable belongs to, or nullopt when missing, not runnable,
// or unrecognized.
[[nodiscard]] std::optional<PlayerId> identifyPlayerExecutable(const QString& path);

// The players of this computer other than mpv, which AnimeHub brings (Windows) or depends on
// (Linux), in the order of PlayerId.
[[nodiscard]] QList<PlayerApp> installedPlayers();

// The player the system opens files with this suffix ("mp4") with, when it is one of PlayerId.
// On Linux it asks xdg-mime, which may take a few tenths of a second.
[[nodiscard]] std::optional<PlayerApp> defaultPlayer(const QString& suffix);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_INSTALLED_APPS_H
