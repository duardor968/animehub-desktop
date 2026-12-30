#include "later_view.h"

#include "display.h"
#include "downloads/download_scheduler.h"

#include <algorithm>
#include <utility>

namespace animehub::app {

using Answer = downloads::HeldSizes::Answer;
using downloads::Task;

namespace {

// The computer may sleep past the hour: the clock is looked at every so often.
constexpr qint64 kClockLook = 60'000;
// Started this long after its hour, the notice says which one it was.
constexpr qint64 kLate = 2 * kClockLook;

QString without(qsizetype count) {
    return QStringLiteral("%1 sin servidores disponibles").arg(display::count(count));
}

QList<qint64> idsOf(const QList<Task>& tasks) {
    QList<qint64> ids;
    for (const auto& task : tasks) {
        ids.append(task.id);
    }
    return ids;
}

} // namespace

LaterView::LaterView(downloads::DownloadManager& downloads, library::LibraryService& library,
                     AppSettings& settings, downloads::HeldSizes& sizes, QObject* parent, Clock now)
    : QObject(parent), downloads_(downloads), library_(library), settings_(settings), sizes_(sizes),
      now_(std::move(now)), requests_(downloads, library) {
    rebuild_timer_.setSingleShot(true);
    rebuild_timer_.setInterval(60);
    connect(&rebuild_timer_, &QTimer::timeout, this, &LaterView::rebuild);
    const auto later = [this] { rebuild_timer_.start(); };
    using downloads::DownloadManager;
    connect(&downloads_, &DownloadManager::taskAdded, this, later);
    connect(&downloads_, &DownloadManager::taskRemoved, this, later);
    connect(&downloads_, &DownloadManager::taskChanged, this, [this, later](qint64 id) {
        const auto task = downloads_.task(id);
        const bool held = task && task->held;
        const auto* row = task ? series_.row(task->slug) : nullptr;
        // The queue changes several times a second, and most of that is not from here.
        if (held ||
            (row != nullptr && std::ranges::contains(row->episodes, id, &DownloadEpisodeRow::id))) {
            later();
        }
    });
    connect(&downloads_, &DownloadManager::loaded, this, [this, later] {
        later();
        watchClock();
    });
    connect(&library_, &library::LibraryService::animeChanged, this,
            [this, later](const QString& slug) {
                works_.remove(slug);
                if (series_.row(slug) != nullptr) {
                    later();
                }
            });
    connect(&sizes_, &downloads::HeldSizes::changed, this, later);
    // The queue being paused or out of its hours by then changes what the hour does.
    connect(&downloads_, &DownloadManager::queueStateChanged, this, &LaterView::startChanged);
    connect(&settings_, &AppSettings::scheduleChanged, this, &LaterView::startChanged);
    connect(&settings_, &AppSettings::providersChanged, &sizes_,
            &downloads::HeldSizes::serversChanged);
    clock_.setSingleShot(true);
    connect(&clock_, &QTimer::timeout, this, &LaterView::watchClock);
    connect(&settings_, &AppSettings::laterStartChanged, this, [this] {
        emit startChanged();
        watchClock();
    });
    rebuild();
    watchClock();
}

void LaterView::setActive(bool active) {
    if (std::exchange(active_, active) != active) {
        sizes_.setLooking(active);
        emit activeChanged();
    }
}

QList<Task> LaterView::tasks(const std::optional<QStringList>& slugs) const {
    auto tasks = downloads_.tasks();
    tasks.removeIf([&slugs](const Task& task) {
        return !task.held || (slugs && !slugs->contains(task.slug));
    });
    return tasks;
}

QList<Task> LaterView::missingOf(const QList<Task>& tasks) const {
    QList<Task> missing;
    std::ranges::copy_if(tasks, std::back_inserter(missing), [this](const Task& task) {
        return sizes_.answer(task) == Answer::Missing;
    });
    return missing;
}

QString LaterView::sizeText(const QList<Task>& tasks) const {
    qint64 known = 0;
    int sized = 0;
    int unsized = 0;
    for (const auto& task : tasks) {
        switch (sizes_.answer(task)) {
        case Answer::Pending:
            if (task.bytesTotal <= 0) {
                return sizes_.offline() ? QString() : QStringLiteral("Buscando enlaces…");
            }
            [[fallthrough]]; // asked again; what it was stays meanwhile
        case Answer::Sized:
            known += task.bytesTotal;
            ++sized;
            break;
        case Answer::Unsized:
            ++unsized;
            break;
        case Answer::Missing:
            break;
        }
    }
    if (sized == 0) {
        return {};
    }
    // The ones whose server does not say it are taken for as large as the rest.
    return unsized == 0 ? display::bytes(known)
                        : QStringLiteral("unos ") + display::bytes(known + known / sized * unsized);
}

const LaterView::Work& LaterView::workOf(const QString& slug) {
    if (const auto known = works_.constFind(slug); known != works_.cend()) {
        return *known;
    }
    Work work;
    const auto& repository = library_.repository();
    if (const auto anime = repository.anime(slug); anime && *anime) {
        work.poster = (*anime)->posterUrl;
    }
    if (const auto episodes = repository.episodes(slug)) {
        for (const auto& episode : *episodes) {
            work.episodes.insert(episode.number,
                                 {.title = episode.title, .image = episode.imageUrl});
        }
    }
    return *works_.insert(slug, std::move(work));
}

DownloadSeriesRow LaterView::rowOf(const QList<Task>& tasks) {
    const auto& slug = tasks.first().slug;
    const auto& work = workOf(slug);
    const auto missing = missingOf(tasks);
    DownloadSeriesRow row;
    row.slug = slug;
    row.title = tasks.first().animeTitle;
    row.poster = work.poster;
    row.summary = display::episodes(static_cast<int>(tasks.size()));
    row.amountText = sizeText(tasks);
    row.failed = static_cast<int>(missing.size());
    row.problemText = missing.size() == 1
                          ? (tasks.size() == 1 ? QStringLiteral("Sin servidores disponibles")
                                               : display::shortEpisode(missing.first().number) +
                                                     QStringLiteral(" sin servidores disponibles"))
                      : missing.isEmpty() ? QString()
                                          : without(missing.size());
    row.hasForceable = missing.size() < tasks.size();
    row.canRetry = !row.hasForceable;
    row.cancelCount = static_cast<int>(tasks.size());
    for (const auto& task : tasks) {
        const auto answer = sizes_.answer(task);
        DownloadEpisodeRow episode{
            .id = task.id,
            .number = task.number,
            .episode = display::episodeNumber(task.number),
            .label = display::episode(task.number),
            .stateGroup = QStringLiteral("later"),
            .stateText = answer == Answer::Missing ? QStringLiteral("Sin servidores disponibles")
                         : task.bytesTotal > 0 && display::begun(task.bytesDone)
                             ? display::amount(task.bytesDone, task.bytesTotal)
                             : sizeText({task}),
            .problem = answer == Answer::Missing,
            .canRetry = answer == Answer::Missing,
            .canCancel = true,
            .canForce = answer != Answer::Missing};
        const auto known = work.episodes.value(task.number);
        episode.title = known.title;
        episode.image = known.image;
        row.episodes.append(std::move(episode));
    }
    return row;
}

void LaterView::catchUp() {
    if (rebuild_timer_.isActive()) {
        rebuild_timer_.stop();
        rebuild();
    }
}

void LaterView::rebuild() {
    const auto all = tasks();
    QList<QList<Task>> groups;
    QHash<QString, qsizetype> places;
    for (const auto& task : all) {
        auto place = places.constFind(task.slug);
        if (place == places.cend()) {
            place = places.insert(task.slug, groups.size());
            groups.append(QList<Task>());
        }
        groups[*place].append(task);
    }
    QList<DownloadSeriesRow> rows;
    for (auto& group : groups) {
        std::ranges::sort(group, {}, &Task::number);
        rows.append(rowOf(group));
    }
    series_.setRows(std::move(rows));
    works_.removeIf(
        [&places](QHash<QString, Work>::iterator work) { return !places.contains(work.key()); });
    const auto missing = missingOf(all).size();
    const int was = std::exchange(count_, static_cast<int>(all.size()));
    ready_ = static_cast<int>(all.size() - missing);
    const auto size = sizeText(all);
    summary_ =
        display::episodes(count_) + (size.isEmpty() ? QString() : QStringLiteral(" · ") + size);
    problem_ = missing > 0 ? without(missing) : QString();
    emit changed();
    if ((was == 1) != (count_ == 1)) {
        emit startChanged(); // "Empieza a las…"
    }
}

void LaterView::startThese(const QList<Task>& tasks, bool force, const QString& why) {
    const auto missing = missingOf(tasks);
    const bool some = missing.size() < tasks.size();
    QList<qint64> ids;
    for (const auto& task : tasks) {
        if (!some || !std::ranges::contains(missing, task.id, &Task::id)) {
            ids.append(task.id);
        }
    }
    QStringList said;
    if (!why.isEmpty()) {
        said.append(why);
    }
    if (some && !missing.isEmpty()) {
        said.append(missing.size() == 1 ? QStringLiteral("1 sin servidores se queda en Más tarde")
                                        : QStringLiteral("%1 sin servidores se quedan en Más tarde")
                                              .arg(display::count(missing.size())));
    }
    requests_.start(ids, force, said.join(QStringLiteral(". ")));
}

void LaterView::start(const QString& slug, bool force) {
    startThese(slug.isEmpty() ? tasks() : tasks(QStringList{slug}), force);
}

void LaterView::start(const QStringList& slugs) {
    startThese(tasks(slugs), false);
}

void LaterView::startEpisode(qint64 id, bool force) {
    requests_.start({id}, force);
}

void LaterView::lookAgain(const QString& slug) {
    lookAgain(QStringList{slug});
}

void LaterView::lookAgain(const QStringList& slugs) {
    sizes_.lookAgain(idsOf(tasks(slugs)));
}

void LaterView::remove(const QString& slug) {
    requests_.removeFromLater(idsOf(slug.isEmpty() ? tasks() : tasks(QStringList{slug})));
}

void LaterView::remove(const QStringList& slugs) {
    requests_.removeFromLater(idsOf(tasks(slugs)));
}

void LaterView::removeEpisode(qint64 id) {
    requests_.removeFromLater({id});
}

int LaterView::startMinute() const {
    const auto at = settings_.laterStart().toLocalTime();
    return at.isValid() ? at.time().hour() * 60 + at.time().minute() : -1;
}

QString LaterView::startText() const {
    const auto at = settings_.laterStart();
    return at.isValid() ? requests_.hourText(count_, at) : QString();
}

QString LaterView::chosenText(int minute, qint64 now) const {
    const auto from = QDateTime::fromMSecsSinceEpoch(now);
    return requests_.hourText(count_, downloads::nextAt(minute, from), from);
}

void LaterView::setStart(int minute) {
    if (minute < 0) {
        settings_.setLaterStart({});
        return;
    }
    settings_.setLaterStart(downloads::nextAt(minute, now_()));
}

void LaterView::watchClock() {
    clock_.stop();
    const auto at = settings_.laterStart();
    if (!at.isValid() || !downloads_.isLoaded() || !downloads_.transfersEnabled()) {
        return;
    }
    const auto left = now_().msecsTo(at);
    if (left > 0) {
        clock_.start(static_cast<int>(std::min(left, kClockLook)));
        return;
    }
    if (const auto held = tasks(); !held.isEmpty()) {
        // Out of its hours the queue has one of its own, which the notice gives.
        const bool other = downloads_.queueRunning() && downloads_.scheduleBlocked() &&
                           downloads_.nextScheduleStart().isValid();
        const auto late = held.size() == 1 ? QStringLiteral("Empezaba a las ")
                                           : QStringLiteral("Empezaban a las ");
        startThese(held, false, -left >= kLate && !other ? late + display::time(at) : QString());
        if (tasks().size() == held.size()) {
            clock_.start(static_cast<int>(kClockLook)); // it could not be saved
            return;
        }
    }
    settings_.setLaterStart({});
}

} // namespace animehub::app
