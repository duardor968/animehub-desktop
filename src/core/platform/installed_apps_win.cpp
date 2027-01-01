#include "installed_apps.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <utility>

#include <windows.h>

#include <shlwapi.h>

namespace animehub::platform {
namespace {

QString registryValue(const QString& key, const QString& name) {
    return QSettings(key, QSettings::NativeFormat).value(name).toString();
}

// `path` when the file is there; the registry may have it in quotes.
QString existing(QString path) {
    path.remove(u'"');
    return !path.isEmpty() && QFileInfo(path).isFile()
               ? QDir::cleanPath(QFileInfo(path).absoluteFilePath())
               : QString();
}

// The program that opens what `association` names: a file type (".mp4") or, with
// ASSOCF_INIT_BYEXENAME, an application registered for "Open with" ("vlc.exe").
QString associatedProgram(ASSOCF flags, const QString& association) {
    std::array<wchar_t, MAX_PATH * 2> buffer{};
    auto size = static_cast<DWORD>(buffer.size());
    if (FAILED(AssocQueryStringW(flags, ASSOCSTR_EXECUTABLE, association.toStdWString().c_str(),
                                 L"open", buffer.data(), &size))) {
        return {};
    }
    return existing(QString::fromWCharArray(buffer.data()));
}

std::optional<PlayerId> playerOf(const QString& program) {
    const auto name = QFileInfo(program).fileName().toLower();
    if (!name.endsWith(u".exe") || name.contains(u"setup") || name.contains(u"install") ||
        name.contains(u"unins")) {
        return std::nullopt;
    }
    if (name == u"mpv.exe") {
        return PlayerId::Mpv;
    }
    if (name == u"vlc.exe") {
        return PlayerId::Vlc;
    }
    // PotPlayerMini64.exe, PotPlayerMini.exe, PotPlayer64.exe…
    if (name.startsWith(u"potplayer")) {
        return PlayerId::PotPlayer;
    }
    // mpc-hc64.exe, mpc-hc.exe, mpc-hc64_nvo.exe (K-Lite)…
    if (name == u"mpc-hc.exe" || (name.startsWith(u"mpc-hc") && !name.startsWith(u"mpc-hc."))) {
        return PlayerId::MpcHc;
    }
    if (name == u"mpc-be.exe" || (name.startsWith(u"mpc-be") && !name.startsWith(u"mpc-be."))) {
        return PlayerId::MpcBe;
    }
    return std::nullopt;
}

// What each player records about itself, and the names of its executable.
struct KnownPlayer {
    QList<std::pair<QString, QString>> records; // key under a root, value
    QStringList executables;
};

KnownPlayer knownPlayer(PlayerId id) {
    const auto path = QStringLiteral("ExePath");
    switch (id) {
    case PlayerId::PotPlayer:
        return {.records = {{QStringLiteral("DAUM\\PotPlayer64"), QStringLiteral("ProgramPath")},
                            {QStringLiteral("DAUM\\PotPlayer"), QStringLiteral("ProgramPath")}},
                .executables = {}};
    case PlayerId::Vlc:
        return {.records = {{QStringLiteral("VideoLAN\\VLC"), QStringLiteral(".")},
                            {QStringLiteral("WOW6432Node\\VideoLAN\\VLC"), QStringLiteral(".")}},
                .executables = {QStringLiteral("vlc.exe")}};
    case PlayerId::MpcHc:
        return {.records = {{QStringLiteral("MPC-HC\\MPC-HC"), path}},
                .executables = {QStringLiteral("mpc-hc64.exe"), QStringLiteral("mpc-hc.exe")}};
    case PlayerId::MpcBe:
        return {.records = {{QStringLiteral("MPC-BE"), path}},
                .executables = {QStringLiteral("mpc-be64.exe"), QStringLiteral("mpc-be.exe")}};
    default:
        return {};
    }
}

// Where `id` is, or empty.
QString installedPlayer(PlayerId id) {
    const auto known = knownPlayer(id);
    for (const auto* root : {"HKEY_CURRENT_USER", "HKEY_LOCAL_MACHINE"}) {
        const auto software = QString::fromLatin1(root) + QStringLiteral("\\Software\\");
        for (const auto& [key, value] : known.records) {
            if (const auto program = existing(registryValue(software + key, value));
                playerOf(program) == id) {
                return program;
            }
        }
        for (const auto& executable : known.executables) {
            if (const auto program = existing(registryValue(
                    software + QStringLiteral("Microsoft\\Windows\\CurrentVersion\\App Paths\\") +
                        executable,
                    QStringLiteral(".")));
                playerOf(program) == id) {
                return program;
            }
        }
    }
    for (const auto& executable : known.executables) {
        if (const auto program = associatedProgram(ASSOCF_INIT_BYEXENAME, executable);
            playerOf(program) == id) {
            return program;
        }
    }
    return {};
}

} // namespace

QString jdownloaderExecutable() {
    for (const auto* root : {"HKEY_CURRENT_USER", "HKEY_LOCAL_MACHINE"}) {
        const auto folder = registryValue(
            QString::fromLatin1(root) +
                QStringLiteral("\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                               "jdownloader2"),
            QStringLiteral("InstallLocation"));
        if (const auto path = existing(QDir(folder).filePath(QStringLiteral("JDownloader2.exe")));
            !folder.isEmpty() && !path.isEmpty()) {
            return path;
        }
    }
    // Where its installer puts it by default.
    return existing(QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                        .filePath(QStringLiteral("JDownloader 2/JDownloader2.exe")));
}

QList<PlayerId> supportedPlayers() {
    return {PlayerId::PotPlayer, PlayerId::Vlc, PlayerId::MpcHc, PlayerId::MpcBe};
}

std::optional<PlayerId> identifyPlayerExecutable(const QString& path) {
    const auto clean = existing(path);
    return clean.isEmpty() ? std::nullopt : playerOf(clean);
}

QList<PlayerApp> installedPlayers() {
    // The player of a default application counts too: a portable copy is known by nothing else.
    QList<PlayerApp> defaults;
    for (const auto* suffix : {"mp4", "mkv"}) {
        if (auto player = defaultPlayer(QString::fromLatin1(suffix))) {
            defaults.append(*std::move(player));
        }
    }
    QList<PlayerApp> players;
    for (const auto id : supportedPlayers()) {
        if (const auto program = installedPlayer(id); !program.isEmpty()) {
            players.append({.id = id, .program = program});
        } else if (const auto it = std::ranges::find(defaults, id, &PlayerApp::id);
                   it != defaults.cend()) {
            players.append(*it);
        }
    }
    return players;
}

std::optional<PlayerApp> defaultPlayer(const QString& suffix) {
    // With the "open" verb: without it, a choice made in "Open with" is not found.
    const auto program = associatedProgram(ASSOCF_NONE, QStringLiteral(".") + suffix);
    if (const auto id = playerOf(program)) {
        return PlayerApp{.id = *id, .program = program};
    }
    return std::nullopt;
}

} // namespace animehub::platform
