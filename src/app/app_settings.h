#ifndef ANIMEHUB_APP_SETTINGS_H
#define ANIMEHUB_APP_SETTINGS_H

#include "downloads/download_manager.h"
#include "playback/player.h"

#include <QObject>
#include <QSettings>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration>

namespace animehub::app {

// Preferences the user sets, persisted in settings.ini next to the library.
class AppSettings final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(
        QString downloadDirectory READ downloadDirectory WRITE setDownloadDirectory NOTIFY changed)
    Q_PROPERTY(QString nativeDownloadDirectory READ nativeDownloadDirectory NOTIFY changed)
    Q_PROPERTY(QStringList providerOrder READ providerOrder WRITE setProviderOrder NOTIFY changed)
    // Ajustes' provider switches, MEGA to 1Fichier: [{key, name, checked, enabled, reason}].
    // MP4Upload and 1Fichier are off and unavailable while JDownloader is not used; the last
    // usable one on cannot go off. `reason` says why a switch cannot be used.
    Q_PROPERTY(QVariantList providerSwitches READ providerSwitches NOTIFY changed)
    Q_PROPERTY(bool dubbed READ dubbed WRITE setDubbed NOTIFY changed)
    Q_PROPERTY(int maxConcurrent READ maxConcurrent WRITE setMaxConcurrent NOTIFY changed)
    Q_PROPERTY(bool nativeLimitEnabled READ nativeLimitEnabled WRITE setNativeLimitEnabled NOTIFY
                   speedLimitChanged)
    Q_PROPERTY(
        int nativeLimitKBps READ nativeLimitKBps WRITE setNativeLimitKBps NOTIFY speedLimitChanged)
    Q_PROPERTY(QString speedLimitText READ speedLimitText NOTIFY speedLimitChanged)
    // "mpv" (bundled), "potplayer" (only while it is installed) or "system".
    Q_PROPERTY(QString player READ player WRITE setPlayer NOTIFY changed)
    Q_PROPERTY(bool potPlayerFound READ potPlayerFound CONSTANT)
    // Linux: the system's mpv keeps the user's own ~/.config/mpv instead of AnimeHub's profile.
    Q_PROPERTY(bool userMpvConfig READ userMpvConfig WRITE setUserMpvConfig NOTIFY changed FINAL)
    Q_PROPERTY(bool notifications READ notifications WRITE setNotifications NOTIFY changed)
    Q_PROPERTY(
        bool includeSpinOffs READ includeSpinOffs WRITE setIncludeSpinOffs NOTIFY changed FINAL)
    Q_PROPERTY(bool includeAlternatives READ includeAlternatives WRITE setIncludeAlternatives NOTIFY
                   changed FINAL)
    Q_PROPERTY(bool startWithWindows READ startWithWindows WRITE setStartWithWindows NOTIFY changed)
    Q_PROPERTY(bool isolated READ isolated CONSTANT)
    // JDownloader also downloads MEGA and Pixeldrain; only while it is used.
    Q_PROPERTY(bool preferredJDownloader READ preferredJDownloader WRITE setPreferredJDownloader
                   NOTIFY changed)
    Q_PROPERTY(QString jdEndpoint READ jdEndpoint WRITE setJdEndpoint NOTIFY changed)
    Q_PROPERTY(QString jdExecutable READ jdExecutable WRITE setJdExecutable NOTIFY changed)
    Q_PROPERTY(CloseAction closeAction READ closeAction WRITE setCloseAction NOTIFY changed)
    Q_PROPERTY(UpdateMode updateMode READ updateMode WRITE setUpdateMode NOTIFY changed)
    Q_PROPERTY(JDownloader jdownloader READ jdownloader WRITE setJdownloader NOTIFY changed)
    Q_PROPERTY(
        QString jdownloaderDevice READ jdownloaderDevice WRITE setJdownloaderDevice NOTIFY changed)
    Q_PROPERTY(QString downloadEpisodesStyle READ downloadEpisodesStyle WRITE
                   setDownloadEpisodesStyle NOTIFY changed)
    Q_PROPERTY(
        QString scheduleViewMode READ scheduleViewMode WRITE setScheduleViewMode NOTIFY changed)
    Q_PROPERTY(bool scheduleFollowingOnly READ scheduleFollowingOnly WRITE setScheduleFollowingOnly
                   NOTIFY changed)
    Q_PROPERTY(bool autoOpenReleaseNotes READ autoOpenReleaseNotes WRITE setAutoOpenReleaseNotes
                   NOTIFY changed FINAL)
    Q_PROPERTY(bool queueRunning READ queueRunning WRITE setQueueRunning NOTIFY changed FINAL)
    Q_PROPERTY(bool enqueueStartsQueue READ enqueueStartsQueue WRITE setEnqueueStartsQueue NOTIFY
                   changed FINAL)
    Q_PROPERTY(int scheduleMode READ scheduleMode WRITE setScheduleMode NOTIFY changed FINAL)
    Q_PROPERTY(int scheduleStartMinute READ scheduleStartMinute WRITE setScheduleStartMinute NOTIFY
                   changed FINAL)
    Q_PROPERTY(int scheduleEndMinute READ scheduleEndMinute WRITE setScheduleEndMinute NOTIFY
                   changed FINAL)
    Q_PROPERTY(
        int scheduleDaysMask READ scheduleDaysMask WRITE setScheduleDaysMask NOTIFY changed FINAL)
    Q_PROPERTY(qint64 scheduleStartAtMs READ scheduleStartAtMs WRITE setScheduleStartAtMs NOTIFY
                   changed FINAL)

public:
    enum class CloseAction { Ask, Tray, Quit };
    Q_ENUM(CloseAction)
    enum class UpdateMode { Auto, NotifyOnly, Manual };
    Q_ENUM(UpdateMode)
    // How JDownloader is reached: not used, the one of this computer (local API) or one reached
    // through MyJDownloader. Only with it are MP4Upload and 1Fichier downloaded. The values the
    // earlier Click'n'Load and MyJDownloader sending saved keep their meaning, and so does an
    // earlier "Descargar con JDownloader" with its connection.
    enum class JDownloader { Off, Local, Remote };
    Q_ENUM(JDownloader)

    AppSettings(const QString& path, QString default_download_directory, QObject* parent = nullptr);
    void setIsolated(bool value) {
        isolated_ = value;
    }
    bool isolated() const {
        return isolated_;
    }
    bool preferredJDownloader() const;
    void setPreferredJDownloader(bool value);
    QString jdEndpoint() const;
    void setJdEndpoint(const QString& value);
    QString jdExecutable() const;
    void setJdExecutable(const QString& value);
    int remoteProfileRevision(const QByteArray& fingerprint);

    [[nodiscard]] QString downloadDirectory() const;
    [[nodiscard]] QString nativeDownloadDirectory() const;
    void setDownloadDirectory(const QString& directory);
    [[nodiscard]] QStringList providerOrder() const;
    void setProviderOrder(const QStringList& order);
    [[nodiscard]] QStringList disabledProviders() const;
    // Refused when no usable server would stay on.
    void setDisabledProviders(const QStringList& keys);
    [[nodiscard]] QVariantList providerSwitches() const;
    Q_INVOKABLE void setProviderEnabled(const QString& key, bool enabled);
    [[nodiscard]] bool dubbed() const;
    void setDubbed(bool dubbed);
    [[nodiscard]] int maxConcurrent() const;
    void setMaxConcurrent(int count);
    [[nodiscard]] bool nativeLimitEnabled() const;
    void setNativeLimitEnabled(bool enabled);
    [[nodiscard]] int nativeLimitKBps() const;
    void setNativeLimitKBps(int rate);
    [[nodiscard]] QString speedLimitText() const;
    [[nodiscard]] QString player() const;
    void setPlayer(const QString& player);
    [[nodiscard]] bool potPlayerFound() const;
    [[nodiscard]] playback::PlayerKind playerKind() const;
    [[nodiscard]] bool userMpvConfig() const;
    void setUserMpvConfig(bool enabled);
    [[nodiscard]] bool notifications() const;
    void setNotifications(bool enabled);
    [[nodiscard]] bool includeSpinOffs() const;
    void setIncludeSpinOffs(bool enabled);
    [[nodiscard]] bool includeAlternatives() const;
    void setIncludeAlternatives(bool enabled);
    // Windows starts this AnimeHub, in the tray, when the user signs in. An entry left by a moved
    // copy or by another library does not count: turning it on writes this one.
    [[nodiscard]] bool startWithWindows() const;
    void setStartWithWindows(bool enabled);
    [[nodiscard]] CloseAction closeAction() const;
    void setCloseAction(CloseAction action);
    [[nodiscard]] UpdateMode updateMode() const;
    void setUpdateMode(UpdateMode mode);
    [[nodiscard]] JDownloader jdownloader() const;
    // Turning it off brings the preferred of MEGA and Pixeldrain back when neither was on.
    void setJdownloader(JDownloader mode);
    [[nodiscard]] QString jdownloaderDevice() const;
    void setJdownloaderDevice(const QString& id);
    [[nodiscard]] QString downloadEpisodesStyle() const;
    void setDownloadEpisodesStyle(const QString& style);
    [[nodiscard]] QString scheduleViewMode() const;
    void setScheduleViewMode(const QString& mode);
    [[nodiscard]] bool scheduleFollowingOnly() const;
    void setScheduleFollowingOnly(bool followingOnly);
    [[nodiscard]] bool autoOpenReleaseNotes() const;
    void setAutoOpenReleaseNotes(bool enabled);
    [[nodiscard]] bool queueRunning() const;
    void setQueueRunning(bool running);
    [[nodiscard]] bool enqueueStartsQueue() const;
    void setEnqueueStartsQueue(bool enabled);
    [[nodiscard]] int scheduleMode() const;
    void setScheduleMode(int mode);
    [[nodiscard]] int scheduleStartMinute() const;
    void setScheduleStartMinute(int minute);
    [[nodiscard]] int scheduleEndMinute() const;
    void setScheduleEndMinute(int minute);
    [[nodiscard]] int scheduleDaysMask() const;
    void setScheduleDaysMask(int mask);
    [[nodiscard]] qint64 scheduleStartAtMs() const;
    void setScheduleStartAtMs(qint64 epochMs);
    [[nodiscard]] downloads::DownloadSchedule downloadSchedule() const;
    Q_INVOKABLE void clearOneShotSchedule();
    Q_INVOKABLE void setScheduleAlways();
    Q_INVOKABLE void setScheduleWindow(int startMinute, int endMinute, int daysMask);
    Q_INVOKABLE void setScheduleStartInMinutes(int minutes);
    Q_INVOKABLE void setScheduleStartAtLocalTime(int hour, int minute);
    Q_INVOKABLE void toggleScheduleDay(int dayIndex);

    // Whether Windows already said, once, that the window went on running in the tray.
    [[nodiscard]] bool trayNoticeShown() const;
    void setTrayNoticeShown();

    // "No volver a mostrar" on the offers that follow an episode no enabled server has: using
    // JDownloader for it, or turning on the servers that have it.
    [[nodiscard]] bool jdownloaderOfferHidden() const;
    void hideJdownloaderOffer();
    [[nodiscard]] bool serversOfferHidden() const;
    void hideServersOffer();

    [[nodiscard]] downloads::DownloadSettings downloads() const;
    // The enabled servers: MEGA and Pixeldrain in the user's order, then MP4Upload and 1Fichier
    // while JDownloader is used.
    [[nodiscard]] QList<api::Provider> providers() const;

    // A file shipped next to the executable (the license notices of an installed copy), or an
    // empty URL when this copy has none.
    Q_INVOKABLE QUrl bundledFile(const QString& name) const;

    // Window geometry and the library list width survive restarts.
    Q_INVOKABLE QVariant value(const QString& key, const QVariant& fallback = {}) const;
    Q_INVOKABLE void setValue(const QString& key, const QVariant& value);

signals:
    void changed();
    void speedLimitChanged();

private:
    void write(const QString& key, const QVariant& value);
    // MEGA and Pixeldrain always; the others only through JDownloader.
    [[nodiscard]] bool usable(api::Provider provider) const;
    // Whether `disabled` leaves a usable server on.
    [[nodiscard]] bool anyUsable(const QStringList& disabled) const;
    // "C:\…\AnimeHub.exe" --tray, with this library's folder when it is not the default one.
    [[nodiscard]] QString startCommand() const;

    mutable QSettings settings_;
    QString default_download_directory_;
    bool isolated_ = false;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_SETTINGS_H
