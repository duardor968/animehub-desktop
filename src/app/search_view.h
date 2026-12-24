#ifndef ANIMEHUB_APP_SEARCH_VIEW_H
#define ANIMEHUB_APP_SEARCH_VIEW_H

#include "api/api_client.h"
#include "library/library_types.h"
#include "library_model.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QHash>
#include <QTimer>
#include <QUrl>
#include <QtQmlIntegration>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace animehub::app {

// Search over everything (Ctrl+K): the library, the catalog, and the app's pages and actions, in
// one list. The library and the actions answer at once; the catalog, once typing stops. What
// arrives late never changes which row is current, nor moves one the user is on.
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
        SectionRole = Qt::UserRole + 1, // "Mejor resultado", "Biblioteca", "Catálogo", "Acciones"
        KindRole,                       // "work" or "action"
        IdRole,                         // the anime's slug, or the action's id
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

    // `queue_action`: what "queue.toggle" does now, as the queue's button says it. `integrations`:
    // whether Ajustes has Integraciones, which is not there without the identifiers of any service.
    SearchView(api::ApiClient& api, const LibraryModel& library,
               std::function<QString()> queue_action, std::function<bool()> integrations,
               QObject* parent = nullptr);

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
    // An action was chosen, by id: "page.library", "page.catalog", "page.schedule",
    // "page.downloads", "page.storage", "page.history", "page.statistics", "page.year",
    // "filter.towatch", "filter.watchlater", "filter.archive", "settings." with the category of
    // Ajustes, "queue.toggle", which carries the title it was chosen by, "downloads.folder", and
    // "catalog.search", which carries the text to search the Catálogo for.
    void actionRequested(const QString& id, const QString& text);

private:
    friend struct RowReconcile;

    enum class Section { Best, Recent, Library, Catalog, Actions };
    struct Row {
        Section section = Section::Actions;
        QString id;
        QString title;
        QString detail;
        QUrl posterUrl;
        bool action = false;
        bool owned = false;
        bool operator==(const Row&) const = default;
    };
    // A title ready to compare: no accents, case or punctuation.
    struct Name {
        QString text;       // its words, one space apart
        QString compact;    // without the spaces
        QStringList tokens; // its words
    };
    struct Work {
        int entry = 0; // of LibraryModel::entries()
        Name title;
        Name alternative;
    };
    struct Answer {
        QList<api::AnimeSummary> works;
        QDateTime at;
    };

    [[nodiscard]] static Name nameOf(const QString& text);
    // How well a name answers `asked`, 0 for not at all; `loose` forgives typos.
    [[nodiscard]] static int score(const Name& asked, const Name& name, bool loose);
    void readTitles();
    [[nodiscard]] QList<Row> libraryRows(const Name& asked);
    [[nodiscard]] QList<Row> recentRows() const;
    [[nodiscard]] QList<Row> actionRows(const Name& asked) const;
    [[nodiscard]] QList<Action> actions() const;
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
    std::function<bool()> integrations_;
    QString query_;
    QList<Row> rows_;
    int current_ = -1;
    bool touched_ = false; // the user moved to a row
    int pointed_ = -1;     // the row under the pointer, once it moved
    bool searching_ = false;
    QString problem_;
    QList<Work> works_;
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
