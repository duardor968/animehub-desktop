#ifndef ANIMEHUB_APP_ANIME_VIEW_H
#define ANIMEHUB_APP_ANIME_VIEW_H

#include "app_settings.h"
#include "card_model.h"
#include "downloads/download_manager.h"
#include "downloads/keep_ahead.h"
#include "episode_model.h"
#include "history_view.h"
#include "library/library_service.h"
#include "notify_snapshot.h"
#include "playback/player.h"
#include "schedule.h"

#include <QObject>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration>

#include <functional>

namespace animehub::app {

class LibraryModel;

struct Services {
    struct Shell {
        std::function<void(const QString&)> open;
        std::function<void(const QString&)> reveal;
        std::function<void(const QUrl&)> openUrl;
    };

    api::ApiClient& api;
    library::LibraryService& library;
    downloads::DownloadManager& downloads;
    playback::Player& player;
    AppSettings& settings;
    Shell shell{};
    // The weekly schedule the home already holds; none: no next airing.
    const LibraryModel* schedule = nullptr;
    // "Descargar los próximos episodios"; none: off, and it cannot be turned on.
    downloads::KeepAhead* keepAhead = nullptr;
};

// One anime's page: its details, the user's flags, the main action and the figures beside it,
// the episode list and related anime. Works the same for library and catalog anime; watching or
// downloading something keeps the anime in the library.
class AnimeView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Created by AppController")

    Q_PROPERTY(QString slug READ slug NOTIFY slugChanged)
    Q_PROPERTY(bool loaded READ loaded NOTIFY headerChanged)
    Q_PROPERTY(QString title READ title NOTIFY headerChanged)
    Q_PROPERTY(QString alternativeTitle READ alternativeTitle NOTIFY headerChanged)
    Q_PROPERTY(QString synopsis READ synopsis NOTIFY synopsisChanged)
    Q_PROPERTY(QUrl posterUrl READ posterUrl NOTIFY headerChanged)
    Q_PROPERTY(QUrl backdropUrl READ backdropUrl NOTIFY headerChanged)
    // "7,4": Spanish-formatted score alone; empty when missing or <= 0.
    Q_PROPERTY(QString scoreText READ scoreText NOTIFY headerChanged)
    // "En emisión", "Finalizado", "Próximamente", "En pausa", or empty if unknown.
    Q_PROPERTY(QString statusText READ statusText NOTIFY headerChanged)
    // Plain metadata without status: "TV · 2026 · 8 episodios" or "Película · 2024".
    Q_PROPERTY(QString metaLine READ metaLine NOTIFY headerChanged)
    // Interactive genre chips: [{name, slug}] from API detail, or slugified fallback offline.
    Q_PROPERTY(QVariantList genreChips READ genreChips NOTIFY headerChanged)
    // Link to the anime on AnimeAV1 (empty offline or when unavailable).
    Q_PROPERTY(QString sourceUrl READ sourceUrl NOTIFY headerChanged)
    Q_PROPERTY(bool mature READ mature NOTIFY headerChanged)
    // What the header does not say, for the side column: [{label, value}], empty omitted.
    Q_PROPERTY(QVariantList details READ details NOTIFY headerChanged)
    Q_PROPERTY(QUrl trailerUrl READ trailerUrl NOTIFY headerChanged)
    // A film or any work of one episode: no episode list.
    Q_PROPERTY(bool single READ single NOTIFY headerChanged)
    // Airing or upcoming: new episodes can still arrive.
    Q_PROPERTY(bool airing READ airing NOTIFY headerChanged)
    Q_PROPERTY(bool inLibrary READ inLibrary NOTIFY flagsChanged)
    // In the library, but put away in its Archivo.
    Q_PROPERTY(bool archived READ archived NOTIFY flagsChanged FINAL)
    Q_PROPERTY(bool favorite READ favorite NOTIFY flagsChanged)
    Q_PROPERTY(bool notify READ notify NOTIFY flagsChanged)
    Q_PROPERTY(bool autoDownload READ autoDownload NOTIFY flagsChanged)

    // The person's own record of it. `score` above is the community's.
    // 1 to 10, or 0 without one.
    Q_PROPERTY(int ownScore READ ownScore NOTIFY recordChanged FINAL)
    // "8 de 10", or "Sin puntuar".
    Q_PROPERTY(QString ownScoreText READ ownScoreText NOTIFY recordChanged FINAL)
    Q_PROPERTY(QString note READ note NOTIFY recordChanged FINAL)
    // Its playbacks and marks; read while its `active` is set.
    Q_PROPERTY(animehub::app::HistoryView* history READ history CONSTANT FINAL)
    // The next episodes to watch are always on disk: how many, 0 for off, which is also the
    // index of its text in `keepAheadTexts`. Turning it on brings the anime into the library.
    Q_PROPERTY(int keepAhead READ keepAhead NOTIFY keepAheadChanged FINAL)
    Q_PROPERTY(QString keepAheadLabel READ keepAheadLabel CONSTANT FINAL)
    Q_PROPERTY(QStringList keepAheadTexts READ keepAheadTexts CONSTANT FINAL)
    // And the ones already watched go to the bin by themselves; only while `keepAhead` is on.
    Q_PROPERTY(bool binWatched READ binWatched NOTIFY keepAheadChanged FINAL)
    Q_PROPERTY(QString binWatchedLabel READ binWatchedLabel CONSTANT FINAL)
    Q_PROPERTY(QString binWatchedDetail READ binWatchedDetail CONSTANT FINAL)

    // Dual-Role main action: Play when the target episode is on disk (paired with the secondary
    // batch download button whenever others are missing); otherwise stays on global
    // DownloadAll while unqueued unwatched episodes remain, switching to PauseAll/ResumeAll/Failed
    // only once every one is already in the queue. Single-episode works follow their one task.
    // With everything watched: NextSeason when a sequel can be watched, else its downloads if any,
    // Upcoming while it airs, and Rewatch, or Download without the file of the first episode, which
    // step back (see primaryQuiet). The rest of what is watched is never offered for download.
    Q_PROPERTY(PrimaryAction primaryAction READ primaryAction NOTIFY actionChanged)
    Q_PROPERTY(QString primaryText READ primaryText NOTIFY actionChanged)
    Q_PROPERTY(bool primaryEnabled READ primaryEnabled NOTIFY actionChanged)
    // What a press does to the download, in full: "Pausar la descarga del episodio 9". Empty
    // when the text says it all.
    Q_PROPERTY(QString primaryHint READ primaryHint NOTIFY actionChanged)
    // Share of that episode's file already transferred (Downloading, Paused, PauseAll, ResumeAll).
    Q_PROPERTY(double primaryProgress READ primaryProgress NOTIFY actionChanged)
    // True when primaryAction is Play and unqueued unwatched episodes remain to download.
    Q_PROPERTY(bool showSecondaryDownload READ showSecondaryDownload NOTIFY actionChanged)
    // Label for the batch download button: "Descargar ep. 5", "Descargar restantes (7)", or
    // "Descargar todo (8)"; the same with "Añadir … a descargas" when that leaves them for later.
    Q_PROPERTY(QString batchDownloadText READ batchDownloadText NOTIFY actionChanged)
    // Episodes that can be downloaded: neither on disk nor on their way. Of those, the unwatched
    // ones. And whether asking for the first ones leaves them for later.
    Q_PROPERTY(int missingCount READ missingCount NOTIFY actionChanged)
    Q_PROPERTY(int unwatchedMissingCount READ unwatchedMissingCount NOTIFY actionChanged)
    Q_PROPERTY(bool missingLater READ missingLater NOTIFY actionChanged FINAL)
    // What asking for all of them says, the button's own text when they are the same ones:
    // "Descargar también los vistos (12)", "Añadir vistos a descargas (4)".
    Q_PROPERTY(QString missingText READ missingText NOTIFY actionChanged FINAL)
    Q_PROPERTY(double firstMissing READ firstMissing NOTIFY actionChanged)
    Q_PROPERTY(double firstNumber READ firstNumber NOTIFY actionChanged)
    Q_PROPERTY(double lastNumber READ lastNumber NOTIFY actionChanged)
    // Unfinished ones, but for what was left for later.
    Q_PROPERTY(bool hasDownloads READ hasDownloads NOTIFY actionChanged)
    Q_PROPERTY(int unfinishedCount READ unfinishedCount NOTIFY actionChanged FINAL)
    Q_PROPERTY(bool watchedOnDisk READ watchedOnDisk NOTIFY actionChanged)
    Q_PROPERTY(int onDiskCount READ onDiskCount NOTIFY actionChanged)
    // Something is watched or under way.
    Q_PROPERTY(bool started READ started NOTIFY actionChanged)
    // Of all it will have, as the library's cards count it; `unwatchedLeft`, of those there are.
    Q_PROPERTY(double watchedProgress READ watchedProgress NOTIFY actionChanged)
    Q_PROPERTY(bool unwatchedLeft READ unwatchedLeft NOTIFY actionChanged FINAL)
    // The series' downloads: some transferring or waiting their turn, or all of them paused.
    Q_PROPERTY(bool downloadRunning READ downloadRunning NOTIFY actionChanged)
    Q_PROPERTY(bool downloadPaused READ downloadPaused NOTIFY actionChanged)
    Q_PROPERTY(int failedCount READ failedCount NOTIFY actionChanged)
    // The figures beside the main button, each only when it applies, in the order they give
    // way to a narrow window: [{caption, value, progress (< 0: no bar), problem}].
    Q_PROPERTY(QVariantList figures READ figures NOTIFY actionChanged)

    // Seen to the end, what to watch next: {slug, title, posterUrl, state, text, when}. `state` is
    // "available", with `text` "Seguir con *Título*" (the main button's), or "upcoming", with
    // `when` "Próximamente · 7 ene" ("Próximamente" without a date). Empty without one, or while
    // something of this anime is left to watch.
    Q_PROPERTY(QVariantMap nextSeason READ nextSeason NOTIFY actionChanged)
    // The main button is drawn as a secondary one: nothing here waits to be watched.
    Q_PROPERTY(bool primaryQuiet READ primaryQuiet NOTIFY actionChanged)
    // Watching it again, as a secondary button beside "Seguir con…" (see rewatch()): not while the
    // first episode is on its way. Its text says what it does: "Volver a ver", "Descargar ep. 1".
    Q_PROPERTY(bool canRewatch READ canRewatch NOTIFY actionChanged)
    Q_PROPERTY(bool rewatchDownloads READ rewatchDownloads NOTIFY actionChanged FINAL)
    Q_PROPERTY(QString rewatchText READ rewatchText NOTIFY actionChanged FINAL)
    // Kept for some other time ("Ver más tarde"): `notify` and `autoDownload` read false meanwhile.
    Q_PROPERTY(bool watchLater READ watchLater NOTIFY flagsChanged)
    // What this anime's downloads ask for, and the choices as a list shows them, by Audio value:
    // "Según Ajustes · Subtitulado", "Subtitulado", "Doblado".
    Q_PROPERTY(Audio audio READ audio NOTIFY flagsChanged)
    Q_PROPERTY(QStringList audioChoices READ audioChoices NOTIFY flagsChanged)
    // Its public page on AnimeHub Web, for "Copiar enlace".
    Q_PROPERTY(QString shareUrl READ shareUrl NOTIFY slugChanged)

    Q_PROPERTY(bool refreshing READ refreshing NOTIFY loadingChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY loadingChanged)
    // The network does not answer: what is on view was saved before, `savedSince` ("las 10:41",
    // "ayer"; empty when the page does not know).
    Q_PROPERTY(bool offline READ offline NOTIFY loadingChanged)
    Q_PROPERTY(QString savedSince READ savedSince NOTIFY loadingChanged)
    // Where its downloads go; looked for again only when something can move it.
    Q_PROPERTY(QString downloadFolder READ downloadFolder NOTIFY downloadFolderChanged)
    Q_PROPERTY(animehub::app::EpisodeModel* episodes READ episodes CONSTANT FINAL)
    // What is asked to download here.
    Q_PROPERTY(animehub::app::DownloadRequests* requests READ requests CONSTANT FINAL)
    Q_PROPERTY(animehub::app::CardModel* related READ related CONSTANT FINAL)

public:
    // What the main button does with the episode to watch next: watch it, download it, or
    // follow its download (queued or waiting to retry, transferring, paused, failed). With
    // everything watched: wait for the next one of an airing series, or watch it again. For the
    // whole series: download what is missing, pause or resume its batch.
    enum class PrimaryAction {
        None,
        Play,
        Download,
        Downloading,
        Paused,
        Queued,
        Failed,
        Upcoming,
        Rewatch,
        DownloadAll,
        PauseAll,
        ResumeAll,
        NextSeason // go on with the sequel
    };
    Q_ENUM(PrimaryAction)

    enum class Audio { FromSettings, Subtitled, Dubbed };
    Q_ENUM(Audio)

    AnimeView(Services services, QObject* parent = nullptr);

    // Shows `slug`; `hint` (a catalog card) paints the header before the API answers.
    void open(const QString& slug, const library::AnimeRecord& hint = {});

    [[nodiscard]] QString slug() const {
        return slug_;
    }
    [[nodiscard]] bool loaded() const {
        return record_.has_value();
    }
    [[nodiscard]] QString title() const;
    [[nodiscard]] QString alternativeTitle() const;
    [[nodiscard]] QString synopsis() const;
    [[nodiscard]] QUrl posterUrl() const;
    [[nodiscard]] QUrl backdropUrl() const;
    [[nodiscard]] QString scoreText() const;
    [[nodiscard]] QString statusText() const;
    [[nodiscard]] QString metaLine() const;
    [[nodiscard]] QVariantList genreChips() const;
    [[nodiscard]] QString sourceUrl() const;
    [[nodiscard]] bool mature() const;
    [[nodiscard]] QVariantList details() const;
    [[nodiscard]] QUrl trailerUrl() const;
    [[nodiscard]] bool single() const;
    [[nodiscard]] bool airing() const;
    [[nodiscard]] bool inLibrary() const;
    [[nodiscard]] bool archived() const;
    [[nodiscard]] bool favorite() const;
    [[nodiscard]] bool notify() const;
    [[nodiscard]] bool autoDownload() const;

    [[nodiscard]] int ownScore() const;
    [[nodiscard]] QString ownScoreText() const;
    [[nodiscard]] QString note() const;
    [[nodiscard]] HistoryView* history() {
        return &history_;
    }
    [[nodiscard]] int keepAhead() const;
    [[nodiscard]] static QString keepAheadLabel();
    [[nodiscard]] static QStringList keepAheadTexts();
    [[nodiscard]] bool binWatched() const;
    [[nodiscard]] static QString binWatchedLabel();
    [[nodiscard]] static QString binWatchedDetail();

    [[nodiscard]] PrimaryAction primaryAction() const {
        return summary_.primary;
    }
    [[nodiscard]] QString primaryText() const;
    [[nodiscard]] bool primaryEnabled() const;
    [[nodiscard]] QString primaryHint() const;
    [[nodiscard]] double primaryProgress() const;
    [[nodiscard]] bool showSecondaryDownload() const;
    [[nodiscard]] QString batchDownloadText() const;
    [[nodiscard]] QString missingText() const;
    [[nodiscard]] int missingCount() const {
        return static_cast<int>(summary_.missing.numbers.size());
    }
    [[nodiscard]] int unwatchedMissingCount() const {
        return static_cast<int>(summary_.unwatchedMissing.numbers.size());
    }
    [[nodiscard]] bool missingLater() const {
        return summary_.missing.later;
    }
    [[nodiscard]] double firstMissing() const {
        return summary_.missing.numbers.isEmpty() ? firstNumber()
                                                  : summary_.missing.numbers.first();
    }
    [[nodiscard]] double firstNumber() const;
    [[nodiscard]] double lastNumber() const;
    [[nodiscard]] int unfinishedCount() const {
        return summary_.batchTotal - summary_.batchDone;
    }
    [[nodiscard]] bool hasDownloads() const {
        return unfinishedCount() > 0;
    }
    [[nodiscard]] bool watchedOnDisk() const {
        return summary_.watchedOnDisk;
    }
    [[nodiscard]] int onDiskCount() const {
        return summary_.onDisk;
    }
    [[nodiscard]] bool started() const {
        return summary_.watched > 0 || summary_.watching;
    }
    [[nodiscard]] double watchedProgress() const;
    [[nodiscard]] bool unwatchedLeft() const {
        return summary_.watched < episodes_.total();
    }
    [[nodiscard]] bool downloadRunning() const {
        return summary_.running;
    }
    [[nodiscard]] bool downloadPaused() const {
        return summary_.paused;
    }
    [[nodiscard]] int failedCount() const {
        return summary_.failed;
    }
    [[nodiscard]] QVariantList figures() const;

    [[nodiscard]] QVariantMap nextSeason() const;
    [[nodiscard]] bool primaryQuiet() const {
        return summary_.primary == PrimaryAction::Rewatch ||
               (summary_.primary == PrimaryAction::Download && seen());
    }
    [[nodiscard]] bool canRewatch() const;
    [[nodiscard]] bool rewatchDownloads() const;
    [[nodiscard]] QString rewatchText() const;
    [[nodiscard]] bool watchLater() const;
    [[nodiscard]] Audio audio() const;
    [[nodiscard]] QStringList audioChoices() const;
    [[nodiscard]] QString shareUrl() const;

    [[nodiscard]] bool refreshing() const;
    [[nodiscard]] QString problem() const {
        return problem_;
    }
    [[nodiscard]] bool offline() const {
        return offline_ && problem_.isEmpty();
    }
    [[nodiscard]] QString savedSince() const;
    // As the library has it until its disk answers.
    [[nodiscard]] QString downloadFolder();
    [[nodiscard]] EpisodeModel* episodes() {
        return &episodes_;
    }
    [[nodiscard]] DownloadRequests* requests() {
        return &requests_;
    }
    [[nodiscard]] CardModel* related() {
        return &related_;
    }
    // For probes: how many times the folder was looked for on disk and in the library, and the
    // group of properties of `notify` was read to tell whether it changed.
    [[nodiscard]] int folderReads() const {
        return folder_reads_;
    }
    template <typename Signal> [[nodiscard]] int groupReads(Signal notify) const {
        return notifier_.reads(notify);
    }

    Q_INVOKABLE void primary();
    Q_INVOKABLE void play(double number);
    Q_INVOKABLE void download(double number);
    // Through `requests`, which asks first when they are many and says how it went.
    Q_INVOKABLE void downloadMissing();
    Q_INVOKABLE void downloadUnwatched();
    Q_INVOKABLE void downloadSelection();
    Q_INVOKABLE void downloadRange(double from, double to);
    Q_INVOKABLE int missingBetween(double from, double to) const;
    Q_INVOKABLE void pauseSeries();
    // As in Descargas: all of it, or one episode.
    [[nodiscard]] Q_INVOKABLE bool canMoveToLater(double number = -1) const;
    Q_INVOKABLE void moveToLater(double number = -1);
    Q_INVOKABLE void resumeSeries();
    Q_INVOKABLE void retryFailed();
    // "Reintentar ahora": the series' waiting downloads try again without waiting for their time.
    Q_INVOKABLE void retryWaiting();
    // The disk that has the place of the one of its videos, or of those that wait, is one of its
    // own from now on.
    Q_INVOKABLE void useDisk();
    // Asks first when downloaded bytes would be lost (cancelConfirmationNeeded).
    Q_INVOKABLE void cancelSeries(bool confirmed = false);
    Q_INVOKABLE void pauseDownload(double number);
    Q_INVOKABLE void resumeDownload(double number);
    Q_INVOKABLE void cancelDownload(double number, bool confirmed = false);
    Q_INVOKABLE void retryDownload(double number);
    Q_INVOKABLE void markWatched(double number);
    Q_INVOKABLE void markUnwatched(double number);
    Q_INVOKABLE void markWatchedThrough(double number);
    // Going back several episodes: from `number` on, none is watched nor under way.
    Q_INVOKABLE void markUnwatchedFrom(double number);
    // Whether one before `number` is still to be watched, and one after it is watched or begun:
    // without them, marking up to it or from it on is marking that one.
    Q_INVOKABLE bool unwatchedBefore(double number) const;
    Q_INVOKABLE bool startedAfter(double number) const;
    Q_INVOKABLE void markAllWatched();
    Q_INVOKABLE void markAllUnwatched();
    Q_INVOKABLE void markSelection(bool watched);
    // The minute an episode was left at, as it is typed: "12:34"; empty without one.
    Q_INVOKABLE QString positionText(double number) const;
    // A position typed by the user ("12:34", "1:02:03"): whether it can be saved, and what is
    // wrong with it once that is certain (an empty text while it may still become valid).
    Q_INVOKABLE bool clockValid(double number, const QString& clock) const;
    Q_INVOKABLE QString clockProblem(double number, const QString& clock) const;
    Q_INVOKABLE void continueFrom(double number, const QString& clock);
    Q_INVOKABLE void trashFile(double number);
    Q_INVOKABLE void trashWatched();
    Q_INVOKABLE void showFile(double number);
    // By its disk; what it said last while it does not answer.
    Q_INVOKABLE bool hasFolder();
    Q_INVOKABLE void openFolder();
    Q_INVOKABLE void openTrailer();
    Q_INVOKABLE void openSource();
    // Joins the library when it is not there yet, saying so; saved for later, it is followed.
    Q_INVOKABLE void joinLibrary();
    Q_INVOKABLE void setFavorite(bool value);
    // What happens when an episode comes out: a notice, its download, both or nothing.
    Q_INVOKABLE void setNews(bool notify, bool download);
    // 1 to 10; 0 takes it away. A score or a note brings the anime into the library.
    Q_INVOKABLE void setOwnScore(int score);
    Q_INVOKABLE void setNote(const QString& note);
    // Plays the first episode, or downloads it when it is no longer on disk.
    Q_INVOKABLE void rewatch();
    // Kept for some other time, joining the library if it is not there; false: followed again.
    Q_INVOKABLE void setWatchLater(bool value);
    // For the downloads asked for from now on.
    Q_INVOKABLE void setAudio(animehub::app::AnimeView::Audio audio);
    Q_INVOKABLE void setKeepAhead(int episodes);
    Q_INVOKABLE void setBinWatched(bool value);
    // The title of another anime the library knows of, or nothing.
    Q_INVOKABLE QString titleOf(const QString& slug) const;
    Q_INVOKABLE void reload();
    // Reverts the change last announced with `undoable` or `quietlyUndoable`.
    Q_INVOKABLE void undo();
    // Another view took the last change: stop updating this one if a delayed rule answers later.
    Q_INVOKABLE void forgetUndo();

signals:
    void slugChanged();
    void synopsisChanged();
    // The header: titles, artwork, score, facts, genres, status.
    void headerChanged();
    // In the library, favorite, notices, automatic download.
    void flagsChanged();
    // The person's score and note.
    void recordChanged();
    void keepAheadChanged();
    // The main action, the figures beside it and the episode counts.
    void actionChanged();
    void loadingChanged();
    void downloadFolderChanged();
    // The main button goes on with another anime: `play` when its next episode is on disk;
    // otherwise its page opens.
    void nextSeasonRequested(const QString& slug, bool play);
    // A short outcome for the user; `problem` marks failures.
    void message(const QString& text, bool problem);
    // A change that did not ask first; `undo()` reverts it.
    void undoable(const QString& text);
    // The same of one the page shows by itself, which needs no notice.
    void quietlyUndoable(const QString& text);
    // One that nothing takes back: what came before it is not the last any more.
    void doneForGood();
    // What `undo` was to take back has been gone on with since: it stays.
    void undoDeclined();
    // Something done here (a download, watching, a mark, the button) brought the anime into the
    // library.
    void addedToLibrary(const QString& slug, const QString& text);
    // `number` < 0: the whole series.
    void cancelConfirmationNeeded(double number, const QString& question, const QString& detail);

private:
    struct Summary {
        PrimaryAction primary = PrimaryAction::None;
        std::optional<double> target;       // the episode the main button acts on
        std::optional<downloads::Task> job; // its unfinished download
        int place = 0;                      // queued: its place among those waiting for a slot
        DownloadRequests::Offer missing;
        DownloadRequests::Offer unwatchedMissing;
        int held = 0; // left for later
        int watched = 0;
        int onDisk = 0;        // also on a disk that is not there: those of `away`
        bool replaced = false; // another one has its place
        int away = 0;
        qint64 diskBytes = 0;
        bool watchedOnDisk = false;
        bool canBeCleaned = false; // watched whole, and all of it can go to the bin
        bool watching = false;
        bool running = false;
        bool paused = false;
        bool transferring = false; // a file is found, transferred or checked
        int active = 0;            // unfinished downloads that are not failed nor held
        QDateTime retryAt;         // valid when what runs only waits to try again
        QString disk;              // what runs only waits for its disk: why, as its row says it
        int batchDone = 0;
        int batchTotal = 0;
        double batchProgress = 0;
        int failed = 0;
        qint64 partialBytes = 0;
    };
    void readLibrary();
    // Which of `episodes` have a file that is not there, and why.
    void readAbsences(const QList<library::EpisodeRecord>& episodes);
    // Whether the episode's file is there; says why when it is not.
    [[nodiscard]] bool isThere(const library::EpisodeRecord& episode);
    void readTasks();
    [[nodiscard]] QList<qint64> movableToLater(double number) const;
    void fetchDetail();
    void readSchedule();
    void loadFailed(const api::ApiError& error);
    // Something that can move the anime's folder changed: the next read of `downloadFolder`
    // looks for it again (in the library and on disk), and a new one is announced.
    void invalidateFolder();
    // What of the anime itself places its folder: its title and year, which name it, and the
    // files it has.
    [[nodiscard]] QStringList folderInputs() const;
    // Recomputes what `groups` (NotifySnapshot::mask) show and announces those that changed,
    // once per event-loop turn.
    void update(quint64 groups);
    void syncSynopsis();
    void updateFromQueue(bool removed = false);
    // Announces the groups of properties that changed since the last time.
    void notifyChanges();
    bool report(const storage::Stored<void>& result); // whether it went well
    void request(const QList<double>& numbers, std::function<void()> then = {},
                 bool confirmed = false);
    [[nodiscard]] DownloadRequests::Work askedOf(const QList<double>& numbers);
    [[nodiscard]] const library::AnimeRecord& source() const;
    // `on_disk`: by the folders there are, which asks the disk.
    [[nodiscard]] QString folderPath(bool on_disk) const;
    void lookForFolder();
    // The videos of the anime.
    [[nodiscard]] QStringList files() const;
    [[nodiscard]] Summary summarize() const;
    // Seen to its end, with files that only take room: all of them can go.
    [[nodiscard]] bool canBeCleaned(const QSet<QString>& files) const;
    // The numbers in the queue: what is on its way back is not cleaned.
    [[nodiscard]] QList<double> queuedNumbers() const;
    // How many episodes it has or will have: those announced, or those there are if they are more.
    [[nodiscard]] int episodeCount() const;
    // The main action once everything is watched.
    void summarizeSeen(Summary& summary) const;
    // It follows the download of the series, or of its one episode; false without any.
    bool followDownloads(Summary& summary) const;
    bool followFilm(Summary& summary) const;
    [[nodiscard]] int queuedPlace(qint64 task_id) const;
    [[nodiscard]] QString downloadText(double number) const;
    [[nodiscard]] QString filmText(bool later) const;
    // Seen to the end: what is left of it, if anything, comes later.
    [[nodiscard]] bool seen() const;
    // Looks again for what to watch next: by what the library knows and this page's relations,
    // which it has also for an anime that is not followed.
    void readNextSeason();
    [[nodiscard]] QList<library::StoryWork> sequelsOf(const QString& slug) const;
    // Before the first episode, when it premieres.
    [[nodiscard]] QDateTime premiere() const;
    // The series' downloads, not one episode's: several of them are on their way.
    [[nodiscard]] bool batch() const;
    [[nodiscard]] library::AnimeRecord snapshot() const;
    void rememberRelated();
    // What `act` does to the anime, to take it back; nothing if it could not be done, said here.
    [[nodiscard]] std::optional<library::WorkChange>
    change(const std::function<library::Stored<void>()>& act);
    void takeBack(const library::WorkChange& change);
    void offerUndo(const QString& text, library::WorkChange change);
    void keepUndo(const QString& text, library::WorkChange change);
    // Into the library when it is not there yet, saying so; saved for later, it is followed.
    library::Stored<void> join();
    // The same of the anime of now, for later: the page may be of another one by then.
    [[nodiscard]] std::function<library::Stored<void>()> joining();
    // `act` leaves the chosen episodes in that state; `text` says it, with the way to undo it, when
    // any of them was not in it already.
    void mark(const QString& text, library::WatchState state, const QList<double>& chosen,
              const std::function<library::Stored<void>()>& act);
    [[nodiscard]] QList<double> everyNumber() const;
    // Whichever anime the page is of by the time its disk answers.
    void trashNow(const QString& slug, const library::EpisodeRecord& episode, const QString& name);
    void trashWatchedNow(const QString& slug, const QList<double>& watched, bool single);
    void offerRestore(const QString& text, const QString& slug, QList<library::TrashedFile> files,
                      const QString& what = {});
    // WaitingUndos::bringBack of `files`; `late` is true when it ran after its disk answered later.
    void bringBack(const QString& text, const QList<library::TrashedFile>& files,
                   std::function<bool(bool late)> back);
    // Of `files` in the bin, those that did not come back; false when it says something or
    // everything was already back on disk.
    bool sayRestored(const library::Stored<int>& restored, const QList<library::TrashedFile>& files,
                     int already = 0, bool late = false);
    // Says it when a change of the person's record (a mark, a score) brought it in.
    void announceJoined(bool was_in_library,
                        const QString& text = QStringLiteral("Añadido a la biblioteca"));

    // What cancelConfirmationNeeded() asked about: kept across JDownloader's own id reuse only
    // while it is still the same attempt.
    struct CancelAsked {
        qint64 id = 0;
        QString submission;
        bool wasBeingCancelled = false;
    };
    void trackCancelAsked(const downloads::Task& task);
    void pruneRemovedCancelAsked();
    [[nodiscard]] bool matchesCancelAsked(const CancelAsked& asked,
                                          const downloads::Task& task) const;

    Services services_;
    QString slug_;
    library::AnimeRecord hint_;
    std::optional<library::LibraryEntry> record_;
    std::optional<api::AnimeDetail> detail_;
    std::optional<schedule::Next> next_airing_; // from the home's weekly schedule
    std::optional<library::NextSeason> next_season_;
    QList<downloads::Task> tasks_; // every task of this anime, finished ones too
    DownloadRequests requests_;
    EpisodeModel episodes_;
    CardModel related_;
    HistoryView history_;
    Summary summary_;
    QString last_synopsis_;
    QString problem_;
    bool offline_ = false;
    std::optional<CancelAsked> cancel_asked_; // the download cancelConfirmationNeeded() asks about
    QList<CancelAsked> cancel_series_asked_;  // the downloads cancelSeries() asks about
    QDateTime saved_at_;                      // when what is on view was brought
    std::function<void()> undo_;
    QTimer notify_timer_;
    NotifySnapshot notifier_;
    struct Groups {
        quint64 header = 0;
        quint64 flags = 0;
        quint64 record = 0;
        quint64 action = 0;
        quint64 loading = 0;
        quint64 folder = 0;
        quint64 all = 0;
    } groups_;
    quint64 dirty_ = 0;          // the groups to read on the next notifyChanges()
    bool summary_stale_ = false; // the queue changed since: made again there
    bool tasks_stale_ = false;   // and one of its episodes left it
    QString folder_;             // downloadFolder, native separators
    bool folder_stale_ = true;
    int folder_reads_ = 0;
    bool folder_there_ = false;
    bool positioned_ = false;
    bool reading_ = false; // readLibrary() is reading the anime
    bool fetching_ = false;
    quint64 generation_ = 0;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_ANIME_VIEW_H
