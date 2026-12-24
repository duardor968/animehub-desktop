#ifndef ANIMEHUB_APP_CONTROLLER_H
#define ANIMEHUB_APP_CONTROLLER_H

#include "anime_view.h"
#include "app_settings.h"
#include "backup/restore.h"
#include "backup_view.h"
#include "catalog_view.h"
#include "downloads/aria2.h"
#include "downloads_view.h"
#include "history_view.h"
#include "integrations_view.h"
#include "jdownloader_view.h"
#include "library_model.h"
#include "notice_posters.h"
#include "notices.h"
#include "platform/notifier.h"
#include "proxy_view.h"
#include "remote_view.h"
#include "search_view.h"
#include "stats_view.h"
#include "storage_view.h"
#include "tray_notifier.h"
#include "up_next_view.h"
#include "update/update_service.h"
#include "update_view.h"

#include <QLocalServer>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSystemTrayIcon>
#include <QWindow>
#include <QtQmlIntegration>

#include <expected>
#include <memory>

class QMenu;

namespace animehub::app {

struct AppPaths {
    QString data;      // library, settings, caches
    QString engines;   // aria2 and mpv shipped next to the executable
    QString downloads; // default download folder
    QUrl apiBase;
    bool isolated = false;
    // Portable mode: `data` is beside the executable. In all else, a normal install.
    bool portable = false;
    QString account; // portable mode: names its accounts in the system's store, wherever it is
    // The library still names the folder a portable copy was in before: no file is given up.
    bool staleFiles = false;
    backup::RestoreOutcome restore; // what this start restored
    bool transfers = true;
    bool smoke = false;
    // A capture of JDownloader's setup as on a PC without it.
    bool detectJDownloader = true;
    QString postUpdateVerifyToken;
    // Windows started it for a notice that was clicked: it opens what that notice says.
    bool fromNotice = false;
#ifndef QT_NO_DEBUG
    // Set by a walk of scripts/smoke.py: the folder deleted files go to instead of the system's
    // bin, and the local server that answers for MEGA and Pixeldrain.
    QString testTrash;
    QUrl testServers;
#endif
};

// Builds and owns everything the window shows, and the app's life outside it: tray icon,
// notifications, closing and the single running instance.
class AppController final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by main()")

    Q_PROPERTY(animehub::app::AppSettings* settings READ settings CONSTANT FINAL)
    Q_PROPERTY(animehub::app::LibraryModel* library READ library CONSTANT FINAL)
    Q_PROPERTY(animehub::app::CatalogView* catalog READ catalog CONSTANT FINAL)
    Q_PROPERTY(animehub::app::DownloadsView* downloads READ downloads CONSTANT FINAL)
    Q_PROPERTY(animehub::app::JDownloaderView* jdownloader READ jdownloader CONSTANT FINAL)
    Q_PROPERTY(animehub::app::ProxyView* proxy READ proxy CONSTANT FINAL)
    Q_PROPERTY(animehub::app::RemoteView* remote READ remote CONSTANT FINAL)
    Q_PROPERTY(animehub::app::DiscordView* discord READ discord CONSTANT FINAL)
    Q_PROPERTY(animehub::app::AniListView* anilist READ anilist CONSTANT FINAL)
    Q_PROPERTY(animehub::app::UpdateView* updater READ updater CONSTANT FINAL)
    Q_PROPERTY(animehub::app::BackupView* backup READ backup CONSTANT FINAL)
    Q_PROPERTY(animehub::app::AnimeView* libraryAnime READ libraryAnime CONSTANT FINAL)
    Q_PROPERTY(animehub::app::AnimeView* catalogAnime READ catalogAnime CONSTANT FINAL)
    Q_PROPERTY(animehub::app::UpNextView* upNext READ upNext CONSTANT FINAL)
    Q_PROPERTY(animehub::app::HistoryView* history READ history CONSTANT FINAL)
    Q_PROPERTY(animehub::app::StatsView* stats READ stats CONSTANT FINAL)
    Q_PROPERTY(animehub::app::YearView* yearInReview READ yearInReview CONSTANT FINAL)
    Q_PROPERTY(animehub::app::SearchView* search READ search CONSTANT FINAL)
    Q_PROPERTY(animehub::app::StorageView* storage READ storage CONSTANT FINAL)
    Q_PROPERTY(bool quitting READ quitting NOTIFY quittingChanged)
    // What goes on, as the tray says it: "Descargando 2 · 3,4 MB/s"; empty at rest.
    Q_PROPERTY(QString activity READ activity NOTIFY activityChanged FINAL)
    // What leaving does to the downloads in progress, in one line; empty without any.
    Q_PROPERTY(QString quitNote READ quitNote NOTIFY activityChanged FINAL)
    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(QString qtVersion READ qtVersion CONSTANT)
    Q_PROPERTY(QString platformLabel READ platformLabel CONSTANT)
    Q_PROPERTY(QString aria2Version READ aria2Version CONSTANT)
    Q_PROPERTY(QString mpvVersion READ mpvVersion CONSTANT)
    Q_PROPERTY(QString sqliteVersion READ sqliteVersion CONSTANT)
    Q_PROPERTY(QUrl homepageUrl READ homepageUrl CONSTANT)
    Q_PROPERTY(QUrl releasesUrl READ releasesUrl CONSTANT)
    Q_PROPERTY(QUrl issuesUrl READ issuesUrl CONSTANT)
    Q_PROPERTY(QString dataDirectory READ dataDirectory CONSTANT)
    // The desktop shows tray icons: GNOME without its extension does not.
    Q_PROPERTY(bool tray READ hasTray CONSTANT)
    // What the window shows, set by it: "library" for its home, "anime/<slug>", "downloads", or
    // empty for the rest. No notice repeats it.
    Q_PROPERTY(QString place READ place WRITE setPlace NOTIFY placeChanged FINAL)

public:
    // Fails (empty `problem()`, false return of `ready()`) when the library cannot be opened.
    explicit AppController(AppPaths paths, QObject* parent = nullptr);
    ~AppController() override;

    [[nodiscard]] bool ready() const {
        return database_ != nullptr && problem_.isEmpty();
    }
    [[nodiscard]] QString problem() const {
        return problem_;
    }
    [[nodiscard]] bool hasTray() const {
        return QSystemTrayIcon::isSystemTrayAvailable();
    }
    [[nodiscard]] QNetworkAccessManager& network() {
        return network_;
    }
    // Another AnimeHub with this library already runs: it shows its window, if asked to.
    [[nodiscard]] static bool handOffToRunningInstance(const QString& data_directory, bool show);
    // Asks a running AnimeHub instance for this library to quit cleanly; false if none runs.
    [[nodiscard]] static bool handOffQuitToRunningInstance(const QString& data_directory);
    // After an update, an AnimeHub opened while it was applied is still the version before: it
    // quits, and this start waits until the library is free.
    static void replaceEarlierVersion(const QString& data_directory);
    // The address the browser came back with; false when no AnimeHub waits for it.
    [[nodiscard]] static bool handOffSignIn(const QString& data_directory, const QString& address);
    void listenForOtherInstances(const QString& data_directory);

    [[nodiscard]] AppSettings* settings() {
        return settings_.get();
    }
    [[nodiscard]] LibraryModel* library() {
        return library_model_.get();
    }
    [[nodiscard]] CatalogView* catalog() {
        return catalog_view_.get();
    }
    [[nodiscard]] DownloadsView* downloads() {
        return downloads_view_.get();
    }
    [[nodiscard]] JDownloaderView* jdownloader() {
        return jdownloader_view_.get();
    }
    [[nodiscard]] ProxyView* proxy() {
        return proxy_view_.get();
    }
    RemoteView* remote() {
        return remote_view_.get();
    }
    [[nodiscard]] DiscordView* discord() {
        return discord_view_.get();
    }
    [[nodiscard]] AniListView* anilist() {
        return anilist_view_.get();
    }
    [[nodiscard]] UpdateView* updater() {
        return update_view_.get();
    }
    [[nodiscard]] BackupView* backup() {
        return backup_view_.get();
    }
    [[nodiscard]] bool quitting() const {
        return quitting_;
    }
    // It quits to start again: a copy waits to be restored.
    [[nodiscard]] bool restarting() const {
        return restarting_;
    }
    [[nodiscard]] QString activity() const {
        return activity_;
    }
    [[nodiscard]] QString quitNote() const;
    [[nodiscard]] AnimeView* libraryAnime() {
        return library_anime_.get();
    }
    [[nodiscard]] AnimeView* catalogAnime() {
        return catalog_anime_.get();
    }
    [[nodiscard]] UpNextView* upNext() {
        return up_next_view_.get();
    }
    [[nodiscard]] HistoryView* history() {
        return history_view_.get();
    }
    [[nodiscard]] StatsView* stats() {
        return stats_view_.get();
    }
    [[nodiscard]] YearView* yearInReview() {
        return year_view_.get();
    }
    [[nodiscard]] SearchView* search() {
        return search_view_.get();
    }
    [[nodiscard]] StorageView* storage() {
        return storage_view_.get();
    }
    [[nodiscard]] static QString version();
    [[nodiscard]] static QString qtVersion();
    [[nodiscard]] static QString platformLabel();
    [[nodiscard]] static QString aria2Version();
    [[nodiscard]] static QString mpvVersion();
    [[nodiscard]] QString sqliteVersion() const;
    [[nodiscard]] static QUrl homepageUrl();
    [[nodiscard]] static QUrl releasesUrl();
    [[nodiscard]] static QUrl issuesUrl();
    [[nodiscard]] QString dataDirectory() const {
        return paths_.data;
    }

    [[nodiscard]] QString place() const {
        return place_;
    }
    void setPlace(const QString& place);

    void start();
    void reportBrokenMediaUrl(const QUrl& url);

    Q_INVOKABLE void openLibraryAnime(const QString& slug);
    Q_INVOKABLE void openCatalogAnime(const QString& slug);
    // Plays the episode the anime resumes at if it is on disk; otherwise downloads it.
    Q_INVOKABLE void continueWatching(const QString& slug);
    Q_INVOKABLE void requestClose();
    Q_INVOKABLE void closeTo(AppSettings::CloseAction action, bool remember);
    // The person leaves: with downloads in progress the window asks first (quitDecisionNeeded).
    Q_INVOKABLE void requestQuit();
    Q_INVOKABLE void quit();
    // False when it is not there.
    Q_INVOKABLE bool openDownloadFolder();
    Q_INVOKABLE void openDataDirectory();
    Q_INVOKABLE QString diagnosticsText() const;
    Q_INVOKABLE void copyToClipboard(const QString& text);
    Q_INVOKABLE void openUrl(const QUrl& url);
    Q_INVOKABLE QString localPath(const QUrl& url) const;
    Q_INVOKABLE void tintTitleBar(QWindow* window, const QColor& background, const QColor& text);

signals:
    void showRequested();
    void hideRequested();
    void closeDecisionNeeded();
    void quitDecisionNeeded();
    void activityChanged();
    void quittingChanged();
    void postUpdateReady(const QString& version);
    // A notice was clicked: the window shows this anime, or this one of its tabs.
    void animeRequested(const QString& slug);
    void pageRequested(int page);
    void placeChanged();
    void message(const QString& text, bool problem);

private:
    void setupTray();
    void setupNotices();
    void notifyNewEpisodes(const QString& slug, const QList<double>& numbers);
    void notifyUpdate();
    void show(const platform::Notice& notice);
    void withdraw(const QString& tag);
    // Takes away the notices of what the window has in front.
    void withdrawSeen();
    void useNotifier();
    void openNotice(const QString& target);
    std::expected<void, QString> play(const library::LibraryEntry& anime,
                                      const library::EpisodeRecord& episode);
    // Playing or downloading a work saved for later starts it.
    void follow(const QString& slug);
    // False when none is ready.
    bool applyUpdate();
    void hideToTray();
    void updateActivity();
    void publishRemoteProfiles();
    void setupIntegrations(const QByteArray& user_agent);
    void finishSignIn(const QString& address);

    AppPaths paths_;
    QNetworkAccessManager network_;
    std::unique_ptr<AppSettings> settings_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_repository_;
    std::unique_ptr<downloads::DownloadRepository> download_repository_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<library::LibraryService> library_;
    std::unique_ptr<downloads::Aria2> aria2_;
    std::unique_ptr<downloads::mega::Api> mega_;
    std::unique_ptr<downloads::pixeldrain::Api> pixeldrain_;
    std::unique_ptr<downloads::myjd::Client> myjd_;
    std::unique_ptr<ProxyView> proxy_view_;
    std::unique_ptr<JDownloaderView> jdownloader_view_;
    std::unique_ptr<downloads::DownloadManager> downloads_;
    std::unique_ptr<downloads::KeepAhead> keep_ahead_;
    std::unique_ptr<remote::RemoteService> remote_service_;
    std::unique_ptr<RemoteView> remote_view_;
    std::unique_ptr<playback::Player> player_;
    // None without the public identifier of each service.
    std::unique_ptr<integrations::DiscordPresence> discord_;
    std::unique_ptr<DiscordView> discord_view_;
    std::unique_ptr<integrations::anilist::Service> anilist_;
    std::unique_ptr<AniListView> anilist_view_;
    std::unique_ptr<LibraryModel> library_model_;
    std::unique_ptr<CatalogView> catalog_view_;
    std::unique_ptr<DownloadsView> downloads_view_;
    std::unique_ptr<AnimeView> library_anime_;
    std::unique_ptr<AnimeView> catalog_anime_;
    std::unique_ptr<UpNextView> up_next_view_;
    std::unique_ptr<HistoryView> history_view_;
    std::unique_ptr<StatsView> stats_view_;
    std::unique_ptr<YearView> year_view_;
    std::unique_ptr<SearchView> search_view_;
    std::unique_ptr<StorageView> storage_view_;
    std::unique_ptr<update::UpdateService> update_service_;
    std::unique_ptr<UpdateView> update_view_;
    std::unique_ptr<backup::BackupService> backup_service_;
    std::unique_ptr<BackupView> backup_view_;
    std::unique_ptr<QMenu> tray_menu_;
    std::unique_ptr<QSystemTrayIcon> tray_;
    std::unique_ptr<NoticePosters> posters_;
    std::unique_ptr<Notices> notices_;
    std::unique_ptr<platform::Notifier> notifier_; // the system's, with or without a tray
    std::unique_ptr<TrayNotifier> tray_notifier_;  // where there is none
    QLocalServer instance_server_;
    QString sqlite_version_;
    QString place_;
    QString activity_;
    QString problem_;
    bool notice_opened_ = false;
    int last_max_concurrent_ = 0;
    bool last_include_spinoffs_ = false;
    bool last_include_alternatives_ = false;
    bool quitting_ = false;
    bool restarting_ = false;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_CONTROLLER_H
