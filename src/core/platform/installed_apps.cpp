#include "installed_apps.h"

namespace animehub::platform {

QString playerKey(PlayerId id) {
    switch (id) {
    case PlayerId::Mpv:
        return QStringLiteral("mpv");
    case PlayerId::PotPlayer:
        return QStringLiteral("potplayer");
    case PlayerId::Vlc:
        return QStringLiteral("vlc");
    case PlayerId::MpcHc:
        return QStringLiteral("mpc-hc");
    case PlayerId::MpcBe:
        return QStringLiteral("mpc-be");
    case PlayerId::Celluloid:
        return QStringLiteral("celluloid");
    case PlayerId::Haruna:
        return QStringLiteral("haruna");
    case PlayerId::SmPlayer:
        return QStringLiteral("smplayer");
    case PlayerId::Clapper:
        return QStringLiteral("clapper");
    case PlayerId::Showtime:
        return QStringLiteral("showtime");
    }
    return {};
}

QString playerName(PlayerId id) {
    switch (id) {
    case PlayerId::Mpv:
        return QStringLiteral("mpv");
    case PlayerId::PotPlayer:
        return QStringLiteral("PotPlayer");
    case PlayerId::Vlc:
        return QStringLiteral("VLC");
    case PlayerId::MpcHc:
        return QStringLiteral("MPC-HC");
    case PlayerId::MpcBe:
        return QStringLiteral("MPC-BE");
    case PlayerId::Celluloid:
        return QStringLiteral("Celluloid");
    case PlayerId::Haruna:
        return QStringLiteral("Haruna");
    case PlayerId::SmPlayer:
        return QStringLiteral("SMPlayer");
    case PlayerId::Clapper:
        return QStringLiteral("Clapper");
    case PlayerId::Showtime:
        return QStringLiteral("Showtime");
    }
    return {};
}

} // namespace animehub::platform
