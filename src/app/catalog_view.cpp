#include "catalog_view.h"

#include "display.h"

#include <QSet>
#include <QVariantMap>

#include <algorithm>

namespace animehub::app {
namespace {

// The API's own, until it says which years it has.
constexpr int kFirstYear = 1900;
constexpr auto kClockInterval = std::chrono::minutes(1);

QVariantList choicesOf(const QList<api::Category>& categories) {
    QVariantList choices;
    for (const auto& category : categories) {
        choices.append(QVariantMap{{QStringLiteral("slug"), category.slug},
                                   {QStringLiteral("name"), category.name}});
    }
    return choices;
}

} // namespace

void CatalogCards::refreshOwned() {
    if (rowCount() > 0) {
        emit dataChanged(index(0), index(rowCount() - 1), {OwnedRole});
    }
}

QVariant CatalogCards::data(const QModelIndex& index, int role) const {
    if (role == OwnedRole) {
        return index.isValid() && index.row() < rowCount() &&
               library_.contains(cards().at(index.row()).slug);
    }
    return CardModel::data(index, role);
}

QHash<int, QByteArray> CatalogCards::roleNames() const {
    auto names = CardModel::roleNames();
    names.insert(OwnedRole, "owned");
    return names;
}

CatalogView::CatalogView(api::ApiClient& api, const LibraryModel& library, QObject* parent)
    : QObject(parent), api_(api), first_year_(kFirstYear), last_year_(QDate::currentDate().year()),
      results_(library), recent_episodes_(library) {
    query_.order = defaultOrder();
    debounce_.setSingleShot(true);
    debounce_.setInterval(350);
    connect(&debounce_, &QTimer::timeout, this, [this] {
        if (!upToDate()) {
            reload();
            return;
        }
        // Typed back to what is on view: nothing to ask.
        loading_ = false;
        refreshing_ = false;
        emit stateChanged();
    });
    clock_.setInterval(kClockInterval);
    connect(&clock_, &QTimer::timeout, this, &CatalogView::showRecent);
    connect(&library, &LibraryModel::membershipChanged, this, [this] {
        results_.refreshOwned();
        recent_episodes_.refreshOwned();
    });
}

QString CatalogView::ago(const QDateTime& when, const QDateTime& now) {
    const auto seconds = when.secsTo(now);
    if (seconds < 60) {
        return QStringLiteral("ahora");
    }
    if (seconds < 3600) {
        return QStringLiteral("hace %1 min").arg(seconds / 60);
    }
    if (seconds < 24 * 3600) {
        return QStringLiteral("hace %1 h").arg(seconds / 3600);
    }
    const auto date = when.toLocalTime().date();
    const auto today = now.toLocalTime().date();
    const auto days = date.daysTo(today);
    if (days <= 1) {
        return QStringLiteral("ayer");
    }
    if (days < 7) {
        return QStringLiteral("hace %1 días").arg(days);
    }
    return display::date(when, today);
}

QString CatalogView::captionOf(const api::AnimeSummary& anime) {
    QStringList parts;
    if (anime.category) {
        // "TV Anime": everything here is anime.
        auto name = anime.category->name;
        if (name.endsWith(QStringLiteral(" Anime"))) {
            name.chop(6);
        }
        parts.append(name);
    }
    if (anime.startDate.isValid()) {
        parts.append(QString::number(anime.startDate.year()));
    }
    return parts.join(QStringLiteral(" · "));
}

QString CatalogView::captionOf(const api::Episode& episode, const QDateTime& now) {
    const auto number = display::shortEpisode(episode.number);
    return episode.publishedAt.isValid()
               ? number + QStringLiteral(" · ") + ago(episode.publishedAt, now)
               : number;
}

void CatalogView::remember(const api::AnimeSummary& anime) {
    known_.insert(anime.slug, anime);
}

library::AnimeRecord CatalogView::hint(const QString& slug) const {
    const auto it = known_.find(slug);
    if (it == known_.end()) {
        library::AnimeRecord record;
        record.slug = slug;
        return record;
    }
    return library::snapshotOf(*it);
}

bool CatalogView::isFilm(const QString& slug) const {
    return hint(slug).category == u"Película";
}

void CatalogView::start() {
    if (started_) {
        // Back on the page: how long ago the episodes came out has moved on.
        showRecent();
        return;
    }
    started_ = true;
    fetchHome();
    reload();
}

void CatalogView::fetchHome() {
    home_loading_ = true;
    home_failed_ = false;
    emit stateChanged();
    api_.home(this, [this](const api::Result<api::Home>& home) {
        home_loading_ = false;
        if (!home) {
            // The shelf stays away; the catalog below says whether the connection is the reason.
            home_failed_ = true;
            emit stateChanged();
            return;
        }
        recent_ = home->value.recentEpisodes;
        for (const auto& recent : recent_) {
            remember(recent.anime);
        }
        showRecent();
        followClock();
        emit stateChanged();
    });
}

void CatalogView::followClock() {
    if (window_shown_ && !recent_.isEmpty()) {
        clock_.start();
    } else {
        clock_.stop();
    }
}

void CatalogView::setWindowShown(bool shown) {
    if (window_shown_ == shown) {
        return;
    }
    window_shown_ = shown;
    if (shown) {
        showRecent();
    }
    followClock();
}

// Only the words that changed reach the shelf.
void CatalogView::showRecent() {
    const auto now = QDateTime::currentDateTimeUtc();
    QList<Card> cards;
    for (const auto& recent : recent_) {
        cards.append({.slug = recent.anime.slug,
                      .title = recent.anime.title,
                      .posterUrl = recent.anime.posterUrl,
                      .caption = captionOf(recent.episode, now),
                      .episode = recent.episode.number});
    }
    const auto same = [](const Card& a, const Card& b) {
        return a.slug == b.slug && a.title == b.title && a.posterUrl == b.posterUrl &&
               a.caption == b.caption && a.episode == b.episode;
    };
    if (!std::ranges::equal(cards, recent_episodes_.cards(), same)) {
        recent_episodes_.setCards(std::move(cards));
    }
}

QString CatalogView::since() const {
    return saved_at_.isValid() && offline_
               ? LibraryModel::since(saved_at_, QDateTime::currentDateTimeUtc())
               : QString();
}

bool CatalogView::upToDate() const {
    return shown_ && shown_->search.simplified() == query_.search.simplified() &&
           shown_->status == query_.status && shown_->genres == query_.genres &&
           shown_->categories == query_.categories && shown_->minYear == query_.minYear &&
           shown_->maxYear == query_.maxYear && shown_->order == query_.order;
}

// As in the web: by what was added last, "naru" would bury Naruto.
api::CatalogOrder CatalogView::defaultOrder() const {
    return query_.search.simplified().isEmpty() ? api::CatalogOrder::LatestAdded
                                                : api::CatalogOrder::Popular;
}

void CatalogView::setText(const QString& search) {
    query_.search = search;
    query_.order = chosen_order_.value_or(defaultOrder());
}

void CatalogView::dropFilters() {
    query_.status.reset();
    query_.genres.clear();
    query_.categories.clear();
    query_.minYear.reset();
    query_.maxYear.reset();
}

void CatalogView::setSearch(const QString& search) {
    if (query_.search == search) {
        return;
    }
    setText(search);
    // An answer still on its way is for another search, and no page follows until this one's.
    ++generation_;
    loading_ = true;
    refreshing_ = true;
    problem_.clear();
    problem_below_ = false;
    emit queryChanged();
    emit stateChanged();
    debounce_.start();
}

void CatalogView::searchFor(const QString& text) {
    setText(text);
    dropFilters();
    emit queryChanged();
    reload();
}

void CatalogView::showGenre(const QString& slug) {
    setText({});
    dropFilters();
    query_.genres = {slug};
    emit queryChanged();
    reload();
}

int CatalogView::status() const {
    if (!query_.status) {
        return 0;
    }
    switch (*query_.status) {
    case api::AnimeStatus::Airing:
        return 1;
    case api::AnimeStatus::Finished:
        return 2;
    case api::AnimeStatus::Upcoming:
    case api::AnimeStatus::Paused: // the API's "proximamente" filter returns both
        return 3;
    case api::AnimeStatus::Unknown:
        break;
    }
    return 0;
}

void CatalogView::setStatus(int status) {
    static constexpr std::array kStatuses = {api::AnimeStatus::Airing, api::AnimeStatus::Finished,
                                             api::AnimeStatus::Upcoming};
    const auto value = status >= 1 && status <= 3
                           ? std::optional(kStatuses[static_cast<std::size_t>(status - 1)])
                           : std::nullopt;
    if (query_.status == value) {
        return;
    }
    query_.status = value;
    emit queryChanged();
    reload();
}

QString CatalogView::genre() const {
    return query_.genres.value(0);
}

void CatalogView::setGenre(const QString& genre) {
    if (this->genre() == genre) {
        return;
    }
    query_.genres = genre.isEmpty() ? QStringList() : QStringList{genre};
    emit queryChanged();
    reload();
}

void CatalogView::setFormat(const QString& slug, bool wanted) {
    if (query_.categories.contains(slug) == wanted) {
        return;
    }
    if (wanted) {
        query_.categories.append(slug);
        // One list whatever order they were chosen in: the same question.
        query_.categories.sort();
    } else {
        query_.categories.removeAll(slug);
    }
    emit queryChanged();
    reload();
}

void CatalogView::setYears(int from, int to) {
    if (from > to) {
        std::swap(from, to);
    }
    // At its ends it narrows nothing, and what has no date shows too.
    const auto low = from > first_year_ ? std::optional(from) : std::nullopt;
    const auto high = to < last_year_ ? std::optional(to) : std::nullopt;
    if (query_.minYear == low && query_.maxYear == high) {
        return;
    }
    query_.minYear = low;
    query_.maxYear = high;
    emit queryChanged();
    reload();
}

void CatalogView::setOrder(int order) {
    const auto value = static_cast<api::CatalogOrder>(
        std::clamp(order, 0, static_cast<int>(api::CatalogOrder::LatestReleased)));
    if (query_.order == value) {
        return;
    }
    // Back to the one it has by itself, it goes on following the search.
    chosen_order_ = value == defaultOrder() ? std::nullopt : std::optional(value);
    query_.order = value;
    emit queryChanged();
    reload();
}

// The order is the whole catalog's own: it does not take the recent episodes away.
bool CatalogView::browsing() const {
    return !query_.search.simplified().isEmpty() || filtered();
}

bool CatalogView::filtered() const {
    return query_.status || !query_.genres.isEmpty() || !query_.categories.isEmpty() ||
           query_.minYear || query_.maxYear;
}

void CatalogView::clearFilters() {
    dropFilters();
    emit queryChanged();
    reload();
}

// Told again only when it changes: a new year, or a genre the catalog did not have.
void CatalogView::readChoices(const api::CatalogPage& page) {
    const auto genres = page.genres.isEmpty() ? genres_ : choicesOf(page.genres);
    const auto formats = page.categories.isEmpty() ? formats_ : choicesOf(page.categories);
    const auto [first, last] = page.years.isEmpty() ? std::pair(first_year_, last_year_)
                                                    : std::pair(std::ranges::min(page.years),
                                                                std::ranges::max(page.years));
    if (genres == genres_ && formats == formats_ && first == first_year_ && last == last_year_) {
        return;
    }
    genres_ = genres;
    formats_ = formats;
    first_year_ = first;
    last_year_ = last;
    emit choicesChanged();
}

// The results on view stay until the new ones arrive, with their count.
void CatalogView::reload() {
    debounce_.stop();
    if (home_failed_) {
        fetchHome();
    }
    ++generation_;
    refreshing_ = true;
    fetch(1);
}

void CatalogView::loadMore() {
    if (!loading_ && !refreshing_ && hasMore()) {
        fetch(page_ + 1);
    }
}

void CatalogView::fetch(int page) {
    loading_ = true;
    problem_.clear();
    problem_below_ = false;
    emit stateChanged();
    auto query = query_;
    query.page = page;
    const auto generation = generation_;
    api_.catalog(
        query, this, [this, page, generation](const api::Result<api::CatalogPage>& result) {
            if (generation != generation_) {
                return;
            }
            loading_ = false;
            if (!result) {
                // A first page that failed leaves what was on view: the previous results,
                // dimmed, or this query's from the cache, with the reason above them.
                problem_below_ = page > 1;
                problem_ = result.error().kind == api::ApiError::Kind::RateLimited
                               ? QStringLiteral("Demasiadas búsquedas seguidas. Espera un momento.")
                               : LibraryModel::reasonOf(result.error());
                emit stateChanged();
                return;
            }
            if (page == 1) {
                refreshing_ = false;
                shown_ = query_;
                saved_at_ = {};
                offline_ = false;
            }
            if (result->origin == api::Origin::Cache &&
                (!saved_at_.isValid() || result->savedAt < saved_at_)) {
                saved_at_ = result->savedAt;
            }
            offline_ |= result->offline;
            const auto& value = result->value;
            // An anime added meanwhile pushes the rest on: the last ones of a page come again at
            // the start of the next.
            QSet<QString> listed;
            if (page > 1) {
                for (const auto& card : results_.cards()) {
                    listed.insert(card.slug);
                }
            }
            QList<Card> cards;
            for (const auto& anime : value.items) {
                remember(anime);
                if (listed.contains(anime.slug)) {
                    continue;
                }
                listed.insert(anime.slug);
                cards.append({.slug = anime.slug,
                              .title = anime.title,
                              .posterUrl = anime.posterUrl,
                              .caption = captionOf(anime)});
            }
            // Before the cards: the page asks for more as soon as it has room for them.
            page_ = page;
            total_pages_ = value.totalPages;
            total_ = value.totalRecords;
            capped_ = value.capped;
            if (page == 1) {
                results_.setCards(std::move(cards));
            } else {
                results_.append(cards);
            }
            readChoices(value);
            emit stateChanged();
            if (page == 1) {
                emit resultsReplaced();
            }
        });
}

} // namespace animehub::app
