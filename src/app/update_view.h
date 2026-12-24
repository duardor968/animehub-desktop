#ifndef ANIMEHUB_APP_UPDATE_VIEW_H
#define ANIMEHUB_APP_UPDATE_VIEW_H

#include "app_settings.h"
#include "notify_snapshot.h"
#include "update/update_service.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration>

#include <functional>
#include <optional>

namespace animehub::app {

// Thin QML adapter for the in-app self-updater: exposes formatted Spanish state, header pill
// visibility/copy according to the active update mode, and actions for Main and Ajustes.
class UpdateView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(bool checking READ checking NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(bool downloading READ downloading NOTIFY stateChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(bool error READ error NOTIFY stateChanged)
    Q_PROPERTY(bool majorUpdate READ majorUpdate NOTIFY stateChanged)
    Q_PROPERTY(bool manualOnly READ manualOnly NOTIFY stateChanged)
    Q_PROPERTY(QString targetVersion READ targetVersion NOTIFY stateChanged)
    Q_PROPERTY(QString notes READ notes NOTIFY stateChanged)
    Q_PROPERTY(QUrl releaseUrl READ releaseUrl NOTIFY stateChanged)
    Q_PROPERTY(QUrl manualDownloadUrl READ manualDownloadUrl NOTIFY stateChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(int progressPercent READ progressPercent NOTIFY progressChanged)
    Q_PROPERTY(QString sizeText READ sizeText NOTIFY progressChanged)
    Q_PROPERTY(QString progressDetailText READ progressDetailText NOTIFY progressChanged)
    Q_PROPERTY(bool everChecked READ everChecked NOTIFY stateChanged)
    Q_PROPERTY(QString lastCheckedText READ lastCheckedText NOTIFY stateChanged)
    Q_PROPERTY(QString readySubtitleText READ readySubtitleText NOTIFY stateChanged)
    Q_PROPERTY(QString errorDetailText READ errorDetailText NOTIFY stateChanged)
    Q_PROPERTY(bool pillVisible READ pillVisible NOTIFY pillChanged)
    Q_PROPERTY(QString pillIcon READ pillIcon NOTIFY pillChanged)
    Q_PROPERTY(QString pillLabel READ pillLabel NOTIFY pillChanged)
    Q_PROPERTY(QString pillTooltip READ pillTooltip NOTIFY pillChanged)
    Q_PROPERTY(
        int activeDownloadsCount READ activeDownloadsCount NOTIFY activeDownloadsCountChanged)
    // Newest first: the version that waits, if any, and those up to the installed one.
    Q_PROPERTY(
        QVariantList releaseNotesHistory READ releaseNotesHistory NOTIFY releaseNotesChanged FINAL)
    Q_PROPERTY(int unreadReleaseCount READ unreadReleaseCount NOTIFY releaseNotesChanged FINAL)
    Q_PROPERTY(
        bool hasUnreadReleaseNotes READ hasUnreadReleaseNotes NOTIFY releaseNotesChanged FINAL)
    Q_PROPERTY(QString unreadReleaseBadge READ unreadReleaseBadge NOTIFY releaseNotesChanged FINAL)

public:
    UpdateView(update::UpdateService& service, AppSettings& settings,
               std::function<void(const QUrl&)> open_url,
               std::function<int()> active_downloads = {}, QObject* parent = nullptr);

    [[nodiscard]] QString state() const;
    [[nodiscard]] bool checking() const;
    [[nodiscard]] bool busy() const;
    [[nodiscard]] bool available() const;
    [[nodiscard]] bool downloading() const;
    [[nodiscard]] bool ready() const;
    [[nodiscard]] bool error() const;
    [[nodiscard]] bool majorUpdate() const;
    [[nodiscard]] bool manualOnly() const;
    [[nodiscard]] QString targetVersion() const;
    [[nodiscard]] QString notes() const;
    [[nodiscard]] QUrl releaseUrl() const;
    [[nodiscard]] QUrl manualDownloadUrl() const;
    [[nodiscard]] double progress() const;
    [[nodiscard]] int progressPercent() const;
    [[nodiscard]] QString sizeText() const;
    [[nodiscard]] QString progressDetailText() const;
    [[nodiscard]] bool everChecked() const;
    [[nodiscard]] QString lastCheckedText() const;
    [[nodiscard]] QString readySubtitleText() const;
    [[nodiscard]] QString errorDetailText() const;
    [[nodiscard]] bool pillVisible() const;
    [[nodiscard]] QString pillIcon() const;
    [[nodiscard]] QString pillLabel() const;
    [[nodiscard]] QString pillTooltip() const;
    [[nodiscard]] int activeDownloadsCount() const;
    [[nodiscard]] QVariantList releaseNotesHistory() const;
    [[nodiscard]] int unreadReleaseCount() const;
    [[nodiscard]] bool hasUnreadReleaseNotes() const;
    [[nodiscard]] QString unreadReleaseBadge() const;

    Q_INVOKABLE void checkNow();
    Q_INVOKABLE void downloadNow();
    Q_INVOKABLE void cancelDownload();
    Q_INVOKABLE void requestApply();
    Q_INVOKABLE void applyAndRestart();
    Q_INVOKABLE void openManualDownload();
    Q_INVOKABLE void handlePillClick();
    Q_INVOKABLE void markReleaseNotesSeen();

    // Overrides the bundled release notes list (used by tests).
    void setReleaseNotesEntries(QList<update::ReleaseNoteEntry> entries);

    // Emits restartConfirmationRequested() for callers such as the tray menu or smoke capture.
    void requestRestartConfirmation();
    // The downloads changed: announces the count, and what shows it, when it changed.
    void notifyActiveDownloadsChanged();

    // Translates technical updater errors into concise Spanish copy (never leaks raw English).
    [[nodiscard]] static QString formatErrorSummary(const QString& raw);

    // Smoke-capture helper used ONLY with --smoke-update-state under --smoke-screenshot.
    void previewState(const QString& state, const QString& mode = {});

signals:
    // Where the update is: checking, available, downloading, ready, failed; and its details.
    void stateChanged();
    void progressChanged();
    void pillChanged();
    void activeDownloadsCountChanged();
    void releaseNotesChanged();
    void openAboutRequested();
    void restartConfirmationRequested();

private:
    struct Preview {
        update::UpdateState state = update::UpdateState::Idle;
        AppSettings::UpdateMode mode = AppSettings::UpdateMode::Auto;
        update::CheckSource source = update::CheckSource::Api;
        bool majorUpdate = false;
        bool manualOnly = false;
        QString targetVersion;
        QString notes;
        QUrl releaseUrl;
        QUrl manualDownloadUrl;
        qint64 downloadedBytes = 0;
        qint64 totalBytes = 0;
        qint64 speedBytesPerSec = 0;
        qint64 lastCheckedAtMs = 0;
        QString errorMessage;
        int activeDownloads = 0;
    };

    [[nodiscard]] update::UpdateState effectiveState() const;
    [[nodiscard]] AppSettings::UpdateMode effectiveMode() const;
    [[nodiscard]] update::CheckSource effectiveSource() const;
    [[nodiscard]] qint64 effectiveDownloadedBytes() const;
    [[nodiscard]] qint64 effectiveTotalBytes() const;
    [[nodiscard]] qint64 effectiveSpeedBytesPerSec() const;
    [[nodiscard]] qint64 effectiveLastCheckedAtMs() const;
    [[nodiscard]] QString effectiveErrorMessage() const;
    // A version waits for the person: found, on its way or ready.
    [[nodiscard]] bool offersVersion() const;
    void rebuildReleaseNotes();
    void onReleaseNotesStateChanged();
    // Announces the groups of properties that changed since the last time.
    void notifyChanges();

    update::UpdateService& service_;
    AppSettings& settings_;
    std::function<void(const QUrl&)> open_url_;
    std::function<int()> active_downloads_;
    std::optional<Preview> preview_;
    QList<update::ReleaseNoteEntry> raw_release_notes_;
    NotifySnapshot notifier_;
    bool has_custom_release_notes_ = false;
    QVariantList release_notes_history_;
    QString offered_; // the version that waits and its notes, as the history has them
    int unread_release_count_ = 0;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_UPDATE_VIEW_H
