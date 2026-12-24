#ifndef ANIMEHUB_APP_HISTORY_VIEW_H
#define ANIMEHUB_APP_HISTORY_VIEW_H

#include "library/library_service.h"

#include <QAbstractListModel>
#include <QDate>
#include <QTimer>
#include <QtQmlIntegration>

#include <optional>
#include <utility>

namespace animehub::app {

// Says when the local day changes under a page that is open: midnight, another time zone. While
// nobody sees the window it waits, and says it as the window comes back.
class DayWatch final : public QObject {
    Q_OBJECT

public:
    explicit DayWatch(QObject* parent = nullptr);
    void setActive(bool active);
    void setWindowShown(bool shown);
    [[nodiscard]] bool watching() const {
        return timer_.isActive();
    }

signals:
    void changed();

private:
    void look(bool announce);
    void follow();

    QTimer timer_;
    bool active_ = false;
    bool window_shown_ = true;
    QDate day_;
    int offset_ = 0;
};

// The history, newest first: what was played, one line per episode and sitting, and what was
// marked as watched, one line for what was marked at once. `day` heads each run of lines. The
// view asks for more as it scrolls. Of all, or of one anime (its page has one of these).
// Removing from it never changes what is watched.
class HistoryView final : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    // On view: only then is it read, and kept up to date.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged FINAL)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged FINAL)
    // Read, and there is nothing.
    Q_PROPERTY(bool empty READ empty NOTIFY countChanged FINAL)
    Q_PROPERTY(QString emptyText READ emptyText CONSTANT FINAL)
    // "5 h 12 min · última vez: ayer"; empty for the whole history, or without playbacks.
    Q_PROPERTY(QString summary READ summary NOTIFY summaryChanged FINAL)
    // What is asked before clear().
    Q_PROPERTY(QString clearQuestion READ clearQuestion CONSTANT FINAL)
    Q_PROPERTY(QString clearDetail READ clearDetail CONSTANT FINAL)

public:
    enum Role {
        SlugRole = Qt::UserRole + 1,
        TitleRole,
        PosterRole,
        // "Episodio 3", "Película", "12 episodios marcados como vistos".
        TextRole,
        // "24 min", "8 min · sin terminar", "Episodios 1 a 12"; may be empty.
        DetailRole,
        TimeRole, // "22:15", when it ended
        DayRole,
        MarkedRole,   // by hand, instead of played
        FinishedRole, // seen to the end
        EpisodeRole,  // its number; < 0 when it is several
    };

    explicit HistoryView(library::LibraryService& library, QObject* parent = nullptr);

    [[nodiscard]] bool active() const {
        return active_;
    }
    void setActive(bool active);
    [[nodiscard]] DayWatch& day() {
        return day_;
    }
    // The anime it is about; empty, all of them.
    void setSlug(const QString& slug);
    [[nodiscard]] bool empty() const {
        return read_ && lines_.isEmpty() && !next_;
    }
    [[nodiscard]] static QString emptyText();
    [[nodiscard]] QString summary() const {
        return summary_;
    }
    [[nodiscard]] static QString clearQuestion();
    [[nodiscard]] static QString clearDetail();

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;
    [[nodiscard]] bool canFetchMore(const QModelIndex& parent) const override;
    void fetchMore(const QModelIndex& parent) override;

    // Reads all that is left, for its end: wholeRead() once it is there.
    Q_INVOKABLE void readWhole();
    Q_INVOKABLE void remove(int row);
    // The whole history, whatever this one shows; the page asks first (clearQuestion).
    Q_INVOKABLE void clear();
    // Reverts what was last announced with `undoable`.
    Q_INVOKABLE void undo();

signals:
    void activeChanged();
    void countChanged();
    void summaryChanged();
    void wholeRead();
    // undo() brought back a line, or all of them, from this row on.
    void lineRestored(int row);
    void undoable(const QString& text);
    // Not while another change is being written.
    void undoDeclined();
    void message(const QString& text, bool problem);

private:
    void changed(const QString& slug);
    void reload();
    // What a new reading changes: a stretch of lines, and others one by one.
    struct Change {
        qsizetype head = 0; // the lines before it stay
        qsizetype gone = 0;
        QList<library::HistoryLine> added;
        QList<std::pair<int, library::HistoryLine>> changed; // by their row afterwards
        std::optional<qint64> next;
    };
    static Change changeOf(const QList<library::HistoryLine>& now, library::HistoryPage page);
    void read(storage::Stored<Change> change);
    void show(Change change);
    void readSummary();
    void removed(const storage::Stored<int>& removal, const QString& text);
    void report(const storage::StorageError& error);
    [[nodiscard]] QString textOf(const library::HistoryLine& line) const;
    [[nodiscard]] QString detailOf(const library::HistoryLine& line) const;

    library::LibraryService& library_;
    QString slug_;
    QList<library::HistoryLine> lines_;
    std::optional<qint64> next_;
    QString summary_;
    QDate today_;
    int removal_ = 0;       // what undo() brings back
    qint64 removed_ = 0;    // its line, by its oldest viewing; 0 when it was all of them
    qint64 removed_at_ = 0; // when that line started
    // What the next reading is for: all that is left, and what undo() brought back.
    bool whole_ = false;
    bool restored_ = false;
    // One reading at a time; what it was asked of may not be what is on view when it answers.
    bool reading_ = false;
    bool stale_ = false;
    bool writing_ = false; // clear() or undo(), and what is read meanwhile is from before
    bool active_ = false;
    bool read_ = false;
    QTimer reload_timer_;
    DayWatch day_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_HISTORY_VIEW_H
