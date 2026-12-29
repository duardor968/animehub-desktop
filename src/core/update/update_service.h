#ifndef ANIMEHUB_CORE_UPDATE_SERVICE_H
#define ANIMEHUB_CORE_UPDATE_SERVICE_H

#include "ahpack.h"
#include "update_http.h"
#include "update_keys.h"
#include "update_manifest.h"
#include "update_types.h"
#include "zsync_delta.h"

#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <expected>
#include <functional>
#include <optional>

class QNetworkAccessManager;

namespace animehub::update {

struct UpdateHooks {
    // Creates a consistent SQLite backup at `backup_path` (default: `VACUUM INTO ?`).
    std::function<std::expected<void, UpdateError>(const QString& db_path,
                                                   const QString& backup_path)>
        snapshotDatabase;
    // Returns true if `<install_dir>/engines/mpv/mpv.exe` is currently running.
    std::function<bool(const QString& mpv_exe_path)> isMpvRunning;
    // Launches the detached updater helper process (`AnimeHubUpdater.exe --apply <plan.json>`).
    std::function<std::expected<void, UpdateError>(const QString& helper_path,
                                                   const QStringList& args)>
        launchUpdater;
    // Requests graceful shutdown of the current app after launching the updater helper.
    std::function<void()> requestAppQuit;
    // Returns current process PID (default: QCoreApplication::applicationPid()).
    std::function<qint64()> currentPid;
};

struct InstallContext {
    QString installDir;
    QString dataDir;
    QString executablePath;
    QString updaterHelperPath; // Windows: defaults to `<installDir>/AnimeHubUpdater.exe`
    SemVer currentVersion;
    InstallMode installMode = InstallMode::Unsupported;
    QString channel = QStringLiteral("stable");
    QUrl apiBaseUrl{QStringLiteral("https://animehub-api.duardo.dev/api/v1/")};
    QUrl githubFallbackUrl; // defaults per platform to duardor968/animehub-desktop latest release
    KeyRing keyRing = KeyRing::production();
    UrlPolicy urlPolicy;
    bool isolatedProfile = false;
    bool existingProfile = false;
    QString releaseNotesResourcePath; // Empty -> default ":/AnimeHub/releases.json"
    UpdateHooks hooks;
};

// Core in-app self-updater state machine: API control-plane check with GitHub fallback,
// Ed25519 manifest verification, Windows `.ahpack` delta + Win32 helper handoff,
// Linux AppImage `.zsync` delta + atomic rename & rollback, SQLite pre-update snapshot,
// and deferred `engines/mpv` swap when `mpv.exe` is running.
class UpdateService final : public QObject {
    Q_OBJECT

public:
    UpdateService(QNetworkAccessManager& network, InstallContext context,
                  QObject* parent = nullptr);
    ~UpdateService() override;

    // Platform helpers usable at startup before constructing UpdateService.
    [[nodiscard]] static InstallMode detectInstallMode(const QString& install_dir,
                                                       const QString& executable_path,
                                                       const QString& appimage_env = {});
    [[nodiscard]] static QString platformIdForMode(InstallMode mode);
    [[nodiscard]] static QUrl defaultGitHubFallbackUrl(const QString& platform);
    [[nodiscard]] static bool isExecutableRunningAtPath(const QString& exe_path);

    // What a start of AnimeHub looks at, with no UpdateService yet. Only Windows has an updater:
    // on Linux nothing is ever found.
    // An AnimeHub.exe opened while this folder was updated, which the updater moved aside: it is
    // the version before, and goes on running. This one counts, if it is.
    [[nodiscard]] static bool isEarlierCopyRunning(const QString& install_dir);
    // One of those that shows nothing on the screen yet.
    [[nodiscard]] static bool isEarlierCopyStarting(const QString& install_dir);
    // Whether this process is one of them.
    [[nodiscard]] static bool isEarlierCopy(const QString& install_dir, qint64 process);
    // Removes what the updater could not take away while one of them ran, and what opened this one.
    // Not the program of before while an update that was cut short has still to be ended; from then
    // on it leaves the library alone, as an AnimeHub is about to use it.
    static void removeEarlierCopy(const QString& install_dir);
    // The update that the updater is applying to this folder at this moment.
    struct RunningUpdate {
        QString newVersion;
        QString verifyToken;
    };
    [[nodiscard]] static std::optional<RunningUpdate> runningUpdate(const QString& install_dir);
    // Has the updater end the update that was cut short here, and says to which version: a power
    // cut leaves files of both. The program has to be let go for that. Nothing when there is none,
    // or when this AnimeHub was opened after trying.
    [[nodiscard]] static std::optional<QString> resumeUpdate(const QString& install_dir, bool tray);
    // Has the updater put what was downloaded before the computer closed, and says which version it
    // is, before this start opens the library of `data_dir`. Nothing when there is none, or when it
    // is not whole, signed and newer: then it is asked for again.
    [[nodiscard]] static bool isWaiting(const QString& install_dir);
    [[nodiscard]] static std::optional<QString> putWaiting(const QString& install_dir,
                                                           const QString& data_dir,
                                                           const QStringList& relaunch_args);
    // Has AnimeHub opened once that update ends, however it ends, by a program that holds nothing
    // of this folder: the updater cannot put back what an AnimeHub that waits here has loaded. With
    // `arguments` if it is `new_version` that is there then. Unless `quiet`, when it takes long or
    // cannot be done it says so on the screen.
    static void openOnceUpdated(const QString& install_dir, const QString& new_version,
                                const QStringList& arguments, bool quiet);
    // Tells the updater that the new version can run here, so that it keeps it: without a word in
    // 15 s, it puts back the version before and the library as it was. False when nobody waits.
    static bool signalHealthy(const QString& verify_token);

    // Persisted preferences & configuration.
    [[nodiscard]] UpdateMode updateMode() const {
        return update_mode_;
    }
    void setUpdateMode(UpdateMode mode);

    [[nodiscard]] InstallMode installMode() const {
        return context_.installMode;
    }
    [[nodiscard]] UpdateState state() const {
        return state_;
    }
    [[nodiscard]] bool isBusy() const {
        return state_ == UpdateState::Checking || state_ == UpdateState::Downloading ||
               state_ == UpdateState::Verifying || state_ == UpdateState::Applying;
    }
    [[nodiscard]] bool updateAvailable() const {
        return available_manifest_.has_value() &&
               (state_ == UpdateState::Available || state_ == UpdateState::Downloading ||
                state_ == UpdateState::Verifying || state_ == UpdateState::Ready ||
                state_ == UpdateState::Applying);
    }
    [[nodiscard]] bool isReadyToApply() const {
        return state_ == UpdateState::Ready;
    }
    [[nodiscard]] bool isMajorUpdate() const;
    [[nodiscard]] bool requiresManualUpdate() const {
        return requires_manual_update_;
    }
    [[nodiscard]] bool isPaused() const {
        return paused_;
    }
    [[nodiscard]] bool minSupportedViolated() const {
        return min_supported_violated_;
    }
    [[nodiscard]] CheckSource lastCheckSource() const {
        return last_check_source_;
    }
    [[nodiscard]] QString currentVersion() const {
        return context_.currentVersion.toString();
    }
    [[nodiscard]] QString availableVersion() const {
        return available_manifest_ ? available_manifest_->version.toString() : QString();
    }
    [[nodiscard]] QString releaseNotes() const {
        return available_manifest_ ? available_manifest_->notes : QString();
    }
    [[nodiscard]] QUrl releaseUrl() const {
        return available_manifest_ ? available_manifest_->releaseUrl : QUrl();
    }
    [[nodiscard]] qint64 downloadedBytes() const {
        return downloaded_bytes_;
    }
    [[nodiscard]] qint64 totalBytes() const {
        return total_bytes_;
    }
    [[nodiscard]] qint64 speedBytesPerSec() const {
        return speed_bytes_per_sec_;
    }
    [[nodiscard]] QString errorMessage() const {
        return error_message_;
    }
    [[nodiscard]] QString lastAppliedVersion() const {
        return last_applied_version_;
    }
    [[nodiscard]] QString lastSeenReleaseVersion() const {
        return last_seen_release_version_;
    }
    [[nodiscard]] QString lastRollbackVersion() const {
        return last_rollback_version_;
    }
    [[nodiscard]] QString lastRollbackReason() const {
        return last_rollback_reason_;
    }
    [[nodiscard]] qint64 lastCheckedAtMs() const {
        return last_checked_at_ms_;
    }
    [[nodiscard]] const QSet<QString>& revokedKeyIds() const {
        return revoked_key_ids_;
    }
    [[nodiscard]] const QSet<QString>& failedVersions() const {
        return failed_versions_;
    }
    [[nodiscard]] const std::optional<UpdateManifest>& availableManifest() const {
        return available_manifest_;
    }
    [[nodiscard]] const std::optional<UpdatePlan>& preparedPlan() const {
        return prepared_plan_;
    }
    [[nodiscard]] QString preparedPlanPath() const {
        return prepared_plan_path_;
    }

    // Lifecycle & actions.
    void startBackgroundChecks(std::chrono::milliseconds initial_delay = std::chrono::seconds{15},
                               std::chrono::milliseconds interval = std::chrono::hours{6});
    void stopBackgroundChecks();

    void checkNow(bool user_triggered = true);
    void downloadNow();
    void cancelDownload();

    // Applies a Ready update immediately and launches the helper / restarts the app.
    bool applyAndRestart(const QStringList& relaunch_args = {});

    // Called during normal app shutdown: applies a Ready update silently ONLY if
    // (user explicitly requested apply) OR (UpdateMode::Auto AND !isMajor AND source == Api).
    bool applyOnQuitIfReady(const QStringList& relaunch_args = {});
    // The computer is closing, or an installer closes AnimeHub: the updater would be cut short.
    // What is ready waits for the next start.
    static void leaveForLater();
    // `putWaiting` for this folder.
    std::optional<QString> applyWaiting(const QStringList& relaunch_args = {});

    // Startup maintenance: swaps any deferred `engines/mpv/*` staged while mpv.exe was running.
    bool consumePendingEnginesOnStartup();

    // Called once the updated app has opened its library and started: what it leaves noted.
    void confirmPostUpdateHealthy();

    // Reads any `.update/rollback.json` written by the helper after an automatic rollback.
    void ingestRollbackMarkerIfPresent();

    void acknowledgeLastAppliedVersion();
    void acknowledgeRollback();
    void markReleaseNotesSeen(const QString& up_to_version = {});

signals:
    void stateChanged(animehub::update::UpdateState state);
    void checkFinished(const animehub::update::UpdateCheckResult& result);
    void progressChanged(qint64 downloaded_bytes, qint64 total_bytes, qint64 speed_bytes_per_sec);
    void readyToApply(const QString& version);
    void errorOccurred(const QString& message);
    void releaseNotesStateChanged();
    void changed();

private:
    void setState(UpdateState next);
    void loadPersistentState();
    void savePersistentState();
    std::uint64_t effectiveInstalledReleaseSeq() const;

    struct ApiReleaseFallback {
        QHash<QString, QList<QUrl>> extraMirrors;
        std::optional<SemVer> minSupported;
        QString notes;
        QUrl releaseUrl;
    };

    void fetchApiRelease(bool user_triggered);
    void fetchManifestFromUrls(QList<QUrl> urls, CheckSource source, ApiReleaseFallback fallback,
                               bool user_triggered);
    void fetchGitHubFallback(bool user_triggered);
    void processVerifiedEnvelope(const QByteArray& envelope_json, CheckSource source,
                                 const ApiReleaseFallback& fallback, bool user_triggered);
    void finishCheck(UpdateCheckResult result);

    std::expected<void, UpdateError> createPreUpdateSnapshots(QString& out_db_backup,
                                                              QString& out_settings_backup,
                                                              QString& out_state_backup);
    void pruneOldBackups(const QString& pattern, int keep_count) const;
    std::expected<QString, UpdateError> writePlanJson(const UpdatePlan& plan) const;
    [[nodiscard]] bool isMajor(const UpdateManifest& manifest) const;
    [[nodiscard]] bool needsInstaller(const UpdateManifest& manifest) const;
    bool preparePlan();
    std::expected<void, UpdateError> applyWaiting(const QByteArray& envelope,
                                                  const QStringList& relaunch_args);
    bool applyPreparedUpdate(const QStringList& relaunch_args, bool launch_restarted_app);
    bool applyLinuxAppImageUpdate(const QStringList& relaunch_args, bool relaunch);

    QString updateWorkDir() const;
    QString stateFilePath() const;
    QString platformId() const;

    QNetworkAccessManager& network_;
    InstallContext context_;
    UpdateMode update_mode_ = UpdateMode::Auto;
    UpdateState state_ = UpdateState::Idle;

    UpdateHttpRequest* check_request_ = nullptr;
    AhpackDownloader* ahpack_downloader_ = nullptr;
    ZsyncDownloader* zsync_downloader_ = nullptr;
    QTimer* initial_timer_ = nullptr;
    QTimer* periodic_timer_ = nullptr;

    CheckSource last_check_source_ = CheckSource::None;
    bool paused_ = false;
    bool min_supported_violated_ = false;
    bool requires_manual_update_ = false;
    bool user_triggered_check_ = false;

    std::optional<UpdateManifest> available_manifest_;
    QByteArray available_envelope_; // as it was signed, when it may be put without asking
    std::optional<AhpackDiff> current_diff_;
    QList<UpdatePlanFile> staged_files_;
    QString staged_appimage_path_;
    std::optional<UpdatePlan> prepared_plan_;
    QString prepared_plan_path_;

    qint64 downloaded_bytes_ = 0;
    qint64 total_bytes_ = 0;
    qint64 speed_bytes_per_sec_ = 0;
    QString error_message_;

    // Persisted in `<dataDir>/update-state.json`.
    QSet<QString> revoked_key_ids_;
    QSet<QString> failed_versions_;
    std::uint64_t persisted_release_seq_ = 0;
    std::uint64_t pending_release_seq_ = 0;
    QString pending_release_version_;
    QString last_applied_version_;
    QString last_seen_release_version_;
    QString last_rollback_version_;
    QString last_rollback_reason_;
    qint64 last_checked_at_ms_ = 0;
};

} // namespace animehub::update

#endif // ANIMEHUB_CORE_UPDATE_SERVICE_H
