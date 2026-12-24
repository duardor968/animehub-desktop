#include "library_model.h"

#include "display.h"
#include "schedule.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <utility>

namespace animehub::app {
namespace {

using library::LibraryEntry;

QString formatGenres(const QString& raw) {
    if (raw.isEmpty()) {
        return {};
    }
    QStringList parts;
    for (const auto& item : raw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const auto trimmed = item.trimmed();
        if (!trimmed.isEmpty()) {
            parts.append(trimmed);
            if (parts.size() == 3) {
                break;
            }
        }
    }
    return parts.join(QStringLiteral(" · "));
}

} // namespace

LibraryModel::LibraryModel(library::LibraryService& library, downloads::DownloadManager& downloads,
                           api::ApiClient& api, QObject* parent)
    : QAbstractListModel(parent), library_(library), downloads_(downloads), api_(api) {
    reload_timer_.setSingleShot(true);
    reload_timer_.setInterval(40);
    connect(&reload_timer_, &QTimer::timeout, this, &LibraryModel::applyChanges);
    connect(&library_, &library::LibraryService::listChanged, this, [this] {
        reload_pending_ = true;
        reload_timer_.start();
    });
    connect(&library_, &library::LibraryService::animeChanged, this, [this](const QString& slug) {
        changed_slugs_.insert(slug);
        reload_timer_.start();
    });
    // A new episode moves its slot in the schedule.
    connect(&library_, &library::LibraryService::newEpisodes, this, &LibraryModel::fetchSchedule);

    // A queued episode is no longer missing; a removed one is again.
    rebuild_timer_.setSingleShot(true);
    rebuild_timer_.setInterval(40);
    connect(&rebuild_timer_, &QTimer::timeout, this, [this] {
        readFailures();
        rebuildRows();
        rebuildShelves();
        rebuildFranchise();
    });
    for (const auto signal :
         {&downloads::DownloadManager::taskAdded, &downloads::DownloadManager::taskRemoved}) {
        connect(&downloads_, signal, &rebuild_timer_, [this] {
            // Not started again by each of a thousand episodes.
            if (!rebuild_timer_.isActive()) {
                rebuild_timer_.start();
            }
        });
    }
    connect(&downloads_, &downloads::DownloadManager::loaded, &rebuild_timer_,
            qOverload<>(&QTimer::start));
    // The open franchise's button follows its download (paused, failed, done), wherever it is
    // changed from.
    franchise_timer_.setSingleShot(true);
    franchise_timer_.setInterval(300);
    connect(&franchise_timer_, &QTimer::timeout, this, &LibraryModel::rebuildFranchise);
    connect(&downloads_, &downloads::DownloadManager::taskChanged, this, [this](qint64 id) {
        const auto task = downloads_.task(id);
        // A cancelled episode is missing again, though its row may stay; a failure shows in the
        // list for as long as it lasts.
        if (task && (task->state == downloads::TaskState::Cancelled ||
                     (task->state == downloads::TaskState::Failed) != failed_tasks_.contains(id))) {
            rebuild_timer_.start();
        }
        const auto* group = franchiseFor(selected_franchise_);
        if (task && group && group->members.contains(task->slug)) {
            franchise_timer_.start();
        }
    });

    schedule_timer_.setInterval(std::chrono::minutes(30));
    connect(&schedule_timer_, &QTimer::timeout, this, &LibraryModel::fetchSchedule);
    // "Hoy", "Próximo", "Retrasado" and the local clock depend on wall-clock time.
    clock_timer_.setSingleShot(true);
    connect(&clock_timer_, &QTimer::timeout, this, &LibraryModel::tickClock);
    updateClock(QDateTime::currentDateTimeUtc(), false);
    readFailures();
    reload();
}

void LibraryModel::readFailures() {
    failures_.clear();
    failed_tasks_.clear();
    for (const auto& task : downloads_.tasks()) {
        if (task.state == downloads::TaskState::Failed) {
            failures_[task.slug].append(task.number);
            failed_tasks_.insert(task.id);
        }
    }
}

QString LibraryModel::problemOf(const QList<double>& episodes) {
    if (episodes.isEmpty()) {
        return {};
    }
    return episodes.size() == 1
               ? QStringLiteral("No se pudo descargar · ") + display::shortEpisode(episodes.first())
               : QStringLiteral("No se pudieron descargar %1 episodios").arg(episodes.size());
}

void LibraryModel::start() {
    started_ = true;
    fetchSchedule();
    schedule_timer_.start();
    if (window_shown_) {
        startClock();
    }
}

void LibraryModel::startClock() {
    constexpr int kMinute = 60'000;
    const int into = QDateTime::currentDateTimeUtc().time().msecsSinceStartOfDay() % kMinute;
    clock_timer_.start(std::min(kMinute / 2, kMinute - into + 20));
}

void LibraryModel::setWindowShown(bool shown) {
    if (window_shown_ == shown) {
        return;
    }
    window_shown_ = shown;
    if (!window_shown_) {
        clock_timer_.stop();
    } else {
        tickClock();
        if (started_) {
            startClock();
        }
    }
    emit windowShownChanged();
}

// On first load, paint the saved copy at once while the network catches up; subsequent
// refreshes wait for the network so a cached copy never flashes the stale warning strip.
void LibraryModel::fetchSchedule() {
    schedule_fetch_elapsed_.restart();
    const auto generation = ++schedule_generation_;
    if (!std::exchange(schedule_refreshing_, true)) {
        emit scheduleRefreshingChanged();
    }
    if (schedule_failed_) {
        schedule_failed_ = false;
        emit scheduleChanged();
    }
    const auto policy =
        schedule_loaded_ ? api::CachePolicy::NetworkElseCache : api::CachePolicy::CacheThenNetwork;
    api_.schedule(
        this,
        [this, policy, generation](const api::Result<api::Schedule>& result) {
            if (generation != schedule_generation_) {
                return;
            }
            const bool optimistic_cache = result && result->origin == api::Origin::Cache &&
                                          policy == api::CachePolicy::CacheThenNetwork;
            if (!optimistic_cache && std::exchange(schedule_refreshing_, false)) {
                emit scheduleRefreshingChanged();
            }
            if (!result) {
                schedule_problem_ = reasonOf(result.error());
                if (schedule_loaded_ && (!schedule_stale_ || !schedule_offline_)) {
                    schedule_stale_ = true;
                    schedule_offline_ = true;
                    schedule_unconfirmed_ = false;
                    rebuildSchedule(true);
                } else if (!schedule_loaded_ && !schedule_failed_) {
                    schedule_failed_ = true;
                    emit scheduleChanged();
                }
                return; // the shelf keeps what it had; offline it may have nothing to show
            }
            schedule_ = result->value.entries;
            schedule_as_of_ = result->origin == api::Origin::Cache
                                  ? result->savedAt
                                  : QDateTime::currentDateTimeUtc();
            const bool offline = !optimistic_cache && result->origin == api::Origin::Cache;
            const bool stale =
                optimistic_cache ? false
                                 : ((result->origin == api::Origin::Cache) || result->value.stale);
            const bool unconfirmed = optimistic_cache;
            const bool meta_changed = (schedule_stale_ != stale) ||
                                      (schedule_unconfirmed_ != unconfirmed) ||
                                      (schedule_offline_ != offline) || !schedule_loaded_;
            schedule_offline_ = offline;
            schedule_stale_ = stale;
            schedule_unconfirmed_ = unconfirmed;
            schedule_loaded_ = true;
            schedule_failed_ = false;
            rebuildSchedule(meta_changed);
        },
        policy);
}

std::optional<schedule::Next> LibraryModel::nextAiring(const QString& slug) const {
    const auto slot = std::ranges::find(
        schedule_, slug, [](const api::ScheduleEntry& entry) { return entry.anime.slug; });
    if (slot == schedule_.end()) {
        return std::nullopt;
    }
    auto next = schedule::next(*slot, QDateTime::currentDateTimeUtc());
    // A copy from the cache, or one the server marks stale, cannot tell late from aired.
    if (next && next->late && (schedule_stale_ || schedule_unconfirmed_)) {
        return std::nullopt;
    }
    return next;
}

void LibraryModel::retrySchedule() {
    if (!schedule_refreshing_) {
        fetchSchedule();
    }
}

QString LibraryModel::since(const QDateTime& at, const QDateTime& now) {
    const auto local = at.toLocalTime();
    const auto days = local.date().daysTo(now.toLocalTime().date());
    if (days <= 0) {
        return (local.time().hour() == 1 ? QStringLiteral("la ") : QStringLiteral("las ")) +
               display::time(at);
    }
    return days == 1 ? QStringLiteral("ayer") : QStringLiteral("hace %1 días").arg(days);
}

QString LibraryModel::reasonOf(const api::ApiError& error) {
    using Kind = api::ApiError::Kind;
    switch (error.kind) {
    case Kind::Offline:
    case Kind::Timeout:
        return QStringLiteral("Revisa la conexión.");
    case Kind::RateLimited:
        return QStringLiteral("Demasiadas peticiones seguidas. Espera un momento.");
    case Kind::NotFound:
    case Kind::Server:
    case Kind::Contract:
        break;
    }
    return QStringLiteral("El servidor de AnimeHub no responde bien. Prueba en unos minutos.");
}

void LibraryModel::refreshSchedule() {
    tickClock();
    constexpr qint64 kRefreshThrottleMs = 30'000;
    if (!schedule_failed_ && schedule_fetch_elapsed_.isValid() &&
        schedule_fetch_elapsed_.elapsed() < kRefreshThrottleMs) {
        return;
    }
    fetchSchedule();
}

// A watched episode or one in progress.
bool LibraryModel::started(const LibraryEntry& entry) {
    return entry.watchedEpisodes > 0 || entry.resumePositionMs > 0;
}

// What the user keeps up with: a series begun and not finished, or one still running (airing,
// or paused between seasons).
bool LibraryModel::following(const LibraryEntry& entry) {
    if (entry.watchLater) {
        return false;
    }
    return (started(entry) && !entry.finished()) || entry.status == api::AnimeStatus::Airing ||
           entry.status == api::AnimeStatus::Paused;
}

// "Para ver", on the home and as a filter: the episode it goes on with is on disk, so its card
// plays it. What is kept for later is not for now, on disk or not.
bool LibraryModel::toWatch(const LibraryEntry& entry) {
    return !entry.watchLater && entry.resumeNumber && entry.resumeOnDisk;
}

// The episodes a followed anime still needs on disk: from the next one to watch on, without
// those already queued.
QList<double> LibraryModel::pendingOf(const LibraryEntry& entry) const {
    return following(entry) ? missingOf(entry) : QList<double>{};
}

QList<double> LibraryModel::missingOf(const LibraryEntry& entry) const {
    QList<double> missing;
    for (const auto number : entry.missingEpisodes) {
        if (!downloads_.activeTaskFor(entry.slug, number)) {
            missing.append(number);
        }
    }
    return missing;
}

namespace {

bool isSingle(const library::LibraryEntry& entry) {
    return entry.episodeCount.value_or(0) == 1 ||
           (!entry.episodeCount && entry.knownEpisodes == 1 &&
            entry.status == api::AnimeStatus::Finished);
}

} // namespace

QVariantMap LibraryModel::workState(const QString& slug, double episode) const {
    const auto* entry = entryFor(slug);
    const bool archived = entry != nullptr && entry->archived;
    QVariantMap state{{QStringLiteral("inLibrary"), entry != nullptr && !archived},
                      {QStringLiteral("archived"), archived},
                      {QStringLiteral("single"), entry != nullptr && isSingle(*entry)},
                      {QStringLiteral("episode"), -1.0},
                      {QStringLiteral("missing"), QVariantList{}}};
    if (archived) {
        return state;
    }
    if (entry != nullptr) {
        QVariantList missing;
        for (const auto number : missingOf(*entry)) {
            missing.append(number);
        }
        state.insert(QStringLiteral("missing"), missing);
    }
    if (episode >= 0 && !downloads_.activeTaskFor(slug, episode)) {
        const auto stored = library_.repository().episode(slug, episode);
        if (stored && (!*stored || (*stored)->filePath.isEmpty())) {
            state.insert(QStringLiteral("episode"), episode);
        }
    }
    return state;
}

library::AnimeRecord LibraryModel::recordOf(const QString& slug, const QString& title,
                                            const QUrl& poster) const {
    if (const auto stored = library_.repository().anime(slug); stored && *stored) {
        return **stored;
    }
    const auto slot = std::ranges::find(
        schedule_, slug, [](const api::ScheduleEntry& entry) { return entry.anime.slug; });
    if (slot != schedule_.end()) {
        return library::snapshotOf(slot->anime);
    }
    library::AnimeRecord record;
    record.slug = slug;
    record.title = title;
    record.posterUrl = poster;
    return record;
}

void LibraryModel::addWork(const QString& slug, const QString& title, const QUrl& poster) {
    if (contains(slug)) {
        return;
    }
    // Its details and episodes follow from the network.
    if (const auto added = library_.add(recordOf(slug, title, poster)); !added) {
        emit message(display::storageError(added.error().message), true);
        return;
    }
    emit addedToLibrary(slug, title);
}

void LibraryModel::downloadWork(const QString& slug, const QString& title, const QUrl& poster,
                                const QList<double>& numbers) {
    const auto queued = downloads_.enqueueMany(slug, numbers, title, downloads::TaskOrigin::Manual);
    if (!queued) {
        emit message(display::storageError(queued.error()), true);
        return;
    }
    // Only what is queued joins the library: a refused download leaves it as it was.
    addWork(slug, title, poster);
    if (queued->added > 0 && !queued->started) {
        emit queuedHeld(slug, queued->added);
    }
}

// Where the user is with the anime; whether it airs is the page's business, not the list's.
QString LibraryModel::captionOf(const LibraryEntry& entry) {
    if (entry.watchLater) {
        return QStringLiteral("Ver más tarde");
    }
    if (entry.newEpisodes > 0) {
        return entry.newEpisodes == 1
                   ? QStringLiteral("1 episodio nuevo")
                   : QStringLiteral("%1 episodios nuevos").arg(entry.newEpisodes);
    }
    if (entry.resumeNumber && entry.resumePositionMs > 0) {
        return isSingle(entry)
                   ? QStringLiteral("Continuar")
                   : QStringLiteral("Continuar ep. ") + display::episodeNumber(*entry.resumeNumber);
    }
    if (entry.resumeNumber && entry.watchedEpisodes > 0) {
        return QStringLiteral("Siguiente · ") + display::shortEpisode(*entry.resumeNumber);
    }
    if (entry.finished()) {
        return QStringLiteral("Visto");
    }
    if (entry.watchedEpisodes > 0) {
        return QStringLiteral("Al día");
    }
    return QStringLiteral("Sin empezar");
}

// Every card of the home reads the same way: the episode it is about, then how far the series
// is. " · 3/12 vistos", or nothing before the first one is watched.
QString LibraryModel::seenCaption(const LibraryEntry& entry) {
    const int total = std::max(entry.episodeCount.value_or(0), entry.knownEpisodes);
    return entry.watchedEpisodes > 0 && total > 0
               ? QStringLiteral(" · %1/%2 vistos").arg(entry.watchedEpisodes).arg(total)
               : QString();
}

// "Ep. 6 · 3/12 vistos", "Ep. 6 · 8:12 de 24:00" while it is under way.
QString LibraryModel::readyCaption(const LibraryEntry& entry) {
    if (isSingle(entry)) {
        if (entry.resumePositionMs > 0) {
            auto caption = display::clock(entry.resumePositionMs);
            if (entry.resumeDurationMs > 0) {
                caption += QStringLiteral(" de ") + display::clock(entry.resumeDurationMs);
            }
            return caption;
        }
        return entry.category.isEmpty() ? QStringLiteral("En disco")
                                        : display::category(entry.category);
    }
    auto caption = display::shortEpisode(*entry.resumeNumber);
    if (entry.resumePositionMs > 0) {
        caption += QStringLiteral(" · ") + display::clock(entry.resumePositionMs);
        if (entry.resumeDurationMs > 0) {
            caption += QStringLiteral(" de ") + display::clock(entry.resumeDurationMs);
        }
        return caption;
    }
    return caption + seenCaption(entry);
}

// "Ep. 4 · 3/12 vistos", "Ep. 4 a 7 · 3/12 vistos", "5 episodios"
QString LibraryModel::pendingCaption(const LibraryEntry& entry, const QList<double>& pending) {
    if (pending.size() == 1) {
        return display::shortEpisode(pending.first()) + seenCaption(entry);
    }
    const bool run =
        pending.last() - pending.first() == static_cast<double>(pending.size() - 1) &&
        std::ranges::all_of(pending, [](double number) { return number == std::trunc(number); });
    return run ? display::shortEpisode(pending.first()) + QStringLiteral(" a ") +
                     display::episodeNumber(pending.last()) + seenCaption(entry)
               : QStringLiteral("%1 episodios").arg(pending.size()) + seenCaption(entry);
}

// How far a series is, while it is under way: a seen one needs no full bar.
double LibraryModel::progressOf(const LibraryEntry& entry) {
    const int total = std::max(entry.episodeCount.value_or(0), entry.knownEpisodes);
    if (!started(entry) || entry.finished()) {
        return -1;
    }
    return total > 0 ? std::clamp(static_cast<double>(entry.watchedEpisodes) / total, 0.0, 1.0)
                     : -1;
}

bool LibraryModel::passes(const LibraryEntry& entry) const {
    if (on_disk_only_ && entry.downloadedEpisodes == 0) {
        return false;
    }
    switch (filter_) {
    case Filter::All:
        return true;
    case Filter::Airing:
        return entry.status == api::AnimeStatus::Airing;
    case Filter::Watching:
        return started(entry) && !entry.finished();
    case Filter::NotStarted:
        return !started(entry);
    case Filter::Watched:
        return entry.finished();
    case Filter::Favorites:
        return entry.favorite;
    case Filter::ToWatch:
        return toWatch(entry);
    case Filter::WatchLater:
        return entry.watchLater;
    }
    return true;
}

bool LibraryModel::named(const QString& title) const {
    return !search_.isEmpty() && title_search_.finds(title);
}

bool LibraryModel::shown(const LibraryEntry& entry, bool franchise_named) const {
    if (entry.archived != archived_only_) {
        return false;
    }
    if (search_.isEmpty()) {
        return passes(entry);
    }
    return franchise_named || named(entry.title) || named(entry.alternativeTitle);
}

const LibraryEntry* LibraryModel::entryFor(const QString& slug) const {
    const auto it = entry_index_.constFind(slug);
    return it == entry_index_.cend() ? nullptr : &entries_[*it];
}

const library::FranchiseRecord* LibraryModel::franchiseFor(qint64 id) const {
    const auto it = franchise_index_.constFind(id);
    return it == franchise_index_.cend() ? nullptr : &franchises_[*it];
}

void LibraryModel::setFilter(Filter filter) {
    // A saved value from another version falls back to the whole library.
    if (filter < Filter::All || filter > Filter::WatchLater) {
        filter = Filter::All;
    }
    if (filter_ == filter) {
        return;
    }
    filter_ = filter;
    collapsed_filtered_.clear();
    emit filterChanged();
    rebuildRows();
    rebuildShelves();
}

void LibraryModel::setOnDiskOnly(bool on_disk_only) {
    if (on_disk_only_ == on_disk_only) {
        return;
    }
    on_disk_only_ = on_disk_only;
    collapsed_filtered_.clear();
    emit filterChanged();
    rebuildRows();
    rebuildShelves();
}

void LibraryModel::setGrouped(bool grouped) {
    if (grouped_ == grouped) {
        return;
    }
    grouped_ = grouped;
    emit filterChanged();
    rebuildRows();
    rebuildShelves();
}

void LibraryModel::setOrder(Order order) {
    // A saved value from another version falls back to the title.
    if (order < Order::Title || order > Order::Score) {
        order = Order::Title;
    }
    if (order_ == order) {
        return;
    }
    order_ = order;
    emit orderChanged();
    rebuildRows();
}

QList<int> LibraryModel::filterCounts() const {
    QList<int> counts(static_cast<int>(Filter::WatchLater) + 1, 0);
    for (const auto& entry : entries_) {
        if (entry.archived || (on_disk_only_ && entry.downloadedEpisodes == 0)) {
            continue;
        }
        ++counts[static_cast<int>(Filter::All)];
        counts[static_cast<int>(Filter::Watching)] += started(entry) && !entry.finished();
        counts[static_cast<int>(Filter::Airing)] += entry.status == api::AnimeStatus::Airing;
        counts[static_cast<int>(Filter::NotStarted)] += !started(entry);
        counts[static_cast<int>(Filter::Watched)] += entry.finished();
        counts[static_cast<int>(Filter::Favorites)] += entry.favorite;
        counts[static_cast<int>(Filter::ToWatch)] += toWatch(entry);
        counts[static_cast<int>(Filter::WatchLater)] += entry.watchLater;
    }
    return counts;
}

// A franchise defaults to folded under "Todos" (expanded by explicit user toggle) and unfolded
// under any active filter or search, while still letting the user fold individual groups back.
bool LibraryModel::unfolded(qint64 id) const {
    return filterActive() ? !collapsed_filtered_.contains(id) : expanded_.contains(id);
}

// Under its franchise, a work says what sets it apart: "Part 2" under "Chitose-kun wa Ramune
// Bin no Naka". One that only repeats the franchise, or does not start with it, stays whole.
QString LibraryModel::distinctTitle(const QString& title, const QString& franchise) {
    // Letter by letter, punctuation aside: "Re:Zero kara…" starts with "ReZero kara…".
    qsizetype at = 0;
    for (const auto c : franchise) {
        if (!c.isLetterOrNumber()) {
            continue;
        }
        while (at < title.size() && !title[at].isLetterOrNumber()) {
            ++at;
        }
        if (at == title.size() || title[at].toCaseFolded() != c.toCaseFolded()) {
            return title;
        }
        ++at;
    }
    while (at < title.size() && !title[at].isLetterOrNumber()) {
        ++at;
    }
    const auto rest = title.sliced(at);
    // "…The Animation", "… TV" say nothing of their own, and "II" alone reads as a mistake: those
    // keep their whole name.
    static const QStringList kGeneric{QStringLiteral("the"), QStringLiteral("animation"),
                                      QStringLiteral("tv"), QStringLiteral("anime")};
    const auto words = rest.toLower().split(u' ', Qt::SkipEmptyParts);
    const bool generic =
        std::ranges::all_of(words, [](const QString& word) { return kGeneric.contains(word); });
    return rest.size() < 4 || generic ? title : rest;
}

// Titles sort by their first letter or digit: "[Oshi no Ko]" goes with the O.
QString LibraryModel::sortKey(const QString& title) {
    const auto first = std::ranges::find_if(title, [](QChar c) { return c.isLetterOrNumber(); });
    return first == title.end() ? title : title.sliced(first - title.begin());
}

void LibraryModel::setSearch(const QString& search) {
    const auto normalized = search.simplified();
    if (search_ == normalized) {
        return;
    }
    search_ = normalized;
    title_search_ = TitleSearch(normalized);
    collapsed_filtered_.clear();
    emit searchChanged();
    rebuildRows();
}

void LibraryModel::recount() {
    archived_count_ = 0;
    total_ = 0;
    for (const auto& entry : std::as_const(entries_)) {
        archived_count_ += entry.archived ? 1 : 0;
        total_ += entry.archived == archived_only_ ? 1 : 0;
    }
}

void LibraryModel::applyChanges() {
    if (std::exchange(reload_pending_, false)) {
        reload();
        return;
    }
    const auto slugs = std::exchange(changed_slugs_, {});
    const auto& repository = library_.repository();
    bool touched = false;
    for (const auto& slug : slugs) {
        const auto listed = entry_index_.constFind(slug);
        if (listed == entry_index_.cend()) {
            // Not on the list: only joining the library brings it there.
            const auto record = repository.anime(slug);
            if (!record || (*record && (*record)->inLibrary)) {
                reload();
                return;
            }
            continue;
        }
        auto fresh = repository.entry(slug);
        // Gone from the library, renamed (its place in the list) or unreadable: read it all.
        if (!fresh || !*fresh || !(*fresh)->inLibrary ||
            (*fresh)->title != entries_[*listed].title) {
            reload();
            return;
        }
        entries_[*listed] = std::move(**fresh);
        touched = true;
    }
    if (!touched) {
        return;
    }
    readSequels();
    recount();
    rebuildRows();
    rebuildShelves();
    rebuildFranchise();
    emit entriesChanged();
}

void LibraryModel::readSequels() {
    if (auto links = library_.repository().sequelLinks()) {
        sequels_ = std::move(*links);
    } else {
        qWarning("library sequels: %s", qPrintable(links.error().message));
    }
}

void LibraryModel::reload() {
    // Everything is read below: what was announced until now is in it.
    reload_timer_.stop();
    reload_pending_ = false;
    changed_slugs_.clear();
    auto entries = library_.repository().entries(true);
    if (!entries) {
        qWarning("library list: %s", qPrintable(entries.error().message));
        return;
    }
    entries_ = std::move(*entries);
    if (auto groups = library_.repository().franchises()) {
        franchises_ = std::move(*groups);
    }
    readSequels();
    recount();
    QHash<QString, int> next_entry_index;
    next_entry_index.reserve(entries_.size());
    for (int i = 0; i < entries_.size(); ++i) {
        next_entry_index.insert(entries_[i].slug, i);
    }
    bool membership = (next_entry_index.size() != entry_index_.size());
    if (!membership) {
        for (const auto& entry : entries_) {
            if (!entry_index_.contains(entry.slug)) {
                membership = true;
                break;
            }
        }
    }
    entry_index_ = std::move(next_entry_index);
    franchise_index_.clear();
    franchise_index_.reserve(franchises_.size());
    member_franchise_index_.clear();
    for (int i = 0; i < franchises_.size(); ++i) {
        franchise_index_.insert(franchises_[i].id, i);
        for (const auto& slug : franchises_[i].members) {
            if (!member_franchise_index_.contains(slug)) {
                member_franchise_index_.insert(slug, i);
            }
        }
    }
    rebuildRows();
    rebuildShelves();
    rebuildFranchise();
    if (membership) {
        emit membershipChanged();
    }
    emit entriesChanged();
}

// Where each story seen goes on, the last finished first. One kept for later, or put away with
// its first season, is not offered here.
QList<LibraryModel::NextOffer> LibraryModel::nextOffers() const {
    const auto sequels_of = [this](const QString& slug) {
        QList<library::StoryWork> works;
        for (const auto& next : sequels_.sequels.value(slug)) {
            if (const auto* entry = entryFor(next)) {
                works.append(library::storyWorkOf(*entry));
            } else if (const auto it = sequels_.outside.constFind(next);
                       it != sequels_.outside.cend()) {
                works.append(*it);
            }
        }
        return works;
    };
    QList<NextOffer> offers;
    QHash<QString, qsizetype> places;
    for (const auto& entry : entries_) {
        if (entry.archived || !sequels_.sequels.contains(entry.slug) ||
            !library::storyWorkOf(entry).seen()) {
            continue;
        }
        const auto next = library::nextSeason(entry.slug, false, sequels_of);
        if (!next || !next->available || next->work.watchLater) {
            continue;
        }
        // Two seen works may lead to the same one: it goes with the last finished.
        const auto place = places.constFind(next->work.slug);
        if (place == places.cend()) {
            places.insert(next->work.slug, offers.size());
            offers.append({.work = next->work, .after = entry.title, .at = entry.lastActivityAt});
        } else if (auto& known = offers[*place]; entry.lastActivityAt > known.at) {
            known.after = entry.title;
            known.at = entry.lastActivityAt;
        }
    }
    std::ranges::sort(offers, [](const NextOffer& a, const NextOffer& b) {
        return a.at != b.at ? a.at > b.at
                            : QString::localeAwareCompare(a.work.title, b.work.title) < 0;
    });
    return offers;
}

QString LibraryModel::followedText() const {
    QList<const LibraryEntry*> followed;
    for (const auto& entry : entries_) {
        if (!entry.archived && following(entry)) {
            followed.append(&entry);
        }
    }
    std::ranges::sort(followed, [](const LibraryEntry* a, const LibraryEntry* b) {
        return QString::localeAwareCompare(sortKey(a->title), sortKey(b->title)) < 0;
    });
    QStringList lines;
    for (const auto* entry : followed) {
        lines.append(entry->title + QStringLiteral(" · ") + display::webPage(entry->slug));
    }
    return lines.join(QLatin1Char('\n'));
}

void LibraryModel::rebuildShelves() {
    // What goes on first: new episodes, then the last watched, then what airs.
    const auto sooner = [](const LibraryEntry* a, const LibraryEntry* b) {
        if ((a->newEpisodes > 0) != (b->newEpisodes > 0)) {
            return a->newEpisodes > 0;
        }
        if (a->lastActivityAt != b->lastActivityAt) {
            return a->lastActivityAt > b->lastActivityAt;
        }
        const bool a_airs = a->status == api::AnimeStatus::Airing;
        if (a_airs != (b->status == api::AnimeStatus::Airing)) {
            return a_airs;
        }
        return QString::localeAwareCompare(a->title, b->title) < 0;
    };
    QList<const LibraryEntry*> watchable;
    QList<std::pair<const LibraryEntry*, QList<double>>> missing;
    if (!archived_only_) {
        for (const auto& entry : entries_) {
            if (entry.archived) {
                continue;
            }
            if (toWatch(entry)) {
                watchable.append(&entry);
            }
            if (auto pending = pendingOf(entry); !pending.isEmpty()) {
                missing.append({&entry, std::move(pending)});
            }
        }
    }
    std::ranges::sort(watchable, sooner);
    std::ranges::sort(missing, sooner, &decltype(missing)::value_type::first);
    ready_count_ = static_cast<int>(watchable.size());
    download_count_ = static_cast<int>(missing.size());

    // Featured: what was last watched, or the sequel of what was last finished. With nothing
    // watched yet, the first of the shelf. The shelf goes on with the rest.
    const auto offers = archived_only_ ? QList<NextOffer>() : nextOffers();
    featured_slug_.clear();
    std::optional<NextOffer> featured_next;
    QDateTime last;
    for (const auto* entry : watchable) {
        if (started(*entry) && entry->lastActivityAt.isValid() &&
            (!last.isValid() || entry->lastActivityAt > last)) {
            last = entry->lastActivityAt;
            featured_slug_ = entry->slug;
        }
    }
    if (!offers.isEmpty() && offers.first().at.isValid() &&
        (!last.isValid() || offers.first().at > last)) {
        const auto& next = offers.first();
        featured_slug_ = next.work.slug;
        if (!std::ranges::contains(watchable, next.work.slug, &LibraryEntry::slug)) {
            featured_next = next;
        }
    }
    if (featured_slug_.isEmpty() && !watchable.isEmpty()) {
        featured_slug_ = watchable.first()->slug;
    }
    updateFeatured(featured_next);

    QList<Card> ready_cards;
    for (const auto* entry : watchable) {
        if (entry->slug == featured_slug_) {
            continue;
        }
        ready_cards.append({.slug = entry->slug,
                            .title = entry->title,
                            .posterUrl = entry->posterUrl,
                            .caption = readyCaption(*entry),
                            .progress = progressOf(*entry),
                            .episode = *entry->resumeNumber,
                            .fresh = entry->newEpisodes > 0,
                            .action = QStringLiteral("play")});
    }
    ready_shelf_.setCards(std::move(ready_cards));

    QList<Card> download_cards;
    pending_count_ = 0;
    for (const auto& [entry, pending] : missing) {
        pending_count_ += static_cast<int>(pending.size());
        download_cards.append({.slug = entry->slug,
                               .title = entry->title,
                               .posterUrl = entry->posterUrl,
                               .caption = pendingCaption(*entry, pending),
                               // How far it is seen belongs to "Para ver", not here.
                               .progress = -1,
                               .episode = pending.first(),
                               .fresh = entry->newEpisodes > 0,
                               .action = QStringLiteral("download")});
    }
    download_shelf_.setCards(std::move(download_cards));

    // Neither above, nor on its way.
    QSet<QString> elsewhere{featured_slug_};
    for (const auto* entry : watchable) {
        elsewhere.insert(entry->slug);
    }
    for (const auto& item : missing) {
        elsewhere.insert(item.first->slug);
    }
    for (const auto& task : downloads_.tasks()) {
        if (task.state != downloads::TaskState::Completed &&
            task.state != downloads::TaskState::Cancelled) {
            elsewhere.insert(task.slug);
        }
    }
    QList<Card> next_cards;
    for (const auto& offer : offers) {
        const auto& slug = offer.work.slug;
        if (elsewhere.contains(slug) || offer.work.started()) {
            continue;
        }
        next_cards.append({.slug = slug,
                           .title = offer.work.title,
                           .posterUrl = offer.work.posterUrl,
                           .caption = QStringLiteral("Secuela de ") + offer.after,
                           .action = QStringLiteral("open")});
    }
    next_shelf_.setCards(std::move(next_cards));
    emit countChanged();

    // The home's agenda and the weekly schedule follow library membership and archive state.
    rebuildSchedule(false);
}

void LibraryModel::updateClock(const QDateTime& now, bool notify) {
    const auto time_text = display::time(now);
    const bool time_changed = (local_time_text_ != time_text);
    local_time_text_ = time_text;
    const auto local_time = now.toLocalTime().time();
    now_minutes_ = local_time.hour() * 60 + local_time.minute();
    if (!notify) {
        const auto local_date = now.toLocalTime().date();
        today_weekday_ = local_date.dayOfWeek() - 1;
        today_heading_ = schedule::todayHeading(local_date);
        return;
    }
    if (time_changed) {
        emit clockChanged();
    }
}

void LibraryModel::tickClock() {
    const auto now = QDateTime::currentDateTimeUtc();
    updateClock(now, true);
    rebuildSchedule(false);
    if (started_ && window_shown_) {
        startClock();
    }
}

QString LibraryModel::downloadPendingOf(const QString& slug) {
    const auto* entry = entryFor(slug);
    const auto pending = entry ? pendingOf(*entry) : QList<double>{};
    if (pending.isEmpty()) {
        return {};
    }
    const auto queued =
        downloads_.enqueueMany(slug, pending, entry->title, downloads::TaskOrigin::Manual);
    return queued ? QString() : display::storageError(queued.error());
}

QString LibraryModel::downloadPending() {
    QStringList failed;
    for (const auto& entry : entries_) {
        if (entry.archived) {
            continue;
        }
        const auto pending = pendingOf(entry);
        if (pending.isEmpty()) {
            continue;
        }
        const auto queued =
            downloads_.enqueueMany(entry.slug, pending, entry.title, downloads::TaskOrigin::Manual);
        if (!queued) {
            failed.append(display::storageError(queued.error()));
        }
    }
    failed.removeDuplicates();
    return failed.join(QLatin1Char('\n'));
}

// Rebuilds both the home's today-only rail (followed, non-archived library anime airing today)
// and the full catalog Monday–Sunday weekly timetable.
void LibraryModel::rebuildSchedule(bool force_emit) {
    const auto now = QDateTime::currentDateTimeUtc();
    const auto local_date = now.toLocalTime().date();
    const int next_today_weekday = local_date.dayOfWeek() - 1;
    const QString next_today_heading = schedule::todayHeading(local_date);

    // 1) Home right rail: strictly today's followed, non-archived library anime.
    struct Upcoming {
        const LibraryEntry* entry;
        schedule::Next next;
    };
    QList<Upcoming> today_entries;
    for (const auto& slot : schedule_) {
        const auto next = schedule::agenda(slot, now);
        if (!next || !schedule::isToday(*next, now)) {
            continue;
        }
        const auto* entry = entryFor(slot.anime.slug);
        if (!entry || entry->archived || entry->watchLater) {
            continue;
        }
        // A copy from the cache cannot tell a late episode from one already out.
        if (next->late && (schedule_stale_ || schedule_unconfirmed_)) {
            continue;
        }
        today_entries.append({.entry = entry, .next = *next});
    }
    std::ranges::sort(today_entries, [](const Upcoming& a, const Upcoming& b) {
        if (a.next.at != b.next.at) {
            return a.next.at < b.next.at;
        }
        return QString::localeAwareCompare(a.entry->title, b.entry->title) < 0;
    });

    QVariantList upcoming_list;
    upcoming_list.reserve(today_entries.size());
    for (const auto& item : today_entries) {
        const auto slot_text = schedule::slot(item.next, now);
        const auto state = schedule::state(item.next, now);
        const auto badge = schedule::badge(item.next, now);
        const auto time_text = schedule::timeText(item.next, now);
        upcoming_list.append(
            QVariantMap{{QStringLiteral("slug"), item.entry->slug},
                        {QStringLiteral("title"), item.entry->title},
                        {QStringLiteral("posterUrl"), item.entry->posterUrl.toString()},
                        {QStringLiteral("episode"), display::episodeNumber(item.next.number)},
                        {QStringLiteral("episodeNumber"), item.next.number},
                        {QStringLiteral("episodeText"), display::shortEpisode(item.next.number)},
                        {QStringLiteral("time"), time_text},
                        {QStringLiteral("timeText"), time_text},
                        {QStringLiteral("state"), state},
                        {QStringLiteral("stateLabel"), badge},
                        {QStringLiteral("badgeText"), badge},
                        {QStringLiteral("day"), QStringLiteral("Hoy")},
                        {QStringLiteral("caption"), slot_text},
                        {QStringLiteral("slot"), slot_text}});
    }
    QVariantList days;
    if (!upcoming_list.isEmpty()) {
        days.append(QVariantMap{{QStringLiteral("day"), QStringLiteral("Hoy")},
                                {QStringLiteral("isToday"), true},
                                {QStringLiteral("items"), upcoming_list}});
    }

    // 2) Full catalog Monday–Sunday weekly timetable (strictly 0..6, never rotating Today first).
    struct WeeklyItem {
        QString slug;
        QString title;
        QString posterUrl;
        QString backdropUrl;
        QString category;
        schedule::WeeklySlot slot;
        bool inLibrary = false;
        bool followed = false;
    };
    QList<WeeklyItem> weekly_items;
    weekly_items.reserve(schedule_.size());
    for (const auto& entry_slot : schedule_) {
        const auto derived = schedule::weekly(
            entry_slot, now, schedule_stale_ || schedule_unconfirmed_, schedule_as_of_);
        if (!derived) {
            continue;
        }
        const auto* lib = entryFor(entry_slot.anime.slug);
        const auto title = !entry_slot.anime.title.isEmpty()
                               ? entry_slot.anime.title
                               : (lib ? lib->title : entry_slot.anime.slug);
        const auto poster = !entry_slot.anime.posterUrl.isEmpty() ? entry_slot.anime.posterUrl
                                                                  : (lib ? lib->posterUrl : QUrl());
        const auto backdrop = !entry_slot.anime.backdropUrl.isEmpty()
                                  ? entry_slot.anime.backdropUrl
                                  : (lib ? lib->backdropUrl : QUrl());
        weekly_items.append({.slug = entry_slot.anime.slug,
                             .title = title,
                             .posterUrl = poster.toString(),
                             .backdropUrl = backdrop.toString(),
                             .category = entry_slot.anime.category
                                             ? display::category(entry_slot.anime.category->name)
                                             : QString(),
                             .slot = *derived,
                             .inLibrary = lib != nullptr && !lib->archived,
                             .followed = lib && !lib->archived && !lib->watchLater});
    }
    std::ranges::sort(weekly_items, [](const WeeklyItem& a, const WeeklyItem& b) {
        if (a.slot.weekday != b.slot.weekday) {
            return a.slot.weekday < b.slot.weekday;
        }
        if (a.slot.slotMinutes != b.slot.slotMinutes) {
            return a.slot.slotMinutes < b.slot.slotMinutes;
        }
        return QString::localeAwareCompare(a.title, b.title) < 0;
    });

    QVariantList weekly_list;
    weekly_list.reserve(weekly_items.size());
    for (const auto& item : weekly_items) {
        weekly_list.append(
            QVariantMap{{QStringLiteral("slug"), item.slug},
                        {QStringLiteral("title"), item.title},
                        {QStringLiteral("posterUrl"), item.posterUrl},
                        {QStringLiteral("backdropUrl"), item.backdropUrl},
                        {QStringLiteral("episode"), display::episodeNumber(item.slot.number)},
                        {QStringLiteral("episodeNumber"), item.slot.number},
                        {QStringLiteral("time"), item.slot.time},
                        {QStringLiteral("slotMinutes"), item.slot.slotMinutes},
                        {QStringLiteral("weekday"), item.slot.weekday},
                        {QStringLiteral("isToday"), item.slot.isToday},
                        {QStringLiteral("state"), item.slot.state},
                        {QStringLiteral("stateLabel"), item.slot.stateLabel},
                        {QStringLiteral("until"), item.slot.until},
                        {QStringLiteral("category"), item.category},
                        {QStringLiteral("inLibrary"), item.inLibrary},
                        // For "Solo los que sigo": one kept for later is not.
                        {QStringLiteral("followed"), item.followed}});
    }

    const int next_upcoming_count = static_cast<int>(today_entries.size());
    const bool upcoming_changed = (upcoming_list != upcoming_) || (days != upcoming_days_) ||
                                  (next_upcoming_count != upcoming_count_);
    const auto next_since = schedule_offline_ ? since(schedule_as_of_, now) : QString();
    const bool weekly_changed = weekly_list != weekly_schedule_;
    // What is left until an episode is the week's page's alone.
    const auto same_airing = [](const QVariant& a, const QVariant& b) {
        auto one = a.toMap();
        auto other = b.toMap();
        one.remove(QStringLiteral("until"));
        other.remove(QStringLiteral("until"));
        return one == other;
    };
    const bool airings_changed =
        weekly_changed && !std::ranges::equal(weekly_list, weekly_schedule_, same_airing);
    const bool schedule_changed =
        upcoming_changed || airings_changed || (next_today_weekday != today_weekday_) ||
        (next_today_heading != today_heading_) || (next_since != schedule_since_) || force_emit;

    upcoming_ = std::move(upcoming_list);
    upcoming_days_ = std::move(days);
    upcoming_count_ = next_upcoming_count;
    weekly_schedule_ = std::move(weekly_list);
    today_weekday_ = next_today_weekday;
    today_heading_ = next_today_heading;
    schedule_since_ = next_since;

    if (upcoming_changed || force_emit) {
        emit upcomingChanged();
    }
    if (schedule_changed) {
        emit scheduleChanged();
    }
    if (weekly_changed) {
        emit weeklyScheduleChanged();
    }
}

void LibraryModel::updateFeatured(const std::optional<NextOffer>& next) {
    const auto* entry = featured_slug_.isEmpty() ? nullptr : entryFor(featured_slug_);
    QVariantMap featured;
    if (next) {
        const auto& work = next->work;
        featured = {{QStringLiteral("slug"), work.slug},
                    {QStringLiteral("title"), work.title},
                    {QStringLiteral("backdropUrl"), work.backdropUrl},
                    {QStringLiteral("posterUrl"), work.posterUrl},
                    {QStringLiteral("detail"), QStringLiteral("Secuela de ") + next->after},
                    {QStringLiteral("progress"), -1.0},
                    {QStringLiteral("action"), QStringLiteral("open")},
                    {QStringLiteral("actionText"), QStringLiteral("Seguir con ") + work.title},
                    {QStringLiteral("episodeLabel"), QString()},
                    {QStringLiteral("unwatchedOnDisk"), 0},
                    {QStringLiteral("statusText"), display::status(work.status)},
                    {QStringLiteral("genres"), entry ? formatGenres(entry->genres) : QString()},
                    {QStringLiteral("hasBackdrop"), !work.backdropUrl.isEmpty()},
                    {QStringLiteral("remainingText"), QString()}};
    } else if (entry && entry->resumeNumber) {
        // The line reads as the posters' beside it; the button only says what it does.
        double progress = -1;
        QString remaining_text;
        if (entry->resumePositionMs > 0 && entry->resumeDurationMs > 0) {
            progress = std::clamp(
                static_cast<double>(entry->resumePositionMs) / entry->resumeDurationMs, 0.0, 1.0);
            if (entry->resumeDurationMs > entry->resumePositionMs) {
                const qint64 secs = (entry->resumeDurationMs - entry->resumePositionMs) / 1000;
                remaining_text = display::remainingPhrase(secs, true);
            }
        } else if (entry->resumePositionMs <= 0) {
            progress = progressOf(*entry);
        }
        // It is on disk: the button plays it.
        featured = {{QStringLiteral("slug"), entry->slug},
                    {QStringLiteral("title"), entry->title},
                    {QStringLiteral("backdropUrl"), entry->backdropUrl},
                    {QStringLiteral("posterUrl"), entry->posterUrl},
                    {QStringLiteral("detail"), readyCaption(*entry)},
                    {QStringLiteral("progress"), progress},
                    {QStringLiteral("action"), QStringLiteral("play")},
                    {QStringLiteral("actionText"),
                     started(*entry) ? QStringLiteral("Continuar") : QStringLiteral("Empezar")},
                    {QStringLiteral("episodeLabel"),
                     isSingle(*entry) ? QString() : display::episode(*entry->resumeNumber)},
                    {QStringLiteral("unwatchedOnDisk"), entry->unwatchedOnDisk},
                    {QStringLiteral("statusText"), display::status(entry->status)},
                    {QStringLiteral("genres"), formatGenres(entry->genres)},
                    {QStringLiteral("hasBackdrop"),
                     entry->backdropUrl.isValid() && !entry->backdropUrl.isEmpty()},
                    {QStringLiteral("remainingText"), remaining_text}};
    }
    if (featured != featured_) {
        featured_ = std::move(featured);
        emit featuredChanged();
    }
}

void LibraryModel::rebuildRows(bool force_groups_emit) {
    struct DraftRow {
        int entry = -1;
        qint64 group = 0;
        int depth = 0;
        int score = 0;
    };
    QList<DraftRow> draft;
    QSet<QString> in_group;
    int shown_count = 0;
    if (grouped_) {
        for (const auto& group : franchises_) {
            int visible_members = 0;
            int best = 0;
            const bool group_named = named(group.title);
            for (const auto& slug : group.members) {
                const auto idx = entry_index_.constFind(slug);
                if (idx == entry_index_.cend())
                    continue;
                in_group.insert(slug);
                if (shown(entries_[*idx], group_named)) {
                    ++visible_members;
                    best = std::max(best, entries_[*idx].score.value_or(0));
                }
            }
            if (visible_members == 0)
                continue;
            shown_count += visible_members;
            draft.append({-1, group.id, 0, best});
        }
    }
    for (int i = 0; i < entries_.size(); ++i) {
        if (shown(entries_[i], false) && !in_group.contains(entries_[i].slug)) {
            draft.append({i, 0, 0, entries_[i].score.value_or(0)});
            ++shown_count;
        }
    }
    shown_count_ = shown_count;
    const auto title_key = [this](const DraftRow& row) {
        if (row.entry >= 0)
            return sortKey(entries_[row.entry].title);
        const auto* group = franchiseFor(row.group);
        return group ? sortKey(group->title) : QString();
    };
    std::ranges::stable_sort(draft, [&](const DraftRow& a, const DraftRow& b) {
        if (order_ == Order::Score && a.score != b.score)
            return a.score > b.score;
        return QString::localeAwareCompare(title_key(a), title_key(b)) < 0;
    });
    if (grouped_) {
        for (int row = 0; row < draft.size(); ++row) {
            const auto id = draft[row].group;
            if (!id || !unfolded(id))
                continue;
            const auto* group = franchiseFor(id);
            if (!group)
                continue;
            QList<int> members;
            const bool group_named = named(group->title);
            for (const auto& slug : group->members) {
                const auto idx = entry_index_.constFind(slug);
                if (idx != entry_index_.cend() && shown(entries_[*idx], group_named))
                    members.append(*idx);
            }
            std::ranges::stable_sort(members, [this](int a, int b) {
                const auto ay = entries_[a].startYear.value_or(9999);
                const auto by = entries_[b].startYear.value_or(9999);
                return ay == by
                           ? QString::localeAwareCompare(entries_[a].title, entries_[b].title) < 0
                           : ay < by;
            });
            for (int member : members)
                draft.insert(++row, {member, id, 1});
        }
    }

    QList<Row> rows;
    rows.reserve(draft.size());
    overview_.clear();
    // Under "Sin empezar", "Vistos" or "Ver más tarde", where the user is says nothing: what the
    // work is does.
    const bool state_said =
        search_.isEmpty() && (filter_ == Filter::NotStarted || filter_ == Filter::Watched ||
                              filter_ == Filter::WatchLater);
    for (const auto& item : draft) {
        if (item.entry >= 0) {
            const auto& entry = entries_[item.entry];
            QString row_title = entry.title;
            if (item.depth > 0) {
                if (const auto* group = franchiseFor(item.group))
                    row_title = distinctTitle(entry.title, group->title);
            }
            rows.append({.slug = entry.slug,
                         .title = std::move(row_title),
                         .posterUrl = entry.posterUrl,
                         .caption = captionOf(entry),
                         .progress = progressOf(entry),
                         .fresh = entry.newEpisodes > 0,
                         .favorite = entry.favorite,
                         .group = item.group,
                         .isGroup = false,
                         .depth = item.depth,
                         .expanded = item.group != 0 && unfolded(item.group),
                         .ready = entry.unwatchedOnDisk > 0,
                         .problem = problemOf(failures_.value(entry.slug)),
                         .score = entry.score.value_or(0)});
            if (item.depth == 0) {
                auto card = workMap(entry);
                card.insert(QStringLiteral("groupId"), 0);
                if (state_said)
                    card.insert(QStringLiteral("caption"), card.value(QStringLiteral("facts")));
                overview_.append(card);
            }
            continue;
        }
        const auto* group = franchiseFor(item.group);
        if (!group)
            continue;
        QList<int> matched;
        const bool group_named = named(group->title);
        bool group_ready = false;
        bool group_fresh = false;
        QList<double> group_failures;
        for (const auto& slug : group->members) {
            const auto idx = entry_index_.constFind(slug);
            if (idx == entry_index_.cend())
                continue;
            if (entries_[*idx].unwatchedOnDisk > 0) {
                group_ready = true;
            }
            if (shown(entries_[*idx], group_named)) {
                matched.append(*idx);
                group_fresh = group_fresh || entries_[*idx].newEpisodes > 0;
                group_failures.append(failures_.value(slug));
            }
        }
        std::ranges::sort(matched);
        QUrl poster;
        for (const int idx : matched) {
            if (!entries_[idx].posterUrl.isEmpty()) {
                poster = entries_[idx].posterUrl;
                break;
            }
        }
        const auto count = matched.size(); // the works that pass, as the filter counts them
        const QString caption =
            count == 1 ? QStringLiteral("1 entrega") : QStringLiteral("%1 entregas").arg(count);
        rows.append({.slug = {},
                     .title = group->title,
                     .posterUrl = poster,
                     .caption = caption,
                     .progress = -1.0,
                     // Folded, it speaks for its works; unfolded, each one shows its own.
                     .fresh = group_fresh && !unfolded(group->id),
                     .favorite = false,
                     .group = group->id,
                     .isGroup = true,
                     .depth = 0,
                     .expanded = unfolded(group->id),
                     .ready = group_ready,
                     .problem = unfolded(group->id) ? QString() : problemOf(group_failures)});
        overview_.append(QVariantMap{{QStringLiteral("groupId"), group->id},
                                     {QStringLiteral("slug"), QString()},
                                     {QStringLiteral("title"), group->title},
                                     {QStringLiteral("posterUrl"), poster},
                                     {QStringLiteral("caption"), caption},
                                     {QStringLiteral("fresh"), group_fresh},
                                     {QStringLiteral("progress"), -1.0}});
    }

    bool has_groups = false;
    bool all_expanded = true;
    for (const auto& row : rows) {
        if (row.isGroup) {
            has_groups = true;
            if (!row.expanded) {
                all_expanded = false;
            }
        }
    }
    if (!has_groups) {
        all_expanded = false;
    }
    const bool groups_changed = (has_groups_ != has_groups) || (all_expanded_ != all_expanded);
    has_groups_ = has_groups;
    all_expanded_ = all_expanded;

    const auto row_key = [](const Row& row) {
        return row.isGroup ? QStringLiteral("g:") + QString::number(row.group)
                           : QStringLiteral("a:") + row.slug;
    };
    const auto diff_roles = [](const Row& a, const Row& b) {
        QList<int> roles;
        if (a.slug != b.slug) {
            roles.append(SlugRole);
        }
        if (a.title != b.title) {
            roles.append(TitleRole);
            roles.append(Qt::DisplayRole);
        }
        if (a.posterUrl != b.posterUrl) {
            roles.append(PosterRole);
        }
        if (a.caption != b.caption) {
            roles.append(CaptionRole);
        }
        if (a.progress != b.progress) {
            roles.append(ProgressRole);
        }
        if (a.fresh != b.fresh) {
            roles.append(FreshRole);
        }
        if (a.problem != b.problem) {
            roles.append(ProblemRole);
        }
        if (a.favorite != b.favorite) {
            roles.append(FavoriteRole);
        }
        if (a.group != b.group) {
            roles.append(GroupIdRole);
        }
        if (a.isGroup != b.isGroup) {
            roles.append(IsGroupRole);
        }
        if (a.depth != b.depth) {
            roles.append(DepthRole);
        }
        if (a.expanded != b.expanded) {
            roles.append(ExpandedRole);
        }
        if (a.ready != b.ready) {
            roles.append(ReadyRole);
        }
        if (a.score != b.score) {
            roles.append(ScoreRole);
        }
        return roles;
    };
    const auto unique_keys = [&row_key](const QList<Row>& list) {
        QSet<QString> seen;
        seen.reserve(list.size());
        for (const auto& row : list) {
            const auto key = row_key(row);
            if (seen.contains(key)) {
                return false;
            }
            seen.insert(key);
        }
        return true;
    };

    emit rowsAboutToChange();
    // Reconcile incrementally by stable row identity so expanding/collapsing franchises and
    // refreshes keep ListView delegates, currentIndex, and scroll position intact. Another order
    // moves nearly every row: one reset costs less than a thousand moves.
    const bool reordered = std::exchange(rows_order_, order_) != order_;
    if (!reordered && unique_keys(rows_) && unique_keys(rows)) {
        QSet<QString> wanted;
        wanted.reserve(rows.size());
        for (const auto& row : rows) {
            wanted.insert(row_key(row));
        }
        for (qsizetype i = rows_.size() - 1; i >= 0;) {
            if (wanted.contains(row_key(rows_[i]))) {
                --i;
                continue;
            }
            qsizetype first = i;
            while (first > 0 && !wanted.contains(row_key(rows_[first - 1]))) {
                --first;
            }
            beginRemoveRows({}, static_cast<int>(first), static_cast<int>(i));
            rows_.remove(first, i - first + 1);
            endRemoveRows();
            i = first - 1;
        }

        QSet<QString> in_current;
        in_current.reserve(rows_.size());
        for (const auto& row : rows_) {
            in_current.insert(row_key(row));
        }

        for (qsizetype i = 0; i < rows.size();) {
            const auto key = row_key(rows[i]);
            if (i < rows_.size() && row_key(rows_[i]) == key) {
                if (const auto roles = diff_roles(rows_[i], rows[i]); !roles.isEmpty()) {
                    rows_[i] = rows[i];
                    const auto idx = index(static_cast<int>(i));
                    emit dataChanged(idx, idx, roles);
                }
                ++i;
                continue;
            }
            if (!in_current.contains(key)) {
                qsizetype last = i;
                while (last + 1 < rows.size() && !in_current.contains(row_key(rows[last + 1]))) {
                    ++last;
                }
                beginInsertRows({}, static_cast<int>(i), static_cast<int>(last));
                rows_.reserve(rows_.size() + (last - i + 1));
                for (qsizetype k = i; k <= last; ++k) {
                    rows_.insert(k, rows[k]);
                    in_current.insert(row_key(rows[k]));
                }
                endInsertRows();
                i = last + 1;
                continue;
            }
            qsizetype found = -1;
            for (qsizetype j = i + 1; j < rows_.size(); ++j) {
                if (row_key(rows_[j]) == key) {
                    found = j;
                    break;
                }
            }
            if (found > i) {
                beginMoveRows({}, static_cast<int>(found), static_cast<int>(found), {},
                              static_cast<int>(i));
                rows_.move(found, i);
                endMoveRows();
                if (const auto roles = diff_roles(rows_[i], rows[i]); !roles.isEmpty()) {
                    rows_[i] = rows[i];
                    const auto idx = index(static_cast<int>(i));
                    emit dataChanged(idx, idx, roles);
                }
            }
            ++i;
        }
    } else {
        beginResetModel();
        rows_ = std::move(rows);
        endResetModel();
    }
    emit rowsChanged();
    emit countChanged();
    if (groups_changed || force_groups_emit) {
        emit groupsChanged();
    }
}

int LibraryModel::indexOf(const QString& slug) const {
    for (int row = 0; row < rows_.size(); ++row) {
        if (!rows_[row].isGroup && rows_[row].slug == slug) {
            return row;
        }
    }
    return -1;
}

int LibraryModel::rowFor(const QString& slug) const {
    const int row = indexOf(slug);
    if (row >= 0 || slug.isEmpty())
        return row;
    const auto group = std::ranges::find_if(
        franchises_, [&](const auto& franchise) { return franchise.members.contains(slug); });
    return group == franchises_.end() ? -1 : indexOfGroup(group->id);
}

QString LibraryModel::slugAt(int row) const {
    return row >= 0 && row < rows_.size() && !rows_[row].isGroup ? rows_[row].slug : QString();
}

bool LibraryModel::contains(const QString& slug) const {
    return entry_index_.contains(slug);
}

QVariantMap LibraryModel::franchiseStep(const QString& slug) const {
    const auto it = member_franchise_index_.constFind(slug);
    if (it == member_franchise_index_.cend())
        return {};
    const auto& group = franchises_[*it];
    if (group.members.size() < 2)
        return {};
    // Its letters and digits alone: "Ansatsu Kyoushitsu" names the series "Ansatsu Kyoushitsu".
    const auto letters = [](const QString& text) {
        QString kept;
        for (const auto c : text) {
            if (c.isLetterOrNumber())
                kept.append(c.toCaseFolded());
        }
        return kept;
    };
    const auto* entry = entryFor(slug);
    if (entry && letters(entry->title) == letters(group.title))
        return {};
    return {{QStringLiteral("id"), group.id}, {QStringLiteral("title"), group.title}};
}

int LibraryModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant LibraryModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size()) {
        return {};
    }
    const auto& row = rows_[index.row()];
    switch (role) {
    case SlugRole:
        return row.slug;
    case TitleRole:
    case Qt::DisplayRole:
        return row.title;
    case PosterRole:
        return row.posterUrl;
    case CaptionRole:
        return row.caption;
    case ProgressRole:
        return row.progress;
    case FreshRole:
        return row.fresh;
    case FavoriteRole:
        return row.favorite;
    case GroupIdRole:
        return row.group;
    case IsGroupRole:
        return row.isGroup;
    case DepthRole:
        return row.depth;
    case ExpandedRole:
        return row.expanded;
    case ReadyRole:
        return row.ready;
    case ProblemRole:
        return row.problem;
    case ScoreRole:
        return row.score;
    default:
        return {};
    }
}

void LibraryModel::setArchivedOnly(bool archived) {
    if (archived_only_ == archived)
        return;
    archived_only_ = archived;
    collapsed_filtered_.clear();
    emit archivedOnlyChanged();
    reload();
}

int LibraryModel::indexOfGroup(qint64 id) const {
    for (int row = 0; row < rows_.size(); ++row)
        if (rows_[row].isGroup && rows_[row].group == id)
            return row;
    return -1;
}

qint64 LibraryModel::groupAt(int row) const {
    return row >= 0 && row < rows_.size() && rows_[row].isGroup ? rows_[row].group : 0;
}

void LibraryModel::toggleGroup(qint64 id) {
    auto& set = filterActive() ? collapsed_filtered_ : expanded_;
    if (set.contains(id)) {
        set.remove(id);
    } else {
        set.insert(id);
    }
    rebuildRows(true);
}

void LibraryModel::expandAll() {
    bool mutated = false;
    if (filterActive()) {
        if (!collapsed_filtered_.isEmpty()) {
            collapsed_filtered_.clear();
            mutated = true;
        }
    } else {
        for (const auto& group : franchises_) {
            if (!expanded_.contains(group.id)) {
                expanded_.insert(group.id);
                mutated = true;
            }
        }
    }
    if (!mutated) {
        return;
    }
    rebuildRows(true);
}

void LibraryModel::collapseAll() {
    bool mutated = false;
    if (filterActive()) {
        for (const auto& group : franchises_) {
            if (!collapsed_filtered_.contains(group.id)) {
                collapsed_filtered_.insert(group.id);
                mutated = true;
            }
        }
    } else {
        if (!expanded_.isEmpty()) {
            expanded_.clear();
            mutated = true;
        }
    }
    if (!mutated) {
        return;
    }
    rebuildRows(true);
}

QVariantMap LibraryModel::workMap(const LibraryEntry& entry) const {
    const bool single = isSingle(entry);
    // "TV · 2012 · 26 ep.": what the work is, short enough for a card.
    QStringList facts;
    if (!entry.category.isEmpty()) {
        facts.append(display::category(entry.category));
    }
    if (entry.startYear) {
        facts.append(QString::number(*entry.startYear));
    }
    if (const int count = std::max(entry.episodeCount.value_or(0), entry.knownEpisodes);
        count > 1) {
        facts.append(QStringLiteral("%1 ep.").arg(count));
    }
    // Where the user is with it: "Siguiente: Ep. 6".
    QString state = QStringLiteral("Sin empezar");
    if (entry.resumeNumber && entry.resumePositionMs > 0) {
        state =
            single ? QStringLiteral("Continuar")
                   : QStringLiteral("Continuar ep. ") + display::episodeNumber(*entry.resumeNumber);
    } else if (entry.resumeNumber && entry.watchedEpisodes > 0) {
        state = QStringLiteral("Siguiente: ") + display::shortEpisode(*entry.resumeNumber);
    } else if (entry.finished()) {
        state = QStringLiteral("Visto");
    } else if (entry.watchedEpisodes > 0) {
        state = QStringLiteral("Al día");
    }
    // The poster's own button, as on the home: play the episode it goes on with, or fetch it.
    QString action;
    if (entry.resumeNumber && !entry.finished()) {
        if (entry.resumeOnDisk) {
            action = QStringLiteral("play");
        } else if (!downloads_.activeTaskFor(entry.slug, *entry.resumeNumber)) {
            action = QStringLiteral("download");
        }
    }
    return {{QStringLiteral("slug"), entry.slug},
            {QStringLiteral("facts"), facts.join(QStringLiteral(" · "))},
            {QStringLiteral("state"), state},
            {QStringLiteral("action"), action},
            {QStringLiteral("fresh"), entry.newEpisodes > 0},
            {QStringLiteral("title"), entry.title},
            {QStringLiteral("posterUrl"), entry.posterUrl},
            {QStringLiteral("caption"), captionOf(entry)},
            {QStringLiteral("progress"), progressOf(entry)},
            {QStringLiteral("archived"), entry.archived},
            {QStringLiteral("score"), entry.score.value_or(0)},
            {QStringLiteral("watchLater"), entry.watchLater},
            {QStringLiteral("bytesText"),
             entry.downloadedBytes > 0 ? display::bytes(entry.downloadedBytes) : QString()},
            {QStringLiteral("diskText"),
             entry.downloadedEpisodes > 0
                 ? (single ? QStringLiteral("En disco")
                    : entry.downloadedEpisodes == 1
                        ? QStringLiteral("1 episodio en disco")
                        : QStringLiteral("%1 episodios en disco").arg(entry.downloadedEpisodes))
                 : QStringLiteral("Sin archivos locales")}};
}

void LibraryModel::openFranchise(qint64 id) {
    selected_franchise_ = id;
    rebuildFranchise();
}

void LibraryModel::rebuildFranchise() {
    QVariantMap value;
    if (const auto* it = franchiseFor(selected_franchise_)) {
        QVariantList works;
        QStringList slugs;
        QUrl backdrop;
        QUrl poster;
        int files = 0;
        int episodes = 0;
        qint64 bytes = 0;
        int started_works = 0;
        int watched = 0;
        std::optional<int> first_year;
        std::optional<int> last_year;
        QList<const LibraryEntry*> members;
        for (const auto& slug : it->members) {
            if (const auto* entry = entryFor(slug); entry && entry->archived == archived_only_) {
                members.append(entry);
            }
        }
        std::ranges::stable_sort(members, [](const LibraryEntry* a, const LibraryEntry* b) {
            const auto ay = a->startYear.value_or(9999);
            const auto by = b->startYear.value_or(9999);
            return ay == by ? QString::localeAwareCompare(a->title, b->title) < 0 : ay < by;
        });
        for (const auto* member : members) {
            const auto& entry = *member;
            auto work = workMap(entry);
            // Under its franchise, a work goes by what sets it apart.
            work.insert(QStringLiteral("shortTitle"), distinctTitle(entry.title, it->title));
            works.append(work);
            if (backdrop.isEmpty())
                backdrop = entry.backdropUrl;
            if (poster.isEmpty())
                poster = entry.posterUrl;
            files += entry.downloadedEpisodes;
            episodes += entry.knownEpisodes;
            bytes += entry.downloadedBytes;
            slugs.append(entry.slug);
            started_works += started(entry) ? 1 : 0;
            watched += entry.watchedEpisodes;
            if (entry.startYear) {
                first_year = std::min(first_year.value_or(*entry.startYear), *entry.startYear);
                last_year = std::max(last_year.value_or(*entry.startYear), *entry.startYear);
            }
        }
        // The work the main button goes on with: the first one under way; else the first one
        // not seen after the last one seen, else before it. All seen, none.
        const auto pending = [](const LibraryEntry* entry) {
            return entry->resumeNumber && !entry->finished();
        };
        const auto under_way = std::ranges::find_if(
            members, [&](const LibraryEntry* entry) { return pending(entry) && started(*entry); });
        const auto last_seen =
            std::ranges::find_if(members | std::views::reverse,
                                 [](const LibraryEntry* entry) { return entry->finished(); });
        const auto after = std::find_if(last_seen.base(), members.end(), pending);
        const auto first = std::ranges::find_if(members, pending);
        const LibraryEntry* next = under_way != members.end() ? *under_way
                                   : after != members.end()   ? *after
                                   : first != members.end()   ? *first
                                                              : nullptr;
        // The years head the page; the rest goes beside the main button.
        QString facts;
        if (first_year) {
            facts = *first_year == *last_year
                        ? QString::number(*first_year)
                        : QStringLiteral("%1–%2").arg(*first_year).arg(*last_year);
        }
        const auto figure = [](const QString& caption, const QString& value,
                               double progress = -1.0) {
            return QVariantMap{{QStringLiteral("caption"), caption},
                               {QStringLiteral("value"), value},
                               {QStringLiteral("progress"), progress},
                               {QStringLiteral("problem"), false}};
        };
        // Beside the main button: which work it goes on with, how many are seen, what is on
        // disk. The button says what a press does with that work's next episode, as an anime's
        // does: watch it, or bring it to disk.
        QVariantList figures;
        QString next_text;
        QString next_action;
        if (next) {
            figures.append(
                figure(QStringLiteral("Entrega"), distinctTitle(next->title, it->title)));
            // A film is not counted in episodes, as its card does not.
            const bool single = next->episodeCount.value_or(0) == 1 ||
                                (!next->episodeCount && next->knownEpisodes == 1 &&
                                 next->status == api::AnimeStatus::Finished);
            const auto number = *next->resumeNumber;
            const auto episode =
                single ? QString() : QStringLiteral(" ep. ") + display::episodeNumber(number);
            const auto download = single ? QStringLiteral(" la descarga") : episode;
            if (next->resumeOnDisk) {
                next_action = QStringLiteral("play");
                next_text = (next->resumePositionMs > 0 ? QStringLiteral("Continuar")
                                                        : QStringLiteral("Ver")) +
                            episode;
            } else if (const auto task = downloads_.activeTaskFor(next->slug, number)) {
                if (task->state == downloads::TaskState::Paused) {
                    next_action = QStringLiteral("resume");
                    next_text = QStringLiteral("Reanudar") + download;
                } else if (task->state == downloads::TaskState::Failed) {
                    next_action = QStringLiteral("retry");
                    next_text = QStringLiteral("Reintentar") + download;
                } else {
                    next_action = QStringLiteral("busy"); // on its way: nothing to press
                    next_text = QStringLiteral("Descargando") + episode;
                }
            } else {
                next_action = QStringLiteral("download");
                next_text = QStringLiteral("Descargar") + episode;
            }
        }
        // Episodes, as an anime's page counts them: "30/52", then "4/52 · 532 MB".
        if (started_works > 0 && episodes > 0) {
            figures.append(figure(QStringLiteral("Vistos"),
                                  QStringLiteral("%1/%2").arg(watched).arg(episodes),
                                  std::clamp(static_cast<double>(watched) / episodes, 0.0, 1.0)));
        }
        // Counted as an anime's are: "195/196 · 44,0 GB".
        if (files > 0) {
            figures.append(figure(QStringLiteral("En disco"),
                                  QStringLiteral("%1/%2 · ").arg(files).arg(episodes) +
                                      display::bytes(bytes)));
        }
        value = {{QStringLiteral("id"), it->id},
                 {QStringLiteral("title"), it->title},
                 {QStringLiteral("works"), works},
                 {QStringLiteral("slugs"), slugs},
                 {QStringLiteral("backdropUrl"), backdrop},
                 {QStringLiteral("posterUrl"), poster},
                 {QStringLiteral("files"), files},
                 {QStringLiteral("facts"), facts},
                 {QStringLiteral("figures"), figures},
                 {QStringLiteral("nextSlug"), next ? next->slug : QString()},
                 {QStringLiteral("nextText"), next_text},
                 // play, download, resume, retry; busy while its download runs or waits.
                 {QStringLiteral("nextAction"), next_action}};
    }
    if (value != franchise_) {
        franchise_ = std::move(value);
        emit franchiseChanged();
    }
}

bool LibraryModel::report(const library::Stored<void>& result) {
    if (!result) {
        qWarning("library model: %s", qPrintable(result.error().message));
    }
    const auto error = result ? QString() : display::storageError(result.error().message);
    if (error_ != error) {
        error_ = error;
        emit errorChanged();
    }
    return result.has_value();
}

bool LibraryModel::archive(const QStringList& slugs, bool archived) {
    for (const auto& slug : slugs) {
        if (!report(library_.archive(slug, archived))) {
            reload();
            return false;
        }
    }
    reload();
    return true;
}

bool LibraryModel::removePersonal(const QStringList& slugs) {
    for (const auto& slug : slugs) {
        if (!report(library_.remove(slug))) {
            reload();
            return false;
        }
    }
    reload();
    return true;
}

bool LibraryModel::setFranchiseMember(qint64 id, const QString& slug, bool included) {
    if (!report(library_.repository().setFranchiseMember(id, slug, included)))
        return false;
    library_.announce(slug);
    reload();
    return true;
}

QVariantList LibraryModel::memberChoices(qint64 id) const {
    const auto* group = franchiseFor(id);
    QSet<QString> existing;
    if (group) {
        existing = QSet<QString>(group->members.cbegin(), group->members.cend());
    }
    QVariantList choices;
    for (const auto& entry : entries_) {
        if (existing.contains(entry.slug))
            continue;
        choices.append(workMap(entry));
    }
    return choices;
}

bool LibraryModel::createFranchise(const QString& title, const QString& slug) {
    if (title.trimmed().isEmpty() || !contains(slug))
        return false;
    auto created = library_.repository().createFranchise(title.trimmed(), slug);
    if (!created)
        return report(std::unexpected(created.error()));
    report({});
    library_.announce(slug);
    reload();
    openFranchise(*created);
    return true;
}

QHash<int, QByteArray> LibraryModel::roleNames() const {
    static const QHash<int, QByteArray> kRoles{
        {SlugRole, "slug"},         {TitleRole, "title"},       {PosterRole, "posterUrl"},
        {CaptionRole, "caption"},   {ProgressRole, "progress"}, {FreshRole, "fresh"},
        {FavoriteRole, "favorite"}, {GroupIdRole, "groupId"},   {IsGroupRole, "isGroup"},
        {DepthRole, "depth"},       {ExpandedRole, "expanded"}, {ReadyRole, "ready"},
        {ProblemRole, "problem"},   {ScoreRole, "score"},
    };
    return kRoles;
}

} // namespace animehub::app
