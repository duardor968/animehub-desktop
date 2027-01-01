#ifndef ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H
#define ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H

#include "disk_requests.h"

#include <QHash>
#include <QString>
#include <QStringList>

#include <functional>

namespace animehub::library {

// What there is to know of a video AnimeHub has, had or finds, or of the folder of a work.
enum class FileState {
    Here,         // on a disk of its folder
    BeingWritten, // the same, and somebody is still writing it
    Deleted,      // not there, on the disk where it was seen: the one the library forgets
    Lost,         // not there either, and never seen on the disk there is, or gone with its folder
    Away,         // its disk is not there
    Replaced,     // nor is it, and another one has its place, with a file of that name or without
    Unknown,      // there may be something, and it cannot be read
};

// Whether what is there now is not the disk it was on: it comes back with it.
[[nodiscard]] constexpr bool isAway(FileState state) {
    return state == FileState::Away || state == FileState::Replaced;
}

// Whether a video is there to be shown, played, dragged or counted as on disk: the one question of
// everything that is not about to move it. What cannot be read is told by whoever opens it.
[[nodiscard]] constexpr bool isThere(FileState state) {
    return state == FileState::Here || state == FileState::BeingWritten ||
           state == FileState::Unknown;
}

using FileStates = QHash<QString, FileState>; // by path, without those that are Here

// Who knows the disks (downloads::whereabouts()).
struct Whereabouts {
    using Ask = std::function<FileState(const QString& path)>;
    Ask of; // looked at now, or a moment ago for what `ask` runs
    // The same for a round of files, on one other thread: what is known now goes with it.
    std::function<Ask()> asker;
    // Gives `then` the state of those of `paths` that are not Here, looked for off the
    // interface's thread. False when it cannot tell yet: KnownDisks::changed() says when.
    std::function<bool(const QStringList& paths, std::function<void(const FileStates&)> then)> find;
    // DiskRequests::ask / DiskRequests::cancel.
    std::function<bool(DiskRequests::Request request)> ask;
    std::function<void(const QObject* who, const QString& what)> cancel;
    // Updates the current snapshot of `path` after a move to or from the bin, with no disk read.
    std::function<void(const QString& path, FileState state)> noteFile;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H
