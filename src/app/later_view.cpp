#include "later_view.h"

#include "display.h"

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
    return QStringLiteral("%1 sin servidores disponibles").arg(count);
}

QString startsText(int count, const QDateTime& at) {
    return (count == 1 ? QStringLiteral("Empieza a las ") : QStringLiteral("Empiezan a las ")) +
           display::time(at);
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
                if (series_.row(slug) != nullptr) {
                    later();
                }
            });
    connect(&sizes_, &downloads::HeldSizes::changed, this, later);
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

QList<Task> LaterView::tasks(const QString& slug) const {
    auto tasks = downloads_.tasks();
    tasks.removeIf(
        [&slug](const Task& task) { return !task.held || (!slug.isEmpty() && task.slug != slug); });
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
            return sizes_.offline() ? QString() : QStringLiteral("Buscando enlaces…");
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

DownloadSeriesRow LaterView::rowOf(const QList<Task>& tasks) const {
    const auto& slug = tasks.first().slug;
    const auto& repository = library_.repository();
    const auto anime = repository.anime(slug);
    const auto episodes = repository.episodes(slug);
    const auto missing = missingOf(tasks);
    DownloadSeriesRow row;
    row.slug = slug;
    row.title = tasks.first().animeTitle;
    row.poster = anime && *anime ? (*anime)->posterUrl : QUrl();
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
        DownloadEpisodeRow episode{.id = task.id,
                                   .number = task.number,
                                   .episode = display::episodeNumber(task.number),
                                   .label = display::episode(task.number),
                                   .stateGroup = QStringLiteral("later"),
                                   .stateText = answer == Answer::Missing
                                                    ? QStringLiteral("Sin servidores disponibles")
                                                    : sizeText({task}),
                                   .problem = answer == Answer::Missing,
                                   .canRetry = answer == Answer::Missing,
                                   .canCancel = true,
                                   .canForce = answer != Answer::Missing};
        if (episodes) {
            const auto known =
                std::ranges::find(*episodes, task.number, &library::EpisodeRecord::number);
            if (known != episodes->cend()) {
                episode.title = known->title;
                episode.image = known->imageUrl;
            }
        }
        row.episodes.append(std::move(episode));
    }
    return row;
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
        said.append(
            missing.size() == 1
                ? QStringLiteral("1 sin servidores se queda en Más tarde")
                : QStringLiteral("%1 sin servidores se quedan en Más tarde").arg(missing.size()));
    }
    requests_.start(ids, force, said.join(QStringLiteral(". ")));
}

void LaterView::start(const QString& slug, bool force) {
    startThese(tasks(slug), force);
}

void LaterView::startEpisode(qint64 id, bool force) {
    requests_.start({id}, force);
}

void LaterView::lookAgain(const QString& slug) {
    QList<qint64> ids;
    for (const auto& task : tasks(slug)) {
        ids.append(task.id);
    }
    sizes_.lookAgain(ids);
}

void LaterView::removeThese(const QList<Task>& tasks) {
    QList<qint64> ids;
    for (const auto& task : tasks) {
        ids.append(task.id);
    }
    auto removed = downloads_.removeAll(ids);
    if (removed.isEmpty()) {
        return;
    }
    const auto text = removed.size() == 1
                          ? QStringLiteral("Quitado de Más tarde")
                          : QStringLiteral("%1 quitados de Más tarde")
                                .arg(display::episodes(static_cast<int>(removed.size())));
    undo_ = [this, removed = std::move(removed)] { downloads_.putBack(removed); };
    emit undoable(text);
}

void LaterView::remove(const QString& slug) {
    removeThese(tasks(slug));
}

void LaterView::removeEpisode(qint64 id) {
    auto one = tasks();
    one.removeIf([id](const Task& task) { return task.id != id; });
    removeThese(one);
}

void LaterView::undo() {
    if (const auto undo = std::exchange(undo_, {})) {
        undo();
    }
}

int LaterView::startMinute() const {
    const auto at = settings_.laterStart().toLocalTime();
    return at.isValid() ? at.time().hour() * 60 + at.time().minute() : -1;
}

QString LaterView::startText() const {
    const auto at = settings_.laterStart();
    return at.isValid() ? startsText(count_, at) : QString();
}

void LaterView::setStart(int minute) {
    if (minute < 0) {
        settings_.setLaterStart({});
        return;
    }
    const auto now = now_().toLocalTime();
    const QTime time(minute / 60 % 24, minute % 60);
    auto at = now.date().startOfDay();
    at.setTime(time);
    if (at <= now) {
        at = QDateTime(now.date().addDays(1), time);
    }
    settings_.setLaterStart(at);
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
        const auto late = held.size() == 1 ? QStringLiteral("Empezaba a las ")
                                           : QStringLiteral("Empezaban a las ");
        startThese(held, false, -left >= kLate ? late + display::time(at) : QString());
        if (tasks().size() == held.size()) {
            clock_.start(static_cast<int>(kClockLook)); // it could not be saved
            return;
        }
    }
    settings_.setLaterStart({});
}

} // namespace animehub::app
