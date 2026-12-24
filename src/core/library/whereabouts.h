#ifndef ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H
#define ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H

#include <QHash>
#include <QString>
#include <QStringList>

#include <functional>

namespace animehub::library {

// Why a video of the library is not where the library has it.
enum class Absence {
    None,    // it is there
    Away,    // its disk is not there: it comes back with it
    Lost,    // nobody can tell: on another disk, renamed, or deleted before AnimeHub looked
    Deleted, // its disk is there without it: the one the library forgets
};

using Absences = QHash<QString, Absence>; // by path, without those that are there

// Who knows the disks (downloads::whereabouts()).
struct Whereabouts {
    std::function<Absence(const QString& path)> of;
    // Gives `then` those of `paths` that are not there, looked for off the interface's thread.
    // False when it cannot tell yet: KnownDisks::changed() says when.
    std::function<bool(const QStringList& paths, std::function<void(const Absences&)> then)>
        missing;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_WHEREABOUTS_H
