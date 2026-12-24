#ifndef ANIMEHUB_APP_DOWNLOADS_VIEW_H
#define ANIMEHUB_APP_DOWNLOADS_VIEW_H

#include "app_settings.h"
#include "download_series_model.h"
#include "downloads/download_manager.h"
#include "downloads/keep_ahead.h"
#include "library/library_service.h"
#include "notify_snapshot.h"
#include "playback/player.h"

#include <QTimer>
#include <QtQmlIntegration>

#include <functional>

namespace animehub::app {

// The Downloads page, by series as in Steam, and the bar at the bottom of the window: the
// series in line, the completed ones, the download on view and the speed of the session.
class DownloadsView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(animehub::app::DownloadSeriesModel* queue READ queue CONSTANT FINAL)
    Q_PROPERTY(animehub::app::DownloadSeriesModel* completed READ completed CONSTANT FINAL)
    // The series on view at the top of the page (none or one), out of the queue, as in Steam.
    Q_PROPERTY(animehub::app::DownloadSeriesModel* current READ current CONSTANT FINAL)
    // Other series transferring at the same time, under it: they are not "next".
    Q_PROPERTY(animehub::app::DownloadSeriesModel* active READ active CONSTANT FINAL)
    // Episodes of the hero series on view, for direct expansion in the Hero section.
    Q_PROPERTY(animehub::app::DownloadEpisodesModel* headerTasks READ headerTasks CONSTANT FINAL)

    // Whether pausing or resuming everything, or retrying the failures, has anything to act on.
    // What JDownloader already transfers is not AnimeHub's to pause.
    Q_PROPERTY(bool canPauseAll READ canPauseAll NOTIFY controlsChanged)
    Q_PROPERTY(bool canResumeAll READ canResumeAll NOTIFY controlsChanged)
    Q_PROPERTY(bool canRetryFailed READ canRetryFailed NOTIFY controlsChanged)

    // JDownloader 2-style global queue state, scheduler, and concurrency telemetry.
    Q_PROPERTY(bool queueRunning READ queueRunning NOTIFY controlsChanged FINAL)
    // What toggleQueueRunning() does now, with the one name every surface gives it: "Pausar cola",
    // "Reanudar cola" or, waiting for its schedule, "Iniciar ahora". `queueStarts`: it starts.
    Q_PROPERTY(QString queueActionText READ queueActionText NOTIFY controlsChanged FINAL)
    Q_PROPERTY(bool queueStarts READ queueStarts NOTIFY controlsChanged FINAL)
    Q_PROPERTY(bool scheduleBlocked READ scheduleBlocked NOTIFY controlsChanged FINAL)
    Q_PROPERTY(bool scheduleOverridden READ scheduleOverridden NOTIFY controlsChanged FINAL)
    Q_PROPERTY(QString scheduleSummary READ scheduleSummary NOTIFY controlsChanged FINAL)
    Q_PROPERTY(QString scheduleWaitText READ scheduleWaitText NOTIFY controlsChanged FINAL)
    Q_PROPERTY(int activeTransferCount READ activeTransferCount NOTIFY controlsChanged FINAL)
    Q_PROPERTY(int forcedActiveCount READ forcedActiveCount NOTIFY controlsChanged FINAL)
    Q_PROPERTY(int maxConcurrent READ maxConcurrent NOTIFY controlsChanged FINAL)
    Q_PROPERTY(QString activeSlotsText READ activeSlotsText NOTIFY controlsChanged FINAL)
    // Nothing transfers and some episode waits for the connection to come back.
    Q_PROPERTY(bool offline READ offline NOTIFY controlsChanged FINAL)

    // The download on view at the top of the page.
    Q_PROPERTY(Mode headerMode READ headerMode NOTIFY headerChanged)
    Q_PROPERTY(QString headerSlug READ headerSlug NOTIFY headerChanged)
    Q_PROPERTY(QString headerTitle READ headerTitle NOTIFY headerChanged)
    Q_PROPERTY(QString headerDetail READ headerDetail NOTIFY headerChanged)
    // The figures of what the series on view transfers: "42 % · 3,2 MB/s · 77 MB de 183 MB · quedan
    // 33 s", or each episode's percentage when there are several. Empty when nothing of it runs.
    Q_PROPERTY(QString headerActiveSummary READ headerActiveSummary NOTIFY headerChanged)
    // What holds it back beyond a failure (MEGA's quota); empty when nothing.
    Q_PROPERTY(QString headerNotice READ headerNotice NOTIFY headerChanged)
    Q_PROPERTY(double headerProgress READ headerProgress NOTIFY headerChanged)
    // Real backdrop URL of the hero anime when available (different from poster); empty otherwise.
    Q_PROPERTY(QString headerBackdrop READ headerBackdrop NOTIFY headerChanged)
    // The series' poster, beside its title: the art behind is only ambience.
    Q_PROPERTY(QUrl headerPoster READ headerPoster NOTIFY headerChanged)
    // True when the series shown in the header has only 1 unfinished episode.
    Q_PROPERTY(bool headerSingleEpisode READ headerSingleEpisode NOTIFY headerChanged)
    // Total episodes listed in the hero series expansion.
    Q_PROPERTY(int headerTaskCount READ headerTaskCount NOTIFY headerChanged)
    // True when a JDownloader task is transferring or contributed to the latest speed sample.
    Q_PROPERTY(bool jdActive READ jdActive NOTIFY jdActiveChanged)

    // The bar at the bottom of the window: shown while something is unfinished, counting only
    // active/pending work without mixing in completed items.
    Q_PROPERTY(bool barVisible READ barVisible NOTIFY barChanged)
    Q_PROPERTY(Mode barMode READ barMode NOTIFY barChanged)
    Q_PROPERTY(QString barState READ barState NOTIFY barChanged)
    Q_PROPERTY(bool barPaused READ barPaused NOTIFY barChanged)
    Q_PROPERTY(bool barError READ barError NOTIFY barChanged)
    Q_PROPERTY(QString barText READ barText NOTIFY barChanged)
    Q_PROPERTY(QString barBannerText READ barBannerText NOTIFY barChanged FINAL)
    Q_PROPERTY(bool barWaitingSchedule READ barWaitingSchedule NOTIFY barChanged FINAL)
    Q_PROPERTY(bool barQueuePaused READ barQueuePaused NOTIFY barChanged FINAL)
    Q_PROPERTY(QString barProblem READ barProblem NOTIFY barChanged)
    Q_PROPERTY(QString barNotice READ barNotice NOTIFY barChanged)
    Q_PROPERTY(double barProgress READ barProgress NOTIFY barChanged)
    Q_PROPERTY(QString barPercent READ barPercent NOTIFY barChanged) // "45 %"; empty when none
    Q_PROPERTY(QString barPercentText READ barPercentText NOTIFY barChanged)
    Q_PROPERTY(QString barSpeedText READ barSpeedText NOTIFY speedChanged)
    Q_PROPERTY(QUrl barPoster READ barPoster NOTIFY barChanged)
    Q_PROPERTY(int activeSeriesCount READ activeSeriesCount NOTIFY barChanged)
    Q_PROPERTY(int activeTaskCount READ activeTaskCount NOTIFY barChanged)
    Q_PROPERTY(int pendingTaskCount READ pendingTaskCount NOTIFY barChanged)

    // Total speed of the last minutes (bytes per second, oldest first) and the session's figures.
    Q_PROPERTY(QList<qreal> speedSamples READ speedSamples NOTIFY speedChanged)
    Q_PROPERTY(QList<qreal> nativeSpeedSamples READ nativeSpeedSamples NOTIFY speedChanged)
    Q_PROPERTY(QString nativeSpeedText READ nativeSpeedText NOTIFY speedChanged)
    Q_PROPERTY(QString jdSpeedText READ jdSpeedText NOTIFY speedChanged)
    Q_PROPERTY(QString speedText READ speedText NOTIFY speedChanged)
    Q_PROPERTY(QString totalSpeedText READ totalSpeedText NOTIFY speedChanged)
    Q_PROPERTY(QString peakText READ peakText NOTIFY speedChanged)
    Q_PROPERTY(QString totalText READ totalText NOTIFY totalChanged)

    // After an episode that none of the enabled servers has, once per session each and only while
    // the window shows: "jdownloader" offers JDownloader for the servers only it downloads,
    // "servers" turning on the ones that have it; empty when there is none.
    Q_PROPERTY(QString offer READ offer NOTIFY offerChanged)
    Q_PROPERTY(QString offerTitle READ offerTitle NOTIFY offerChanged)
    Q_PROPERTY(QString offerText READ offerText NOTIFY offerChanged)
    // Whether the window is on screen; set by the window.
    Q_PROPERTY(bool windowShown READ windowShown WRITE setWindowShown NOTIFY windowShownChanged)

public:
    enum class Mode {
        Idle,    // nothing in line
        Active,  // something transfers, looks for its file or is checked
        Waiting, // nothing runs; something will start or retry by itself
        Paused,  // what is left waits for the user to resume it
        Failed,  // only failed downloads are left
    };
    Q_ENUM(Mode)
    enum class Offer { None, JDownloader, Servers };
    // Where a series or an episode goes in line: to an end, or past the one next to it.
    enum class Move { First, Up, Down, Last };
    Q_ENUM(Move)

    struct Shell {
        std::function<void(const QString&)> open;
        std::function<void(const QString&)> reveal;
    };

    DownloadsView(downloads::DownloadManager& manager, library::LibraryService& library,
                  playback::Player& player, AppSettings& settings, QObject* parent = nullptr,
                  Shell shell = {});

    // Tells what `keep_ahead` moves to the bin, with its undo.
    void setKeepAhead(downloads::KeepAhead& keep_ahead);

    // Whether a path is on disk, as a file or as a folder (`directory`); tests count the looks.
    using DiskProbe = std::function<bool(const QString& path, bool directory)>;
    void setDiskProbe(DiskProbe probe);

    [[nodiscard]] DownloadSeriesModel* queue() {
        return &queue_;
    }
    [[nodiscard]] DownloadSeriesModel* completed() {
        return &completed_;
    }
    [[nodiscard]] DownloadSeriesModel* current() {
        return &current_;
    }
    [[nodiscard]] DownloadSeriesModel* active() {
        return &active_;
    }
    [[nodiscard]] DownloadEpisodesModel* headerTasks() {
        return &header_tasks_;
    }

    [[nodiscard]] bool canPauseAll() const {
        return can_pause_all_;
    }
    [[nodiscard]] bool canResumeAll() const {
        return can_resume_all_;
    }
    [[nodiscard]] bool canRetryFailed() const {
        return can_retry_failed_;
    }

    [[nodiscard]] bool queueRunning() const {
        return queue_running_;
    }
    [[nodiscard]] QString queueActionText() const;
    [[nodiscard]] bool queueStarts() const {
        return !queue_running_ || schedule_blocked_;
    }
    [[nodiscard]] bool scheduleBlocked() const {
        return schedule_blocked_;
    }
    [[nodiscard]] bool scheduleOverridden() const {
        return schedule_overridden_;
    }
    [[nodiscard]] QString scheduleSummary() const {
        return schedule_summary_;
    }
    [[nodiscard]] QString scheduleWaitText() const {
        return schedule_wait_text_;
    }
    [[nodiscard]] int activeTransferCount() const {
        return active_transfer_count_;
    }
    [[nodiscard]] int forcedActiveCount() const {
        return forced_active_count_;
    }
    [[nodiscard]] int maxConcurrent() const {
        return max_concurrent_;
    }
    [[nodiscard]] QString activeSlotsText() const {
        return active_slots_text_;
    }

    [[nodiscard]] bool offline() const {
        return offline_;
    }

    [[nodiscard]] Mode headerMode() const {
        return header_.mode;
    }
    [[nodiscard]] QString headerSlug() const {
        return header_.slug;
    }
    [[nodiscard]] QString headerTitle() const {
        return header_.title;
    }
    [[nodiscard]] QString headerDetail() const {
        return header_.detail;
    }
    [[nodiscard]] QString headerActiveSummary() const {
        return header_.activeSummary;
    }
    [[nodiscard]] QString headerNotice() const {
        return header_.notice;
    }
    [[nodiscard]] double headerProgress() const {
        return header_.progress;
    }
    [[nodiscard]] QString headerBackdrop() const {
        return header_.backdrop;
    }
    [[nodiscard]] QUrl headerPoster() const {
        return header_.poster;
    }
    [[nodiscard]] bool headerSingleEpisode() const {
        return header_.singleEpisode;
    }
    [[nodiscard]] int headerTaskCount() const {
        return header_.taskCount;
    }
    [[nodiscard]] bool jdActive() const {
        return jd_active_;
    }

    [[nodiscard]] bool barVisible() const {
        return bar_.mode != Mode::Idle;
    }
    [[nodiscard]] Mode barMode() const {
        return bar_.mode;
    }
    [[nodiscard]] QString barState() const;
    // Held by the person or the schedule; what waits for its turn or to retry is not.
    [[nodiscard]] bool barPaused() const {
        return bar_.mode == Mode::Paused || (bar_.mode == Mode::Waiting && !bar_.moves);
    }
    [[nodiscard]] bool barError() const {
        return bar_.mode == Mode::Failed;
    }
    [[nodiscard]] QString barText() const {
        return bar_.text;
    }
    [[nodiscard]] QString barBannerText() const {
        return bar_.bannerText;
    }
    [[nodiscard]] bool barWaitingSchedule() const {
        return bar_.waitingSchedule;
    }
    [[nodiscard]] bool barQueuePaused() const {
        return bar_.queuePaused;
    }
    [[nodiscard]] QString barProblem() const {
        return bar_.problem;
    }
    [[nodiscard]] QString barNotice() const {
        return bar_.notice;
    }
    [[nodiscard]] double barProgress() const {
        return bar_.progress;
    }
    [[nodiscard]] QString barPercent() const {
        return bar_.percent;
    }
    [[nodiscard]] QString barPercentText() const {
        return bar_.percent;
    }
    [[nodiscard]] QString barSpeedText() const;
    [[nodiscard]] QUrl barPoster() const {
        return bar_.poster;
    }
    [[nodiscard]] int activeSeriesCount() const {
        return bar_.activeSeriesCount;
    }
    [[nodiscard]] int activeTaskCount() const {
        return bar_.activeTaskCount;
    }
    [[nodiscard]] int pendingTaskCount() const {
        return bar_.pendingTaskCount;
    }

    [[nodiscard]] QList<qreal> speedSamples() const {
        return samples_;
    }
    [[nodiscard]] QList<qreal> nativeSpeedSamples() const {
        return native_samples_;
    }
    [[nodiscard]] QString speedText() const;
    [[nodiscard]] QString totalSpeedText() const;
    [[nodiscard]] QString nativeSpeedText() const;
    [[nodiscard]] QString jdSpeedText() const;
    void recordSpeedSample(qint64 total, qint64 native);
    [[nodiscard]] QString peakText() const;
    [[nodiscard]] QString totalText() const;

    [[nodiscard]] QString offer() const;
    [[nodiscard]] QString offerTitle() const {
        return offer_title_;
    }
    [[nodiscard]] QString offerText() const {
        return offer_text_;
    }
    [[nodiscard]] bool windowShown() const {
        return window_shown_;
    }
    void setWindowShown(bool shown);
    // Closes the offer; `never` keeps it from coming back.
    Q_INVOKABLE void dismissOffer(bool never);
    // "servers" turns them on and tries the episodes again; "jdownloader" only closes it, as the
    // window goes on to JDownloader's setup.
    Q_INVOKABLE void acceptOffer(bool never);
    // JDownloader was just connected: the episodes only it can download try again.
    void retryWithJdownloader();
    // A capture shows an offer with no download behind it.
    void previewOffer(Offer kind, const QString& title, double number,
                      const QList<api::Provider>& servers);

    // Resuming all brings back only what pausing all stopped; what the user paused on its own
    // waits for them (DownloadManager::resumeAll).
    Q_INVOKABLE void pauseAll();
    Q_INVOKABLE void resumeAll();
    Q_INVOKABLE void retryAllFailed();
    Q_INVOKABLE void toggleQueueRunning();
    Q_INVOKABLE void pauseQueue();
    Q_INVOKABLE void forceTask(qint64 id);
    Q_INVOKABLE void forceSeries(const QString& slug);
    Q_INVOKABLE void clearScheduleOverride();

    Q_INVOKABLE void pauseSeries(const QString& slug);
    Q_INVOKABLE void resumeSeries(const QString& slug);
    Q_INVOKABLE void retryFailed(const QString& slug);
    // "Reintentar ahora": what waits tries again at once; what waits for MEGA's quota lifts it
    // for every episode (DownloadManager::retryWaiting).
    Q_INVOKABLE void retryWaiting(const QString& slug);
    Q_INVOKABLE void retryMegaQuota();
    // What waits for the connection tries again at once.
    Q_INVOKABLE void retryOffline();
    // The action of a series' problems (DownloadProblem::action) on every episode it is for.
    Q_INVOKABLE void fixProblem(const QString& slug, const QString& action);
    Q_INVOKABLE void prioritize(const QString& slug);
    // `Up` and `Down` go past the series shown next to it in its section, `First` and `Last` to
    // the ends of the whole line; an episode moves among its series' unfinished ones.
    Q_INVOKABLE void move(const QString& slug, animehub::app::DownloadsView::Move where);
    Q_INVOKABLE void moveEpisode(qint64 id, animehub::app::DownloadsView::Move where);
    // Drag and drop in "A continuación": the series at `from` goes to `to`.
    Q_INVOKABLE void moveSeries(int from, int to);
    // Out of the list at once with one notice and its undo, whatever their state: what was not
    // finished stops, its partial files go once the undo is no longer offered, and the videos
    // stay. The rest of the removals below are the same for part of a series.
    Q_INVOKABLE void removeDownloads(const QList<qint64>& ids);
    Q_INVOKABLE void removeSeries(const QStringList& slugs);
    // The series' unfinished episodes.
    Q_INVOKABLE void cancelSeries(const QString& slug);
    // The series' finished and failed episodes.
    Q_INVOKABLE void forgetSeries(const QString& slug);
    // Moves the series' downloaded files to the Recycle Bin, then it leaves the list.
    Q_INVOKABLE void trashSeries(const QString& slug);
    Q_INVOKABLE void undo();
    // Every completed series leaves the list; the files stay.
    Q_INVOKABLE void clearCompleted();
    // The series' completed episodes whose files are gone go in line again.
    Q_INVOKABLE void downloadAgain(const QString& slug);
    Q_INVOKABLE void openSeriesFolder(const QString& slug);
    // The finished videos of a series that are on disk, or only that of one of its downloads, for
    // dragging them out.
    [[nodiscard]] Q_INVOKABLE QList<QUrl> files(const QString& slug, qint64 only = 0) const;
    // Plays the series' next episode to watch among the downloaded ones.
    Q_INVOKABLE void watchNext(const QString& slug);

    Q_INVOKABLE void pause(qint64 id);
    Q_INVOKABLE void resume(qint64 id);
    Q_INVOKABLE void retry(qint64 id);
    Q_INVOKABLE void cancel(qint64 id);
    Q_INVOKABLE void forget(qint64 id);
    Q_INVOKABLE void play(qint64 id);
    Q_INVOKABLE void showFile(qint64 id);

signals:
    // Pause, resume and retry everything, the queue's state, its schedule and its slots.
    void controlsChanged();
    // The download on view at the top of the page.
    void headerChanged();
    void jdActiveChanged();
    // The bar at the bottom of the window and the counts it shows.
    void barChanged();
    void speedChanged();
    void totalChanged();
    void message(const QString& text, bool problem);
    void undoable(const QString& text);
    // A problem asked for JDownloader's setup.
    void jdownloaderRequested();
    void offerChanged();
    void windowShownChanged();

private:
    // What the page needs from the library about a series, read once per change.
    struct SeriesInfo {
        QUrl backdrop; // real backdrop only (empty when none or same as poster)
        QUrl poster;
        std::optional<double> resumeNumber;
        QHash<double, library::EpisodeRecord> episodes;
    };
    struct Header {
        Mode mode = Mode::Idle;
        QString slug;
        QString title;
        QString detail;
        QString activeSummary;
        QString notice;
        double progress = 0;
        QString backdrop;
        QUrl poster;
        bool singleEpisode = false;
        int taskCount = 0;

        bool operator==(const Header&) const = default;
    };
    struct Bar {
        Mode mode = Mode::Idle;
        QString text;
        QString bannerText;
        bool waitingSchedule = false;
        bool queuePaused = false;
        bool moves = false; // nothing in it is held: it goes on by itself
        QString problem;
        QString notice;
        double progress = 0;
        QString percent;
        QUrl poster;
        int activeSeriesCount = 0;
        int activeTaskCount = 0;
        int pendingTaskCount = 0;

        bool operator==(const Bar&) const = default;
    };
    // What the session counter last saw of a task.
    struct Seen {
        downloads::TaskState state = downloads::TaskState::Queued;
        qint64 bytes = 0;
    };

    // What the texts of every series depend on, besides their tasks.
    struct Context {
        bool queueRunning = true;
        bool scheduleBlocked = false;
        QDateTime nextStart;
        QDateTime quotaUntil; // MEGA's; invalid when it has none
        bool quotaKnown = false;
        bool jdownloader = false;
        QStringList disabledServers;
        QDate today;

        bool operator==(const Context&) const = default;
    };
    // A series as it was last worded, and from what: only what changed is worded again.
    struct Worded {
        QList<downloads::Task> tasks;
        DownloadSeriesRow row;
    };

    void rebuild();
    void rebuildLater();
    [[nodiscard]] Worded word(const QList<downloads::Task>& tasks, const QString& title,
                              bool in_line, const Context& context);
    [[nodiscard]] QList<DownloadProblem> problemsOf(const QList<downloads::Task>& tasks) const;
    [[nodiscard]] QString actionFor(const downloads::Task& task) const;
    void reorderNow();
    void taskChanged(qint64 id);
    void sample();
    const SeriesInfo& info(const QString& slug);
    [[nodiscard]] bool fileExists(const QString& path);
    [[nodiscard]] bool dirExists(const QString& path);
    [[nodiscard]] bool hasExistingFolder(const QList<downloads::Task>& tasks);
    void invalidateDiskCache();
    // What is known of one series and its files; and of one task's file and folder.
    void invalidateSeries(const QString& slug);
    void invalidateTask(const downloads::Task& task);
    [[nodiscard]] bool computeJdActive() const;
    [[nodiscard]] std::optional<double> nextToWatch(const QString& slug,
                                                    const QList<downloads::Task>& tasks);
    void playEpisode(const QString& slug, double number, const QString& title);
    void follow(const QString& slug);
    [[nodiscard]] QList<downloads::Task> tasksOf(const QString& slug) const;

    // The failed episodes an offer of that kind is about, and the servers it names.
    struct OfferMatch {
        QList<downloads::Task> tasks;
        QList<api::Provider> servers;
    };
    // Where the episode is, of the servers the downloads do not use.
    [[nodiscard]] std::pair<Offer, QList<api::Provider>>
    elsewhere(const downloads::Task& task) const;
    [[nodiscard]] std::pair<Offer, QList<api::Provider>>
    offerFor(const downloads::Task& task) const;
    [[nodiscard]] OfferMatch offerMatch(Offer kind) const;
    [[nodiscard]] bool offerHidden(Offer kind) const;
    void considerOffer();
    void updateOffer();
    void presentOffer(Offer kind, const OfferMatch& match);
    void closeOffer(bool never);

    void remove(const QList<qint64>& ids);
    void putBack(const QList<downloads::Task>& tasks);
    [[nodiscard]] QList<qint64> finishedOf(const QString& slug) const;
    void sayMissingInBin(qsizetype missing);
    // Says what went to the bin once the person is looking.
    void tellBinned();

    downloads::DownloadManager& manager_;
    library::LibraryService& library_;
    playback::Player& player_;
    AppSettings& settings_;
    Shell shell_;
    DownloadSeriesModel queue_;
    DownloadSeriesModel completed_;
    DownloadSeriesModel current_;
    DownloadSeriesModel active_;
    DownloadEpisodesModel header_tasks_;
    QStringList line_order_; // every series in line, in order
    QHash<QString, SeriesInfo> infos_;
    QHash<QString, Worded> worded_;
    Context context_;
    QHash<QString, bool> file_exists_cache_;
    QHash<QString, bool> dir_exists_cache_;
    DiskProbe disk_probe_;
    NotifySnapshot notifier_;
    std::function<void()> undo_;
    downloads::KeepAhead* keep_ahead_ = nullptr;
    bool completed_dirty_ = true;
    QTimer rebuild_timer_;

    bool can_pause_all_ = false;
    bool can_resume_all_ = false;
    bool can_retry_failed_ = false;
    bool queue_running_ = true;
    bool schedule_blocked_ = false;
    bool schedule_overridden_ = false;
    QString schedule_summary_;
    QString schedule_wait_text_;
    int active_transfer_count_ = 0;
    int forced_active_count_ = 0;
    int max_concurrent_ = 2;
    QString active_slots_text_;
    bool offline_ = false;
    downloads::DownloadSchedule last_schedule_;
    bool jd_downloading_ = false;
    bool jd_active_ = false;
    Header header_;
    Bar bar_;

    QTimer sample_timer_;
    QList<qreal> samples_;
    QList<qreal> native_samples_;
    qint64 speed_ = 0;        // total now, read at each rebuild
    qint64 native_speed_ = 0; // native now, read at each rebuild
    qint64 shown_speed_ = 0;  // the last sample's: what "Actual" says
    qint64 peak_ = 0;
    qint64 session_bytes_ = 0;
    QHash<qint64, Seen> seen_;

    Offer offer_ = Offer::None;
    QString offer_title_;
    QString offer_text_;
    QList<Offer> offered_; // shown this session
    bool offer_preview_ = false;
    bool window_shown_ = false;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_DOWNLOADS_VIEW_H
