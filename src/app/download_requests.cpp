#include "download_requests.h"

#include "display.h"

#include <QDir>
#include <QGuiApplication>
#include <QStyleHints>

#include <algorithm>
#include <utility>

namespace animehub::app {

using downloads::Task;
using downloads::TaskState;

namespace {

// A title as long as the notice it goes in can take.
QString shortTitle(const QString& title) {
    constexpr int kLongest = 60;
    return title.size() <= kLongest ? title
                                    : title.first(kLongest - 1).trimmed() + QStringLiteral("…");
}

// "Episodio 5 de Frieren", "12 episodios de Frieren"; a film, by its title.
QString nameOf(const QString& title, const QList<double>& numbers, bool single) {
    return single ? shortTitle(title)
                  : (numbers.size() == 1 ? display::episode(numbers.first())
                                         : display::episodes(static_cast<int>(numbers.size()))) +
                        QStringLiteral(" de ") + shortTitle(title);
}

} // namespace

DownloadRequests::DownloadRequests(downloads::DownloadManager& downloads,
                                   library::LibraryService& library, QObject* parent)
    : QObject(parent), downloads_(downloads), library_(library),
      later_(!downloads.settings().enqueueStartsQueue) {
    connect(&downloads_, &downloads::DownloadManager::addingChanged, this, [this] {
        const bool later = !downloads_.settings().enqueueStartsQueue;
        if (std::exchange(later_, later) != later) {
            emit laterChanged();
        }
    });
}

DownloadRequests::Offer DownloadRequests::offer(const QList<double>& fresh,
                                                const QList<double>& held) const {
    if (later_ && !fresh.isEmpty()) {
        return {.numbers = fresh, .later = true};
    }
    auto numbers = fresh + held;
    std::ranges::sort(numbers);
    return {.numbers = numbers, .later = later_ && held.isEmpty()};
}

void DownloadRequests::ask(QList<Work> works, std::function<void()> then, bool confirmed) {
    works.removeIf([](const Work& work) { return work.numbers.isEmpty(); });
    int episodes = 0;
    for (const auto& work : std::as_const(works)) {
        episodes += static_cast<int>(work.numbers.size());
    }
    if (episodes == 0) {
        return;
    }
    // Every one of them left for later: what is asked is to start them.
    QList<qint64> held;
    for (const auto& work : std::as_const(works)) {
        for (const auto number : work.numbers) {
            if (const auto task = downloads_.activeTaskFor(work.slug, number); task && task->held) {
                held.append(task->id);
            }
        }
    }
    const bool starts = held.size() == episodes;
    if (starts && pressedTwice(held)) {
        return;
    }
    const bool later = later_ && !starts;
    const auto run = [this, works, held, starts, then = std::move(then)] {
        if (starts) {
            release(held, false, {}, works);
        } else {
            add(works);
        }
        if (then) {
            then();
        }
    };
    if (confirmed || episodes < kConfirmFrom) {
        run();
        return;
    }
    const auto directory = downloads_.settings().directory;
    library_.ask(
        {.who = this,
         .what = QStringLiteral("question"),
         .paths = {.folders = {directory}},
         .act =
             [this, run, works, episodes, later, directory] {
                 confirmed_ = run;
                 const auto& first = works.first();
                 const auto one = works.size() == 1;
                 const auto folder = one ? library_.repository()
                                               .workFolder(directory, first.slug, first.title)
                                               .value_or(directory)
                                         : directory;
                 const auto what =
                     display::episodes(episodes) +
                     (one ? QStringLiteral(" de ") + shortTitle(first.title) : QString());
                 emit confirmationNeeded(QStringLiteral("¿") + display::downloadLabel(later, what) +
                                             QLatin1Char('?'),
                                         one ? QStringLiteral("Se guardarán en %1.")
                                                   .arg(QDir::toNativeSeparators(folder))
                                             : QStringLiteral("De %1 animes, en %2.")
                                                   .arg(display::count(works.size()))
                                                   .arg(QDir::toNativeSeparators(folder)),
                                         display::downloadLabel(later));
             },
         .asked = true});
}

void DownloadRequests::confirm() {
    if (const auto confirmed = std::exchange(confirmed_, {})) {
        confirmed();
    }
}

void DownloadRequests::add(const QList<Work>& works) {
    QStringList files;
    for (const auto& work : works) {
        files += library_.repository().filesOf(work.slug).value_or(QStringList());
    }
    library_.ask({.who = this,
                  .line = QStringLiteral("download"),
                  .paths = {.files = files, .folders = {downloads_.settings().directory}},
                  .act = [this, works] { addNow(works); },
                  .asked = true});
}

void DownloadRequests::addNow(const QList<Work>& works) {
    Moved moved;
    for (const auto& work : works) {
        QHash<double, Task> before;
        QList<Task> replaced; // finished downloads whose video is gone
        for (const auto number : work.numbers) {
            if (const auto task = downloads_.activeTaskFor(work.slug, number)) {
                before.insert(number, *task);
            }
        }
        for (const auto& task : downloads_.tasks()) {
            if (task.state == TaskState::Completed && task.slug == work.slug &&
                work.numbers.contains(task.number)) {
                replaced.append(task);
            }
        }
        const auto queued = downloads_.enqueueMany(work.slug, work.numbers, work.title,
                                                   downloads::TaskOrigin::Manual);
        if (!queued) {
            moved.refuse(display::storageError(queued.error()));
            continue;
        }
        QList<double> in;
        for (const auto number : work.numbers) {
            const auto task = downloads_.activeTaskFor(work.slug, number);
            if (!task) {
                continue;
            }
            const auto was = before.constFind(number);
            if (was == before.cend()) {
                std::ranges::copy_if(replaced, std::back_inserter(moved.before),
                                     [&](const Task& old) { return old.number == number; });
            } else if (was->held != task->held ||
                       (was->state != task->state &&
                        (was->state == TaskState::Paused || was->state == TaskState::Failed))) {
                moved.before.append(*was);
            } else {
                ++moved.already;
                moved.stopped = moved.stopped || task->state == TaskState::Paused ||
                                task->state == TaskState::Failed;
                continue;
            }
            in.append(number);
            moved.ids.append(task->id);
        }
        if (in.isEmpty()) {
            continue;
        }
        moved.episodes += static_cast<int>(in.size());
        moved.works.append(nameOf(work.title, in, work.single));
        join(work, moved);
    }
    tell(moved, later_, false);
    askRoom(moved, later_, false);
}

void DownloadRequests::join(const Work& work, Moved& moved) {
    if (!work.join) {
        return;
    }
    if (auto joined = library_.change(work.slug, work.join)) {
        moved.joined.append(std::move(*joined));
    } else {
        moved.refuse(display::storageError(joined.error().message));
    }
}

// The button that leaves an episode for later is the one that starts it from then on: the second
// press of a double one is not for that.
bool DownloadRequests::pressedTwice(const QList<qint64>& ids) const {
    return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) && left_at_.isValid() &&
           left_at_.elapsed() < QGuiApplication::styleHints()->mouseDoubleClickInterval() &&
           std::ranges::all_of(ids, [this](qint64 id) { return just_left_.contains(id); });
}

void DownloadRequests::start(const QList<qint64>& ids, bool force, const QString& left) {
    if (!pressedTwice(ids)) {
        release(ids, force, left);
    }
}

void DownloadRequests::release(const QList<qint64>& ids, bool force, const QString& left,
                               const QList<Work>& asked) {
    Moved moved{.left = left};
    QStringList order;
    QHash<QString, std::pair<QString, QList<double>>> works;
    for (const auto id : ids) {
        const auto task = downloads_.task(id);
        if (!task || !task->held) {
            continue;
        }
        moved.before.append(*task);
        moved.ids.append(id);
        if (!works.contains(task->slug)) {
            order.append(task->slug);
            works[task->slug].first = task->animeTitle;
        }
        works[task->slug].second.append(task->number);
    }
    downloads_.release(moved.ids, force);
    if (moved.ids.isEmpty() || downloads_.task(moved.ids.first()).value_or(Task{}).held) {
        return; // it could not be saved, and the queue says so
    }
    for (const auto& slug : std::as_const(order)) {
        const auto& [title, numbers] = works[slug];
        const auto entry = library_.repository().entry(slug);
        const bool single = entry && *entry && (*entry)->episodeCount.value_or(0) == 1;
        moved.works.append(nameOf(title, numbers, single));
        // One of the library that waits starts here; one that is not there is not brought back.
        for (const auto& work : asked) {
            if (work.slug == slug && entry && *entry && (*entry)->inLibrary) {
                join(work, moved);
            }
        }
    }
    moved.episodes = static_cast<int>(moved.ids.size());
    tell(moved, false, force);
    askRoom(moved, false, force);
}

void DownloadRequests::moveToLater(const QList<qint64>& ids) {
    QList<Task> before;
    QList<qint64> movable;
    for (const auto id : ids) {
        if (const auto task = downloads_.task(id);
            task && downloads::DownloadManager::canMoveToLater(*task)) {
            before.append(*task);
            movable.append(id);
        }
    }
    downloads_.moveToLater(movable);
    if (movable.isEmpty() || !downloads_.task(movable.first()).value_or(Task{}).held) {
        return;
    }
    const auto count = static_cast<int>(movable.size());
    const auto change = count == 1
                            ? QStringLiteral("Movido a Más tarde")
                            : display::episodes(count) + QStringLiteral(" movidos a Más tarde");
    auto text = change;
    if (const auto start = downloads_.settings().heldStart; start.isValid()) {
        text += QStringLiteral(". ") + hourText(count, start);
    }
    ++turn_;
    proceed_ = {};
    undo_ = [this, before = std::move(before)] {
        const bool any = std::ranges::any_of(before, [this](const Task& task) {
            return downloads_.task(task.id).value_or(Task{}).held;
        });
        downloads_.moveBack(before);
        return any;
    };
    emit told(text, {}, change, false);
}

void DownloadRequests::removeFromLater(const QList<qint64>& ids) {
    auto held = ids;
    held.removeIf([this](qint64 id) { return !downloads_.task(id).value_or(Task{}).held; });
    auto removed = downloads_.removeAll(held);
    if (removed.isEmpty()) {
        return;
    }
    const auto text = removed.size() == 1
                          ? QStringLiteral("Quitado de Más tarde")
                          : QStringLiteral("%1 quitados de Más tarde")
                                .arg(display::episodes(static_cast<int>(removed.size())));
    ++turn_;
    proceed_ = {};
    undo_ = [this, removed = std::move(removed)] { return downloads_.putBack(removed) > 0; };
    emit told(text, {}, text, false);
}

bool DownloadRequests::queueGoesAt(const QDateTime& at) const {
    return downloads_.queueRunning() &&
           downloads::evaluate(downloads_.settings().schedule, at.toLocalTime()).allowed;
}

QString DownloadRequests::hourText(int count, const QDateTime& at) const {
    return queueGoesAt(at) ? display::startsAt(count, at) : display::joinsQueueAt(count, at);
}

QString DownloadRequests::hourText(int count, const QDateTime& at, const QDateTime& now) const {
    return queueGoesAt(at) ? display::nextHour(at, now) : display::joinsQueueAt(count, at, now);
}

// The queue as it is now says why what went in waits, if it does.
void DownloadRequests::tell(const Moved& moved, bool later, bool force, qint64 missing) {
    ++turn_;
    const auto settings = downloads_.settings();
    proceed_ = {};
    if (moved.episodes == 0) { // the change before this one can still be taken back
        if (!moved.problems.isEmpty()) {
            emit told(moved.problems.join(QLatin1Char('\n')), {}, {}, true);
        } else if (moved.already > 0) {
            const auto verb =
                moved.already == 1 ? QStringLiteral("Ya está") : QStringLiteral("Ya están");
            emit told(verb + (later || moved.stopped ? QStringLiteral(" en Descargas")
                                                     : QStringLiteral(" en cola")),
                      {}, {}, false);
        }
        return;
    }
    const auto what = moved.works.size() == 1 ? moved.works.first()
                                              : QStringLiteral("%1 de %2 animes")
                                                    .arg(display::episodes(moved.episodes))
                                                    .arg(display::count(moved.works.size()));
    const auto any = [&](auto is) {
        return std::ranges::any_of(moved.ids, [&](qint64 id) {
            const auto task = downloads_.task(id);
            return task && is(*task);
        });
    };
    // One that JDownloader has goes on whatever is chosen, and does not wait for the queue.
    const bool held = later && any([](const Task& task) { return task.held; });
    const bool waits = !held && any([this](const Task& task) { return !downloads_.goes(task); });
    QStringList sentences;
    QString way_out;
    if (held) {
        sentences.append(what + QStringLiteral(" en Descargas, para más tarde"));
        if (settings.heldStart.isValid()) {
            sentences.append(hourText(moved.episodes, settings.heldStart));
        }
        way_out = QStringLiteral("Descargar");
        proceed_ = [this, ids = moved.ids] { release(ids, false, {}); };
        just_left_ = {moved.ids.cbegin(), moved.ids.cend()};
        left_at_.start();
    } else if (force) {
        const bool episode = what.startsWith(QStringLiteral("Episodio "));
        sentences.append(QStringLiteral("Descarga forzada: ") +
                         (episode ? what.first(1).toLower() + what.sliced(1) : what));
    } else {
        sentences.append(what + QStringLiteral(" en cola"));
        if (waits && !downloads_.queueRunning()) {
            sentences.append(QStringLiteral("La cola está en pausa"));
            way_out = QStringLiteral("Reanudar cola");
        } else if (waits && downloads_.scheduleBlocked()) {
            const auto start = downloads_.nextScheduleStart();
            sentences.append(start.isValid() ? display::startsAt(moved.episodes, start)
                                             : QStringLiteral("Fuera del horario de descargas"));
            way_out = QStringLiteral("Iniciar ahora");
        }
        if (!way_out.isEmpty()) {
            proceed_ = [this] { downloads_.setQueueRunning(true, downloads_.scheduleBlocked()); };
        }
    }
    if (moved.already > 0) {
        sentences.append(moved.already == 1
                             ? QStringLiteral("1 ya estaba")
                             : QStringLiteral("%1 ya estaban").arg(display::count(moved.already)));
    }
    if (!moved.left.isEmpty()) {
        sentences.append(moved.left);
    }
    for (const auto& problem : std::as_const(moved.problems)) {
        sentences.append(problem.endsWith(QLatin1Char('.')) ? problem.chopped(1) : problem);
    }
    if (missing > 0) {
        sentences.append(display::spaceProblem(missing));
        way_out = QStringLiteral("Almacenamiento");
        proceed_ = [this] { emit storageAsked(); };
    }
    const bool problem = !moved.problems.isEmpty() || missing > 0;
    undo_ = [this, moved] { return takeBack(moved); };
    emit told(sentences.join(QStringLiteral(". ")), way_out, sentences.first(), problem,
              missing > 0);
}

// The disk answers later, or not at all: what went in is told at once, and again with what does not
// fit, unless something else was asked for meanwhile.
void DownloadRequests::askRoom(const Moved& moved, bool later, bool force) {
    downloads_.readRoom(this, [this, moved, later, force, turn = turn_] {
        if (turn != turn_) {
            return;
        }
        QSet<QString> slugs;
        for (const auto id : moved.ids) {
            if (const auto task = downloads_.task(id); task && task->inQueue()) {
                slugs.insert(task->slug);
            }
        }
        qint64 missing = 0;
        for (const auto& slug : std::as_const(slugs)) {
            missing = std::max(missing, downloads_.missingSpace(slug));
        }
        if (missing > 0) {
            tell(moved, later, force, missing);
        }
    });
}

bool DownloadRequests::takeBack(const Moved& moved) {
    // One that has ended is a video already: it stays, and so does its download.
    auto unfinished = moved.ids;
    unfinished.removeIf([this](qint64 id) {
        const auto task = downloads_.task(id);
        return !task || task->state == TaskState::Completed;
    });
    const auto removed = downloads_.removeAll(unfinished);
    bool any = std::ranges::any_of(
        removed, [](const Task& task) { return task.state != TaskState::Cancelled; });
    any = downloads_.putBack(moved.before) > 0 || any;
    for (const auto& joined : moved.joined) {
        const auto undone = library_.undo(joined);
        if (!undone) {
            emit told(display::storageError(undone.error().message), {}, {}, true);
        }
        any = any || undone.value_or(true);
    }
    return any;
}

void DownloadRequests::undo() {
    ++turn_;
    if (const auto undo = std::exchange(undo_, {}); undo && !undo()) {
        emit undoDeclined();
    }
}

void DownloadRequests::proceed() {
    if (const auto proceed = std::exchange(proceed_, {})) {
        proceed();
    }
}

} // namespace animehub::app
