#ifndef ANIMEHUB_CORE_PLATFORM_TRASH_H
#define ANIMEHUB_CORE_PLATFORM_TRASH_H

#include <QString>

#include <expected>

namespace animehub::platform {

// Why a file stays where it is.
enum class TrashProblem {
    TooBig,  // it does not fit in what is left of the bin of its disk
    NoBin,   // its disk has no bin (a network one, a card), or it is turned off
    Refused, // the system did not let it go
};

// Moves a file to the Recycle Bin and says where it went there, to bring it back. Nothing is ever
// deleted, neither the file (with a problem it is still at `path`) nor what the bin has to make
// room for it. Any thread.
[[nodiscard]] std::expected<QString, TrashProblem> moveToTrash(const QString& path);
// Brings a file moved by moveToTrash() back to `path`, leaving no entry behind in the bin.
[[nodiscard]] bool restoreFromTrash(const QString& trash_path, const QString& path);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_TRASH_H
