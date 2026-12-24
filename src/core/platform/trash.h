#ifndef ANIMEHUB_CORE_PLATFORM_TRASH_H
#define ANIMEHUB_CORE_PLATFORM_TRASH_H

#include <QString>

#include <expected>

namespace animehub::platform {

// Why a file stays where it is.
enum class TrashProblem {
    TooBig,  // the bin of its disk would not hold it beside what has to stay there
    NoBin,   // its disk has no bin (a network one, a card), or it is turned off
    Refused, // the system did not let it go
};

// Moves a file to the Recycle Bin and says where it went there, to bring it back. The file is never
// deleted: with a problem it is still at `path`. A full bin makes room as it always does, by
// deleting the oldest it has, but never the `beside` bytes this same action already put there. Any
// thread.
[[nodiscard]] std::expected<QString, TrashProblem> moveToTrash(const QString& path,
                                                               qint64 beside = 0);
// Brings a file moved by moveToTrash() back to `path`, leaving no entry behind in the bin.
[[nodiscard]] bool restoreFromTrash(const QString& trash_path, const QString& path);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_TRASH_H
