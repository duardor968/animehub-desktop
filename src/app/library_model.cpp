#include "library_model.h"

#include "display.h"
#include "row_reconcile.h"
#include "schedule.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>
#include <utility>

namespace animehub::app {
namespace {

using library::LibraryEntry;

// Where a task is, as far as a row tells.
enum class Stage { Gone, Failed, Running, Waiting, Paused, Later };

Stage stageOf(const downloads::Task& task) {
    using downloads::TaskState;
    switch (task.state) {
    case TaskState::Queued:
    case TaskState::Waiting:
        return Stage::Waiting;
    case TaskState::Resolving:
    case TaskState::Downloading:
    case TaskState::Verifying:
        return Stage::Running;
    case TaskState::Paused:
        return task.held ? Stage::Later : Stage::Paused;
    case TaskState::Failed:
        return Stage::Failed;
    case TaskState::Completed:
    case TaskState::Cancelled:
        break;
    }
    return Stage::Gone;
}

// A film, or anything told as one episode.
bool isSingle(const LibraryEntry& entry) {
    return entry.episodeCount.value_or(0) == 1 ||
           (!entry.episodeCount && entry.knownEpisodes == 1 &&
            entry.status == api::AnimeStatus::Finished);
}

// The same of a work known by its card alone.
bool isSingle(const library::AnimeRecord& record) {
    return record.episodeCount.value_or(record.category == u"Película" ? 1 : 0) == 1;
}

// As the page of an anime names it.
QString batchText(int count, bool begun, bool later) {
    return display::downloadLabel(
        later, begun ? QStringLiteral("restantes") : QStringLiteral("todo"), count);
}

QList<double> unwatchedOf(const LibraryEntry& entry, QList<double> numbers) {
    numbers.removeIf([&entry](double number) { return !entry.missingEpisodes.contains(number); });
    return numbers;
}

QString episodeLabel(bool later, double number, bool single) {
    return display::downloadLabel(
        later, single ? QString() : QStringLiteral("ep. ") + display::episodeNumber(number));
}

int episodesOf(const LibraryEntry& entry) {
    return std::max(entry.episodeCount.value_or(0), entry.knownEpisodes);
}

// What is coming first; a franchise is where the first of its works is.
constexpr std::array kAiring{api::AnimeStatus::Airing, api::AnimeStatus::Paused,
                             api::AnimeStatus::Upcoming, api::AnimeStatus::Finished};
int airingRank(api::AnimeStatus status) {
    return static_cast<int>(std::ranges::find(kAiring, status) - kAiring.begin());
}

// "Ep. 9", "Ep. 9 a 11", "5 episodios" when they do not follow one another.
QString episodesText(QList<double> numbers) {
    std::ranges::sort(numbers);
    if (numbers.size() == 1) {
        return display::shortEpisode(numbers.first());
    }
    const bool run =
        numbers.last() - numbers.first() == static_cast<double>(numbers.size() - 1) &&
        std::ranges::all_of(numbers, [](double number) { return number == std::trunc(number); });
    return run ? display::shortEpisode(numbers.first()) + QStringLiteral(" a ") +
                     display::episodeNumber(numbers.last())
               : display::episodes(static_cast<int>(numbers.size()));
}

QString episodesNew(int count) {
    return count == 1 ? QStringLiteral("1 episodio nuevo")
                      : QStringLiteral("%1 episodios nuevos").arg(display::count(count));
}

} // namespace

LibraryModel::LibraryModel(library::LibraryService& library, downloads::DownloadManager& downloads,
                           api::ApiClient& api, QObject* parent)
    : QAbstractListModel(parent), library_(library), downloads_(downloads), api_(api),
      requests_(downloads, library) {
    reload_timer_.setSingleShot(true);
    reload_timer_.setInterval(40);
    connect(&reload_timer_, &QTimer::timeout, this, &LibraryModel::applyChanges);
    for (const auto signal :
         {&library::LibraryService::listChanged, &library::LibraryService::absencesChanged}) {
        connect(&library_, signal, this, [this] {
            reload_pending_ = true;
            reload_timer_.start();
        });
    }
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
        readTransfers();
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
    connect(&requests_, &DownloadRequests::laterChanged, &rebuild_timer_,
            qOverload<>(&QTimer::start));
    // The open franchise's button follows its download (paused, failed, done), wherever it is
    // changed from.
    franchise_timer_.setSingleShot(true);
    franchise_timer_.setInterval(300);
    connect(&franchise_timer_, &QTimer::timeout, this, &LibraryModel::rebuildFranchise);
    connect(&downloads_, &downloads::DownloadManager::taskChanged, this, [this](qint64 id) {
        const auto task = downloads_.task(id);
        // Its row says where it is: on its way, held, failed. A cancelled episode is missing again,
        // though its task may stay.
        if (task && static_cast<int>(stageOf(*task)) !=
                        transfer_stages_.value(id, static_cast<int>(Stage::Gone))) {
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
    posters_.setFilterRole(DepthRole);
    posters_.setFilterFixedString(QStringLiteral("0"));
    posters_.setSourceModel(this);
    readTransfers();
    reload();
}

void LibraryModel::readTransfers() {
    transfers_.clear();
    transfer_stages_.clear();
    for (const auto& task : downloads_.tasks()) {
        const auto stage = stageOf(task);
        transfer_stages_.insert(task.id, static_cast<int>(stage));
        if (stage == Stage::Gone) {
            continue;
        }
        auto& transfers = transfers_[task.slug];
        auto& list = stage == Stage::Failed    ? transfers.failed
                     : stage == Stage::Running ? transfers.running
                     : stage == Stage::Paused  ? transfers.paused
                     : stage == Stage::Later   ? transfers.held
                                               : transfers.waiting;
        list.append(task.number);
    }
}

QString LibraryModel::problemOf(const QList<double>& episodes, bool single) {
    if (episodes.isEmpty()) {
        return {};
    }
    return single ? QStringLiteral("Con error")
                  : QStringLiteral("Con error · ") + episodesText(episodes);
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
                const bool offline = result.error().offline();
                if (schedule_loaded_ && (!schedule_stale_ || schedule_offline_ != offline)) {
                    schedule_stale_ = true;
                    schedule_offline_ = offline;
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
            const bool offline = result->offline;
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
    return days == 1 ? QStringLiteral("ayer")
                     : QStringLiteral("hace %1 días").arg(display::count(days));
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

// "Continuar ep. 5" once a series is under way, "Ver ep. 1" before it begins.
QString LibraryModel::playText(const LibraryEntry& entry) {
    const bool single = isSingle(entry);
    const bool resume = single ? entry.resumePositionMs > 0 : started(entry);
    const auto verb = resume ? QStringLiteral("Continuar") : QStringLiteral("Ver");
    return single ? verb
                  : verb + QStringLiteral(" ep. ") + display::episodeNumber(*entry.resumeNumber);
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

QList<double> LibraryModel::heldOf(const LibraryEntry& entry) const {
    const auto held = transfers_.value(entry.slug).held;
    const auto unwatched = unwatchedOf(entry, held);
    return unwatched.isEmpty() ? held : unwatched;
}

DownloadRequests::Offer LibraryModel::offerOf(const LibraryEntry& entry) const {
    const auto missing = missingOf(entry);
    const auto held = heldOf(entry);
    return requests_.offer(missing, missing.isEmpty() ? held : unwatchedOf(entry, held));
}

bool LibraryModel::begun(const LibraryEntry& entry) const {
    return entry.watchedEpisodes > 0 || entry.downloadedEpisodes > 0 ||
           transfers_.contains(entry.slug);
}

QVariantMap LibraryModel::workState(const QString& slug, double episode) const {
    const auto* entry = entryFor(slug);
    const bool archived = entry != nullptr && entry->archived;
    QVariantMap state{{QStringLiteral("inLibrary"), entry != nullptr && !archived},
                      {QStringLiteral("archived"), archived},
                      {QStringLiteral("single"),
                       entry != nullptr ? isSingle(*entry) : isSingle(recordOf(slug, {}, {}))},
                      {QStringLiteral("link"), display::webPage(slug)},
                      {QStringLiteral("failed"), false},
                      {QStringLiteral("episode"), -1.0},
                      {QStringLiteral("next"), -1.0},
                      {QStringLiteral("missing"), QVariantList{}}};
    if (entry != nullptr) {
        const auto it = member_franchise_index_.constFind(slug);
        state.insert(QStringLiteral("favorite"), entry->favorite);
        state.insert(QStringLiteral("watchLater"), entry->watchLater);
        state.insert(QStringLiteral("franchise"),
                     it == member_franchise_index_.cend() ? 0 : franchises_[*it].id);
        state.insert(QStringLiteral("playText"),
                     entry->resumeNumber && entry->resumeOnDisk ? playText(*entry) : QString());
    }
    if (archived) {
        return state;
    }
    state.insert(QStringLiteral("failed"), !transfers_.value(slug).failed.isEmpty());
    if (entry != nullptr) {
        const auto [numbers, later] = offerOf(*entry);
        QVariantList missing;
        for (const auto number : numbers) {
            missing.append(number);
        }
        state.insert(QStringLiteral("missing"), missing);
        state.insert(QStringLiteral("later"), later);
        state.insert(QStringLiteral("downloadText"),
                     batchText(static_cast<int>(numbers.size()), begun(*entry), later));
        state.insert(QStringLiteral("next"), entry->resumeNumber.value_or(-1));
    }
    const auto task = episode >= 0 ? downloads_.activeTaskFor(slug, episode) : std::nullopt;
    if (episode >= 0 && (!task || task->held)) {
        const auto stored = library_.repository().episode(slug, episode);
        if (stored && (!*stored || !library_.repository().hasFile(**stored))) {
            state.insert(QStringLiteral("episode"), episode);
            state.insert(QStringLiteral("episodeLater"), !task && requests_.later());
        }
    }
    return state;
}

library::AnimeRecord LibraryModel::hint(const QString& slug) const {
    const auto slot = std::ranges::find(
        schedule_, slug, [](const api::ScheduleEntry& entry) { return entry.anime.slug; });
    return slot == schedule_.end() ? library::AnimeRecord{} : library::snapshotOf(slot->anime);
}

library::AnimeRecord LibraryModel::recordOf(const QString& slug, const QString& title,
                                            const QUrl& poster) const {
    if (const auto stored = library_.repository().anime(slug); stored && *stored) {
        return **stored;
    }
    if (const auto scheduled = hint(slug); !scheduled.slug.isEmpty()) {
        return scheduled;
    }
    library::AnimeRecord record;
    record.slug = slug;
    record.title = title;
    record.posterUrl = poster;
    return record;
}

void LibraryModel::addWork(const QString& slug, const QString& title, const QUrl& poster) {
    // Its details and episodes follow from the network.
    bringIn(slug, QStringLiteral("Añadido a la biblioteca"),
            [&] { return library_.add(recordOf(slug, title, poster)); });
}

void LibraryModel::bringIn(const QString& slug, const QString& text,
                           const std::function<library::Stored<void>()>& act) {
    if (contains(slug)) {
        return;
    }
    const auto changes = change({slug}, [&act](const QString& /*slug*/) { return act(); });
    if (!changes) {
        emit message(error_, true);
        return;
    }
    undo_ = [this, changes = *changes] { takeBack(changes); };
    emit quietlyUndoable(text);
    emit addedToLibrary(slug, text);
}

void LibraryModel::addForLater(const QString& slug, const QString& title, const QUrl& poster) {
    bringIn(slug, QStringLiteral("Añadido a Ver más tarde"),
            [&] { return library_.saveForLater(recordOf(slug, title, poster)); });
}

void LibraryModel::downloadWork(const QString& slug, const QString& title, const QUrl& poster,
                                const QList<double>& numbers) {
    const auto record = recordOf(slug, title, poster);
    const auto* entry = entryFor(slug);
    requests_.ask({{.slug = slug,
                    .title = record.title.isEmpty() ? title : record.title,
                    .numbers = numbers,
                    .single = entry != nullptr ? isSingle(*entry) : isSingle(record),
                    .join = [this, record] { return joinBy(record); }}});
}

DownloadRequests::Work LibraryModel::askedOf(const LibraryEntry& entry,
                                             const QList<double>& numbers) {
    return {.slug = entry.slug,
            .title = entry.title,
            .numbers = numbers,
            .single = isSingle(entry),
            .join = [this, record = static_cast<library::AnimeRecord>(entry)] {
                return joinBy(record);
            }};
}

// What is asked for joins the library, and one kept for later starts here.
library::Stored<void> LibraryModel::joinBy(const library::AnimeRecord& record) {
    if (!contains(record.slug)) {
        if (auto added = library_.add(record); !added) {
            return added;
        }
    }
    return library_.follow(record.slug); // also one just kept, which the cards do not have yet
}

// Where the user is with the anime; whether it airs is the page's business, not the list's.
QString LibraryModel::captionOf(const LibraryEntry& entry) {
    if (entry.watchLater) {
        return QStringLiteral("Ver más tarde");
    }
    if (entry.newEpisodes > 0) {
        return episodesNew(entry.newEpisodes);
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

// "Ep. 6 de 12 · quedan 15 min": the episode a press plays, and what is left of it.
QString LibraryModel::readyCaption(const LibraryEntry& entry) {
    const auto left = entry.resumePositionMs > 0 && entry.resumeDurationMs > entry.resumePositionMs
                          ? (entry.resumeDurationMs - entry.resumePositionMs) / 1000
                          : 0;
    if (isSingle(entry)) {
        if (left > 0) {
            return display::remainingPhrase(left, true);
        }
        return entry.category.isEmpty() ? QStringLiteral("En disco")
                                        : display::category(entry.category);
    }
    auto caption = display::shortEpisode(*entry.resumeNumber);
    // How many a series will have is not known by those out so far; once it is, the special ones
    // count too, as everywhere else.
    const int total =
        entry.episodeCount || entry.status == api::AnimeStatus::Finished ? episodesOf(entry) : 0;
    if (total > 0) {
        caption += QStringLiteral(" de %1").arg(display::count(total));
    }
    return left > 0 ? caption + QStringLiteral(" · ") + display::remainingPhrase(left) : caption;
}

// Shorter caption for a narrow card: drops " de N" first, then "quedan " if still tight.
QString LibraryModel::readyBrief(const LibraryEntry& entry) {
    const auto left = entry.resumePositionMs > 0 && entry.resumeDurationMs > entry.resumePositionMs
                          ? (entry.resumeDurationMs - entry.resumePositionMs) / 1000
                          : 0;
    if (left <= 0 || isSingle(entry)) {
        return {};
    }
    const auto ep = display::shortEpisode(*entry.resumeNumber);
    const auto phrase = ep + QStringLiteral(" · ") + display::remainingPhrase(left);
    const auto compact = ep + QStringLiteral(" · ") + display::remaining(left);
    const int total =
        entry.episodeCount || entry.status == api::AnimeStatus::Finished ? episodesOf(entry) : 0;
    if (total > 0) {
        return compact != phrase ? phrase + QChar(0x9c) + compact : phrase;
    }
    return compact != phrase ? compact : QString();
}

double LibraryModel::episodeProgress(const LibraryEntry& entry) {
    return entry.resumePositionMs > 0 && entry.resumeDurationMs > 0
               ? std::clamp(static_cast<double>(entry.resumePositionMs) / entry.resumeDurationMs,
                            0.0, 1.0)
               : -1;
}

// "TV · 2012 · 26 ep.": what the work is, short enough for a card.
QString LibraryModel::factsOf(const LibraryEntry& entry) {
    QStringList facts;
    if (!entry.category.isEmpty()) {
        facts.append(display::category(entry.category));
    }
    if (entry.startYear) {
        facts.append(QString::number(*entry.startYear));
    }
    if (const int count = episodesOf(entry); count > 1) {
        facts.append(QStringLiteral("%1 ep.").arg(display::count(count)));
    }
    return facts.join(QStringLiteral(" · "));
}

// What is going on with it now, else what it waits for, else where the user is; and the same in
// fewer letters, when it can be.
std::pair<QString, QString> LibraryModel::lineOf(const LibraryEntry& entry) const {
    const bool single = isSingle(entry);
    const auto line = [single](const QString& what,
                               const QList<double>& numbers) -> std::pair<QString, QString> {
        if (single) {
            return {what, {}};
        }
        const auto told = what + QStringLiteral(" · ");
        return {told + episodesText(numbers),
                numbers.size() > 1
                    ? told + QStringLiteral("%1 ep.").arg(display::count(numbers.size()))
                    : QString()};
    };
    const auto transfers = transfers_.value(entry.slug);
    if (!transfers.failed.isEmpty()) {
        return line(QStringLiteral("Con error"), transfers.failed);
    }
    if (!transfers.running.isEmpty()) {
        return line(QStringLiteral("Descargando"), transfers.running);
    }
    if (!(entry.resumeNumber && entry.resumeOnDisk)) {
        if (!transfers.waiting.isEmpty()) {
            return line(QStringLiteral("En cola"), transfers.waiting);
        }
        if (!transfers.paused.isEmpty()) {
            return line(QStringLiteral("En pausa"), transfers.paused);
        }
        if (const auto pending = entry.archived ? QList<double>() : pendingOf(entry);
            !pending.isEmpty()) {
            return line(QStringLiteral("Para descargar"), offerOf(entry).numbers);
        }
        if (!transfers.held.isEmpty()) {
            return line(QStringLiteral("En Descargas"), transfers.held);
        }
    }
    return {captionOf(entry), {}};
}

std::pair<QString, QString> LibraryModel::actionOf(const LibraryEntry& entry) const {
    if (entry.archived) {
        return {};
    }
    if (!transfers_.value(entry.slug).failed.isEmpty()) {
        return {QStringLiteral("retry"), QStringLiteral("Reintentar")};
    }
    if (entry.resumeNumber && entry.resumeOnDisk) {
        return {QStringLiteral("play"), playText(entry)};
    }
    if (pendingOf(entry).isEmpty() && heldOf(entry).isEmpty()) {
        return {};
    }
    // As its menu says.
    const auto [numbers, later] = offerOf(entry);
    return {missingOf(entry).isEmpty() ? QStringLiteral("start") : QStringLiteral("download"),
            numbers.size() == 1 ? episodeLabel(later, numbers.first(), isSingle(entry))
                                : batchText(static_cast<int>(numbers.size()), begun(entry), later)};
}

LibraryModel::Step LibraryModel::stepOf(const LibraryEntry& entry) const {
    if (entry.resumeOnDisk) {
        return {QStringLiteral("play"), playText(entry)};
    }
    const bool single = isSingle(entry);
    const auto number = *entry.resumeNumber;
    const auto episode =
        single ? QString() : QStringLiteral(" ep. ") + display::episodeNumber(number);
    const auto download = single ? QStringLiteral(" la descarga") : episode;
    const auto task = downloads_.activeTaskFor(entry.slug, number);
    if (!task) {
        return {QStringLiteral("download"), episodeLabel(requests_.later(), number, single)};
    }
    if (task->held) {
        return {QStringLiteral("start"), episodeLabel(false, number, single)};
    }
    if (task->state == downloads::TaskState::Paused) {
        return {QStringLiteral("resume"), QStringLiteral("Reanudar") + download};
    }
    if (task->state == downloads::TaskState::Failed) {
        return {QStringLiteral("retry"), QStringLiteral("Reintentar") + download};
    }
    return {QStringLiteral("busy"), QStringLiteral("Descargando") + episode};
}

void LibraryModel::bring(const LibraryEntry& entry) {
    if (!entry.resumeNumber) {
        return;
    }
    const auto action = stepOf(entry).action;
    const auto task = downloads_.activeTaskFor(entry.slug, *entry.resumeNumber);
    if (action == u"download" || action == u"start") {
        requests_.ask({askedOf(entry, {*entry.resumeNumber})});
    } else if (action == u"resume") {
        downloads_.resume(task->id);
    } else if (action == u"retry") {
        downloads_.retry(task->id);
    }
}

void LibraryModel::act(const QString& slug) {
    const auto* entry = entryFor(slug);
    if (entry == nullptr) {
        return;
    }
    if (actionOf(*entry).first == u"retry") {
        retryDownloads(slug);
    } else {
        requests_.ask({askedOf(*entry, offerOf(*entry).numbers)});
    }
}

// How far a series is, while it is under way: a seen one needs no full bar.
double LibraryModel::progressOf(const LibraryEntry& entry) {
    const int total = episodesOf(entry);
    if (!started(entry) || entry.finished()) {
        return -1;
    }
    return total > 0 ? std::clamp(static_cast<double>(entry.watchedEpisodes) / total, 0.0, 1.0)
                     : -1;
}

int LibraryModel::filteredCount() const {
    return static_cast<int>(std::ranges::count_if(entries_, [this](const LibraryEntry& entry) {
        return entry.archived == archived_only_ && passes(entry);
    }));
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
    if (order < Order::Title || order > Order::Added) {
        order = Order::Title;
    }
    if (order_ == order) {
        return;
    }
    order_ = order;
    reversed_ = false;
    emit orderChanged();
    rebuildRows();
}

void LibraryModel::setReversed(bool reversed) {
    if (reversed_ == reversed) {
        return;
    }
    reversed_ = reversed;
    emit orderChanged();
    rebuildRows();
}

void LibraryModel::sortBy(Order order) {
    if (order_ == order) {
        setReversed(!reversed_);
    } else {
        setOrder(order);
    }
}

QList<int> LibraryModel::filterCounts() const {
    QList<int> counts(static_cast<int>(Filter::WatchLater) + 1, 0);
    const bool on_disk = archived_only_ ? kept_on_disk_only_ : on_disk_only_;
    for (const auto& entry : entries_) {
        if (entry.archived || (on_disk && entry.downloadedEpisodes == 0)) {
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
    if (unreadable_ != !entries) {
        unreadable_ = !entries;
        emit unreadableChanged();
    }
    if (!entries) {
        qWarning("library list: %s", qPrintable(entries.error().message));
        return;
    }
    entries_ = std::move(*entries);
    bool unused = false;
    if (entries_.isEmpty()) {
        const auto first_day = library_.repository().history().firstDay();
        unused = first_day && !first_day->isValid();
    }
    if (unused != unused_) {
        unused_ = unused;
        emit unusedChanged();
    }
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
        return a.at != b.at ? a.at > b.at : compareTitles(a.work.title, b.work.title) < 0;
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
        return compareTitles(sortKey(a->title), sortKey(b->title)) < 0;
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
        return compareTitles(a->title, b->title) < 0;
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
                            .brief = readyBrief(*entry),
                            .progress = episodeProgress(*entry),
                            .episode = *entry->resumeNumber,
                            .fresh = entry->newEpisodes > 0,
                            .action = QStringLiteral("play"),
                            .actionText = playText(*entry)});
    }
    ready_shelf_.setCards(std::move(ready_cards));

    QList<Card> download_cards;
    pending_count_ = 0;
    for (const auto& [entry, pending] : missing) {
        pending_count_ += static_cast<int>(pending.size());
        download_cards.append(
            {.slug = entry->slug,
             .title = entry->title,
             .posterUrl = entry->posterUrl,
             .caption = isSingle(*entry) ? factsOf(*entry) : episodesText(pending),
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
        today_ = now.toLocalTime().date();
        return;
    }
    if (time_changed) {
        emit clockChanged();
    }
}

QList<int> LibraryModel::weekDates() const {
    QList<int> dates;
    for (int day = 1; day <= 7; ++day) {
        dates.append(today_.addDays(day - today_.dayOfWeek()).day());
    }
    return dates;
}

void LibraryModel::tickClock() {
    const auto now = QDateTime::currentDateTimeUtc();
    updateClock(now, true);
    rebuildSchedule(false);
    if (started_ && window_shown_) {
        startClock();
    }
}

void LibraryModel::downloadPendingOf(const QString& slug) {
    if (const auto* entry = entryFor(slug)) {
        const auto pending = pendingOf(*entry);
        requests_.ask({askedOf(*entry, pending.isEmpty() ? heldOf(*entry) : pending)});
    }
}

void LibraryModel::downloadPending() {
    QList<DownloadRequests::Work> works;
    for (const auto& entry : entries_) {
        if (!entry.archived) {
            works.append(askedOf(entry, pendingOf(entry)));
        }
    }
    requests_.ask(works);
}

QString LibraryModel::nearText(int slot_minutes, int now_minutes) {
    constexpr int kNear = 6 * 60; // further than that, the hour says it better
    const int left = slot_minutes - now_minutes;
    return left <= kNear ? schedule::until(left) : QString();
}

// Rebuilds both the home's agenda (what airs of the followed anime from today on) and the full
// catalog Monday–Sunday weekly timetable.
void LibraryModel::rebuildSchedule(bool force_emit) {
    const auto now = QDateTime::currentDateTimeUtc();
    const auto local_date = now.toLocalTime().date();

    // 1) The home's agenda: today, then each later day with something.
    struct Airing {
        const LibraryEntry* entry;
        schedule::Next next;
        QDate day;
    };
    QList<Airing> airings;
    const bool stale = schedule_stale_ || schedule_unconfirmed_;
    for (const auto& slot : schedule_) {
        const auto* entry = entryFor(slot.anime.slug);
        if (!entry || entry->archived || entry->watchLater) {
            continue;
        }
        const auto next = schedule::agenda(slot, now, stale);
        if (!next) {
            continue;
        }
        airings.append(
            {.entry = entry,
             .next = *next,
             .day = schedule::isToday(*next, now) ? local_date : next->at.toLocalTime().date()});
    }
    std::ranges::sort(airings, [](const Airing& a, const Airing& b) {
        if (a.day != b.day) {
            return a.day < b.day;
        }
        if (a.next.at != b.next.at) {
            return a.next.at < b.next.at;
        }
        return compareTitles(a.entry->title, b.entry->title) < 0;
    });

    const auto itemOf = [&](const Airing& airing) {
        const auto& next = airing.next;
        const auto due = next.at.toLocalTime();
        const auto state = schedule::state(next, now);
        QString since;
        if (next.late && due.date() < local_date) {
            since = due.date().daysTo(local_date) < 7
                        ? schedule::weekdayName(due.date().dayOfWeek() - 1).toLower()
                        : display::date(next.at, local_date);
        }
        return QVariantMap{
            {QStringLiteral("slug"), airing.entry->slug},
            {QStringLiteral("title"), airing.entry->title},
            {QStringLiteral("posterUrl"), airing.entry->posterUrl},
            {QStringLiteral("time"), display::time(next.at)},
            {QStringLiteral("slotMinutes"), due.time().hour() * 60 + due.time().minute()},
            {QStringLiteral("episodeNumber"), next.number},
            {QStringLiteral("episodeText"), display::shortEpisode(next.number)},
            {QStringLiteral("state"), state},
            {QStringLiteral("stateLabel"),
             state == u"upcoming" ? QString() : schedule::badge(next, now)},
            {QStringLiteral("since"), since}};
    };
    QVariantList days;
    const auto addDay = [&](const QDate& date) {
        QVariantList items;
        for (const auto& airing : std::as_const(airings)) {
            if (airing.day == date) {
                items.append(itemOf(airing));
            }
        }
        const bool today = date == local_date;
        if (today || !items.isEmpty()) {
            days.append(QVariantMap{{QStringLiteral("name"), display::day(date, local_date)},
                                    {QStringLiteral("isToday"), today},
                                    {QStringLiteral("items"), items}});
        }
    };
    for (int ahead = 0; ahead < 7; ++ahead) {
        addDay(local_date.addDays(ahead));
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
        const auto derived = schedule::weekly(entry_slot, now, stale, schedule_as_of_);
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
        return compareTitles(a.title, b.title) < 0;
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

    const bool agenda_changed = days != agenda_;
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
        airings_changed || (local_date != today_) || (next_since != schedule_since_) || force_emit;

    agenda_ = std::move(days);
    weekly_schedule_ = std::move(weekly_list);
    today_ = local_date;
    schedule_since_ = next_since;

    if (agenda_changed) {
        emit agendaChanged();
    }
    if (schedule_changed) {
        emit scheduleChanged();
    }
    if (weekly_changed) {
        emit weeklyScheduleChanged();
    }
}

void LibraryModel::updateFeatured(const std::optional<NextOffer>& next) {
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
                    {QStringLiteral("actionText"), QStringLiteral("Ver ficha")}};
    } else if (const auto* entry = featured_slug_.isEmpty() ? nullptr : entryFor(featured_slug_);
               entry && entry->resumeNumber) {
        // It is on disk: the button plays it.
        featured = {{QStringLiteral("slug"), entry->slug},
                    {QStringLiteral("title"), entry->title},
                    {QStringLiteral("backdropUrl"), entry->backdropUrl},
                    {QStringLiteral("posterUrl"), entry->posterUrl},
                    {QStringLiteral("detail"), readyCaption(*entry)},
                    {QStringLiteral("progress"), episodeProgress(*entry)},
                    {QStringLiteral("action"), QStringLiteral("play")},
                    {QStringLiteral("actionText"), playText(*entry)}};
    }
    if (featured != featured_) {
        featured_ = std::move(featured);
        emit featuredChanged();
    }
}

void LibraryModel::inOrder(QList<int>& members) const {
    std::ranges::stable_sort(members, [this](int a, int b) {
        const auto ay = entries_[a].startYear.value_or(9999);
        const auto by = entries_[b].startYear.value_or(9999);
        return ay == by ? compareTitles(entries_[a].title, entries_[b].title) < 0 : ay < by;
    });
}

void LibraryModel::rebuildRows(bool force_groups_emit) {
    // What a row goes by: a work's own, a franchise's the best, the latest or the sum of its works
    // on the list.
    struct Figures {
        int score = 0;
        QDateTime activity;
        QDateTime added;
        int seen = 0;
        int episodes = 0;
        int disk = 0;
        int airing = kAiring.size();

        void add(const LibraryEntry& entry) {
            score = std::max(score, entry.score.value_or(0));
            activity = std::max(activity, entry.lastActivityAt);
            added = std::max(added, entry.addedAt);
            seen += entry.watchedEpisodes;
            episodes += episodesOf(entry);
            disk += entry.downloadedEpisodes;
            airing = std::min(airing, airingRank(entry.status));
        }
        // Lower than any other: nothing to go by.
        [[nodiscard]] double by(Order order) const {
            const auto time = [](const QDateTime& at) {
                return at.isValid() ? static_cast<double>(at.toMSecsSinceEpoch()) : -1.0;
            };
            switch (order) {
            case Order::Title:
                break;
            case Order::Score:
                return score > 0 ? score : -1;
            case Order::Activity:
                return time(activity);
            case Order::Seen:
                return episodes > 0 ? static_cast<double>(seen) / episodes : -1;
            case Order::Disk:
                return disk > 0 ? disk : -1;
            case Order::Status:
                return airing < std::ssize(kAiring) ? airing : -1;
            case Order::Added:
                return time(added);
            }
            return 0;
        }
    };
    struct DraftRow {
        int entry = -1;
        qint64 group = 0;
        int depth = 0;
        double figure = 0;
    };
    QList<DraftRow> draft;
    QSet<QString> in_group;
    int shown_count = 0;
    if (grouped_) {
        for (const auto& group : franchises_) {
            int visible_members = 0;
            Figures figures;
            const bool group_named = named(group.title);
            for (const auto& slug : group.members) {
                const auto idx = entry_index_.constFind(slug);
                if (idx == entry_index_.cend()) {
                    continue;
                }
                in_group.insert(slug);
                if (shown(entries_[*idx], group_named)) {
                    ++visible_members;
                    figures.add(entries_[*idx]);
                }
            }
            if (visible_members == 0) {
                continue;
            }
            shown_count += visible_members;
            draft.append({-1, group.id, 0, figures.by(order_)});
        }
    }
    for (int i = 0; i < entries_.size(); ++i) {
        if (shown(entries_[i], false) && !in_group.contains(entries_[i].slug)) {
            Figures figures;
            figures.add(entries_[i]);
            draft.append({i, 0, 0, figures.by(order_)});
            ++shown_count;
        }
    }
    shown_count_ = shown_count;
    const auto title_key = [this](const DraftRow& row) {
        if (row.entry >= 0) {
            return sortKey(entries_[row.entry].title);
        }
        const auto* group = franchiseFor(row.group);
        return group ? sortKey(group->title) : QString();
    };
    std::ranges::stable_sort(draft, [&](const DraftRow& a, const DraftRow& b) {
        if (a.figure != b.figure) {
            return a.figure < 0 || b.figure < 0 ? b.figure < 0
                   : ascending()                ? a.figure < b.figure
                                                : a.figure > b.figure;
        }
        const int titles = compareTitles(title_key(a), title_key(b));
        return order_ == Order::Title && reversed_ ? titles > 0 : titles < 0;
    });
    if (grouped_) {
        for (int row = 0; row < draft.size(); ++row) {
            const auto id = draft[row].group;
            if (!id || !unfolded(id)) {
                continue;
            }
            const auto* group = franchiseFor(id);
            if (!group) {
                continue;
            }
            QList<int> members;
            const bool group_named = named(group->title);
            for (const auto& slug : group->members) {
                const auto idx = entry_index_.constFind(slug);
                if (idx != entry_index_.cend() && shown(entries_[*idx], group_named)) {
                    members.append(*idx);
                }
            }
            inOrder(members);
            for (int member : members) {
                draft.insert(++row, {member, id, 1});
            }
        }
    }

    QList<Row> rows;
    rows.reserve(draft.size());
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
                if (const auto* group = franchiseFor(item.group)) {
                    row_title = distinctTitle(entry.title, group->title);
                }
            }
            auto row = rowOf(entry);
            row.title = std::move(row_title);
            row.group = item.group;
            row.depth = item.depth;
            row.expanded = item.group != 0 && unfolded(item.group);
            if (state_said && row.plain) {
                row.line = row.facts;
            }
            rows.append(std::move(row));
            continue;
        }
        const auto* group = franchiseFor(item.group);
        if (!group) {
            continue;
        }
        QList<int> matched;
        const bool group_named = named(group->title);
        bool group_ready = false;
        Row row;
        int failures = 0;
        QString problem;
        for (const auto& slug : group->members) {
            const auto idx = entry_index_.constFind(slug);
            if (idx == entry_index_.cend()) {
                continue;
            }
            if (entries_[*idx].unwatchedOnDisk > 0) {
                group_ready = true;
            }
            if (shown(entries_[*idx], group_named)) {
                matched.append(*idx);
                if (const auto failed = transfers_.value(slug).failed; !failed.isEmpty()) {
                    // Of several works, how many: their numbers would be of no one in particular.
                    problem =
                        failures == 0
                            ? problemOf(failed, isSingle(entries_[*idx]))
                            : QStringLiteral("Con error · ") +
                                  display::episodes(failures + static_cast<int>(failed.size()));
                    failures += static_cast<int>(failed.size());
                }
            }
        }
        std::ranges::sort(matched);
        // Its poster is the one of its page: the first that has one.
        auto ordered = matched;
        inOrder(ordered);
        qsizetype front = 0;
        while (front < ordered.size() && entries_[ordered[front]].posterUrl.isEmpty()) {
            ++front;
        }
        front %= ordered.size();
        constexpr qsizetype kInside = 6; // what FranchiseStack shows at most
        for (qsizetype place = 0; place < ordered.size() && row.inside.size() < kInside; ++place) {
            if (place == front) {
                continue;
            }
            const auto& entry = entries_[ordered[place]];
            row.inside.append(QVariantMap{{QStringLiteral("slug"), entry.slug},
                                          {QStringLiteral("title"), entry.title},
                                          {QStringLiteral("posterUrl"), entry.posterUrl},
                                          {QStringLiteral("place"), place + 1}});
        }
        // In numbers it is the sum of the works that pass, as the filter counts them.
        int status = kAiring.size();
        int fresh = 0;
        for (const int idx : matched) {
            const auto& entry = entries_[idx];
            fresh += entry.newEpisodes;
            row.seen += entry.watchedEpisodes;
            row.episodes += episodesOf(entry);
            row.disk += entry.downloadedEpisodes;
            row.bytes += entry.downloadedBytes;
            row.works.append(entry.slug);
            status = std::min(status, airingRank(entry.status));
        }
        const bool open = unfolded(group->id);
        row.title = group->title;
        row.posterUrl = entries_[ordered[front]].posterUrl;
        row.caption = display::animes(matched.size());
        row.news = fresh > 0;
        row.line = !problem.isEmpty() ? problem : row.news ? episodesNew(fresh) : row.caption;
        row.bad = !problem.isEmpty();
        row.facts = row.caption;
        row.status = status == kAiring.size() ? QString() : display::status(kAiring[status]);
        // Folded, it speaks for its works; unfolded, each one shows its own.
        row.fresh = row.news && !open;
        row.problem = open ? QString() : problem;
        row.group = group->id;
        row.isGroup = true;
        row.expanded = open;
        row.ready = group_ready;
        if (const auto* next = archived_only_ ? nullptr : nextOf(membersOf(*group))) {
            const auto step = stepOf(*next);
            row.action = step.action;
            row.actionText = step.text;
        }
        rows.append(std::move(row));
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

    const auto row_key = [](const Row& row) { return row.key(); };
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
        if (a.line != b.line) {
            roles.append(LineRole);
        }
        if (a.brief != b.brief) {
            roles.append(BriefRole);
        }
        if (a.bad != b.bad) {
            roles.append(BadRole);
        }
        if (a.facts != b.facts) {
            roles.append(FactsRole);
        }
        if (a.plain != b.plain) {
            roles.append(PlainRole);
        }
        if (a.news != b.news) {
            roles.append(NewsRole);
        }
        if (a.seen != b.seen || a.episodes != b.episodes) {
            roles.append({SeenTextRole, SeenRole});
        }
        if (a.disk != b.disk || a.bytes != b.bytes) {
            roles.append({DiskCountRole, DiskTextRole});
        }
        if (a.status != b.status) {
            roles.append(StatusRole);
        }
        if (a.action != b.action) {
            roles.append(ActionRole);
        }
        if (a.actionText != b.actionText) {
            roles.append(ActionTextRole);
        }
        if (a.works != b.works) {
            roles.append(WorksRole);
        }
        if (a.inside != b.inside) {
            roles.append(InsideRole);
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
    const std::pair order(order_, reversed_);
    const bool reordered = std::exchange(rows_order_, order) != order;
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
    if (row >= 0 || slug.isEmpty()) {
        return row;
    }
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
    if (it == member_franchise_index_.cend()) {
        return {};
    }
    const auto& group = franchises_[*it];
    if (group.members.size() < 2) {
        return {};
    }
    // Its letters and digits alone: "Ansatsu Kyoushitsu" names the series "Ansatsu Kyoushitsu".
    const auto letters = [](const QString& text) {
        QString kept;
        for (const auto c : text) {
            if (c.isLetterOrNumber()) {
                kept.append(c.toCaseFolded());
            }
        }
        return kept;
    };
    const auto* entry = entryFor(slug);
    if (entry && letters(entry->title) == letters(group.title)) {
        return {};
    }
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
    case KeyRole:
        return row.key();
    case LineRole:
        return row.line;
    case BriefRole:
        return row.brief;
    case BadRole:
        return row.bad;
    case FactsRole:
        return row.facts;
    case PlainRole:
        return row.plain;
    case NewsRole:
        return row.news;
    case SeenTextRole:
        return row.episodes > 0 ? QStringLiteral("%1/%2").arg(display::count(row.seen),
                                                              display::count(row.episodes))
                                : QString();
    case SeenRole:
        return row.episodes > 0 ? static_cast<double>(row.seen) / row.episodes : 0.0;
    case DiskCountRole:
        return row.disk;
    case DiskTextRole:
        return row.disk > 0 ? QStringLiteral("%1 · %2").arg(display::count(row.disk),
                                                            display::bytes(row.bytes))
                            : QString();
    case StatusRole:
        return row.status;
    case ActionRole:
        return row.action;
    case ActionTextRole:
        return row.actionText;
    case WorksRole:
        return row.works;
    case InsideRole:
        return row.inside;
    default:
        return {};
    }
}

void LibraryModel::setArchivedOnly(bool archived) {
    if (archived_only_ == archived) {
        return;
    }
    archived_only_ = archived;
    collapsed_filtered_.clear();
    // It opens whole: the filter was the library's, and would leave it empty. The library has it
    // back when it is left.
    if (archived) {
        kept_filter_ = filter_;
        kept_on_disk_only_ = on_disk_only_;
    }
    const auto filter = archived ? Filter::All : kept_filter_;
    const bool on_disk_only = !archived && kept_on_disk_only_;
    const bool narrowed = std::exchange(filter_, filter) != filter;
    if (std::exchange(on_disk_only_, on_disk_only) != on_disk_only || narrowed) {
        emit filterChanged();
    }
    emit archivedOnlyChanged();
    reload();
}

int LibraryModel::indexOfGroup(qint64 id) const {
    for (int row = 0; row < rows_.size(); ++row) {
        if (rows_[row].isGroup && rows_[row].group == id) {
            return row;
        }
    }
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
    emit aboutToFold();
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
    emit aboutToFold();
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
    emit aboutToFold();
    rebuildRows(true);
}

LibraryModel::Row LibraryModel::rowOf(const LibraryEntry& entry) const {
    const auto failed = transfers_.value(entry.slug).failed;
    auto [action, action_text] = actionOf(entry);
    const auto caption = captionOf(entry);
    auto [line, brief] = lineOf(entry);
    const bool plain =
        line == caption &&
        (entry.watchLater || (entry.newEpisodes == 0 && (entry.finished() || !started(entry))));
    return {.slug = entry.slug,
            .title = entry.title,
            .posterUrl = entry.posterUrl,
            .caption = caption,
            .fresh = entry.newEpisodes > 0,
            .favorite = entry.favorite,
            .ready = entry.unwatchedOnDisk > 0,
            .problem = problemOf(failed, isSingle(entry)),
            .line = std::move(line),
            .brief = std::move(brief),
            .bad = !failed.isEmpty(),
            .facts = factsOf(entry),
            // Under "Sin empezar", "Vistos" or "Ver más tarde", or beside "12/12".
            .plain = plain,
            .news = entry.newEpisodes > 0,
            .seen = entry.watchedEpisodes,
            .episodes = episodesOf(entry),
            .disk = entry.downloadedEpisodes,
            .bytes = entry.downloadedBytes,
            .status = display::status(entry.status),
            .action = std::move(action),
            .actionText = std::move(action_text),
            .works = {entry.slug}};
}

// A work of a franchise, for its page.
QVariantMap LibraryModel::workMap(const LibraryEntry& entry) const {
    const auto row = rowOf(entry);
    return {{QStringLiteral("slug"), row.slug},
            {QStringLiteral("title"), row.title},
            {QStringLiteral("posterUrl"), row.posterUrl},
            {QStringLiteral("facts"), row.facts},
            {QStringLiteral("line"), row.line},
            {QStringLiteral("brief"), row.brief},
            {QStringLiteral("bad"), row.bad},
            {QStringLiteral("fresh"), row.news},
            {QStringLiteral("progress"), progressOf(entry)},
            {QStringLiteral("action"), row.action},
            {QStringLiteral("actionText"), row.actionText},
            {QStringLiteral("diskText"),
             row.disk == 0
                 ? QStringLiteral("Sin archivos en disco")
                 : (isSingle(entry) ? QStringLiteral("En disco")
                                    : display::episodes(row.disk) + QStringLiteral(" en disco")) +
                       QStringLiteral(" · ") + display::bytes(row.bytes)}};
}

void LibraryModel::openFranchise(qint64 id) {
    selected_franchise_ = id;
    rebuildFranchise();
}

QList<const LibraryEntry*> LibraryModel::membersOf(const library::FranchiseRecord& group) const {
    QList<const LibraryEntry*> members;
    for (const auto& slug : group.members) {
        if (const auto* entry = entryFor(slug); entry && entry->archived == archived_only_) {
            members.append(entry);
        }
    }
    std::ranges::stable_sort(members, [](const LibraryEntry* a, const LibraryEntry* b) {
        const auto ay = a->startYear.value_or(9999);
        const auto by = b->startYear.value_or(9999);
        return ay == by ? compareTitles(a->title, b->title) < 0 : ay < by;
    });
    return members;
}

const LibraryEntry* LibraryModel::nextOf(const QList<const LibraryEntry*>& members) {
    const auto pending = [](const LibraryEntry* entry) {
        return entry->resumeNumber && !entry->finished();
    };
    const auto under_way = std::ranges::find_if(
        members, [&](const LibraryEntry* entry) { return pending(entry) && started(*entry); });
    const auto last_seen = std::ranges::find_if(
        members | std::views::reverse, [](const LibraryEntry* entry) { return entry->finished(); });
    const auto after = std::find_if(last_seen.base(), members.end(), pending);
    const auto first = std::ranges::find_if(members, pending);
    return under_way != members.end() ? *under_way
           : after != members.end()   ? *after
           : first != members.end()   ? *first
                                      : nullptr;
}

QVariantMap LibraryModel::franchiseNext(qint64 id) const {
    const auto* group = franchiseFor(id);
    const auto* next = group ? nextOf(membersOf(*group)) : nullptr;
    if (next == nullptr) {
        return {};
    }
    const auto step = stepOf(*next);
    return {{QStringLiteral("slug"), next->slug},
            {QStringLiteral("action"), step.action},
            {QStringLiteral("text"), step.text}};
}

void FranchiseWorks::show(const QVariantMap& franchise) {
    QList<QVariantMap> works;
    for (const auto& work : franchise.value(QStringLiteral("works")).toList()) {
        works.append(work.toMap());
    }
    if (const auto id = franchise.value(QStringLiteral("id")); id != franchise_id_) {
        beginResetModel();
        franchise_id_ = id;
        works_ = works;
        endResetModel();
        return;
    }
    RowReconcile::apply(
        *this, works_, works,
        [](const QVariantMap& work) { return work.value(QStringLiteral("slug")).toString(); },
        [](const QVariantMap& a, const QVariantMap& b) {
            return a == b ? QList<int>() : QList<int>{Qt::UserRole};
        });
}

int FranchiseWorks::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(works_.size());
}

QVariant FranchiseWorks::data(const QModelIndex& index, int role) const {
    return index.isValid() && index.row() < works_.size() && role == Qt::UserRole
               ? QVariant(works_[index.row()])
               : QVariant();
}

QHash<int, QByteArray> FranchiseWorks::roleNames() const {
    static const QHash<int, QByteArray> kRoles{{Qt::UserRole, "modelData"}};
    return kRoles;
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
        const auto members = membersOf(*it);
        const bool all_seen = std::ranges::all_of(
            members, [](const LibraryEntry* entry) { return entry->finished(); });
        for (const auto* member : members) {
            const auto& entry = *member;
            auto work = workMap(entry);
            // Under its franchise, a work goes by what sets it apart. All of them seen, that is not
            // said on each.
            work.insert(QStringLiteral("shortTitle"), distinctTitle(entry.title, it->title));
            const auto line = work.value(QStringLiteral("line")).toString();
            work.insert(QStringLiteral("caption"),
                        all_seen && line == u"Visto" ? work.value(QStringLiteral("facts")) : line);
            works.append(work);
            if (backdrop.isEmpty()) {
                backdrop = entry.backdropUrl;
            }
            if (poster.isEmpty()) {
                poster = entry.posterUrl;
            }
            files += entry.downloadedEpisodes;
            episodes += episodesOf(entry);
            bytes += entry.downloadedBytes;
            slugs.append(entry.slug);
            started_works += started(entry) ? 1 : 0;
            watched += entry.watchedEpisodes;
            if (entry.startYear) {
                first_year = std::min(first_year.value_or(*entry.startYear), *entry.startYear);
                last_year = std::max(last_year.value_or(*entry.startYear), *entry.startYear);
            }
        }
        const auto* next = nextOf(members);
        // "3 animes · 2014–2026": what it is.
        QString facts = display::animes(members.size());
        if (first_year) {
            facts += QStringLiteral(" · ") +
                     (*first_year == *last_year
                          ? QString::number(*first_year)
                          : QStringLiteral("%1–%2").arg(*first_year).arg(*last_year));
        }
        // What the main button does, and with which work, to read beside it.
        const auto step = next ? stepOf(*next) : Step();
        QString next_line;
        if (next) {
            QStringList parts{distinctTitle(next->title, it->title),
                              isSingle(*next) && next->resumePositionMs <= 0 ? factsOf(*next)
                                                                             : readyCaption(*next)};
            parts.removeAll(QString());
            next_line = parts.join(QStringLiteral(" · "));
        }
        // Episodes, as an anime's page counts them: "30/52 vistos · 4 en disco · 532 MB".
        QStringList figures;
        if (started_works > 0 && episodes > 0) {
            figures.append(QStringLiteral("%1/%2 vistos")
                               .arg(display::count(watched), display::count(episodes)));
        }
        if (files > 0) {
            figures.append(QStringLiteral("%1 en disco · %2")
                               .arg(display::count(files), display::bytes(bytes)));
        }
        value = {{QStringLiteral("id"), it->id},
                 {QStringLiteral("title"), it->title},
                 {QStringLiteral("works"), works},
                 {QStringLiteral("slugs"), slugs},
                 {QStringLiteral("backdropUrl"), backdrop},
                 {QStringLiteral("posterUrl"), poster},
                 {QStringLiteral("facts"), facts},
                 {QStringLiteral("figures"), figures.join(QStringLiteral(" · "))},
                 {QStringLiteral("nextSlug"), next ? next->slug : QString()},
                 {QStringLiteral("nextLine"), next_line},
                 {QStringLiteral("nextText"), step.text},
                 {QStringLiteral("nextAction"), step.action}};
    }
    if (value != franchise_) {
        franchise_ = std::move(value);
        // First, whose they are: the page keeps the place of the one it leaves.
        emit franchiseChanged();
        franchise_works_.show(franchise_);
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

std::optional<QList<library::WorkChange>>
LibraryModel::change(const QStringList& slugs,
                     const std::function<library::Stored<void>(const QString&)>& act) {
    QList<library::WorkChange> changes;
    for (const auto& slug : slugs) {
        auto done = library_.change(slug, [&] { return act(slug); });
        if (!report(done ? library::Stored<void>() : std::unexpected(done.error()))) {
            return std::nullopt;
        }
        changes.append(std::move(*done));
    }
    return changes;
}

void LibraryModel::takeBack(const QList<library::WorkChange>& changes) {
    // The last one first: each goes back to what it found.
    bool any = false;
    for (const auto& change : changes | std::views::reverse) {
        const auto undone = library_.undo(change);
        if (!report(undone.transform([](bool) {}))) {
            emit message(error_, true);
            return;
        }
        any = any || *undone;
    }
    if (!any) {
        emit undoDeclined();
    }
}

void LibraryModel::announce(const QString& text, std::function<void()> undo) {
    undo_ = std::move(undo);
    emit undoable(text);
}

void LibraryModel::undo() {
    if (const auto undo = std::exchange(undo_, {})) {
        undo();
    }
}

bool LibraryModel::archive(const QStringList& slugs, bool archived) {
    const auto changes = change(
        slugs, [this, archived](const QString& slug) { return library_.archive(slug, archived); });
    reload();
    if (!changes) {
        return false;
    }
    const auto count = slugs.size();
    announce(archived ? (count == 1 ? QStringLiteral("Movido a Archivo")
                                    : display::animes(count) + QStringLiteral(" movidos a Archivo"))
                      : (count == 1 ? QStringLiteral("De vuelta en la biblioteca")
                                    : display::animes(count) +
                                          QStringLiteral(" de vuelta en la biblioteca")),
             [this, changes = *changes] {
                 takeBack(changes);
                 reload();
             });
    return true;
}

QList<downloads::Task> LibraryModel::unfinishedOf(const QStringList& slugs) const {
    auto tasks = downloads_.tasks();
    tasks.removeIf([&slugs](const downloads::Task& task) {
        return stageOf(task) == Stage::Gone || !slugs.contains(task.slug);
    });
    return tasks;
}

QString LibraryModel::removalDownloadsText(const QStringList& slugs) const {
    const auto tasks = unfinishedOf(slugs);
    if (tasks.isEmpty()) {
        return {};
    }
    qint64 bytes = 0;
    for (const auto& task : tasks) {
        // What JDownloader has got is not deleted here.
        bytes +=
            task.engine == downloads::DownloadEngine::Native ? downloads::downloadedBytes(task) : 0;
    }
    const bool one = tasks.size() == 1;
    auto text = one ? QStringLiteral("Eliminar cancela también 1 descarga sin terminar")
                    : QStringLiteral("Eliminar cancela también %1 descargas sin terminar")
                          .arg(display::count(tasks.size()));
    if (display::begun(bytes)) {
        text += (one ? QStringLiteral(" y borra los %1 que lleva")
                     : QStringLiteral(" y borra los %1 que llevan"))
                    .arg(display::bytes(bytes));
    }
    return text + u'.';
}

bool LibraryModel::removePersonal(const QStringList& slugs) {
    QStringList removed;
    for (const auto& slug : slugs) {
        if (!report(library_.remove(slug))) {
            break;
        }
        removed.append(slug);
    }
    QList<qint64> ids;
    for (const auto& task : unfinishedOf(removed)) {
        ids.append(task.id);
    }
    downloads_.cancelAll(ids);
    if (!removed.isEmpty()) {
        emit doneForGood();
    }
    reload();
    if (removed.size() < slugs.size()) {
        return false;
    }
    emit message(slugs.size() == 1 ? QStringLiteral("Eliminado de la biblioteca")
                                   : display::animes(slugs.size()) +
                                         QStringLiteral(" eliminados de la biblioteca"),
                 false);
    return true;
}

QStringList LibraryModel::worksBetween(const QString& from, const QString& to) const {
    // One inside a franchise that is folded: from it on, or up to it, as they go behind its poster.
    struct End {
        QList<Row>::const_iterator row;
        int inside = -1;
    };
    const auto find = [this](const QString& key) {
        End end{std::ranges::find(rows_, key, &Row::key)};
        if (end.row == rows_.cend() && key.startsWith(QStringLiteral("a:"))) {
            const auto slug = key.sliced(2);
            end.row = std::ranges::find_if(
                rows_, [&slug](const Row& row) { return row.works.contains(slug); });
            if (end.row != rows_.cend()) {
                end.inside = entry_index_.value(slug);
            }
        }
        return end;
    };
    auto first = find(from);
    auto last = find(to);
    if (first.row == rows_.cend() || last.row == rows_.cend()) {
        return {};
    }
    if (last.row < first.row) {
        std::swap(first, last);
    }
    // The franchise itself at the other end has all of them.
    if (first.row == last.row && (first.inside < 0 || last.inside < 0)) {
        return first.row->works;
    }
    QStringList works;
    for (auto row = first.row; row <= last.row; ++row) {
        QList<int> members;
        for (const auto& slug : row->works) {
            members.append(entry_index_.value(slug));
        }
        inOrder(members);
        auto begin = row == first.row && first.inside >= 0 ? members.indexOf(first.inside) : 0;
        auto end =
            row == last.row && last.inside >= 0 ? members.indexOf(last.inside) : members.size() - 1;
        for (auto at = std::min(begin, end); at <= std::max(begin, end); ++at) {
            works.append(entries_[members[at]].slug);
        }
    }
    works.removeDuplicates();
    return works;
}

QStringList LibraryModel::allWorks() const {
    QStringList works;
    for (const auto& row : rows_) {
        if (row.depth == 0) {
            works.append(row.works);
        }
    }
    return works;
}

QVariantList LibraryModel::sampleWorks() const {
    const auto covered = [this](int idx) {
        return !entries_[idx].archived && !entries_[idx].posterUrl.isEmpty();
    };
    QList<int> best;
    for (const auto& group : franchises_) {
        QList<int> members;
        for (const auto& slug : group.members) {
            if (const auto idx = entry_index_.value(slug, -1); idx >= 0 && covered(idx)) {
                members.append(idx);
            }
        }
        if (members.size() > std::max<qsizetype>(best.size(), 1)) {
            best = std::move(members);
        }
    }
    constexpr qsizetype kSample = 7;
    inOrder(best);
    for (int idx = 0; best.size() < 4 && idx < entries_.size(); ++idx) {
        if (covered(idx) && !best.contains(idx)) {
            best.append(idx);
        }
    }
    QVariantList works;
    for (const int idx : std::as_const(best).first(std::min(best.size(), kSample))) {
        works.append(QVariantMap{{QStringLiteral("title"), entries_[idx].title},
                                 {QStringLiteral("posterUrl"), entries_[idx].posterUrl},
                                 {QStringLiteral("place"), works.size() + 1}});
    }
    return works;
}

// What a download of the chosen ones asks for, of each work: what it lacks, or all it lacks with
// the watched ones too.
LibraryModel::Lacking LibraryModel::lackingOf(const QStringList& slugs, bool watched_too) const {
    Lacking lacking;
    const auto states = library_.repository().episodeStates(slugs);
    if (!states) {
        lacking.problem = display::storageError(states.error().message);
        return lacking;
    }
    bool fresh = false;
    for (const auto& slug : slugs) {
        const auto* entry = entryFor(slug);
        if (entry == nullptr) {
            continue;
        }
        auto numbers = missingOf(*entry);
        if (watched_too) {
            numbers.clear();
            for (const auto& episode : states->value(slug)) {
                if (!library_.repository().hasFile(episode) &&
                    !downloads_.activeTaskFor(slug, episode.number)) {
                    numbers.append(episode.number);
                }
            }
        }
        fresh = fresh || !numbers.isEmpty();
        lacking.works.append({entry, numbers, transfers_.value(slug).held});
    }
    // The same rule for all of them together. Of what was left for later, the watched ones are
    // asked for by themselves only with nothing else to ask for.
    const auto left = [](const Lacking::Work& work) { return unwatchedOf(*work.entry, work.held); };
    if (!watched_too && (fresh || std::ranges::any_of(lacking.works, [&left](const auto& work) {
                             return !left(work).isEmpty();
                         }))) {
        for (auto& work : lacking.works) {
            work.held = left(work);
        }
    }
    lacking.later = requests_.later() && fresh;
    int seen = 0;
    for (auto& work : lacking.works) {
        if (!lacking.later) {
            work.numbers = requests_.offer({}, work.numbers + work.held).numbers;
        }
        lacking.count += static_cast<int>(work.numbers.size());
        seen += static_cast<int>(std::ranges::count_if(
            states->value(work.entry->slug), [&work](const library::EpisodeState& episode) {
                return episode.state == library::WatchState::Watched &&
                       work.numbers.contains(episode.number);
            }));
    }
    lacking.seen = lacking.count > 0 && seen == lacking.count;
    return lacking;
}

QVariantMap LibraryModel::selection(const QStringList& slugs) const {
    // By what each of them asks for: downloadWorks() asks for the same.
    const auto lacking = lackingOf(slugs, false);
    const auto all = lackingOf(slugs, true);
    const int missing = lacking.count;
    const bool more = all.later != lacking.later || all.count > missing;
    bool rest = false;
    bool favorite = !slugs.isEmpty();
    bool later = !slugs.isEmpty();
    QString title;
    QString text;
    for (const auto& slug : slugs) {
        const auto* entry = entryFor(slug);
        if (entry == nullptr) {
            continue;
        }
        rest = rest || begun(*entry);
        if (slugs.size() == 1 && missing == 1) {
            text = episodeLabel(lacking.later, lacking.works.first().numbers.first(),
                                isSingle(*entry));
        }
        favorite = favorite && entry->favorite;
        later = later && entry->watchLater;
        title = slugs.size() == 1 ? entry->title : QString();
    }
    if (text.isEmpty()) {
        text = lacking.seen
                   ? display::downloadLabel(lacking.later, QStringLiteral("vistos"), missing)
                   : batchText(missing, rest, lacking.later);
    }
    // A franchise is one of them when all it shows is chosen.
    const QSet<QString> chosen(slugs.cbegin(), slugs.cend());
    const auto franchises = std::ranges::count_if(rows_, [&chosen](const Row& row) {
        return row.isGroup && std::ranges::all_of(row.works, [&chosen](const QString& slug) {
                   return chosen.contains(slug);
               });
    });
    const auto animes = slugs.size() == 1
                            ? QStringLiteral("1 anime")
                            : QStringLiteral("%1 animes").arg(display::count(slugs.size()));
    return {{QStringLiteral("animes"), animes},
            {QStringLiteral("chosen"),
             franchises == 0 ? animes
             : franchises == 1
                 ? QStringLiteral("1 franquicia · ") + animes
                 : QStringLiteral("%1 franquicias · ").arg(display::count(franchises)) + animes},
            {QStringLiteral("missing"), missing},
            {QStringLiteral("downloadText"), text},
            {QStringLiteral("wholeText"),
             all.count == 0 || !more
                 ? QString()
                 : display::downloadLabel(all.later,
                                          missing > 0 && !lacking.seen && all.later == lacking.later
                                              ? QStringLiteral("también los vistos")
                                              : QStringLiteral("vistos"),
                                          all.count)},
            {QStringLiteral("favorite"), favorite},
            {QStringLiteral("watchLater"), later},
            {QStringLiteral("title"), title}};
}

void LibraryModel::setFavorite(const QStringList& slugs, bool favorite) {
    QStringList changed;
    for (const auto& slug : slugs) {
        if (const auto* entry = entryFor(slug); entry && entry->favorite != favorite) {
            changed.append(slug);
        }
    }
    if (changed.isEmpty()) {
        return;
    }
    const auto changes = change(changed, [this, favorite](const QString& slug) {
        return library_.setFlag(slug, library::Flag::Favorite, favorite);
    });
    if (!changes) {
        emit message(error_, true);
        return;
    }
    announce(favorite ? QStringLiteral("Añadido a favoritos")
                      : QStringLiteral("Quitado de favoritos"),
             [this, changes = *changes] { takeBack(changes); });
}

void LibraryModel::setWatchLater(const QStringList& slugs, bool later) {
    QStringList changed;
    for (const auto& slug : slugs) {
        if (const auto* entry = entryFor(slug); entry && entry->watchLater != later) {
            changed.append(slug);
        }
    }
    if (changed.isEmpty()) {
        return;
    }
    const auto changes = change(changed, [this, later](const QString& slug) {
        const auto* entry = entryFor(slug);
        return entry == nullptr ? library::Stored<void>()
               : later          ? library_.saveForLater(*entry)
                                : library_.follow(slug);
    });
    if (!changes) {
        emit message(error_, true);
        return;
    }
    announce(later ? QStringLiteral("Añadido a Ver más tarde")
                   : QStringLiteral("Quitado de Ver más tarde"),
             [this, changes = *changes] { takeBack(changes); });
}

void LibraryModel::downloadWorks(const QStringList& slugs, bool watched_too) {
    const auto lacking = lackingOf(slugs, watched_too);
    if (!lacking.problem.isEmpty()) {
        emit message(lacking.problem, true);
        return;
    }
    QList<DownloadRequests::Work> works;
    for (const auto& work : lacking.works) {
        works.append(askedOf(*work.entry, work.numbers));
    }
    requests_.ask(works);
}

void LibraryModel::retryDownloads(const QString& slug) {
    downloads_.retryFailed(slug);
}

bool LibraryModel::setFranchiseMember(qint64 id, const QString& slug, bool included) {
    auto& repository = library_.repository();
    const auto before = repository.franchiseMember(id, slug);
    if (!before) {
        return report(std::unexpected(before.error()));
    }
    if (!report(repository.setFranchiseMember(id, slug, included))) {
        return false;
    }
    library_.announce(slug);
    reload();
    if (included) {
        emit doneForGood();
        return true;
    }
    announce(QStringLiteral("Quitado de la franquicia"), [this, id, slug, before = *before] {
        const auto work = library_.repository().anime(slug);
        if (work && (!*work || !(*work)->inLibrary)) {
            return; // out of the library since, and with it of every franchise
        }
        if (!report(library_.repository().restoreFranchiseMember(id, slug, before))) {
            emit message(error_, true);
            return;
        }
        library_.announce(slug);
        reload();
    });
    return true;
}

QString LibraryModel::franchiseTitle(qint64 id, bool archived) const {
    const auto* group = franchiseFor(id);
    const bool held = group && std::ranges::any_of(group->members, [&](const QString& slug) {
                          const auto* entry = entryFor(slug);
                          return entry && entry->archived == archived;
                      });
    return held ? group->title : QString();
}

QVariantList LibraryModel::memberChoices(qint64 id) const {
    const auto* group = franchiseFor(id);
    QSet<QString> existing;
    if (group) {
        existing = QSet<QString>(group->members.cbegin(), group->members.cend());
    }
    QVariantList choices;
    for (const auto& entry : entries_) {
        if (existing.contains(entry.slug)) {
            continue;
        }
        choices.append(QVariantMap{{QStringLiteral("slug"), entry.slug},
                                   {QStringLiteral("title"), entry.title}});
    }
    std::ranges::stable_sort(choices, [](const QVariant& a, const QVariant& b) {
        const auto titleOf = [](const QVariant& choice) {
            return choice.toMap().value(QStringLiteral("title")).toString();
        };
        return compareTitles(titleOf(a), titleOf(b)) < 0;
    });
    return choices;
}

bool LibraryModel::createFranchise(const QString& title, const QStringList& slugs) {
    if (title.trimmed().isEmpty() || slugs.isEmpty() ||
        !std::ranges::all_of(slugs, [this](const QString& slug) { return contains(slug); })) {
        return false;
    }
    auto created = library_.repository().createFranchise(title.trimmed(), slugs.first());
    if (!created) {
        return report(std::unexpected(created.error()));
    }
    emit doneForGood();
    report({});
    for (const auto& slug : slugs) {
        if (slug != slugs.first() &&
            !report(library_.repository().setFranchiseMember(*created, slug, true))) {
            break;
        }
    }
    for (const auto& slug : slugs) {
        library_.announce(slug);
    }
    reload();
    openFranchise(*created);
    return error_.isEmpty();
}

QHash<int, QByteArray> LibraryModel::roleNames() const {
    static const QHash<int, QByteArray> kRoles{
        {SlugRole, "slug"},         {TitleRole, "title"},
        {PosterRole, "posterUrl"},  {CaptionRole, "caption"},
        {FreshRole, "fresh"},       {FavoriteRole, "favorite"},
        {GroupIdRole, "groupId"},   {IsGroupRole, "isGroup"},
        {DepthRole, "depth"},       {ExpandedRole, "expanded"},
        {ReadyRole, "ready"},       {ProblemRole, "problem"},
        {KeyRole, "key"},           {LineRole, "line"},
        {BriefRole, "brief"},       {BadRole, "bad"},
        {FactsRole, "facts"},       {PlainRole, "plain"},
        {NewsRole, "news"},         {SeenTextRole, "seenText"},
        {SeenRole, "seen"},         {DiskCountRole, "disk"},
        {DiskTextRole, "diskText"}, {StatusRole, "status"},
        {ActionRole, "quick"},      {ActionTextRole, "quickText"},
        {WorksRole, "works"},       {InsideRole, "inside"},
    };
    return kRoles;
}

} // namespace animehub::app
