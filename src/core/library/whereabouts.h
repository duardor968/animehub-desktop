#ifndef ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H
#define ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H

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

using FileStates = QHash<QString, FileState>; // by path, without those that are Here

// Who knows the disks (downloads::whereabouts()).
struct Whereabouts {
    std::function<FileState(const QString& path)> of; // looked at now
    // Gives `then` the state of those of `paths` that are known not to be Here, looked for off the
    // interface's thread. False when it cannot tell yet: KnownDisks::changed() says when.
    std::function<bool(const QStringList& paths, std::function<void(const FileStates&)> then)> find;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H
