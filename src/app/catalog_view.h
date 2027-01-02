#ifndef ANIMEHUB_APP_CATALOG_VIEW_H
#define ANIMEHUB_APP_CATALOG_VIEW_H

#include "api/api_client.h"
#include "card_model.h"
#include "library/library_types.h"
#include "library_model.h"

#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <QtQmlIntegration>

namespace animehub::app {

// The catalog's cards also say whether the anime is in the library, for the mark on the poster.
class CatalogCards final : public CardModel {
public:
    enum Role {
        OwnedRole = CardModel::ActionTextRole + 1,
    };

    explicit CatalogCards(const LibraryModel& library, QObject* parent = nullptr)
        : CardModel(parent), library_(library) {}

    // The library gained or lost an anime: every mark is looked at again.
    void refreshOwned();

    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

private:
    const LibraryModel& library_;
};

// The Catalog page: the episodes AnimeHub added last, and search, filters and an order over
// the whole catalog.
class CatalogView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY queryChanged)
    Q_PROPERTY(int status READ status WRITE setStatus NOTIFY queryChanged)
    Q_PROPERTY(QString genre READ genre WRITE setGenre NOTIFY queryChanged)
    // The slugs of the formats asked for: any of them, or all when there is none.
    Q_PROPERTY(QStringList formats READ formats NOTIFY queryChanged FINAL)
    // The years asked for; the catalog's own first and last while they are not narrowed.
    Q_PROPERTY(int fromYear READ fromYear NOTIFY queryChanged FINAL)
    Q_PROPERTY(int toYear READ toYear NOTIFY queryChanged FINAL)
    // Only the whole catalog follows it; the recent episodes keep theirs. Until one is chosen, what
    // was added last goes first, and in a search, what is best known.
    Q_PROPERTY(int order READ order WRITE setOrder NOTIFY queryChanged)
    // A search or a filter narrows the catalog: the recent episodes give way to the results.
    Q_PROPERTY(bool browsing READ browsing NOTIFY queryChanged)
    // Something other than the search narrows it.
    Q_PROPERTY(bool filtered READ filtered NOTIFY queryChanged FINAL)
    // What there is to filter by: {slug, name}, and the years of what is in the catalog.
    Q_PROPERTY(QVariantList genres READ genres NOTIFY choicesChanged)
    Q_PROPERTY(QVariantList allFormats READ allFormats NOTIFY choicesChanged FINAL)
    Q_PROPERTY(int firstYear READ firstYear NOTIFY choicesChanged FINAL)
    Q_PROPERTY(int lastYear READ lastYear NOTIFY choicesChanged FINAL)
    Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
    // A new search or filter is on its way, or failed: the results on view are the previous ones.
    Q_PROPERTY(bool refreshing READ refreshing NOTIFY stateChanged)
    Q_PROPERTY(int total READ total NOTIFY stateChanged)
    // The source stops counting at 1000 matches: `total` is then a lower bound.
    Q_PROPERTY(bool capped READ capped NOTIFY stateChanged)
    // Why the last page did not come: "Revisa la conexión."
    Q_PROPERTY(QString problem READ problem NOTIFY stateChanged)
    // The problem came with a later page: it belongs where the list stops, not above it.
    Q_PROPERTY(bool problemBelow READ problemBelow NOTIFY stateChanged)
    // When what is on view was saved ("las 10:41", "ayer") while there is no connection.
    Q_PROPERTY(QString since READ since NOTIFY stateChanged)
    // It was saved too, but there is connection: AnimeHub's server did not answer well.
    Q_PROPERTY(bool stale READ stale NOTIFY stateChanged)
    // The recent episodes have not arrived yet.
    Q_PROPERTY(bool homeLoading READ homeLoading NOTIFY stateChanged)
    Q_PROPERTY(animehub::app::CardModel* results READ results CONSTANT FINAL)
    Q_PROPERTY(animehub::app::CardModel* recentEpisodes READ recentEpisodes CONSTANT FINAL)

public:
    // `library` marks the cards of anime already in it.
    CatalogView(api::ApiClient& api, const LibraryModel& library, QObject* parent = nullptr);

    [[nodiscard]] QString search() const {
        return query_.search;
    }
    void setSearch(const QString& search);
    [[nodiscard]] int status() const;
    void setStatus(int status);
    [[nodiscard]] QString genre() const;
    void setGenre(const QString& genre);
    [[nodiscard]] QStringList formats() const {
        return query_.categories;
    }
    Q_INVOKABLE void setFormat(const QString& slug, bool wanted);
    [[nodiscard]] int fromYear() const {
        return query_.minYear.value_or(first_year_);
    }
    [[nodiscard]] int toYear() const {
        return query_.maxYear.value_or(last_year_);
    }
    // In any order.
    Q_INVOKABLE void setYears(int from, int to);
    [[nodiscard]] int order() const {
        return static_cast<int>(query_.order);
    }
    void setOrder(int order);
    [[nodiscard]] bool browsing() const;
    [[nodiscard]] bool filtered() const;
    [[nodiscard]] QVariantList genres() const {
        return genres_;
    }
    [[nodiscard]] QVariantList allFormats() const {
        return formats_;
    }
    [[nodiscard]] int firstYear() const {
        return first_year_;
    }
    [[nodiscard]] int lastYear() const {
        return last_year_;
    }
    [[nodiscard]] bool loading() const {
        return loading_;
    }
    [[nodiscard]] bool refreshing() const {
        return refreshing_;
    }
    [[nodiscard]] bool hasMore() const {
        return page_ < total_pages_;
    }
    [[nodiscard]] int total() const {
        return total_;
    }
    [[nodiscard]] bool capped() const {
        return capped_;
    }
    [[nodiscard]] QString problem() const {
        return problem_;
    }
    [[nodiscard]] bool problemBelow() const {
        return problem_below_;
    }
    [[nodiscard]] QString since() const;
    [[nodiscard]] bool stale() const {
        return saved_at_.isValid() && !offline_;
    }
    [[nodiscard]] bool homeLoading() const {
        return home_loading_;
    }
    [[nodiscard]] CardModel* results() {
        return &results_;
    }
    [[nodiscard]] CardModel* recentEpisodes() {
        return &recent_episodes_;
    }

    // What a card already knows of an anime, to paint its page at once.
    [[nodiscard]] library::AnimeRecord hint(const QString& slug) const;
    // Whether what was seen of it here is a film's card.
    Q_INVOKABLE bool isFilm(const QString& slug) const;

    // How long ago, cut down: "ahora", "hace 29 min", "hace 3 h", "ayer", "hace 4 días", "2 oct".
    [[nodiscard]] static QString ago(const QDateTime& when, const QDateTime& now);
    // A card's line: "TV · 2026"; a recent episode's, "Ep. 4 · hace 3 h".
    [[nodiscard]] static QString captionOf(const api::AnimeSummary& anime);
    [[nodiscard]] static QString captionOf(const api::Episode& episode, const QDateTime& now);

    // While nobody sees the window, the words that age wait; they are put right as it comes back.
    void setWindowShown(bool shown);
    [[nodiscard]] bool clockActive() const {
        return clock_.isActive();
    }

    Q_INVOKABLE void start();
    Q_INVOKABLE void loadMore();
    Q_INVOKABLE void reload();
    // The search stays.
    Q_INVOKABLE void clearFilters();
    // The whole catalog searched for `text`, without the filters.
    Q_INVOKABLE void searchFor(const QString& text);
    // The whole catalog of a genre, without the search and the other filters.
    Q_INVOKABLE void showGenre(const QString& slug);

signals:
    void queryChanged();
    void choicesChanged();
    void stateChanged();
    // The results start over, for another question or the same one: the page goes to their start.
    void resultsReplaced();

private:
    void fetchHome();
    void showRecent();
    void followClock();
    void fetch(int page);
    void remember(const api::AnimeSummary& anime);
    void dropFilters();
    void setText(const QString& search);
    [[nodiscard]] api::CatalogOrder defaultOrder() const;
    void readChoices(const api::CatalogPage& page);
    // The results on view are this query's; a space more in the search changes nothing.
    [[nodiscard]] bool upToDate() const;

    api::ApiClient& api_;
    api::CatalogQuery query_;
    std::optional<api::CatalogOrder> chosen_order_; // by hand
    std::optional<api::CatalogQuery> shown_;        // whose results are on view
    QVariantList genres_;
    QVariantList formats_;
    int first_year_ = 0;
    int last_year_ = 0;
    CatalogCards results_;
    CatalogCards recent_episodes_;
    QList<api::RecentEpisode> recent_;
    QHash<QString, api::AnimeSummary> known_;
    QTimer debounce_;
    // The recent episodes say how long ago they came out: their words age with the clock.
    QTimer clock_;
    bool window_shown_ = true;
    int page_ = 0;
    int total_pages_ = 0;
    int total_ = 0;
    bool capped_ = false;
    bool loading_ = false;
    bool refreshing_ = false;
    bool started_ = false;
    bool home_loading_ = false;
    bool home_failed_ = false;
    QString problem_;
    bool problem_below_ = false;
    QDateTime saved_at_;   // of the oldest page on view that came from the cache
    bool offline_ = false; // and one of them for want of connection
    quint64 generation_ = 0;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_CATALOG_VIEW_H
