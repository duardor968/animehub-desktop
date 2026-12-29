#include "notices.h"

#include "display.h"

#include <QUrlQuery>

#include <algorithm>
#include <array>
#include <utility>

namespace animehub::app {
namespace {

using Kind = NoticeTarget::Kind;

constexpr std::array<std::pair<Kind, QLatin1StringView>, 12> kKinds{{
    {Kind::Window, QLatin1StringView("window")},
    {Kind::Anime, QLatin1StringView("anime")},
    {Kind::Library, QLatin1StringView("library")},
    {Kind::Downloads, QLatin1StringView("downloads")},
    {Kind::About, QLatin1StringView("about")},
    {Kind::Play, QLatin1StringView("play")},
    {Kind::Download, QLatin1StringView("download")},
    {Kind::Reveal, QLatin1StringView("reveal")},
    {Kind::Folder, QLatin1StringView("folder")},
    {Kind::Retry, QLatin1StringView("retry")},
    {Kind::ApplyUpdate, QLatin1StringView("apply-update")},
    {Kind::DownloadUpdate, QLatin1StringView("download-update")},
}};

const auto kLibraryPlace = QStringLiteral("library");
const auto kDownloadsPlace = QStringLiteral("downloads");

const auto kEpisodesTag = QStringLiteral("episodes");
const auto kAddedTag = QStringLiteral("added");
const auto kDownloadsTag = QStringLiteral("downloads");
const auto kFailedTag = QStringLiteral("failed");
const auto kJdownloaderTag = QStringLiteral("jdownloader");
const auto kUpdateTag = QStringLiteral("update");

// Windows keeps at most 5 KB of a notice, its text and targets together.
constexpr qsizetype kMaxTargetEpisodes = 40;

// The place of an anime's page, and the tag of what is said about it alone.
QString animePlace(const QString& slug) {
    return QStringLiteral("anime/") + slug;
}

// Apart from the above, so that one episode that failed does not hide the ones that finished.
QString failureTag(const QString& slug) {
    return QStringLiteral("failed/") + slug;
}

QString target(Kind kind, const QString& slug = {}, const QList<double>& numbers = {}) {
    NoticeTarget target{.kind = kind};
    if (!slug.isEmpty()) {
        target.items.append({slug, numbers});
    }
    return target.text();
}

QString watchLabel(bool single, double number) {
    return single ? QStringLiteral("Ver")
                  : QStringLiteral("Ver ep. ") + display::episodeNumber(number);
}

bool isSingle(const library::LibraryEntry& entry) {
    return entry.episodeCount.value_or(0) == 1 ||
           (!entry.episodeCount && entry.knownEpisodes == 1 &&
            entry.status == api::AnimeStatus::Finished);
}

// "Episodio 12", "Episodios 11 y 12", "5 episodios"; `state` agrees with them: "disponible",
// "disponibles".
QString episodes(const QList<double>& numbers, const QString& state) {
    if (numbers.size() == 1) {
        return display::episode(numbers.first()) + u' ' + state;
    }
    if (numbers.size() > 3) {
        return QStringLiteral("%1 episodios %2s").arg(display::count(numbers.size())).arg(state);
    }
    QStringList names;
    for (const auto number : numbers) {
        names.append(display::episodeNumber(number));
    }
    const auto last = names.takeLast();
    return QStringLiteral("Episodios %1 y %2 %3s")
        .arg(names.join(QStringLiteral(", ")), last, state);
}

// "Frieren ep. 12 · Dandadan (2) y 3 más".
QString listed(const QStringList& names) {
    if (names.size() <= 3) {
        return names.join(QStringLiteral(" · "));
    }
    return QStringLiteral("%1 · %2 y %3 más")
        .arg(names.at(0), names.at(1))
        .arg(display::count(names.size() - 2));
}

QString named(const QString& title, const QList<double>& numbers, bool single) {
    if (single) {
        return title;
    }
    return numbers.size() == 1
               ? title + QStringLiteral(" ep. ") + display::episodeNumber(numbers.first())
               : title + QStringLiteral(" (%1)").arg(display::count(numbers.size()));
}

void insertSorted(QList<double>& numbers, double number) {
    const auto at = std::ranges::lower_bound(numbers, number);
    if (at == numbers.end() || *at != number) {
        numbers.insert(at, number);
    }
}

} // namespace

QString NoticeTarget::text() const {
    const auto name = std::ranges::find(kKinds, kind, &std::pair<Kind, QLatin1StringView>::first);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("open"), QString(name->second));
    for (const auto& item : items) {
        query.addQueryItem(QStringLiteral("anime"),
                           QString::fromLatin1(QUrl::toPercentEncoding(item.slug)));
        for (const auto number : item.numbers) {
            query.addQueryItem(QStringLiteral("ep"), library::formatEpisodeNumber(number));
        }
    }
    return query.toString(QUrl::FullyEncoded);
}

std::optional<NoticeTarget> NoticeTarget::parse(const QString& text) {
    const auto parts = QUrlQuery(text).queryItems(QUrl::FullyDecoded);
    if (parts.isEmpty() || parts.first().first != u"open") {
        return std::nullopt;
    }
    const auto known = std::ranges::find_if(
        kKinds, [&parts](const auto& kind) { return parts.first().second == kind.second; });
    if (known == kKinds.end()) {
        return std::nullopt;
    }
    NoticeTarget target{.kind = known->first};
    for (const auto& [key, value] : parts.sliced(1)) {
        if (key == u"anime" && !value.isEmpty()) {
            target.items.append({.slug = value});
        } else if (key == u"ep" && !target.items.isEmpty()) {
            bool valid = false;
            if (const auto number = value.toDouble(&valid); valid) {
                target.items.last().numbers.append(number);
            }
        }
    }
    const bool episodes =
        target.kind == Kind::Play || target.kind == Kind::Download || target.kind == Kind::Reveal;
    const bool anime = episodes || target.kind == Kind::Anime || target.kind == Kind::Retry;
    if ((anime && target.items.isEmpty()) ||
        (episodes && std::ranges::any_of(target.items, [](const Episodes& item) {
             return item.numbers.isEmpty();
         }))) {
        return std::nullopt;
    }
    return target;
}

Notices::Notices(Sources sources, QObject* parent) : QObject(parent), sources_(std::move(sources)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &Notices::flush);
}

void Notices::episodesOut(const QString& slug, const QList<double>& numbers, bool automatic) {
    auto known = std::ranges::find(arrivals_, slug, &Arrival::slug);
    if (known == arrivals_.end()) {
        arrivals_.append({.slug = slug});
        known = std::prev(arrivals_.end());
    }
    known->automatic = automatic;
    for (const auto number : numbers) {
        insertSorted(known->numbers, number);
    }
    gather();
}

void Notices::animeAdded(const QStringList& slugs) {
    for (const auto& slug : slugs) {
        if (!added_.contains(slug)) {
            added_.append(slug);
        }
    }
    gather();
}

void Notices::downloadCompleted(const downloads::Task& task) {
    auto& series = finished_[task.slug];
    series.title = task.animeTitle;
    series.pending = true;
    insertSorted(series.numbers, task.number);
    failures_.removeIf([&task](const Failure& one) {
        return one.slug == task.slug && one.number == task.number; // tried again, and well
    });
    gather();
}

void Notices::downloadFailed(const downloads::Task& task) {
    using downloads::TaskIssue;
    // What JDownloader never got; what it did get and lost sight of is that episode's failure.
    const bool jdownloader = task.engine != downloads::DownloadEngine::Native &&
                             task.issue == TaskIssue::Engine && !task.handedOver();
    const bool own_reason = task.engine != downloads::DownloadEngine::Native &&
                            task.issue == TaskIssue::Engine && !task.issueDetail.isEmpty();
    failures_.removeIf(
        [&task](const Failure& one) { return one.slug == task.slug && one.number == task.number; });
    failures_.append({.slug = task.slug,
                      .title = task.animeTitle,
                      .number = task.number,
                      .reason = own_reason ? task.issueDetail : display::issue(task),
                      .jdownloader = jdownloader,
                      .retry = task.issue != TaskIssue::NoSource && !task.unconfirmed()});
    gather();
}

void Notices::downloadsChanged() {
    // Only what waits for its series to finish.
    for (auto it = finished_.cbegin(); it != finished_.cend(); ++it) {
        if (!sources_.downloading(it.key())) {
            if (!timer_.isActive()) {
                gather();
            }
            return;
        }
    }
}

void Notices::gather() {
    if (!timer_.isActive()) {
        since_.start();
    }
    const auto left = timing_.longest - std::chrono::milliseconds(since_.elapsed());
    timer_.start(std::max(std::chrono::milliseconds(0), std::min(timing_.quiet, left)));
}

void Notices::clear() {
    timer_.stop();
    arrivals_.clear();
    added_.clear();
    finished_.clear();
    failures_.clear();
}

void Notices::flush() {
    dropOvertaken();
    tellArrivals();
    tellAdded();
    tellFinished();
    tellFailures();
}

bool Notices::seen(const QString& place) const {
    const auto screen = sources_.screen();
    return screen.active && screen.place == place;
}

std::optional<library::LibraryEntry> Notices::entry(const QString& slug) const {
    auto found = sources_.library.entry(slug);
    return found ? std::move(*found) : std::nullopt;
}

bool Notices::onDisk(const QString& slug, double number) const {
    const auto episode = sources_.library.episode(slug, number);
    return episode && *episode && sources_.library.hasFile(**episode);
}

void Notices::send(platform::Notice notice, const QString& place, const QUrl& poster) {
    const auto turn = ++turn_;
    told_.insert(notice.tag, {.place = place, .turn = turn});
    if (poster.isEmpty()) {
        sources_.show(notice);
        return;
    }
    sources_.poster(poster, [this, turn, notice = std::move(notice)](const QString& file) mutable {
        // Meanwhile a later one took its place, or the person saw it in the window.
        if (told_.value(notice.tag).turn != turn) {
            return;
        }
        notice.image = file;
        sources_.show(notice);
    });
}

bool Notices::due(const QString& slug, const Finished& series) const {
    return series.pending && !(series.told && sources_.downloading(slug));
}

void Notices::dropOvertaken() {
    for (auto& arrival : arrivals_) {
        arrival.numbers.removeIf([this, &arrival](double number) {
            return std::ranges::any_of(failures_, [&](const Failure& failure) {
                return failure.slug == arrival.slug && failure.number == number;
            });
        });
    }
    arrivals_.removeIf([this](const Arrival& arrival) {
        const auto finished = finished_.constFind(arrival.slug);
        return arrival.numbers.isEmpty() ||
               (sources_.wanted().downloads && finished != finished_.cend() &&
                due(arrival.slug, *finished));
    });
}

void Notices::tellArrivals() {
    struct Arrived {
        Arrival arrival;
        library::LibraryEntry entry;
        QList<double> there;   // on disk
        QList<double> missing; // to download by hand
    };
    QList<Arrived> arrived;
    qsizetype total = 0;
    qsizetype missing = 0;
    for (auto& arrival : std::exchange(arrivals_, {})) {
        auto found = entry(arrival.slug);
        if (!found || seen(animePlace(arrival.slug))) {
            continue;
        }
        Arrived one{.arrival = std::move(arrival), .entry = std::move(*found)};
        for (const auto number : one.arrival.numbers) {
            if (onDisk(one.arrival.slug, number)) {
                one.there.append(number);
            } else if (!one.arrival.automatic) {
                one.missing.append(number);
            }
        }
        total += one.arrival.numbers.size();
        missing += one.missing.size();
        arrived.append(std::move(one));
    }
    // The library's home lists them.
    if (arrived.isEmpty() || !sources_.wanted().episodes || seen(kLibraryPlace)) {
        return;
    }
    const bool later = sources_.later && sources_.later();
    platform::Notice notice;
    if (arrived.size() == 1) {
        const auto& one = arrived.first();
        const auto& slug = one.arrival.slug;
        const bool single = isSingle(one.entry);
        const bool waiting = one.arrival.automatic && one.there.size() < one.arrival.numbers.size();
        notice.tag = animePlace(slug);
        notice.title = one.entry.title;
        notice.text = single ? QStringLiteral("Disponible")
                             : episodes(one.arrival.numbers, QStringLiteral("disponible"));
        if (waiting) {
            notice.text += one.arrival.numbers.size() == 1
                               ? QStringLiteral(". Se descargará automáticamente.")
                               : QStringLiteral(". Se descargarán automáticamente.");
        }
        notice.target = target(Kind::Anime, slug);
        if (!one.there.isEmpty()) {
            notice.actions.append({watchLabel(single, one.there.first()),
                                   target(Kind::Play, slug, {one.there.first()})});
        }
        if (!one.missing.isEmpty() && one.missing.size() <= kMaxTargetEpisodes) {
            notice.actions.append(
                {display::downloadLabel(later), target(Kind::Download, slug, one.missing)});
        }
        send(std::move(notice), kLibraryPlace, one.entry.posterUrl);
        return;
    }
    QStringList names;
    NoticeTarget all{.kind = Kind::Download};
    for (const auto& one : std::as_const(arrived)) {
        names.append(named(one.entry.title, one.arrival.numbers, isSingle(one.entry)));
        if (!one.missing.isEmpty()) {
            all.items.append({one.arrival.slug, one.missing});
        }
    }
    notice.tag = kEpisodesTag;
    notice.title = QStringLiteral("%1 episodios nuevos").arg(display::count(total));
    notice.text = listed(names);
    notice.target = target(Kind::Library);
    if (missing > 1 && missing <= kMaxTargetEpisodes) {
        notice.actions.append(
            {display::downloadLabel(later, QStringLiteral("todo"), missing), all.text()});
    }
    send(std::move(notice), kLibraryPlace);
}

void Notices::tellAdded() {
    QList<library::LibraryEntry> added;
    for (const auto& slug : std::exchange(added_, {})) {
        if (auto found = entry(slug); found && found->inLibrary) {
            added.append(std::move(*found));
        }
    }
    // Whoever has the window in front sees the list grow, most times from what they just added.
    if (added.isEmpty() || sources_.screen().active) {
        return;
    }
    platform::Notice notice;
    if (added.size() == 1) {
        const auto& anime = added.first();
        notice.tag = animePlace(anime.slug);
        notice.title = anime.title;
        notice.text = QStringLiteral("Añadido a la biblioteca");
        if (const auto franchise = sources_.library.franchiseForSlug(anime.slug);
            franchise && *franchise && !(*franchise)->title.isEmpty() &&
            (*franchise)->title != anime.title) {
            notice.text += QStringLiteral(" · Franquicia ") + (*franchise)->title;
        }
        notice.target = target(Kind::Anime, anime.slug);
        send(std::move(notice), kLibraryPlace, anime.posterUrl);
        return;
    }
    QStringList titles;
    for (const auto& anime : std::as_const(added)) {
        titles.append(anime.title);
    }
    notice.tag = kAddedTag;
    notice.title =
        QStringLiteral("%1 animes añadidos a la biblioteca").arg(display::count(added.size()));
    notice.text = listed(titles);
    notice.target = target(Kind::Library);
    send(std::move(notice), kLibraryPlace);
}

void Notices::tellFinished() {
    struct Ready {
        QString slug;
        Finished series;
    };
    QList<Ready> ready;
    for (auto it = finished_.begin(); it != finished_.end();) {
        if (due(it.key(), *it) && !seen(animePlace(it.key()))) {
            ready.append({it.key(), *it});
        }
        if (!sources_.downloading(it.key())) {
            it = finished_.erase(it);
            continue;
        }
        if (!it->told) {
            it->told = true;
            it->pending = false;
        }
        ++it;
    }
    if (ready.isEmpty() || !sources_.wanted().downloads || seen(kDownloadsPlace)) {
        return;
    }
    platform::Notice notice;
    if (ready.size() == 1) {
        const auto& [slug, series] = ready.first();
        const auto found = entry(slug);
        const bool single = found && isSingle(*found);
        notice.tag = animePlace(slug);
        notice.title = found ? found->title : series.title;
        notice.text = single ? QStringLiteral("Descargado")
                             : episodes(series.numbers, QStringLiteral("descargado"));
        notice.target = target(Kind::Anime, slug);
        // Of several, the one the person goes on with.
        const auto next =
            series.numbers.size() > 1 && found && found->resumeOnDisk && found->resumeNumber
                ? *found->resumeNumber
                : series.numbers.first();
        if (onDisk(slug, next)) {
            notice.actions = {
                {watchLabel(single, next), target(Kind::Play, slug, {next})},
                {QStringLiteral("Abrir la carpeta"), target(Kind::Reveal, slug, {next})}};
        }
        send(std::move(notice), kDownloadsPlace, found ? found->posterUrl : QUrl());
        return;
    }
    qsizetype total = 0;
    QStringList names;
    for (const auto& [slug, series] : std::as_const(ready)) {
        const auto found = entry(slug);
        total += series.numbers.size();
        names.append(named(series.title, series.numbers, found && isSingle(*found)));
    }
    notice.tag = kDownloadsTag;
    notice.title = QStringLiteral("%1 episodios descargados").arg(display::count(total));
    notice.text = listed(names);
    notice.target = target(Kind::Downloads);
    notice.actions = {{QStringLiteral("Abrir la carpeta"), target(Kind::Folder)}};
    send(std::move(notice), kDownloadsPlace);
}

void Notices::tellFailures() {
    auto failures = std::exchange(failures_, {});
    failures.removeIf([this](const Failure& one) { return seen(animePlace(one.slug)); });
    if (failures.isEmpty() || seen(kDownloadsPlace)) {
        return;
    }
    const auto unreached = std::ranges::stable_partition(failures, &Failure::jdownloader).begin();
    const QList<Failure> jdownloader(failures.begin(), unreached);
    const QList<Failure> others(unreached, failures.end());

    // "Reintentar" goes through every failed episode of these series, as in Descargas.
    const auto retry = [](const QList<Failure>& list) {
        NoticeTarget again{.kind = Kind::Retry};
        for (const auto& one : list) {
            if (one.retry &&
                !std::ranges::contains(again.items, one.slug, &NoticeTarget::Episodes::slug)) {
                again.items.append({.slug = one.slug});
            }
        }
        QList<platform::NoticeAction> actions;
        if (!again.items.isEmpty() && again.items.size() <= kMaxTargetEpisodes) {
            actions.append({list.size() == 1 ? QStringLiteral("Reintentar")
                                             : QStringLiteral("Reintentar fallidos"),
                            again.text()});
        }
        return actions;
    };

    if (!jdownloader.isEmpty()) {
        send({.tag = kJdownloaderTag,
              .title = QStringLiteral("Sin conexión con JDownloader"),
              .text = (jdownloader.size() == 1 ? QStringLiteral("1 episodio sin descargar. ")
                                               : QStringLiteral("%1 episodios sin descargar. ")
                                                     .arg(display::count(jdownloader.size()))) +
                      jdownloader.first().reason,
              .target = target(Kind::Downloads),
              .actions = retry(jdownloader)},
             kDownloadsPlace);
    }
    if (others.isEmpty()) {
        return;
    }
    if (others.size() == 1) {
        const auto& one = others.first();
        const auto found = entry(one.slug);
        send({.tag = failureTag(one.slug),
              .title = one.title,
              .text = (found && isSingle(*found)
                           ? QStringLiteral("No se pudo descargar. ")
                           : QStringLiteral("No se pudo descargar el episodio %1. ")
                                 .arg(display::episodeNumber(one.number))) +
                      one.reason,
              .target = target(Kind::Downloads),
              .actions = retry(others)},
             kDownloadsPlace, found ? found->posterUrl : QUrl());
        return;
    }
    QMap<QString, std::pair<QString, QList<double>>> series;
    for (const auto& one : others) {
        auto& [title, numbers] = series[one.slug];
        title = one.title;
        insertSorted(numbers, one.number);
    }
    QStringList names;
    for (const auto& [slug, episodes] : series.asKeyValueRange()) {
        const auto found = entry(slug);
        names.append(named(episodes.first, episodes.second, found && isSingle(*found)));
    }
    const bool alike = std::ranges::all_of(
        others, [&others](const Failure& one) { return one.reason == others.first().reason; });
    send(
        {.tag = kFailedTag,
         .title = QStringLiteral("%1 descargas con error").arg(display::count(others.size())),
         .text = listed(names) + (alike ? QStringLiteral(". ") + others.first().reason : QString()),
         .target = target(Kind::Downloads),
         .actions = retry(others)},
        kDownloadsPlace);
}

void Notices::updateReady(const QString& version, bool installs_on_quit) {
    // The window's header offers it on every page.
    if (sources_.screen().active) {
        return;
    }
    send({.tag = kUpdateTag,
          .title = QStringLiteral("AnimeHub %1 está lista").arg(version),
          .text = installs_on_quit ? QStringLiteral("Se instalará al salir de AnimeHub.")
                                   : QStringLiteral("La actualización ya está descargada."),
          .target = target(Kind::About),
          .actions = {{QStringLiteral("Actualizar a %1").arg(version), target(Kind::ApplyUpdate)}}},
         {});
}

void Notices::updateAvailable(const QString& version, bool by_hand) {
    if (sources_.screen().active) {
        return;
    }
    platform::Notice notice{.tag = kUpdateTag,
                            .title = QStringLiteral("Nueva versión %1 de AnimeHub").arg(version),
                            .text = QStringLiteral("Ya se puede descargar."),
                            .target = target(Kind::About)};
    if (!by_hand) {
        notice.actions = {{QStringLiteral("Descargar"), target(Kind::DownloadUpdate)}};
    }
    send(std::move(notice), {});
}

QStringList Notices::toldBy(const QString& place) {
    if (place.isEmpty()) {
        return {};
    }
    QStringList tags;
    // Those of several, also from before AnimeHub last closed.
    if (place == kLibraryPlace) {
        tags = {kEpisodesTag, kAddedTag};
    } else if (place == kDownloadsPlace) {
        tags = {kDownloadsTag, kFailedTag, kJdownloaderTag};
    } else if (const auto anime = animePlace({}); place.startsWith(anime)) {
        tags = {place, failureTag(place.sliced(anime.size()))};
    }
    for (const auto& [tag, told] : std::as_const(told_).asKeyValueRange()) {
        if (told.place == place && !tags.contains(tag)) {
            tags.append(tag);
        }
    }
    for (const auto& tag : std::as_const(tags)) {
        told_.remove(tag);
    }
    return tags;
}

} // namespace animehub::app
