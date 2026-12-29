#ifndef ANIMEHUB_APP_EPISODE_MODEL_H
#define ANIMEHUB_APP_EPISODE_MODEL_H

#include "download_requests.h"
#include "downloads/download_types.h"
#include "library/library_types.h"
#include "library/whereabouts.h"

#include <QAbstractListModel>
#include <QSet>
#include <QUrl>
#include <QtQmlIntegration>

#include <functional>

namespace animehub::app {

class EpisodeModel;

// Some rows of the page on view, for a list that draws them its own way: `cards` marks the one
// place where the next episodes go as cards instead.
class EpisodeSpan final : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged FINAL)

public:
    // In a list of rows of the page, the place of the cards.
    static constexpr int kCards = -1;

    explicit EpisodeSpan(const EpisodeModel& source);

    // The rows shown from now on; those that stay keep their delegates.
    void show(const QList<int>& rows);
    // Other episodes altogether.
    void reset(const QList<int>& rows);
    // What the rows `first` to `last` of the page say has changed.
    void refresh(int first, int last);

    // Where an episode is among them, or -1.
    Q_INVOKABLE int rowOf(double number) const;
    // Where the cards go, or -1.
    Q_INVOKABLE int rowOfCards() const {
        return static_cast<int>(rows_.indexOf(kCards));
    }

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

signals:
    void countChanged();

private:
    const EpisodeModel& source_;
    QList<int> rows_;
};

// The episodes of one anime with their watch state and, when there is one, their download. The
// rows are one page of fifty; the selection is kept across pages.
class EpisodeModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int total READ total NOTIFY countChanged)
    Q_PROPERTY(int page READ page WRITE setPage NOTIFY pageChanged)
    Q_PROPERTY(int pageCount READ pageCount NOTIFY pageChanged)
    Q_PROPERTY(QStringList pageLabels READ pageLabels NOTIFY pageChanged)
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY selectionChanged)
    // Of the selected episodes, those that can be downloaded, and what its button says: "Descargar
    // 7 episodios", "Añadir ep. 9 a descargas".
    Q_PROPERTY(int selectedMissing READ selectedMissing NOTIFY selectionChanged)
    Q_PROPERTY(QString downloadText READ downloadText NOTIFY selectionChanged FINAL)
    // Qt::CheckState of the page: none, some or all of its rows selected.
    Q_PROPERTY(int pageSelection READ pageSelection NOTIFY selectionChanged)
    // The page as the anime's own page lists it: the episodes watched before the one to go on
    // with, folded until `showWatched`; the next ones, `cardCount` of them, as the cards of
    // `next`; then the rest. Without an episode to go on with, or on another page, only rows.
    Q_PROPERTY(animehub::app::EpisodeSpan* rows READ rows CONSTANT FINAL)
    Q_PROPERTY(animehub::app::EpisodeSpan* next READ next CONSTANT FINAL)
    Q_PROPERTY(int cardCount READ cardCount WRITE setCardCount NOTIFY arranged FINAL)
    Q_PROPERTY(bool showWatched READ showWatched WRITE setShowWatched NOTIFY arranged FINAL)
    // How many of the page `showWatched` folds.
    Q_PROPERTY(int watchedBefore READ watchedBefore NOTIFY arranged FINAL)

public:
    static constexpr int kPageSize = 50;

    enum Role {
        NumberRole = Qt::UserRole + 1,
        LabelRole,
        TitleRole,
        DateRole,
        ImageRole,
        WatchStateRole,
        ProgressRole,
        FreshRole,
        HasFileRole,
        DownloadStateRole, // by stateKey(), or "later": in Descargas, left for later
        DownloadProgressRole,
        SelectedRole,
        FirstRole,
        // What it stands at, in one line: "Visto · En disco", "Quedan 12 min · En disco", "En
        // cola", "No se pudo descargar · Sin servidores disponibles.", "Sin descargar".
        StandingRole,
        CardsRole, // of an EpisodeSpan: the place of the cards, instead of an episode
    };

    // `requests` says what asking for some of them does; without one, they are downloaded.
    explicit EpisodeModel(const DownloadRequests* requests = nullptr, QObject* parent = nullptr);

    // How many episodes an action takes, as its label names them: "ep. 9", "7 episodios".
    [[nodiscard]] static QString countText(const QList<double>& numbers);

    // A new anime: its list, on the page that holds `shown`, with nothing selected.
    void load(QList<library::EpisodeRecord> episodes, std::optional<double> shown);
    // The same anime again: rows keep their place.
    void setEpisodes(QList<library::EpisodeRecord> episodes);
    void setTask(const downloads::Task& task);
    void setTasks(const QList<downloads::Task>& tasks);
    // The episode to go on with, or none once everything is watched.
    void setNext(std::optional<double> number);

    [[nodiscard]] const QList<library::EpisodeRecord>& episodes() const {
        return episodes_;
    }
    [[nodiscard]] std::optional<library::EpisodeRecord> episode(double number) const;
    [[nodiscard]] std::optional<downloads::Task> task(double number) const;
    // Why the files that are not there are not, by episode; and those of a disk that is not there
    // that would be downloaded to another place.
    void setAbsent(QHash<double, library::FileState> absent, QSet<double> elsewhere);
    // Also on a disk that is not there: it comes back with it.
    [[nodiscard]] bool hasFile(const library::EpisodeRecord& episode) const;
    [[nodiscard]] bool isAway(const library::EpisodeRecord& episode) const;
    // What can be asked for: what has no file, and what is on a disk that is not there and would go
    // to another place.
    [[nodiscard]] bool downloadable(const library::EpisodeRecord& episode) const;
    // What a download of those of `among` asks for: downloadable() and without an unfinished task
    // (not even paused or failed), or left for later.
    [[nodiscard]] DownloadRequests::Offer
    offer(const std::function<bool(const library::EpisodeRecord&)>& among) const;
    [[nodiscard]] DownloadRequests::Offer selectedOffer() const;
    [[nodiscard]] int rowOf(double number) const;

    [[nodiscard]] int total() const {
        return static_cast<int>(episodes_.size());
    }
    [[nodiscard]] int page() const {
        return page_;
    }
    void setPage(int page);
    [[nodiscard]] int pageCount() const;
    [[nodiscard]] QStringList pageLabels() const;

    [[nodiscard]] int selectedCount() const {
        return static_cast<int>(selected_.size());
    }
    [[nodiscard]] int selectedMissing() const;
    [[nodiscard]] QString downloadText() const;
    [[nodiscard]] int pageSelection() const;
    // The selected episodes in list order.
    Q_INVOKABLE [[nodiscard]] QList<double> selection() const;
    // Flips one episode; with `extend`, selects every episode from the last one flipped.
    Q_INVOKABLE void toggle(double number, bool extend);
    Q_INVOKABLE void selectPage(bool selected);
    Q_INVOKABLE void selectAll();
    Q_INVOKABLE void clearSelection();
    // Brings an episode among the rows or the cards: its page, and the watched ones unfolded if it
    // is one of them. False when there is no such episode.
    Q_INVOKABLE bool reveal(double number);
    // The first episode shown, as a row or as a card, from `number` on: that one while it is there,
    // else the one that comes after it, or the last. -1 when none is.
    Q_INVOKABLE double shownFrom(double number) const;
    // What dragging an episode out takes: its file, or those of the whole selection when it is
    // one of them.
    Q_INVOKABLE QList<QUrl> files(double number) const;

    [[nodiscard]] EpisodeSpan* rows() {
        return &rows_;
    }
    [[nodiscard]] EpisodeSpan* next() {
        return &next_;
    }
    [[nodiscard]] int cardCount() const {
        return card_count_;
    }
    void setCardCount(int count);
    [[nodiscard]] bool showWatched() const {
        return show_watched_;
    }
    void setShowWatched(bool show);
    [[nodiscard]] int watchedBefore() const {
        return watched_before_;
    }

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

signals:
    void countChanged();
    void pageChanged();
    void selectionChanged();
    void arranged();

private:
    [[nodiscard]] int first() const {
        return page_ * kPageSize;
    }
    [[nodiscard]] static int rowsOn(qsizetype size, int page);
    [[nodiscard]] int indexOf(double number) const;
    void refresh(double number);
    void refreshPage();
    // Which rows go where; `afresh` when they are not the episodes that were there.
    void arrange(bool afresh);
    [[nodiscard]] QString standing(const library::EpisodeRecord& episode) const;

    QList<library::EpisodeRecord> episodes_;
    QHash<double, downloads::Task> tasks_;
    const DownloadRequests* requests_;
    QHash<double, library::FileState> absent_;
    QSet<double> elsewhere_;
    QSet<double> selected_;
    std::optional<double> anchor_;
    int page_ = 0;
    std::optional<double> next_number_;
    int card_count_ = 0;
    bool show_watched_ = false;
    int watched_before_ = 0;
    EpisodeSpan rows_;
    EpisodeSpan next_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_EPISODE_MODEL_H
