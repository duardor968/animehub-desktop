#ifndef ANIMEHUB_CORE_PLATFORM_FILE_USE_H
#define ANIMEHUB_CORE_PLATFORM_FILE_USE_H

#include <QList>
#include <QString>

namespace animehub::platform {

// Whether a program has the file open now, AnimeHub's own handles included: a player going on
// with it, a transfer writing it. Players let a file they play be moved, so moving it does not
// tell. A file that is not there is in nobody's use; one that cannot be looked at counts as used.
[[nodiscard]] bool isFileInUse(const QString& path);

// The processes that have the file open, but this one: only those started from an executable called
// `program`, and that this user can end.
[[nodiscard]] QList<qint64> processesUsing(const QString& path, const QString& program);
// Ends one of them at once, without asking it.
void endProcess(qint64 process);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_FILE_USE_H
