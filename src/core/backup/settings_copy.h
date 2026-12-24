#ifndef ANIMEHUB_CORE_BACKUP_SETTINGS_COPY_H
#define ANIMEHUB_CORE_BACKUP_SETTINGS_COPY_H

#include "backup_archive.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace animehub::backup {

// The settings a copy carries: the person's preferences. Everything else in settings.ini belongs
// to this PC (folders, programs, window, proxy, JDownloader's connection, linked devices) and is
// neither copied nor touched by a restore. A list, so that a new setting is never copied by
// accident; backup-test fails until each one is placed here or there.
[[nodiscard]] const QStringList& copiedSettings();

// Fails when the file is there and cannot be read: without it a copy would say that every setting
// is at its default.
[[nodiscard]] Backed<QJsonObject> readSettings(const QString& path);
// Leaves the copied settings of the file at `path` as `settings` says: one it does not carry goes
// back to its default.
bool writeSettings(const QString& path, const QJsonObject& settings);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_SETTINGS_COPY_H
