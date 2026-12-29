#ifndef ANIMEHUB_APP_LIBRARY_TURN_H
#define ANIMEHUB_APP_LIBRARY_TURN_H

#include "platform/file_lock.h"

#include <QByteArray>
#include <QString>

#include <chrono>
#include <functional>
#include <optional>

// One AnimeHub at a time has a library. A start takes its lock before it reads or writes anything
// of the profile; one that finds it taken tells whoever has it what it was opened for, and ends.
namespace animehub::app {

// The local server where the AnimeHub that has a library listens to the next ones to start.
[[nodiscard]] QString instanceName(const QString& data_directory);
// What they tell it, each up to its line end. A start that only checks it is there says nothing.
inline const QByteArray kShowMessage = "show\n";
inline const QByteArray kQuitMessage = "quit\n";
inline const QByteArray kSignInMessage = "sign-in "; // and the address the browser came back with

// The lock of a library. Versions before 1.0 know nothing of it.
[[nodiscard]] QString lockPath(const QString& data_directory);

struct StartRequest {
    QString data;
    // Where this AnimeHub is, for what an update leaves going on there; empty in a test profile.
    QString installFolder;
    QByteArray message;
    // Started by the updater: the version before has to leave the library.
    bool updated = false;
    bool asks = false; // it may show a dialog
    // Has an update that was left ready put before this start opens anything, and says to which
    // version.
    std::function<std::optional<QString>()> putUpdate;
};

enum class Turn {
    Mine, // the lock is this one's, and nobody else has the library
    // Another AnimeHub goes on with it, one will be opened once the update of this folder ends, or
    // the person gave up waiting.
    Elsewhere,
    Failed, // there is no lock to take: FileLock::error()
};

struct TurnLimits {
    // One asked to quit may take a moment to say goodbye to its downloads.
    std::chrono::milliseconds leaving = std::chrono::seconds(5);
    // From its first instant until it has the library and listens, on a slow computer.
    std::chrono::milliseconds starting = std::chrono::seconds(10);
};

// Takes the library of `request`, waiting for whoever is leaving it or has still to listen. A
// wait that gets long is told on the screen, with a way out, when the start may ask.
[[nodiscard]] Turn takeLibrary(platform::FileLock& lock, StartRequest& request,
                               const TurnLimits& limits = {});

} // namespace animehub::app

#endif // ANIMEHUB_APP_LIBRARY_TURN_H
