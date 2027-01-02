#ifndef ANIMEHUB_APP_DOWNLOADS_VIEW_H
#define ANIMEHUB_APP_DOWNLOADS_VIEW_H

#include "app_settings.h"
#include "connection_pace.h"
#include "download_requests.h"
#include "download_series_model.h"
#include "downloads/download_manager.h"
#include "downloads/keep_ahead.h"
#include "library/library_service.h"
#include "notify_snapshot.h"
#include "playback/player.h"
#include "speed_history.h"

#include <QTimer>
#include <QtQmlIntegration>

#include <chrono>
#include <functional>

namespace animehub::app {

// The Downloads page, by series as in Steam, and the bar at the bottom of the window: the
// series in line, the completed ones, the download on view and the speed of the session. What was
// left for later is LaterView's: nothing here counts it.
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

    // What is asked for again here, and from a notice of the system.
    Q_PROPERTY(animehub::app::DownloadRequests* requests READ requests CONSTANT FINAL)

    // Whether pausing or resuming everything, or retrying the failures, has anything to act on.
    // What JDownloader already transfers is not AnimeHub's to pause.
    Q_PROPERTY(bool canPauseAll READ canPauseAll NOTIFY controlsChanged)
    Q_PROPERTY(bool canResumeAll READ canResumeAll NOTIFY controlsChanged)
    Q_PROPERTY(bool canRetryFailed READ canRetryFailed NOTIFY controlsChanged)

    // JDownloader 2-style global queue state, scheduler, and concurrency telemetry.
    Q_PROPERTY(bool queueRunning READ queueRunning NOTIFY controlsChanged FINAL)
    // What toggleQueueRunning() does now, with the one name every surface gives it: "Pausar cola",
    // "Reanudar cola", "Iniciar ahora" while it waits for its schedule, "Reanudar todo" when all
    // that is left was paused by hand, "Reintentar fallidos" when it only has failures.
    // `queueStarts`: something starts.
    Q_PROPERTY(QueueAction queueAction READ queueAction NOTIFY controlsChanged FINAL)
    Q_PROPERTY(QString queueActionText READ queueActionText NOTIFY controlsChanged FINAL)
    Q_PROPERTY(bool queueStarts READ queueStarts NOTIFY controlsChanged FINAL)
    Q_PROPERTY(bool scheduleBlocked READ scheduleBlocked NOTIFY controlsChanged FINAL)
    Q_PROPERTY(bool scheduleOverridden READ scheduleOverridden NOTIFY controlsChanged FINAL)
    Q_PROPERTY(QString scheduleSummary READ scheduleSummary NOTIFY controlsChanged FINAL)
    Q_PROPERTY(QString scheduleWaitText READ scheduleWaitText NOTIFY controlsChanged FINAL)
    Q_PROPERTY(int maxConcurrent READ maxConcurrent NOTIFY controlsChanged FINAL)
    Q_PROPERTY(QString activeSlotsText READ activeSlotsText NOTIFY controlsChanged FINAL)
    // Nothing transfers and some episode waits for the connection to come back.
    Q_PROPERTY(bool offline READ offline NOTIFY controlsChanged FINAL)
    // Some download ended since AnimeHub opened: what it brought goes before what is still missing.
    Q_PROPERTY(bool finishedSome READ finishedSome NOTIFY controlsChanged FINAL)
    // What transfers gets nothing, for want of connection: it goes on by itself once there is.
    Q_PROPERTY(bool disconnected READ disconnected NOTIFY controlsChanged FINAL)

    // The download on view at the top of the page.
    Q_PROPERTY(Mode headerMode READ headerMode NOTIFY headerChanged)
    Q_PROPERTY(QString headerSlug READ headerSlug NOTIFY headerChanged)
    Q_PROPERTY(QString headerTitle READ headerTitle NOTIFY headerChanged)
    // The figures of the series on view while something of it runs, of the whole series: "15 % ·
    // 12,5 MB/s · 2 de 10 descargados · 629 MB de 2,1 GB · quedan 3 min". Empty when nothing does.
    Q_PROPERTY(QString headerFigures READ headerFigures NOTIFY headerChanged)
    Q_PROPERTY(double headerProgress READ headerProgress NOTIFY headerChanged)
    // What is left of what goes on by itself, with several series in it: "Quedan en total 38 GB ·
    // 2 h". An episode whose size is not known is counted apart, never given one.
    Q_PROPERTY(QString lineLeftText READ lineLeftText NOTIFY headerChanged FINAL)
    // Real backdrop URL of the hero anime when available (different from poster); empty otherwise.
    Q_PROPERTY(QString headerBackdrop READ headerBackdrop NOTIFY headerChanged)
    // The series' poster, beside its title: the art behind is only ambience.
    Q_PROPERTY(QUrl headerPoster READ headerPoster NOTIFY headerChanged)
    // True when a JDownloader task is transferring or contributed to the latest speed sample.
    Q_PROPERTY(bool jdActive READ jdActive NOTIFY jdActiveChanged)

    // The bar at the bottom of the window: shown while something is unfinished, and a moment more
    // to say what has just finished; what it said last stays for its way out. How far it is is of
    // the whole line, with what it has finished since it last started.
    Q_PROPERTY(bool barVisible READ barVisible NOTIFY barChanged)
    Q_PROPERTY(Mode barMode READ barMode NOTIFY barChanged)
    Q_PROPERTY(QString barState READ barState NOTIFY barChanged)
    Q_PROPERTY(bool barPaused READ barPaused NOTIFY barChanged)
    Q_PROPERTY(bool barError READ barError NOTIFY barChanged)
    // It says what has just finished; also on its way out.
    Q_PROPERTY(bool barDone READ barDone NOTIFY barChanged FINAL)
    Q_PROPERTY(QString barText READ barText NOTIFY barChanged)
    // The end of `barText`, which is not cut when the anime's title does not fit.
    Q_PROPERTY(QString barTail READ barTail NOTIFY barChanged FINAL)
    Q_PROPERTY(QString barBannerText READ barBannerText NOTIFY barChanged FINAL)
    Q_PROPERTY(bool barWaitingSchedule READ barWaitingSchedule NOTIFY barChanged FINAL)
    Q_PROPERTY(bool barQueuePaused READ barQueuePaused NOTIFY barChanged FINAL)
    Q_PROPERTY(QString barProblem READ barProblem NOTIFY barChanged)
    Q_PROPERTY(QString barNotice READ barNotice NOTIFY barChanged)
    Q_PROPERTY(double barProgress READ barProgress NOTIFY barChanged)
    Q_PROPERTY(QString barPercent READ barPercent NOTIFY barChanged) // "45 %"; empty when none
    Q_PROPERTY(QString barPercentText READ barPercentText NOTIFY barChanged)
    Q_PROPERTY(QString barSpeedText READ barSpeedText NOTIFY speedChanged)
    Q_PROPERTY(int activeSeriesCount READ activeSeriesCount NOTIFY barChanged)
    Q_PROPERTY(int activeTaskCount READ activeTaskCount NOTIFY barChanged)
    Q_PROPERTY(int pendingTaskCount READ pendingTaskCount NOTIFY barChanged)

    // The speed of the last minutes, for SpeedCurve, and the session's figures.
    Q_PROPERTY(animehub::app::SpeedHistory speedHistory READ speedHistory NOTIFY speedChanged)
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
        Done,    // nothing is left; only the bar, which says what has just finished
    };
    Q_ENUM(Mode)
    enum class QueueAction { Pause, Resume, Now, All, Retry };
    Q_ENUM(QueueAction)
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

    // Asks whether the computer has a connection: it is the answer that says there is none, never
    // the silence. It is asked at `times`, while nothing of what downloads arrives.
    using ConnectionProbe = std::function<void(std::function<void(bool online)> answer)>;
    void setConnectionProbe(ConnectionProbe probe, ConnectionPace::Times times = {});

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

    [[nodiscard]] DownloadRequests* requests() {
        return &requests_;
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
    [[nodiscard]] QueueAction queueAction() const {
        return queue_action_;
    }
    [[nodiscard]] QString queueActionText() const;
    [[nodiscard]] bool queueStarts() const {
        return queue_action_ != QueueAction::Pause;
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
    [[nodiscard]] int maxConcurrent() const {
        return max_concurrent_;
    }
    [[nodiscard]] QString activeSlotsText() const {
        return active_slots_text_;
    }

    [[nodiscard]] bool offline() const {
        return offline_;
    }

    [[nodiscard]] bool finishedSome() const {
        return finished_some_;
    }
    [[nodiscard]] bool disconnected() const {
        return context_.disconnected;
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
    [[nodiscard]] QString headerFigures() const {
        return header_.figures;
    }
    [[nodiscard]] double headerProgress() const {
        return header_.progress;
    }
    [[nodiscard]] QString lineLeftText() const {
        return line_left_text_;
    }
    [[nodiscard]] QString headerBackdrop() const {
        return header_.backdrop;
    }
    [[nodiscard]] QUrl headerPoster() const {
        return header_.poster;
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
    [[nodiscard]] bool barDone() const {
        return bar_.done;
    }
    [[nodiscard]] QString barText() const {
        return bar_.text + bar_.tail;
    }
    [[nodiscard]] QString barTail() const {
        return bar_.tail;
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
    [[nodiscard]] int activeSeriesCount() const {
        return bar_.activeSeriesCount;
    }
    [[nodiscard]] int activeTaskCount() const {
        return bar_.activeTaskCount;
    }
    [[nodiscard]] int pendingTaskCount() const {
        return bar_.pendingTaskCount;
    }

    [[nodiscard]] const SpeedHistory& speedHistory() const {
        return speed_history_;
    }
    [[nodiscard]] QString speedText() const;
    [[nodiscard]] QString totalSpeedText() const;
    [[nodiscard]] QString nativeSpeedText() const;
    [[nodiscard]] QString jdSpeedText() const;
    void recordSpeed(const SpeedReading& reading);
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

    // Resuming all brings back what pausing all stopped; with nothing left of that, all that is
    // paused goes on, what was added for later included (DownloadManager::resumeAll).
    Q_INVOKABLE void pauseAll();
    Q_INVOKABLE void resumeAll();
    Q_INVOKABLE void retryAllFailed();
    Q_INVOKABLE void toggleQueueRunning();
    Q_INVOKABLE void pauseQueue();
    Q_INVOKABLE void forceTask(qint64 id);
    Q_INVOKABLE void forceSeries(const QString& slug);
    Q_INVOKABLE void clearScheduleOverride();
    // The single start of the queue is a moment, in ms since the epoch: the hour that is read and
    // the one that is chosen come from it.
    [[nodiscard]] Q_INVOKABLE static qint64 nextStart(int minute, qint64 now);
    [[nodiscard]] Q_INVOKABLE static int startMinute(qint64 at);
    [[nodiscard]] Q_INVOKABLE static QString startText(qint64 at, qint64 now);

    Q_INVOKABLE void pauseSeries(const QString& slug);
    Q_INVOKABLE void resumeSeries(const QString& slug);
    // Out of the queue, to wait in "Más tarde" with what it has downloaded: the series, or only one
    // episode of it.
    [[nodiscard]] Q_INVOKABLE bool canMoveToLater(const QString& slug, qint64 only = 0) const;
    Q_INVOKABLE void moveToLater(const QString& slug, qint64 only = 0);
    Q_INVOKABLE void retryFailed(const QString& slug);
    // "Reintentar ahora": what waits tries again at once; what waits for MEGA's quota lifts it
    // for every episode (DownloadManager::retryWaiting).
    Q_INVOKABLE void retryWaiting(const QString& slug);
    // What waits for the connection tries again at once.
    Q_INVOKABLE void retryOffline();
    // The action of a series' problems (DownloadProblem::action) on every episode it is for.
    Q_INVOKABLE void fixProblem(const QString& slug, const QString& action);
    // The disk that has the place of the one of `file` is one of its folder's from now on.
    Q_INVOKABLE void useDiskOf(const QString& file);
    // `Up` and `Down` go past the series shown next to it in its section, `First` and `Last` to
    // the ends of the whole line; an episode moves among its series' unfinished ones.
    Q_INVOKABLE void move(const QString& slug, animehub::app::DownloadsView::Move where);
    Q_INVOKABLE void moveEpisode(qint64 id, animehub::app::DownloadsView::Move where);
    // Drag and drop in "A continuación": the series at `from` goes to `to`.
    Q_INVOKABLE void moveSeries(int from, int to);
    // The same of several series, for what is chosen (DownloadsSelection): one change of the queue
    // and one notice. To an end of the line they go in the order they have; canMove() says whether
    // that changes who goes before whom.
    void pauseSeries(const QStringList& slugs);
    void resumeSeries(const QStringList& slugs);
    void retryFailed(const QStringList& slugs);
    void retryWaiting(const QStringList& slugs);
    void forceSeries(const QStringList& slugs);
    void moveToLater(const QStringList& slugs);
    [[nodiscard]] bool canMove(const QStringList& slugs, Move end) const;
    void move(const QStringList& slugs, Move end);
    // Those of these episodes that are still in line, as cancelSeries(), or still finished, as
    // forgetSeries() and trashSeries(). After a question, what it was about, whatever came to the
    // series meanwhile: unfinishedOf() or finishedOf() then.
    Q_INVOKABLE void cancelEpisodes(const QList<qint64>& ids);
    Q_INVOKABLE void forgetEpisodes(const QList<qint64>& ids);
    Q_INVOKABLE void trashEpisodes(const QList<qint64>& ids);
    [[nodiscard]] Q_INVOKABLE QList<qint64> unfinishedOf(const QString& slug) const;
    [[nodiscard]] Q_INVOKABLE QList<qint64> finishedOf(const QString& slug) const;
    // The series' unfinished episodes leave the list at once, with one notice and its undo: their
    // partial files go once the undo is no longer offered. The removals below are the same.
    Q_INVOKABLE void cancelSeries(const QString& slug);
    // The series' finished and failed episodes; the videos stay.
    Q_INVOKABLE void forgetSeries(const QString& slug);
    // Moves the series' downloaded files to the Recycle Bin, then it leaves the list.
    Q_INVOKABLE void trashSeries(const QString& slug);
    Q_INVOKABLE void undo();
    // What has just changed is in the rows at once, and not a moment later with what follows it.
    Q_INVOKABLE void catchUp();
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
    // It waits for a disk that is not there, as message() says: undo() still takes it back.
    void undoKept(const QString& text);
    // A problem asked for JDownloader's setup.
    void jdownloaderRequested();
    void offerChanged();
    void windowShownChanged();

private:
    // What the page needs from the library about a series, read once per change.
    struct SeriesInfo {
        QUrl backdrop; // real backdrop only (empty when none or same as poster)
        QUrl poster;
        bool single = false;
        std::optional<double> resumeNumber;
        QHash<double, library::EpisodeRecord> episodes;
    };
    struct Header {
        Mode mode = Mode::Idle;
        QString slug;
        QString title;
        QString figures;
        double progress = 0;
        QString backdrop;
        QUrl poster;

        bool operator==(const Header&) const = default;
    };
    struct Bar {
        Mode mode = Mode::Idle;
        QString text; // without its `tail`
        QString tail;
        QString bannerText;
        bool waitingSchedule = false;
        bool queuePaused = false;
        bool moves = false; // nothing in it is held: it goes on by itself
        bool done = false;  // what it says has finished
        QString problem;
        QString notice;
        double progress = 0;
        QString percent;
        int activeSeriesCount = 0;
        int activeTaskCount = 0;
        int pendingTaskCount = 0;

        bool operator==(const Bar&) const = default;
    };
    struct Ended {
        QString slug;
        QString title;
        double number = 0;
    };
    // The last speed there was of something that goes on: said again while the next episode, or the
    // same one from another server or after a pause, still has none of its own.
    struct LastSpeed {
        qint64 speed = 0;
        std::chrono::milliseconds left{}; // of the time it may still be said without a new one
        std::optional<std::chrono::steady_clock::time_point>
            since; // of that time; stopped, none goes

        [[nodiscard]] bool holds() const {
            return speed > 0 && left > std::chrono::milliseconds::zero();
        }
    };
    // What was last seen of a task in line.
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
        bool disconnected = false; // DownloadsView::disconnected
        bool offline = false;      // the band says it, with its way out

        bool operator==(const Context&) const = default;
    };
    // A series as it was last worded, and from what: only what changed is worded again.
    struct Worded {
        QList<downloads::Task> tasks;
        DownloadSeriesRow row;
    };

    void rebuild();
    void rebuildLater();
    void askConnection();
    // Something arrived, or nothing transfers any more: there is nothing to ask.
    void connectionGoesOn(bool transfers);
    void waitForSilence(); // JDownloader tells what arrived only every few seconds: it lasts more
    // Of a download that goes: none under a kilobyte a second, nor without a connection.
    [[nodiscard]] qint64 speedOf(const downloads::Task& task) const;
    [[nodiscard]] Worded word(const QList<downloads::Task>& tasks, const QString& title,
                              bool in_line, const Context& context);
    [[nodiscard]] QList<DownloadProblem> problemsOf(const QList<downloads::Task>& tasks,
                                                    bool offline, bool counted_all) const;
    [[nodiscard]] QString actionFor(const downloads::Task& task) const;
    void reorderNow();
    void taskChanged(qint64 id);
    // Which speeds are said for now, and since when nothing new is known of the others that go on.
    void hearSpeeds(const QList<downloads::Task>& tasks);
    [[nodiscard]] bool speedIsOld(const QList<downloads::Task>& tasks) const;
    void lookAtSpeed(const QList<downloads::Task>& tasks);
    const SeriesInfo& info(const QString& slug);
    // Where a file of the library is, as the library found it last: no disk is read here.
    [[nodiscard]] library::FileState stateOf(const QString& path) const;
    void useDisk(const QStringList& folders);
    // Does `back`, which takes `files` out of the bin, if their disk is there: until then, what
    // `text` told can still be undone.
    void bringBack(const QString& text, const QList<library::TrashedFile>& files,
                   const std::function<void()>& back);
    // Everything is told again, as the library has it now.
    void lookAgain();
    // What is known of one series and its files; and of one task's file and folder.
    void invalidateSeries(const QString& slug);
    void invalidateTask(const downloads::Task& task);
    [[nodiscard]] bool computeJdActive() const;
    [[nodiscard]] std::optional<double> nextToWatch(const QString& slug,
                                                    const QList<downloads::Task>& tasks);
    void playEpisode(const QString& slug, double number, const QString& title);
    void follow(const QString& slug);
    // All but what was left for later.
    [[nodiscard]] QList<downloads::Task> tasks() const;
    [[nodiscard]] QList<qint64> movableToLater(const QStringList& slugs, qint64 only = 0) const;
    [[nodiscard]] QList<downloads::Task> tasksOf(const QStringList& slugs) const;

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
    [[nodiscard]] QList<downloads::Task> takeOut(const QList<qint64>& ids);
    void putBack(const QList<downloads::Task>& tasks);
    void sayMissingInBin(qsizetype missing);
    // Says what went to the bin once the person is looking.
    void tellBinned();

    downloads::DownloadManager& manager_;
    library::LibraryService& library_;
    playback::Player& player_;
    AppSettings& settings_;
    Shell shell_;
    DownloadRequests requests_;
    DownloadSeriesModel queue_;
    DownloadSeriesModel completed_;
    DownloadSeriesModel current_;
    DownloadSeriesModel active_;
    DownloadEpisodesModel header_tasks_;
    QStringList line_order_; // every series in line, in order
    // The series the line finished since it last started, and how many episodes each has.
    QHash<QString, qsizetype> finished_;
    QList<Ended> ended_;         // the episodes that ended meanwhile
    QTimer ended_timer_;         // how long the bar says it
    bool finished_some_ = false; // this session
    bool line_moves_ = false;    // something of it runs or will by itself
    QHash<QString, SeriesInfo> infos_;
    QHash<QString, Worded> worded_;
    Context context_;
    NotifySnapshot notifier_;
    std::function<void()> undo_;
    downloads::KeepAhead* keep_ahead_ = nullptr;
    bool completed_dirty_ = true;
    QTimer rebuild_timer_;
    ConnectionProbe connection_probe_;
    QTimer quiet_timer_; // since the last byte
    ConnectionPace pace_{ConnectionPace::Times{}};
    ConnectionPace::Time silent_since_{};
    int question_ = 0; // the last one asked; an answer to another one comes late
    bool disconnected_ = false;
    bool transfers_ = false; // at the last rebuild
    bool native_transfers_ = false;

    bool can_pause_all_ = false;
    bool can_resume_all_ = false;
    bool can_retry_failed_ = false;
    QueueAction queue_action_ = QueueAction::Pause;
    bool queue_running_ = true;
    bool schedule_blocked_ = false;
    bool schedule_overridden_ = false;
    QString schedule_summary_;
    QString schedule_wait_text_;
    int max_concurrent_ = 2;
    QString active_slots_text_;
    bool offline_ = false;
    downloads::DownloadSchedule last_schedule_;
    bool jd_downloading_ = false;
    bool jd_active_ = false;
    Header header_;
    QString line_left_text_;
    Bar bar_;

    QTimer sample_timer_;
    SpeedHistory speed_history_;
    SpeedReading shown_speed_;          // the last look: what the figures say
    QHash<qint64, qint64> task_speeds_; // of each download in it
    QSet<qint64> held_speeds_;          // of those, the ones that say the last one there was
    LastSpeed last_total_;
    QHash<QString, LastSpeed> last_speeds_; // of each series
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
