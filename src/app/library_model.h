#ifndef ANIMEHUB_APP_LIBRARY_MODEL_H
#define ANIMEHUB_APP_LIBRARY_MODEL_H

#include "api/api_client.h"
#include "card_model.h"
#include "download_requests.h"
#include "downloads/download_manager.h"
#include "library/library_service.h"
#include "schedule.h"
#include "title_search.h"

#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QTimer>
#include <QVariantMap>
#include <QtQmlIntegration>

#include <functional>
#include <utility>

namespace animehub::app {

// The works of the open franchise: each one whole, as `modelData`. A change of one of them is of
// its row alone, so that the page stays where it is.
class FranchiseWorks final : public QAbstractListModel {
    Q_OBJECT

public:
    using QAbstractListModel::QAbstractListModel;

    // Those of LibraryModel::franchise.
    void show(const QVariantMap& franchise);

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

private:
    friend struct RowReconcile;

    QVariant franchise_id_;
    QList<QVariantMap> works_;
};

// The library list on the left of the Library page, with its filter and search, plus the home
// shown when nothing is selected: the shelves of what is ready to watch and what to download,
// and the grid. The filter applies to the list and the grid; a search looks through the whole
// library (the Archivo apart) whatever the filter.
class LibraryModel final : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(Filter filter READ filter WRITE setFilter NOTIFY filterChanged)
    // Two ways of showing, beside the filter: only what has an episode on disk, and a
    // franchise's anime under it.
    Q_PROPERTY(bool onDiskOnly READ onDiskOnly WRITE setOnDiskOnly NOTIFY filterChanged)
    Q_PROPERTY(bool grouped READ grouped WRITE setGrouped NOTIFY filterChanged)
    // Each order has its own direction (the titles from the A, the best score, the last watched or
    // the most first), which `reversed` turns round; what has nothing to go by stays last in both.
    // A franchise goes by the best, the latest or the sum of its works on the list.
    Q_PROPERTY(Order order READ order WRITE setOrder NOTIFY orderChanged)
    Q_PROPERTY(bool reversed READ reversed WRITE setReversed NOTIFY orderChanged FINAL)
    // From the lowest: which way the arrow of the order points.
    Q_PROPERTY(bool ascending READ ascending NOTIFY orderChanged FINAL)
    Q_PROPERTY(bool hasGroups READ hasGroups NOTIFY groupsChanged)
    Q_PROPERTY(bool allExpanded READ allExpanded NOTIFY groupsChanged)
    // How many anime of the library each filter lets through, by Filter value, with its "solo en
    // disco" applied.
    Q_PROPERTY(QList<int> filterCounts READ filterCounts NOTIFY countChanged)
    // And how many the place on view (library or Archivo) shows as it is narrowed, search aside.
    Q_PROPERTY(int filteredCount READ filteredCount NOTIFY countChanged FINAL)
    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY searchChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    // The works the list shows, a franchise counted by its works that pass.
    Q_PROPERTY(int shownCount READ shownCount NOTIFY countChanged)
    Q_PROPERTY(int total READ total NOTIFY countChanged)
    // The Archivo in place of the library. It opens whole, and the library has its filter and "solo
    // en disco" back once it is left.
    Q_PROPERTY(bool archivedOnly READ archivedOnly WRITE setArchivedOnly NOTIFY archivedOnlyChanged)
    Q_PROPERTY(int archivedCount READ archivedCount NOTIFY countChanged)
    Q_PROPERTY(QVariantMap franchise READ franchise NOTIFY franchiseChanged)
    Q_PROPERTY(QAbstractItemModel* franchiseWorks READ franchiseWorks CONSTANT FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    // The library could not be read: what is on view may not be all of it, or nothing.
    Q_PROPERTY(bool unreadable READ unreadable NOTIFY unreadableChanged FINAL)
    // It holds nothing, not even what was seen of works since taken out: there is nowhere to go in
    // it.
    Q_PROPERTY(bool unused READ unused NOTIFY unusedChanged FINAL)
    // The rows without what is under a franchise, for the posters.
    Q_PROPERTY(QAbstractItemModel* posters READ posters CONSTANT FINAL)
    // What the user was last watching, which leads the home: slug, title, backdropUrl, posterUrl,
    // detail, progress (of the episode; < 0, none), action and actionText. "play": its episode is
    // on disk, the first of "Para ver" when nothing was watched. "open": the sequel of what was
    // just finished, not on disk. Empty with neither.
    Q_PROPERTY(QVariantMap featured READ featured NOTIFY featuredChanged)
    // What is followed, split by what it waits for: its next episode is on disk, or episodes
    // still have to be downloaded.
    Q_PROPERTY(animehub::app::CardModel* readyShelf READ readyShelf CONSTANT FINAL)
    Q_PROPERTY(animehub::app::CardModel* downloadShelf READ downloadShelf CONSTANT FINAL)
    // The sequels of what is seen that are neither on those two nor in the queue, the one of the
    // last finished first; the featured one apart. Their caption: "Secuela de *Título*".
    Q_PROPERTY(animehub::app::CardModel* nextShelf READ nextShelf CONSTANT FINAL)
    // The episodes "Descargar todo" queues: every missing one of every anime on the shelf.
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY countChanged)
    // What its cards, rows and menus ask to download.
    Q_PROPERTY(animehub::app::DownloadRequests* requests READ requests CONSTANT FINAL)
    // How many anime each shelf holds, the featured one counted with "Para ver".
    Q_PROPERTY(int readyCount READ readyCount NOTIFY countChanged)
    Q_PROPERTY(int downloadCount READ downloadCount NOTIFY countChanged)
    // What airs of the followed anime from today to six days on: [{name: "Hoy", isToday, items}],
    // today always there and the other days only with something. An item: slug, title, posterUrl,
    // time, episodeText, slotMinutes, state ("aired", "finale", "late", "upcoming" for the rest of
    // today, or empty), stateLabel once something happened ("Emitido", "Final", "Retrasado") and
    // since, the day a late one was due before today ("viernes").
    Q_PROPERTY(QVariantList agenda READ agenda NOTIFY agendaChanged)
    // Full catalog Monday–Sunday weekly schedule, sorted by (weekday, slotMinutes, title).
    // With a signal of its own: "en 28 min" changes by the minute, and only its page cares.
    Q_PROPERTY(QVariantList weeklySchedule READ weeklySchedule NOTIFY weeklyScheduleChanged)
    Q_PROPERTY(int todayWeekday READ todayWeekday NOTIFY scheduleChanged)
    // The day of the month of each of them, Monday first: 28, 29, 30, 31, 1, 2, 3.
    Q_PROPERTY(QList<int> weekDates READ weekDates NOTIFY scheduleChanged FINAL)
    Q_PROPERTY(bool scheduleStale READ scheduleStale NOTIFY scheduleChanged)
    Q_PROPERTY(bool scheduleLoaded READ scheduleLoaded NOTIFY scheduleChanged)
    // Nothing to show: the first load failed and no copy was saved.
    Q_PROPERTY(bool scheduleFailed READ scheduleFailed NOTIFY scheduleChanged)
    // Why it failed, for the person: "Revisa la conexión."
    Q_PROPERTY(QString scheduleProblem READ scheduleProblem NOTIFY scheduleChanged)
    // When what is on view was brought ("las 10:41", "ayer") while there is no connection.
    Q_PROPERTY(QString scheduleSince READ scheduleSince NOTIFY scheduleChanged)
    Q_PROPERTY(bool scheduleRefreshing READ scheduleRefreshing NOTIFY scheduleRefreshingChanged)
    Q_PROPERTY(QString localTimeText READ localTimeText NOTIFY clockChanged)
    // The local clock in minutes since midnight, to place it among the day's slots.
    Q_PROPERTY(int nowMinutes READ nowMinutes NOTIFY clockChanged)
    // Whether the window is on screen; pauses the clock timer while hidden in tray.
    Q_PROPERTY(bool windowShown READ windowShown WRITE setWindowShown NOTIFY windowShownChanged)

public:
    // Where the user is with an anime, or whether it airs; one at a time. ToWatch is the home's
    // "Para ver": something unwatched is on disk. WatchLater, "Ver más tarde". New values go last:
    // the choice is saved.
    enum class Filter {
        All,
        Watching,
        Airing,
        NotStarted,
        Watched,
        Favorites,
        ToWatch,
        WatchLater
    };
    Q_ENUM(Filter)

    // New values go last: the choice is saved.
    enum class Order { Title, Score, Activity, Seen, Disk, Status, Added };
    Q_ENUM(Order)

    enum Role {
        SlugRole = Qt::UserRole + 1,
        TitleRole,
        PosterRole,
        CaptionRole,
        FreshRole,
        FavoriteRole,
        GroupIdRole,
        IsGroupRole,
        DepthRole,
        ExpandedRole,
        // Something unwatched is on disk: the row reads bright, as Steam's installed games.
        ReadyRole,
        // The download that went wrong, for its line: "Con error · Ep. 5".
        ProblemRole,
        // What tells a row apart from any other, folded or not.
        KeyRole,
        // The line under a poster: what is going on with it ("Descargando · Ep. 5"), what waits
        // to be downloaded or where the user is. `bad`: a download failed.
        LineRole,
        // The same in fewer letters, for where it does not fit; empty when there are none to spare.
        BriefRole,
        BadRole,
        // What the work is, "TV · 2012 · 26 ep.", for where its state is said some other way.
        FactsRole,
        // The user's place says no more than the figures beside it: seen, or not begun.
        PlainRole,
        // As `fresh`, a franchise's whether it is folded or not.
        NewsRole,
        // In numbers, a franchise the sum of its works that pass: "8/12" with how far that is,
        // the episodes on disk with their size ("4 · 1,2 GB"), and whether it airs.
        SeenTextRole,
        SeenRole,
        DiskCountRole,
        DiskTextRole,
        StatusRole,
        // What can be done with it at once: "play", "download", "retry" or nothing, and its name. A
        // franchise's is that of `franchiseNext`.
        ActionRole,
        ActionTextRole,
        // The works of the row: itself, or those of the franchise that pass.
        WorksRole,
        // Of a franchise, the ones behind its poster: [{slug, title, posterUrl, place}], those that
        // follow the one on the poster in its order, as many as a poster can show; `place`, from 1.
        InsideRole,
    };

    LibraryModel(library::LibraryService& library, downloads::DownloadManager& downloads,
                 api::ApiClient& api, QObject* parent = nullptr);

    // Starts following the airing schedule for the "Esta semana" agenda.
    void start();

    [[nodiscard]] Filter filter() const {
        return filter_;
    }
    void setFilter(Filter filter);
    [[nodiscard]] bool onDiskOnly() const {
        return on_disk_only_;
    }
    void setOnDiskOnly(bool on_disk_only);
    [[nodiscard]] bool grouped() const {
        return grouped_;
    }
    [[nodiscard]] const library::LibraryEntry* entryFor(const QString& slug) const;
    [[nodiscard]] const QList<library::FranchiseRecord>& franchises() const {
        return franchises_;
    }
    [[nodiscard]] bool hasGroups() const {
        return has_groups_;
    }
    [[nodiscard]] bool allExpanded() const {
        return all_expanded_;
    }
    [[nodiscard]] QList<int> filterCounts() const;
    [[nodiscard]] int filteredCount() const;
    void setGrouped(bool grouped);
    [[nodiscard]] Order order() const {
        return order_;
    }
    // In its own direction, unless it is the one there is.
    void setOrder(Order order);
    [[nodiscard]] bool reversed() const {
        return reversed_;
    }
    void setReversed(bool reversed);
    [[nodiscard]] bool ascending() const {
        return (order_ == Order::Title || order_ == Order::Status) != reversed_;
    }
    // The heading of a column: by it, and the other way round when it already is.
    Q_INVOKABLE void sortBy(Order order);
    [[nodiscard]] QString search() const {
        return search_;
    }
    void setSearch(const QString& search);
    [[nodiscard]] int total() const {
        return total_;
    }
    [[nodiscard]] int shownCount() const {
        return shown_count_;
    }
    bool archivedOnly() const {
        return archived_only_;
    }
    void setArchivedOnly(bool archived);
    int archivedCount() const {
        return archived_count_;
    }
    QVariantMap franchise() const {
        return franchise_;
    }
    [[nodiscard]] QAbstractItemModel* franchiseWorks() {
        return &franchise_works_;
    }
    QString error() const {
        return error_;
    }
    [[nodiscard]] bool unreadable() const {
        return unreadable_;
    }
    [[nodiscard]] bool unused() const {
        return unused_;
    }
    Q_INVOKABLE void readAgain() {
        reload();
    }
    [[nodiscard]] QAbstractItemModel* posters() {
        return &posters_;
    }
    Q_INVOKABLE int indexOfGroup(qint64 id) const;
    Q_INVOKABLE void toggleGroup(qint64 id);
    Q_INVOKABLE void expandAll();
    Q_INVOKABLE void collapseAll();
    Q_INVOKABLE void openFranchise(qint64 id);
    Q_INVOKABLE qint64 groupAt(int row) const;
    // Both say how it went; what goes to Archivo or comes back from it can be undone.
    Q_INVOKABLE bool archive(const QStringList& slugs, bool archived);
    // Deleted for good, with what they had still to download.
    Q_INVOKABLE bool removePersonal(const QStringList& slugs);
    // What that cancels, to be said before; empty when nothing.
    Q_INVOKABLE QString removalDownloadsText(const QStringList& slugs) const;
    // A work joins a franchise and leaves the one it was in, or leaves it for none, which can be
    // undone.
    Q_INVOKABLE bool setFranchiseMember(qint64 id, const QString& slug, bool included);
    // The works a franchise does not have, by title: {slug, title}.
    Q_INVOKABLE QVariantList memberChoices(qint64 id) const;
    // Empty when none of its works is in the library, or in the Archivo with `archived`.
    Q_INVOKABLE QString franchiseTitle(qint64 id, bool archived) const;
    // What a franchise goes on with, as its page and its row offer it: {slug, action, text}. The
    // first work under way; else the first one not seen after the last one seen, else before it.
    // `action` is that of `Step`. Empty with all of it seen.
    Q_INVOKABLE QVariantMap franchiseNext(qint64 id) const;
    // Each work leaves the franchise it was in.
    Q_INVOKABLE bool createFranchise(const QString& title, const QStringList& slugs);

    // Several works at once. The rows between two, both in, by their `key`; every one shown.
    Q_INVOKABLE QStringList worksBetween(const QString& from, const QString& to) const;
    Q_INVOKABLE QStringList allWorks() const;
    // {title, posterUrl, place} of its longest franchise, to show how one looks; a short one, or
    // none, is filled up with other works that have a cover.
    Q_INVOKABLE QVariantList sampleWorks() const;
    // What they are, as the page shows them (`chosen`, and `animes` alone where that is long), and
    // what can be done with them: `missing`, the unwatched episodes to download, by its name
    // (`downloadText`), and `wholeText` with the watched ones too, empty when they are the same
    // ones; `favorite` and `watchLater` when all of them are, and `title` with a single one.
    Q_INVOKABLE QVariantMap selection(const QStringList& slugs) const;
    Q_INVOKABLE void setFavorite(const QStringList& slugs, bool favorite);
    Q_INVOKABLE void setWatchLater(const QStringList& slugs, bool later);
    Q_INVOKABLE void downloadWorks(const QStringList& slugs, bool watched_too = false);
    // The failed downloads of a work, again.
    Q_INVOKABLE void retryDownloads(const QString& slug);
    // Reverts what was last announced with `undoable` or `quietlyUndoable`.
    Q_INVOKABLE void undo();
    [[nodiscard]] CardModel* readyShelf() {
        return &ready_shelf_;
    }
    [[nodiscard]] CardModel* downloadShelf() {
        return &download_shelf_;
    }
    [[nodiscard]] CardModel* nextShelf() {
        return &next_shelf_;
    }
    // The whole library, the Archivo included.
    [[nodiscard]] const QList<library::LibraryEntry>& entries() const {
        return entries_;
    }
    // Where the user is with it, as its row says it.
    [[nodiscard]] static QString captionOf(const library::LibraryEntry& entry);
    // The works being followed as text, one a line with its link, to share it. Empty without any.
    Q_INVOKABLE QString followedText() const;
    [[nodiscard]] QVariantMap featured() const {
        return featured_;
    }
    [[nodiscard]] int pendingCount() const {
        return pending_count_;
    }
    [[nodiscard]] int readyCount() const {
        return ready_count_;
    }
    [[nodiscard]] int downloadCount() const {
        return download_count_;
    }
    // Asks for every episode of the "Para descargar" shelf, or for those of one anime: on it, or
    // left for later.
    Q_INVOKABLE void downloadPending();
    Q_INVOKABLE void downloadPendingOf(const QString& slug);
    [[nodiscard]] DownloadRequests* requests() {
        return &requests_;
    }
    [[nodiscard]] QVariantList agenda() const {
        return agenda_;
    }
    // "en 2 h", for an airing at `slot_minutes` once it is near; asked again by the minute.
    Q_INVOKABLE static QString nearText(int slot_minutes, int now_minutes);
    [[nodiscard]] QVariantList weeklySchedule() const {
        return weekly_schedule_;
    }
    [[nodiscard]] int todayWeekday() const {
        return today_.dayOfWeek() - 1;
    }
    [[nodiscard]] QList<int> weekDates() const;
    [[nodiscard]] bool scheduleStale() const {
        return schedule_stale_;
    }
    [[nodiscard]] bool scheduleLoaded() const {
        return schedule_loaded_;
    }
    [[nodiscard]] bool scheduleFailed() const {
        return schedule_failed_;
    }
    [[nodiscard]] QString localTimeText() const {
        return local_time_text_;
    }
    [[nodiscard]] QString scheduleProblem() const {
        return schedule_problem_;
    }
    [[nodiscard]] QString scheduleSince() const {
        return schedule_since_;
    }
    [[nodiscard]] bool scheduleRefreshing() const {
        return schedule_refreshing_;
    }
    [[nodiscard]] int nowMinutes() const {
        return now_minutes_;
    }
    // On opening its page: asks again unless it did within the last half minute.
    Q_INVOKABLE void refreshSchedule();
    // "Reintentar": asks now.
    Q_INVOKABLE void retrySchedule();
    // The day and hour of a saved copy, after "Datos de": "las 10:41", "ayer", "hace 3 días".
    [[nodiscard]] static QString since(const QDateTime& at, const QDateTime& now);
    // Why the API gave nothing, for the person.
    [[nodiscard]] static QString reasonOf(const api::ApiError& error);
    // The episode `slug` airs next by the schedule this model holds, as its page states it: none
    // when it is not on it, or late by a copy that cannot tell late from aired.
    [[nodiscard]] std::optional<schedule::Next> nextAiring(const QString& slug) const;
    // What its card in Horario says of a work, to paint its page at once.
    [[nodiscard]] library::AnimeRecord hint(const QString& slug) const;
    [[nodiscard]] bool windowShown() const {
        return window_shown_;
    }
    void setWindowShown(bool shown);
    [[nodiscard]] bool clockActive() const {
        return clock_timer_.isActive();
    }

    Q_INVOKABLE int indexOf(const QString& slug) const;
    // The row that stands for an anime: its own, or its franchise's while that is folded.
    Q_INVOKABLE int rowFor(const QString& slug) const;
    Q_INVOKABLE QString slugAt(int row) const;
    Q_INVOKABLE bool contains(const QString& slug) const;
    // What a work's menu offers, wherever its card is: `inLibrary`, `archived`, `single` (a
    // film), `failed` (some download of it), `episode` (the card's, if it can be downloaded; else
    // -1), `missing`, the unwatched ones the library still needs, `later` and `episodeLater`,
    // whether asking for those leaves them for later, and `next`, the one it goes on with (or -1).
    // In the library also `playText` ("Continuar ep. 5" or "Ver ep. 1", with its episode on disk),
    // `favorite`, `watchLater` and `franchise`, the id of its own or 0.
    Q_INVOKABLE QVariantMap workState(const QString& slug, double episode) const;
    // For a work known by its card alone, `addForLater` without following it. They say how it went
    // (`addedToLibrary`, `message`, and `requests` for a download).
    Q_INVOKABLE void addWork(const QString& slug, const QString& title, const QUrl& poster);
    Q_INVOKABLE void addForLater(const QString& slug, const QString& title, const QUrl& poster);
    Q_INVOKABLE void downloadWork(const QString& slug, const QString& title, const QUrl& poster,
                                  const QList<double>& numbers);
    // What the button of its card does, by `action`: retry what failed, or ask for what it lacks.
    Q_INVOKABLE void act(const QString& slug);
    // Brings to disk the episode a work goes on with, as the button of its franchise says.
    void bring(const library::LibraryEntry& entry);
    // What is between the library and an anime: its franchise, {id, title}. Empty
    // when it has none, when the franchise holds only this series or carries its name.
    Q_INVOKABLE QVariantMap franchiseStep(const QString& slug) const;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

signals:
    void filterChanged();
    void orderChanged();
    void groupsChanged();
    // Its works come under a franchise, or leave: the only change of the rows that views move.
    void aboutToFold();
    void searchChanged();
    void countChanged();
    // Around everything a change does to the rows. A view is only whole after the second: until
    // then it may not have heard yet of the last ones that came or went.
    void rowsAboutToChange();
    void rowsChanged();
    void featuredChanged();
    void agendaChanged();
    void scheduleChanged();
    void weeklyScheduleChanged();
    void scheduleRefreshingChanged();
    void clockChanged();
    void windowShownChanged();
    void archivedOnlyChanged();
    void franchiseChanged();
    void errorChanged();
    void unreadableChanged();
    void unusedChanged();
    // An anime entered or left the library.
    void membershipChanged();
    // For the window's toast: what was asked from a work's menu.
    void addedToLibrary(const QString& slug, const QString& text);
    void message(const QString& text, bool problem);
    // Some entry was read again.
    void entriesChanged();
    // Something that `undo` reverts.
    void undoable(const QString& text);
    // The same of what has a notice of its own.
    void quietlyUndoable(const QString& text);
    // A change that nothing takes back.
    void doneForGood();
    // What `undo` was to take back has been gone on with since: it stays.
    void undoDeclined();

private:
    // Reads the whole list again: works joined or left, franchises changed.
    void reload();
    // Applies what the library announced since the last turn: one work's row and cards each,
    // or the whole list when its shape changed.
    void applyChanges();
    void recount();
    // What each work has in the queue, for the rows that say it.
    struct Transfers {
        QList<double> failed;
        QList<double> running;
        QList<double> waiting;
        QList<double> paused;
        QList<double> held; // left for later
    };
    void readTransfers();
    [[nodiscard]] static QString problemOf(const QList<double>& episodes, bool single = false);
    void rebuildRows(bool force_groups_emit = false);
    void rebuildShelves();
    void tickClock();
    // To the next minute, and never more than half a minute: the hour or its zone may change.
    void startClock();
    void updateClock(const QDateTime& now, bool notify);
    void rebuildSchedule(bool force_emit = false);
    // What a finished work goes on with, and when it was finished.
    struct NextOffer {
        library::StoryWork work;
        QString after; // the title of the finished one
        QDateTime at;
    };
    [[nodiscard]] QList<NextOffer> nextOffers() const;
    void readSequels();
    void updateFeatured(const std::optional<NextOffer>& next);
    void fetchSchedule();
    void rebuildFranchise();
    // Those of the place on view (library or Archivo), the oldest first.
    [[nodiscard]] QList<const library::LibraryEntry*>
    membersOf(const library::FranchiseRecord& group) const;
    [[nodiscard]] static const library::LibraryEntry*
    nextOf(const QList<const library::LibraryEntry*>& members);
    struct Row;
    [[nodiscard]] Row rowOf(const library::LibraryEntry& entry) const;
    [[nodiscard]] std::pair<QString, QString> lineOf(const library::LibraryEntry& entry) const;
    // What a press does with it: a role `ActionRole` and its name.
    [[nodiscard]] std::pair<QString, QString> actionOf(const library::LibraryEntry& entry) const;
    QVariantMap workMap(const library::LibraryEntry& entry) const;
    // What they have in the queue or for later, not downloaded yet.
    [[nodiscard]] QList<downloads::Task> unfinishedOf(const QStringList& slugs) const;
    bool report(const library::Stored<void>& result);
    // Said once it is done, with the way back.
    void announce(const QString& text, std::function<void()> undo);
    // A work not there yet comes in with `act`; `text` says it, and that it is taken back.
    void bringIn(const QString& slug, const QString& text,
                 const std::function<library::Stored<void>()>& act);
    // Does something to each work, kept to be taken back whole; no value when one of them fails.
    std::optional<QList<library::WorkChange>>
    change(const QStringList& slugs,
           const std::function<library::Stored<void>(const QString&)>& act);
    void takeBack(const QList<library::WorkChange>& changes);
    [[nodiscard]] bool filterActive() const {
        return !search_.isEmpty() || filter_ != Filter::All || on_disk_only_;
    }
    [[nodiscard]] bool passes(const library::LibraryEntry& entry) const;
    // On the list now: in the place shown (library or Archivo) and, with a search, named by it
    // (or its franchise is), else let through by the filter.
    [[nodiscard]] bool shown(const library::LibraryEntry& entry, bool franchise_named) const;
    [[nodiscard]] bool named(const QString& title) const;
    [[nodiscard]] const library::FranchiseRecord* franchiseFor(qint64 id) const;
    [[nodiscard]] static QString playText(const library::LibraryEntry& entry);
    [[nodiscard]] static QString readyCaption(const library::LibraryEntry& entry);
    [[nodiscard]] static QString readyBrief(const library::LibraryEntry& entry);
    [[nodiscard]] static QString factsOf(const library::LibraryEntry& entry);
    // 0..1 of the episode it goes on with; -1 when that is not under way.
    [[nodiscard]] static double episodeProgress(const library::LibraryEntry& entry);
    [[nodiscard]] static double progressOf(const library::LibraryEntry& entry);
    [[nodiscard]] static bool started(const library::LibraryEntry& entry);
    [[nodiscard]] static bool following(const library::LibraryEntry& entry);
    [[nodiscard]] static bool toWatch(const library::LibraryEntry& entry);
    [[nodiscard]] QList<double> pendingOf(const library::LibraryEntry& entry) const;
    // What there is to do with the episode a work goes on with, and how it is said.
    struct Step {
        QString action; // play, download, start, resume, retry; busy while it runs or waits
        QString text;
    };
    [[nodiscard]] Step stepOf(const library::LibraryEntry& entry) const;
    // Seen, stored or on its way in some part: what it lacks is the rest.
    [[nodiscard]] bool begun(const library::LibraryEntry& entry) const;
    // Those not on disk nor queued, whether it is followed or not.
    [[nodiscard]] QList<double> missingOf(const library::LibraryEntry& entry) const;
    // What was left for later of it: the unwatched ones, or all where only watched ones were.
    [[nodiscard]] QList<double> heldOf(const library::LibraryEntry& entry) const;
    // What its card and its menu ask for.
    [[nodiscard]] DownloadRequests::Offer offerOf(const library::LibraryEntry& entry) const;
    struct Lacking {
        struct Work {
            const library::LibraryEntry* entry = nullptr;
            QList<double> numbers;
            QList<double> held;
        };
        QList<Work> works;
        int count = 0;
        bool later = false; // asking leaves them for later
        bool seen = false;  // all of them are watched
        QString problem;
    };
    [[nodiscard]] Lacking lackingOf(const QStringList& slugs, bool watched_too) const;
    [[nodiscard]] DownloadRequests::Work askedOf(const library::LibraryEntry& entry,
                                                 const QList<double>& numbers);
    library::Stored<void> joinBy(const library::AnimeRecord& record);
    // What is known of a work: its saved record, its slot in the schedule or its card.
    [[nodiscard]] library::AnimeRecord recordOf(const QString& slug, const QString& title,
                                                const QUrl& poster) const;
    [[nodiscard]] bool unfolded(qint64 id) const;
    // The works of a franchise, by the year each began.
    void inOrder(QList<int>& members) const;
    [[nodiscard]] static QString sortKey(const QString& title);
    [[nodiscard]] static QString distinctTitle(const QString& title, const QString& franchise);

    library::LibraryService& library_;
    downloads::DownloadManager& downloads_;
    api::ApiClient& api_;
    DownloadRequests requests_;
    QList<library::LibraryEntry> entries_;
    QHash<QString, int> entry_index_;
    QHash<QString, Transfers> transfers_; // by anime
    QHash<qint64, int> transfer_stages_;  // where each one was when `transfers_` was read
    library::SequelLinks sequels_;
    struct Row {
        QString slug;
        QString title;
        QUrl posterUrl;
        QString caption;
        bool fresh = false;
        bool favorite = false;
        qint64 group = 0;
        bool isGroup = false;
        int depth = 0;
        bool expanded = false;
        bool ready = false;
        QString problem;
        QString line;
        QString brief;
        bool bad = false;
        QString facts;
        bool plain = false;
        bool news = false;
        int seen = 0;
        int episodes = 0;
        int disk = 0;
        qint64 bytes = 0;
        QString status;
        QString action;
        QString actionText;
        QStringList works;
        QVariantList inside;

        [[nodiscard]] QString key() const {
            return isGroup ? QStringLiteral("g:") + QString::number(group)
                           : QStringLiteral("a:") + slug;
        }
        bool operator==(const Row&) const = default;
    };
    QList<Row> rows_;
    QSortFilterProxyModel posters_;
    std::pair<Order, bool> rows_order_{}; // the one rows_ are in
    QList<library::FranchiseRecord> franchises_;
    QHash<qint64, int> franchise_index_;
    QHash<QString, int> member_franchise_index_;
    QSet<qint64> expanded_;
    QSet<qint64> collapsed_filtered_;
    bool has_groups_ = false;
    bool all_expanded_ = false;
    bool archived_only_ = false;
    int total_ = 0;
    int shown_count_ = 0;
    int archived_count_ = 0;
    qint64 selected_franchise_ = 0;
    QVariantMap franchise_;
    FranchiseWorks franchise_works_;
    QString error_;
    bool unreadable_ = false;
    bool unused_ = false;
    Filter filter_ = Filter::All;
    bool on_disk_only_ = false;
    Filter kept_filter_ = Filter::All; // the library's, while the Archivo is on view
    bool kept_on_disk_only_ = false;
    bool grouped_ = true;
    Order order_ = Order::Title;
    bool reversed_ = false;
    QString search_;
    TitleSearch title_search_;
    QString featured_slug_;
    QVariantMap featured_;
    CardModel ready_shelf_;
    CardModel download_shelf_;
    CardModel next_shelf_;
    int pending_count_ = 0;
    int ready_count_ = 0;
    int download_count_ = 0;
    QVariantList agenda_;
    QVariantList weekly_schedule_;
    QDate today_ = QDate::currentDate();
    QList<api::ScheduleEntry> schedule_;
    bool schedule_stale_ = false;       // refresh failed or server marked schedule stale
    bool schedule_unconfirmed_ = false; // initial cache copy painted while network is in flight
    bool schedule_loaded_ = false;
    bool schedule_failed_ = false;
    bool schedule_offline_ = false;    // the last request did not reach the server
    bool schedule_refreshing_ = false; // a request is on its way
    QDateTime schedule_as_of_;         // when `schedule_` was brought
    QString schedule_since_;
    QString schedule_problem_;
    quint64 schedule_generation_ = 0; // the answer of a later request wins
    QString local_time_text_;
    int now_minutes_ = 0;
    QElapsedTimer schedule_fetch_elapsed_;
    bool window_shown_ = true;
    bool started_ = false;
    QSet<QString> changed_slugs_; // announced since the last turn
    bool reload_pending_ = false; // the list's shape changed since then
    std::function<void()> undo_;  // what was last announced with `undoable`
    QTimer reload_timer_;
    QTimer rebuild_timer_; // a download came or went: what is missing changed
    QTimer franchise_timer_;
    QTimer schedule_timer_;
    QTimer clock_timer_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_LIBRARY_MODEL_H
