#ifndef ANIMEHUB_APP_SEARCH_VIEW_H
#define ANIMEHUB_APP_SEARCH_VIEW_H

#include "api/api_client.h"
#include "library/library_types.h"
#include "library_model.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QHash>
#include <QMap>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace animehub::app {

// Search over everything (Ctrl+K): the library, its franchises and filters, the catalog, and the
// app's pages and actions, in one list. All but the catalog answer at once; the catalog, once
// typing stops. What arrives late never changes which row is current, nor moves one the user is on.
//
// The shell calls open() as it shows the list, binds the text to `query`, the current row to
// `current` (moveCurrent() for the arrows, touch() as the pointer moves over the rows) and
// activate() to Intro or a click.
class SearchView final : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    // The row Intro acts on; -1 without rows.
    Q_PROPERTY(int current READ current WRITE setCurrent NOTIFY currentChanged)
    // The catalog's answer to `query` is on its way.
    Q_PROPERTY(bool searching READ searching NOTIFY stateChanged)
    // Why the catalog is not in the list: "Sin conexión: solo se busca en tu biblioteca.".
    Q_PROPERTY(QString problem READ problem NOTIFY stateChanged)
    // Nothing has this name, and nothing is on its way, or what is on its way failed before: "No
    // hay resultados de «…»".
    Q_PROPERTY(QString emptyText READ emptyText NOTIFY stateChanged)

public:
    enum Role {
        // "Mejor resultado", "Biblioteca", "Catálogo", "Páginas", "Filtros", "Acciones"
        SectionRole = Qt::UserRole + 1,
        KindRole, // "work", "franchise" or "action"
        IdRole,   // the anime's slug, the franchise's number or the action's id
        TitleRole,
        DetailRole, // where the user is with it, its other title, or "TV · 2026"
        PosterRole,
        OwnedRole, // in the library
    };

    // What the app does besides showing an anime. `words`: other names people look for it by.
    struct Action {
        QString id;
        QString title;
        QString words;
    };

    // `queue_action`: what "queue.toggle" does now, as the queue's button says it. `anilist`:
    // whether Ajustes has AniList, which is not there without AnimeHub's identifier on it.
    // `genres`: those of the catalog, [{slug, name}], none until it has been on view.
    SearchView(api::ApiClient& api, const LibraryModel& library,
               std::function<QString()> queue_action, std::function<bool()> anilist,
               std::function<QVariantList()> genres, QObject* parent = nullptr);

    [[nodiscard]] QString query() const {
        return query_;
    }
    void setQuery(const QString& query);
    [[nodiscard]] int current() const {
        return current_;
    }
    void setCurrent(int row);
    [[nodiscard]] bool searching() const {
        return searching_;
    }
    [[nodiscard]] QString problem() const {
        return problem_;
    }
    [[nodiscard]] QString emptyText() const;
    // What a result of the catalog already knows of an anime, to paint its page at once.
    [[nodiscard]] library::AnimeRecord hint(const QString& slug) const;

    // Starts over, with what was last watched and the pages.
    Q_INVOKABLE void open();
    // Up or down, around the ends.
    Q_INVOKABLE void moveCurrent(int by);
    // The pointer moved to `row`, or left the list (-1): what comes from the catalog goes below it.
    Q_INVOKABLE void touch(int row) {
        pointed_ = row;
    }
    Q_INVOKABLE void activate(int row);
    // Asks the catalog again, after a `problem`.
    Q_INVOKABLE void retry();
    // The queue changed: its row says what it does now.
    Q_INVOKABLE void nameQueue();

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

signals:
    void queryChanged();
    void countChanged();
    // Around everything a change does to the rows. As they come and go a view moves its own current
    // row, which may be another than `current` by the end, and is only whole after the second:
    // there it takes `current` again. `anew`: they are for another text, and start from the top.
    void rowsAboutToChange();
    void rowsChanged(bool anew);
    void currentChanged();
    void stateChanged();
    // An anime was chosen: its page opens in the library or in the catalog.
    void workRequested(const QString& slug, bool owned);
    // A franchise was chosen: its page opens in the library.
    void franchiseRequested(qint64 id);
    // An action was chosen, by id: "page.library", "page.catalog", "page.schedule",
    // "page.downloads", "page.storage", "page.history", "page.statistics", "page.year",
    // "filter." with one of the library ("watching", "airing", "notstarted", "watched",
    // "favorites", "towatch", "watchlater", "ondisk", "archive"), "genre." with its slug in the
    // Catálogo, "settings." with the category of Ajustes, "queue.toggle", which carries the title
    // it was chosen by, "downloads.folder", and "catalog.search", which carries the text to search
    // the Catálogo for. "page.statistics" carries the period it was asked for by: "week", "month",
    // "year" or none.
    void actionRequested(const QString& id, const QString& text);

private:
    friend struct RowReconcile;

    enum class Section { Best, Recent, Library, Catalog, Pages, Filters, Actions };
    enum class Kind { Work, Franchise, Action };
    struct Row {
        Section section = Section::Actions;
        QString id;
        QString title;
        QString detail;
        QUrl posterUrl;
        Kind kind = Kind::Work;
        bool owned = false;
        bool operator==(const Row&) const = default;
        // Among all the rows: a franchise and an anime may have the same id.
        [[nodiscard]] QString key() const {
            return QString::number(static_cast<int>(kind)) + u':' + id;
        }
    };
    // A title ready to compare: no accents, case or punctuation.
    struct Name {
        QString text;           // its words, one space apart
        QString compact;        // without the spaces
        QStringList tokens;     // its words
        QList<quint64> letters; // those of each word, a bit for each
    };
    // An Action, or a genre of the Catálogo, ready to compare.
    struct Choice {
        QString id;
        QString title;
        Name name;
        Name words;
    };
    struct Work {
        int entry = 0; // of LibraryModel::entries()
        Name title;
        Name alternative;
    };
    struct Franchise {
        qint64 id = 0;
        QString title;
        Name name;
        QUrl posterUrl;
        QStringList works; // of the library, not of the Archivo
    };
    struct Answer {
        QList<api::AnimeSummary> works;
        QDateTime at;
    };

    [[nodiscard]] static Name nameOf(const QString& text);
    // What a longer name takes off its score.
    [[nodiscard]] static int lengthOf(const Name& name);
    // How well a name answers `asked` as it is written, 0 for not at all.
    [[nodiscard]] static int score(const Name& asked, const Name& name);
    // The same with its typos forgiven, for one that does not answer it otherwise.
    [[nodiscard]] static int looseScore(const Name& asked, const Name& name);
    void readTitles();
    [[nodiscard]] QList<Row> libraryRows(const Name& asked);
    [[nodiscard]] QList<Row> recentRows() const;
    // Where a section takes one more: after its last row, or after all.
    [[nodiscard]] static qsizetype endOf(const QList<Row>& rows, Section section);
    [[nodiscard]] QList<Row> actionRows(const Name& asked);
    [[nodiscard]] static QList<Action> actions();
    [[nodiscard]] static QString periodIn(const Name& asked);
    // `genres_` again, if there is anything new in them.
    void readGenres();
    [[nodiscard]] Row rowOf(const library::LibraryEntry& entry, Section section) const;
    [[nodiscard]] Row rowOf(const api::AnimeSummary& anime) const;
    // Every row for the query, with these works of the catalog.
    [[nodiscard]] QList<Row> compose(const QList<api::AnimeSummary>& works);
    // The catalog answered: its works go in without moving the row the user is on, nor the one
    // under the pointer.
    void merge(const QList<api::AnimeSummary>& works);
    // The rows for another text, from the first.
    void startWith(const QList<Row>& rows);
    void setRows(const QList<Row>& rows, int current, bool anew = false);
    void askCatalog();
    void receive(const QString& asked, const api::Result<QList<api::AnimeSummary>>& result);

    api::ApiClient& api_;
    const LibraryModel& library_;
    std::function<QString()> queue_action_;
    std::function<bool()> anilist_;
    std::function<QVariantList()> catalog_genres_;
    QString query_;
    QList<Row> rows_;
    int current_ = -1;
    bool touched_ = false; // the user moved to a row
    int pointed_ = -1;     // the row under the pointer, once it moved
    bool searching_ = false;
    QString problem_;
    QList<Work> works_;
    QList<Franchise> franchises_;
    QList<Choice> actions_;
    QMap<QString, QString> library_genres_; // by slug
    QVariantList known_genres_;             // the catalog's, in `genres_`
    // Those of the library's works, and of the catalog once it has been on view.
    QList<Choice> genres_;
    bool genres_stale_ = true;
    bool index_stale_ = true;
    QHash<QString, Answer> answers_;
    QList<api::AnimeSummary> shown_works_; // the catalog's, for the text before this one
    QHash<QString, api::AnimeSummary> known_;
    QTimer debounce_;
    std::unique_ptr<QObject> request_; // gone, its request is cancelled
    QDateTime paused_until_;           // the API asked to wait
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_SEARCH_VIEW_H
