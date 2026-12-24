#ifndef ANIMEHUB_CORE_PLATFORM_FILE_USE_H
#define ANIMEHUB_CORE_PLATFORM_FILE_USE_H

#include <QString>

namespace animehub::platform {

// Whether a program has the file open now, AnimeHub's own handles included: a player going on
// with it, a transfer writing it. Players let a file they play be moved, so moving it does not
// tell. A file that is not there is in nobody's use; one that cannot be looked at counts as used.
[[nodiscard]] bool isFileInUse(const QString& path);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_FILE_USE_H
