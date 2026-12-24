#include "settings_copy.h"

#include <QJsonArray>
#include <QSettings>

namespace animehub::backup {

const QStringList& copiedSettings() {
    static const QStringList kCopied{
        QStringLiteral("downloads/providers"),
        QStringLiteral("downloads/disabledProviders"),
        QStringLiteral("downloads/dubbed"),
        QStringLiteral("downloads/concurrent"),
        QStringLiteral("downloads/enqueueStartsQueue"),
        QStringLiteral("downloads/scheduleMode"),
        QStringLiteral("downloads/scheduleStartMinute"),
        QStringLiteral("downloads/scheduleEndMinute"),
        QStringLiteral("downloads/scheduleDaysMask"),
        QStringLiteral("downloads/nativeLimitEnabled"),
        QStringLiteral("downloads/nativeLimitKBps"),
        QStringLiteral("playback/player"),
        QStringLiteral("playback/systemPlayer"),
        QStringLiteral("playback/userMpvConfig"),
        QStringLiteral("notifications/enabled"),
        QStringLiteral("library/includeSpinOffs"),
        QStringLiteral("library/includeAlternatives"),
        QStringLiteral("window/closeAction"),
        QStringLiteral("updates/mode"),
        QStringLiteral("updates/autoOpenReleaseNotes"),
        QStringLiteral("notices/jdownloaderOfferHidden"),
        QStringLiteral("notices/serversOfferHidden"),
        QStringLiteral("ui/downloadEpisodesStyle"),
        QStringLiteral("ui/scheduleViewMode"),
        QStringLiteral("ui/scheduleFollowingOnly"),
        QStringLiteral("ui/library/grouped"),
    };
    return kCopied;
}

QJsonObject readSettings(const QString& path) {
    const QSettings settings(path, QSettings::IniFormat);
    QJsonObject copied;
    for (const auto& key : copiedSettings()) {
        const auto value = settings.value(key);
        // "Start at 23:00 today" is over by the time a copy is restored.
        if (!settings.contains(key) ||
            (key == u"downloads/scheduleMode" && value.toString() == QStringLiteral("2")))
            continue;
        // QSettings gives an empty list back as an invalid value.
        if (!value.isValid() || value.typeId() == QMetaType::QStringList)
            copied.insert(key, QJsonArray::fromStringList(value.toStringList()));
        else
            copied.insert(key, value.toString());
    }
    return copied;
}

bool writeSettings(const QString& path, const QJsonObject& settings) {
    QSettings file(path, QSettings::IniFormat);
    for (const auto& key : copiedSettings()) {
        const auto value = settings.value(key);
        if (value.isArray())
            file.setValue(key, value.toVariant().toStringList());
        else if (value.isString())
            file.setValue(key, value.toString());
        else
            file.remove(key);
    }
    file.sync();
    return file.status() == QSettings::NoError;
}

} // namespace animehub::backup
