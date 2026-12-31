#ifndef ANIMEHUB_APP_SETTINGS_H
#define ANIMEHUB_APP_SETTINGS_H

#include "downloads/download_manager.h"
#include "playback/player.h"

#include <QObject>
#include <QSettings>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQmlIntegration>

#include <functional>
#include <optional>

namespace animehub::app {

// Preferences the user sets, persisted in settings.ini next to the library.
class AppSettings final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(QString downloadDirectory READ downloadDirectory WRITE setDownloadDirectory NOTIFY
                   downloadDirectoryChanged)
    Q_PROPERTY(QString nativeDownloadDirectory READ nativeDownloadDirectory NOTIFY
                   downloadDirectoryChanged)
    Q_PROPERTY(
        QStringList providerOrder READ providerOrder WRITE setProviderOrder NOTIFY providersChanged)
    // Ajustes' provider switches, MEGA to 1Fichier:
    // [{key, name, direct, checked, enabled, reason}].
    // Those that are not `direct` are off and unavailable while JDownloader is not used; the last
    // usable one on cannot go off. `reason` says why a switch cannot be used.
    Q_PROPERTY(QVariantList providerSwitches READ providerSwitches NOTIFY providersChanged)
    Q_PROPERTY(bool dubbed READ dubbed WRITE setDubbed NOTIFY dubbedChanged)
    Q_PROPERTY(
        int maxConcurrent READ maxConcurrent WRITE setMaxConcurrent NOTIFY maxConcurrentChanged)
    Q_PROPERTY(bool nativeLimitEnabled READ nativeLimitEnabled WRITE setNativeLimitEnabled NOTIFY
                   speedLimitChanged)
    Q_PROPERTY(
        int nativeLimitKBps READ nativeLimitKBps WRITE setNativeLimitKBps NOTIFY speedLimitChanged)
    Q_PROPERTY(QString speedLimitText READ speedLimitText NOTIFY speedLimitChanged)
    // "mpv" (the bundled one; on Linux, the system's), a platform-supported external player
    // ("vlc", platform::playerKey) or "system". Unsupported/unknown players fall back to "system".
    Q_PROPERTY(QString player READ player WRITE setPlayer NOTIFY playerChanged)
    // What "Reproductor" offers, in order: [{key, name, detail, rowDetail, ready, external,
    // header}]. Ready players come first, then "system", then a non-selectable header and any
    // undetected platform-supported players.
    Q_PROPERTY(QVariantList playerOptions READ playerOptions NOTIFY playersChanged FINAL)
    // The executable state of the selected external player: {key, name, state, detail, ready,
    // warning, hasCustomPath, path, error}; empty for mpv and system.
    Q_PROPERTY(
        QVariantMap playerExecutable READ playerExecutable NOTIFY playerExecutableChanged FINAL)
    // The system's default player, when AnimeHub can follow it and does not use it: {text,
    // action, dismiss}, the notice and its two buttons; empty when there is nothing to suggest.
    Q_PROPERTY(
        QVariantMap playerSuggestion READ playerSuggestion NOTIFY playerSuggestionChanged FINAL)
    // Linux: the system's mpv keeps the user's own ~/.config/mpv instead of AnimeHub's profile.
    Q_PROPERTY(bool userMpvConfig READ userMpvConfig WRITE setUserMpvConfig NOTIFY
                   userMpvConfigChanged FINAL)
    // Anime4K in AnimeHub's mpv profile, from the next playback: "off", "fast" or "quality".
    Q_PROPERTY(QString anime4k READ anime4k WRITE setAnime4k NOTIFY anime4kChanged FINAL)
    Q_PROPERTY(
        bool notifications READ notifications WRITE setNotifications NOTIFY notificationsChanged)
    // Which of them, while they are on: an episode that comes out and a download that ends well.
    // The rest (what fails, what needs the person) has no switch of its own.
    Q_PROPERTY(bool notifyEpisodes READ notifyEpisodes WRITE setNotifyEpisodes NOTIFY
                   notificationKindsChanged FINAL)
    Q_PROPERTY(bool notifyDownloads READ notifyDownloads WRITE setNotifyDownloads NOTIFY
                   notificationKindsChanged FINAL)
    Q_PROPERTY(bool includeSpinOffs READ includeSpinOffs WRITE setIncludeSpinOffs NOTIFY
                   relationPolicyChanged FINAL)
    Q_PROPERTY(bool includeAlternatives READ includeAlternatives WRITE setIncludeAlternatives NOTIFY
                   relationPolicyChanged FINAL)
    // Nothing goes to AniList until the person turns it on.
    Q_PROPERTY(
        bool aniListSync READ aniListSync WRITE setAniListSync NOTIFY aniListSyncChanged FINAL)
    Q_PROPERTY(bool startWithWindows READ startWithWindows WRITE setStartWithWindows NOTIFY
                   startWithWindowsChanged)
    Q_PROPERTY(bool isolated READ isolated CONSTANT)
    // JDownloader also downloads MEGA and Pixeldrain; only while it is used.
    Q_PROPERTY(bool preferredJDownloader READ preferredJDownloader WRITE setPreferredJDownloader
                   NOTIFY jdownloaderChanged)
    Q_PROPERTY(QString jdEndpoint READ jdEndpoint WRITE setJdEndpoint NOTIFY jdownloaderChanged)
    Q_PROPERTY(
        QString jdExecutable READ jdExecutable WRITE setJdExecutable NOTIFY jdownloaderChanged)
    Q_PROPERTY(
        CloseAction closeAction READ closeAction WRITE setCloseAction NOTIFY closeActionChanged)
    Q_PROPERTY(Theme theme READ theme WRITE setTheme NOTIFY themeChanged FINAL)
    Q_PROPERTY(UpdateMode updateMode READ updateMode WRITE setUpdateMode NOTIFY updateModeChanged)
    Q_PROPERTY(
        JDownloader jdownloader READ jdownloader WRITE setJdownloader NOTIFY jdownloaderChanged)
    Q_PROPERTY(QString jdownloaderDevice READ jdownloaderDevice WRITE setJdownloaderDevice NOTIFY
                   jdownloaderDeviceChanged)
    Q_PROPERTY(QString downloadEpisodesStyle READ downloadEpisodesStyle WRITE
                   setDownloadEpisodesStyle NOTIFY downloadEpisodesStyleChanged)
    Q_PROPERTY(QString scheduleViewMode READ scheduleViewMode WRITE setScheduleViewMode NOTIFY
                   scheduleViewModeChanged)
    Q_PROPERTY(bool scheduleFollowingOnly READ scheduleFollowingOnly WRITE setScheduleFollowingOnly
                   NOTIFY scheduleFollowingOnlyChanged)
    Q_PROPERTY(bool autoOpenReleaseNotes READ autoOpenReleaseNotes WRITE setAutoOpenReleaseNotes
                   NOTIFY autoOpenReleaseNotesChanged FINAL)
    Q_PROPERTY(
        bool queueRunning READ queueRunning WRITE setQueueRunning NOTIFY queueRunningChanged FINAL)
    Q_PROPERTY(bool enqueueStartsQueue READ enqueueStartsQueue WRITE setEnqueueStartsQueue NOTIFY
                   enqueueStartsQueueChanged FINAL)
    Q_PROPERTY(
        int scheduleMode READ scheduleMode WRITE setScheduleMode NOTIFY scheduleChanged FINAL)
    Q_PROPERTY(int scheduleStartMinute READ scheduleStartMinute WRITE setScheduleStartMinute NOTIFY
                   scheduleChanged FINAL)
    Q_PROPERTY(int scheduleEndMinute READ scheduleEndMinute WRITE setScheduleEndMinute NOTIFY
                   scheduleChanged FINAL)
    Q_PROPERTY(int scheduleDaysMask READ scheduleDaysMask WRITE setScheduleDaysMask NOTIFY
                   scheduleChanged FINAL)
    Q_PROPERTY(qint64 scheduleStartAtMs READ scheduleStartAtMs WRITE setScheduleStartAtMs NOTIFY
                   scheduleChanged FINAL)

public:
    enum class CloseAction { Ask, Tray, Quit };
    Q_ENUM(CloseAction)
    // How the app looks: always dark, always light, or as the system is.
    enum class Theme { Dark, Light, System };
    Q_ENUM(Theme)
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
    // The library is beside the executable: AnimeHub finds it by itself when Windows starts it.
    void setPortable(bool value) {
        portable_ = value;
    }
    // A portable copy whose folder moved starts at sign-in from where it is now, if it did.
    void followStartEntry();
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
    [[nodiscard]] QVariantList playerOptions() const;
    [[nodiscard]] QVariantMap playerExecutable() const;
    [[nodiscard]] QString playerPath(const QString& key) const;
    Q_INVOKABLE bool choosePlayerExecutable(const QString& key);
    Q_INVOKABLE bool setPlayerExecutable(const QString& key, const QString& path);
    Q_INVOKABLE void resetPlayerExecutable(const QString& key);
    Q_INVOKABLE void clearPlayerExecutableError();
    [[nodiscard]] QVariantMap playerSuggestion() const;
    // Looks for the players again: one may have been installed, removed or made the default since.
    // Reproducción calls it when it opens. The system's default is known a moment later.
    Q_INVOKABLE void refreshPlayers();
    // The two answers to the suggestion: its player from now on, or not to see it again until the
    // default changes. Choosing any player answers it too.
    Q_INVOKABLE void acceptPlayerSuggestion();
    Q_INVOKABLE void dismissPlayerSuggestion();
    // The choice, looked for now: `app` is the player's when it is not mpv nor the system's.
    struct PlayerChoice {
        playback::PlayerKind kind = playback::PlayerKind::Bundled;
        std::optional<platform::PlayerApp> app;
    };
    [[nodiscard]] PlayerChoice playerChoice();
    // Prompts for an executable for `id` starting in `initial_directory`; returns the chosen path
    // or empty when cancelled or unavailable.
    using PlayerExecutablePicker =
        std::function<QString(platform::PlayerId id, const QString& initial_directory)>;
    // Where the players come from: this computer, or a test's. `byDefault` runs off this thread,
    // and may end after the settings: it owns what it uses.
    struct PlayerSource {
        std::function<QList<platform::PlayerApp>()> installed = platform::installedPlayers;
        std::function<std::optional<platform::PlayerApp>()> byDefault = [] {
            return platform::defaultPlayer(QStringLiteral("mp4"));
        };
        PlayerExecutablePicker pickExecutable;
    };
    void setPlayerSource(PlayerSource source);
    void setPlayerExecutablePicker(PlayerExecutablePicker picker);
    [[nodiscard]] bool userMpvConfig() const;
    void setUserMpvConfig(bool enabled);
    [[nodiscard]] QString anime4k() const;
    void setAnime4k(const QString& preset);
    [[nodiscard]] bool notifications() const;
    void setNotifications(bool enabled);
    [[nodiscard]] bool notifyEpisodes() const;
    void setNotifyEpisodes(bool enabled);
    [[nodiscard]] bool notifyDownloads() const;
    void setNotifyDownloads(bool enabled);
    [[nodiscard]] bool includeSpinOffs() const;
    void setIncludeSpinOffs(bool enabled);
    [[nodiscard]] bool includeAlternatives() const;
    void setIncludeAlternatives(bool enabled);
    [[nodiscard]] bool aniListSync() const;
    void setAniListSync(bool enabled);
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
    [[nodiscard]] Theme theme() const;
    void setTheme(Theme theme);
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
    // When what was left for later starts by itself; invalid without an hour. Of this computer:
    // it is not in the backup copy.
    [[nodiscard]] QDateTime laterStart() const;
    void setLaterStart(const QDateTime& at);
    Q_INVOKABLE void setScheduleAlways();
    Q_INVOKABLE void setScheduleWindow(int startMinute, int endMinute, int daysMask);
    // Once, from that moment on; one that has passed starts the queue at once.
    Q_INVOKABLE void setScheduleStartAt(qint64 epochMs);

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

    // The proxy's preferences (`[proxy]`), kept by ProxyView: settings.ini has this one owner.
    [[nodiscard]] QVariant proxyValue(const QString& key, const QVariant& fallback = {}) const;
    void setProxyValues(const QVariantMap& values);

signals:
    void downloadDirectoryChanged();
    // The person chose the folder it is: the disk that is there now is the one.
    void downloadDirectoryChosen();
    // The servers' order and switches; also when JDownloader comes or goes.
    void providersChanged();
    void dubbedChanged();
    void maxConcurrentChanged();
    // The players found, and the system's default among them.
    void playersChanged();
    void speedLimitChanged();
    void playerChanged();
    void playerExecutableChanged();
    void playerSuggestionChanged();
    void userMpvConfigChanged();
    void anime4kChanged();
    void notificationsChanged();
    void notificationKindsChanged();
    void relationPolicyChanged();
    void aniListSyncChanged();
    void startWithWindowsChanged();
    // How JDownloader is reached, whether it downloads everything, its address and program.
    void jdownloaderChanged();
    void jdownloaderDeviceChanged();
    void closeActionChanged();
    void updateModeChanged();
    void downloadEpisodesStyleChanged();
    void scheduleViewModeChanged();
    void scheduleFollowingOnlyChanged();
    void autoOpenReleaseNotesChanged();
    void themeChanged();
    void queueRunningChanged();
    void enqueueStartsQueueChanged();
    void laterStartChanged();
    // When the queue may download: always, a window of hours and days, or from a moment on.
    void scheduleChanged();

private:
    using Signal = void (AppSettings::*)();
    // Writes `value` under `key` when it differs and announces what it changed; inside a Batch,
    // once at its end with one sync.
    void write(const QString& key, const QVariant& value);
    void remove(const QString& key);
    void flush();
    // Several writes, one sync and each signal once.
    class Batch {
    public:
        explicit Batch(AppSettings& settings) : settings_(settings) {
            ++settings_.batch_depth_;
        }
        ~Batch() {
            if (--settings_.batch_depth_ == 0) {
                settings_.flush();
            }
        }
        Batch(const Batch&) = delete;
        Batch& operator=(const Batch&) = delete;

    private:
        AppSettings& settings_;
    };
    // MEGA and Pixeldrain always; the others only through JDownloader.
    [[nodiscard]] bool usable(api::Provider provider) const;
    // Whether `disabled` leaves a usable server on.
    [[nodiscard]] bool anyUsable(const QStringList& disabled) const;
    // "C:\…\AnimeHub.exe" --tray, with this library's folder when AnimeHub would not find it.
    [[nodiscard]] QString startCommand() const;

    [[nodiscard]] const QList<platform::PlayerApp>& installedPlayers() const;
    [[nodiscard]] std::optional<platform::PlayerApp>
    resolvedExternalPlayer(platform::PlayerId id) const;

    mutable QSettings settings_;
    QString default_download_directory_;
    bool isolated_ = false;
    int batch_depth_ = 0;
    bool unsynced_ = false;
    QList<Signal> pending_;
    PlayerSource player_source_;
    mutable std::optional<QList<platform::PlayerApp>> installed_players_;
    std::optional<platform::PlayerApp> default_player_; // as of the last refreshPlayers()
    QString player_executable_error_key_;
    QString player_executable_error_;
    bool portable_ = false;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_SETTINGS_H
