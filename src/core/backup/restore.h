#ifndef ANIMEHUB_CORE_BACKUP_RESTORE_H
#define ANIMEHUB_CORE_BACKUP_RESTORE_H

#include "backup_archive.h"

// Restoring happens in two halves, because the library in use cannot be replaced:
//
//  1. stageRestore(), while AnimeHub runs: the copy is checked, unpacked in `<data>/restore` and
//     brought to this version's schema. Its last step writes `restore.json`: without that file
//     nothing happened, and what is in the folder is rubbish.
//  2. applyPendingRestore(), at the next start and before the library is opened: the current
//     library is saved as a copy, this PC's download queue and AniList session pass to the
//     staged one, and one rename puts it in place. Of a library that cannot be read neither is
//     known: AniList's service settles its own. Each step can be repeated, so a start that is
//     cut short is taken up by the next one, and the library file is always the old one or the new
//     one, whole.
namespace animehub::backup {

// Called between steps; tests end the process there.
using Checkpoint = std::function<void(const char* step)>;

Backed<BackupManifest> stageRestore(const QString& data, const QString& copy,
                                    std::stop_token stop = {}, const Checkpoint& reached = {});

struct RestoreOutcome {
    enum class State { None, Restored, Failed };
    State state = State::None;
    BackupManifest restored;
    // The library before restoring: a copy to go back with, or the damaged file set aside. Both
    // empty when there was no library.
    QString previousCopy;
    QString damagedLibrary;
    bool settingsRestored = true;
    BackupError error; // Failed: the library is the one there was
    // Failed, and it could be neither removed nor noted as given up: the next start tries it again.
    bool again = false;
};

RestoreOutcome applyPendingRestore(const QString& data, const Checkpoint& reached = {});

// What AnimeHub starts again with to restore: what this one was started with, less what only
// belonged to that start (hidden at sign-in, by a click on a notice, after an update).
[[nodiscard]] QStringList restartArguments(QStringList arguments);

[[nodiscard]] QString libraryPath(const QString& data);
[[nodiscard]] QString settingsPath(const QString& data);
// Where automatic copies and the ones made before restoring live.
[[nodiscard]] QString copiesFolder(const QString& data);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_RESTORE_H
