#include "installed_apps.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QProcess>
#include <QStandardPaths>

#include <algorithm>
#include <array>

namespace animehub::platform {
namespace {

// A player's command and its desktop entries: the distribution's, Flatpak's (named as the
// application) and Snap's.
struct KnownPlayer {
    PlayerId id;
    QLatin1StringView command;
    std::array<QLatin1StringView, 3> entries;
};

constexpr std::array kKnownPlayers{
    KnownPlayer{.id = PlayerId::Mpv,
                .command = QLatin1StringView("mpv"),
                .entries = {QLatin1StringView("mpv"), QLatin1StringView("io.mpv.Mpv")}},
    KnownPlayer{.id = PlayerId::Vlc,
                .command = QLatin1StringView("vlc"),
                .entries = {QLatin1StringView("vlc"), QLatin1StringView("org.videolan.VLC"),
                            QLatin1StringView("vlc_vlc")}},
    KnownPlayer{.id = PlayerId::Celluloid,
                .command = QLatin1StringView("celluloid"),
                .entries = {QLatin1StringView("io.github.celluloid_player.Celluloid")}},
    KnownPlayer{.id = PlayerId::Haruna,
                .command = QLatin1StringView("haruna"),
                .entries = {QLatin1StringView("org.kde.haruna")}},
    KnownPlayer{
        .id = PlayerId::SmPlayer,
        .command = QLatin1StringView("smplayer"),
        .entries = {QLatin1StringView("smplayer"), QLatin1StringView("info.smplayer.SMPlayer")}},
    KnownPlayer{.id = PlayerId::Clapper,
                .command = QLatin1StringView("clapper"),
                .entries = {QLatin1StringView("com.github.rafostar.Clapper")}},
    KnownPlayer{.id = PlayerId::Showtime,
                .command = QLatin1StringView("showtime"),
                .entries = {QLatin1StringView("org.gnome.Showtime")}}};

constexpr int kXdgMimeTimeoutMs = 3000;

// Where desktop entries are, the user's first. Flatpak and Snap add theirs to XDG_DATA_DIRS only
// for sessions started after they were installed.
QStringList entryFolders() {
    auto folders = QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
    folders << QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                   .filePath(QStringLiteral("flatpak/exports/share/applications"))
            << QStringLiteral("/var/lib/flatpak/exports/share/applications")
            << QStringLiteral("/var/lib/snapd/desktop/applications");
    folders.removeDuplicates();
    return folders;
}

QString executable(const QString& program) {
    const auto found = QStandardPaths::findExecutable(program);
    return found.isEmpty() ? QString() : QDir::cleanPath(found);
}

// The player a desktop entry starts, when it is a known one and is still there.
std::optional<PlayerApp> playerOf(const QString& entry_path) {
    QFile file(entry_path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return std::nullopt;
    }
    QString exec;
    QString flatpak_id;
    bool in_entry = false;
    while (!file.atEnd()) {
        const auto line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.startsWith(u'[')) {
            if (in_entry) {
                break; // its actions
            }
            in_entry = line == u"[Desktop Entry]";
        } else if (in_entry) {
            const auto equals = line.indexOf(u'=');
            const auto key = line.first(std::max<qsizetype>(equals, 0)).trimmed();
            const auto value = line.sliced(equals + 1).trimmed();
            if (key == u"Exec") {
                exec = value;
            } else if (key == u"X-Flatpak") {
                flatpak_id = value;
            } else if (key == u"Hidden" && value == u"true") {
                return std::nullopt;
            }
        }
    }
    // "env NAME=value program": Snap's.
    auto command = QProcess::splitCommand(exec);
    if (!command.isEmpty() && QFileInfo(command.first()).fileName() == u"env") {
        command.removeFirst();
        while (!command.isEmpty() && command.first().contains(u'=')) {
            command.removeFirst();
        }
    }
    if (command.isEmpty()) {
        return std::nullopt;
    }
    const auto program = executable(command.first());
    if (program.isEmpty()) {
        return std::nullopt;
    }
    const auto name = QFileInfo(command.first()).fileName();
    for (const auto& known : kKnownPlayers) {
        const bool matches =
            flatpak_id.isEmpty()
                ? name == known.command
                : std::ranges::any_of(known.entries, [&flatpak_id](QLatin1StringView entry) {
                      return flatpak_id == entry;
                  });
        if (matches) {
            return PlayerApp{.id = known.id, .program = program, .flatpakId = flatpak_id};
        }
    }
    return std::nullopt;
}

// `id` without ".desktop". A dash in it may stand for a folder.
std::optional<PlayerApp> playerOfEntry(const QString& id) {
    auto nested = id;
    if (const auto dash = nested.indexOf(u'-'); dash > 0) {
        nested[dash] = u'/';
    }
    for (const auto& folder : entryFolders()) {
        for (const auto& name : {id, nested}) {
            if (const auto path = QDir(folder).filePath(name + QStringLiteral(".desktop"));
                QFileInfo(path).isFile()) {
                return playerOf(path); // the first one hides the others
            }
        }
    }
    return std::nullopt;
}

} // namespace

QString jdownloaderExecutable() {
    // JDownloader's Linux installer puts its launcher script in ~/jd2 by default.
    const QFileInfo script(QDir::home().filePath(QStringLiteral("jd2/JDownloader2")));
    return script.isFile() && script.isExecutable() ? script.absoluteFilePath() : QString();
}

QList<PlayerId> supportedPlayers() {
    return {PlayerId::Vlc,      PlayerId::Celluloid, PlayerId::Haruna,
            PlayerId::SmPlayer, PlayerId::Clapper,   PlayerId::Showtime};
}

std::optional<PlayerId> identifyPlayerExecutable(const QString& path) {
    if (path.isEmpty()) {
        return std::nullopt;
    }
    const QFileInfo info(path);
    if (!info.isFile() || !info.isExecutable()) {
        return std::nullopt;
    }
    const auto match_name = [](const QString& file_name) -> std::optional<PlayerId> {
        const auto lower = file_name.toLower();
        for (const auto& known : kKnownPlayers) {
            if (lower == known.command) {
                return known.id;
            }
            if (lower.endsWith(u".appimage") && lower.startsWith(known.command)) {
                const auto next =
                    lower.size() > known.command.size() ? lower.at(known.command.size()) : QChar();
                if (next == u'.' || next == u'-' || next == u'_') {
                    return known.id;
                }
            }
            if (std::ranges::any_of(known.entries, [&file_name](QLatin1StringView entry) {
                    return !entry.isEmpty() && file_name.compare(entry, Qt::CaseInsensitive) == 0;
                })) {
                return known.id;
            }
        }
        return std::nullopt;
    };
    if (const auto id = match_name(info.fileName())) {
        return id;
    }
    if (info.isSymLink()) {
        if (const auto target = info.canonicalFilePath(); !target.isEmpty()) {
            return match_name(QFileInfo(target).fileName());
        }
    }
    return std::nullopt;
}

QList<PlayerApp> installedPlayers() {
    QList<PlayerApp> players;
    for (const auto& known : kKnownPlayers) {
        if (known.id == PlayerId::Mpv) {
            continue;
        }
        std::optional<PlayerApp> found;
        for (const auto& entry : known.entries) {
            if (!found && !entry.isEmpty()) {
                found = playerOfEntry(entry);
            }
        }
        if (!found) {
            // Built or unpacked by hand, without a desktop entry.
            if (const auto program = executable(known.command); !program.isEmpty()) {
                found = PlayerApp{.id = known.id, .program = program};
            }
        }
        if (found && found->id == known.id) {
            players.append(*found);
        }
    }
    return players;
}

std::optional<PlayerApp> defaultPlayer(const QString& suffix) {
    const auto type = QMimeDatabase().mimeTypeForFile(QStringLiteral("video.") + suffix,
                                                      QMimeDatabase::MatchExtension);
    // A type may have been renamed since the choice was made (video/x-matroska).
    for (const auto& name : QStringList{type.name()} + type.aliases()) {
        QProcess xdg_mime;
        xdg_mime.setStandardErrorFile(QProcess::nullDevice());
        xdg_mime.start(QStringLiteral("xdg-mime"),
                       {QStringLiteral("query"), QStringLiteral("default"), name});
        if (!xdg_mime.waitForFinished(kXdgMimeTimeoutMs)) {
            return std::nullopt; // not there, or stuck
        }
        auto entry = QString::fromUtf8(xdg_mime.readAllStandardOutput()).trimmed();
        if (!entry.isEmpty()) {
            entry.chop(entry.endsWith(QStringLiteral(".desktop")) ? 8 : 0);
            return playerOfEntry(entry);
        }
    }
    return std::nullopt;
}

} // namespace animehub::platform
