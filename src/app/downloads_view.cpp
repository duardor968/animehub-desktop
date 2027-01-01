#include "downloads_view.h"

#include "display.h"
#include "shell.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>

#include <algorithm>
#include <cmath>
#include <ranges>

namespace animehub::app {
namespace {

using downloads::Task;
using downloads::TaskState;

bool running(TaskState state) {
    return state == TaskState::Resolving || state == TaskState::Downloading ||
           state == TaskState::Verifying;
}

bool native(const Task& task) {
    return task.engine == downloads::DownloadEngine::Native;
}

// What DownloadManager pauses: anything unfinished that JDownloader does not have yet, excluding
// normal queued items already held by global queue pause or schedule.
bool pausable(const Task& task, bool queue_running, bool schedule_blocked) {
    if (task.handedOver()) {
        return false;
    }
    if (task.state == TaskState::Queued && !task.forced && (!queue_running || schedule_blocked)) {
        return false;
    }
    return task.state == TaskState::Queued || task.state == TaskState::Resolving ||
           task.state == TaskState::Downloading || task.state == TaskState::Waiting;
}

bool retryable(const Task& task) {
    return task.state == TaskState::Failed && !task.unconfirmed();
}

// Whether trying it again may end otherwise: a file that its servers do not have is not there for
// having asked twice. The episode can still be looked for from its own row.
bool worthRetrying(const Task& task) {
    return retryable(task) && task.issue != downloads::TaskIssue::NoSource &&
           task.issue != downloads::TaskIssue::SourceRemoved;
}

// Waiting to try again by itself: "Reintentar ahora" does not wait for its time.
bool retryableNow(const Task& task) {
    return task.state == TaskState::Waiting && !task.unconfirmed();
}

// Can be forced immediately, bypassing queue order, pause, schedule and normal maxConcurrent.
bool forceable(const Task& task) {
    return !task.handedOver() && !task.unconfirmed() && !task.forced &&
           (task.state == TaskState::Queued || task.state == TaskState::Paused ||
            task.state == TaskState::Waiting);
}

QString formatMinute(int minute) {
    const int clamped = std::clamp(minute, 0, 24 * 60 - 1);
    return QStringLiteral("%1:%2")
        .arg(clamped / 60, 2, 10, QLatin1Char('0'))
        .arg(clamped % 60, 2, 10, QLatin1Char('0'));
}

QString scheduleSummaryOf(const downloads::DownloadSchedule& schedule, bool schedule_blocked,
                          const QDateTime& next_start) {
    switch (schedule.mode) {
    case downloads::ScheduleMode::Window:
        return formatMinute(schedule.startMinute) + QChar(0x2013) +
               formatMinute(schedule.endMinute);
    case downloads::ScheduleMode::StartAt:
        if (schedule.startAtUtc.isValid()) {
            return display::startsAt(1, schedule.startAtUtc);
        }
        if (next_start.isValid()) {
            return display::startsAt(1, next_start);
        }
        return QStringLiteral("Programar");
    case downloads::ScheduleMode::Always:
        if (schedule_blocked && next_start.isValid()) {
            return display::startsAt(1, next_start);
        }
        return QStringLiteral("Programar");
    }
    return QStringLiteral("Programar");
}

QString scheduleWaitTextOf(bool schedule_blocked, const QDateTime& next_start) {
    if (!schedule_blocked) {
        return {};
    }
    if (!next_start.isValid()) {
        return QStringLiteral("Esperando horario");
    }
    const QDateTime local = next_start.toLocalTime();
    const QDate today = QDate::currentDate();
    const qint64 days = today.daysTo(local.date());
    const QString hhmm = display::time(local);
    if (days <= 0) {
        return QStringLiteral("Esperando horario · empieza a las ") + hhmm;
    }
    if (days == 1) {
        return QStringLiteral("Esperando horario · mañana ") + hhmm;
    }
    const QString day_label = display::day(local.date(), today);
    return QStringLiteral("Esperando horario · ") + day_label.toLower() + QLatin1Char(' ') + hhmm;
}

// Still in line: what the queue section shows. Completed and cancelled ones are history.
bool inLine(TaskState state) {
    return state != TaskState::Completed && state != TaskState::Cancelled;
}

// Where an active or failed JDownloader hand-off ends up, said with the engine: native tasks
// and completed episodes already moved into the library folder say nothing of it.
QString jdFolder(const Task& task) {
    return native(task) || !inLine(task.state)
               ? QString()
               : QDir::toNativeSeparators(QFileInfo(task.targetPath).absolutePath());
}

QString engineLine(const QStringList& folders) {
    return folders.isEmpty()
               ? QString()
               : QStringLiteral("JDownloader · ") + folders.join(QStringLiteral(" · "));
}

QString phaseName(const Task& task) {
    if (task.enginePhase == u"extracting")
        return QStringLiteral("Extrayendo");
    if (task.enginePhase == u"collecting" || task.enginePhase == u"submitting")
        return QStringLiteral("Recopilando enlaces");
    if (task.enginePhase == u"waiting")
        return QStringLiteral("En espera");
    if (task.enginePhase == u"moving" || task.enginePhase == u"starting")
        return QStringLiteral("Preparando descarga");
    if (task.beingCancelled())
        return QStringLiteral("Cancelación pendiente");
    if (task.enginePhase == u"launching")
        return QStringLiteral("Abriendo JDownloader");
    return QStringLiteral("Descargando");
}

QString taskDetail(const Task& task) {
    using downloads::TaskIssue;
    if (native(task))
        return display::download(task);
    if (task.state == TaskState::Failed && task.unconfirmed())
        return QStringLiteral(
            "Envío sin confirmar · revisa la descarga en JDownloader antes de volver a enviarla");
    // What JDownloader never got says why, and what to do.
    if ((task.state == TaskState::Waiting || task.state == TaskState::Failed) &&
        task.issue == TaskIssue::Engine)
        return task.handedOver() || task.issueDetail.isEmpty()
                   ? QStringLiteral("Sin conexión con JDownloader · último estado: ") +
                         phaseName(task)
                   : task.issueDetail;
    // No source reads the same on both engines; JDownloader's own failures carry their reason,
    // and the network and the API keep theirs.
    if (task.state == TaskState::Failed && task.issue == TaskIssue::NoSource)
        return display::issue(task);
    if (task.state == TaskState::Failed && task.issue != TaskIssue::Network &&
        !task.issueDetail.isEmpty())
        return task.issueDetail;
    if (task.state == TaskState::Downloading || task.state == TaskState::Verifying)
        return phaseName(task) +
               (task.bytesTotal > 0
                    ? QStringLiteral(" · ") + display::amount(task.bytesDone, task.bytesTotal)
                    : QString());
    return display::download(task);
}

QString count(qsizetype n, const QString& one, const QString& many) {
    return n == 1 ? one : many.arg(display::count(n));
}

// Of several series, as the question before it: how many they are.
QString removedText(const QList<Task>& removed) {
    QSet<QString> slugs;
    for (const auto& task : removed) {
        slugs.insert(task.slug);
    }
    return slugs.size() > 1 ? display::animes(slugs.size()) + QStringLiteral(" quitados")
                            : count(removed.size(), QStringLiteral("Descarga quitada"),
                                    QStringLiteral("%1 descargas quitadas"));
}

// The order the page shows a series' episodes in: by number, unless the person gave the ones in
// line another; then those already done go first. `tasks` come in the manager's order.
void arrange(QList<Task>& tasks) {
    const auto line_end =
        std::ranges::find_if_not(tasks, [](const Task& task) { return inLine(task.state); });
    if (std::ranges::is_sorted(tasks.begin(), line_end, {}, &Task::number)) {
        std::ranges::sort(tasks, {}, &Task::number);
        return;
    }
    std::rotate(tasks.begin(), line_end, tasks.end());
    std::ranges::sort(
        tasks.begin(),
        std::ranges::find_if(tasks, [](const Task& task) { return inLine(task.state); }), {},
        &Task::number);
}

// "Este episodio solo está en Mp4Upload" of `servers`, by name.
QString onlyIn(const QString& lead, const QList<api::Provider>& servers) {
    QStringList names;
    for (const auto server : servers) {
        names.append(display::provider(server));
    }
    names.sort(Qt::CaseInsensitive);
    const auto last = names.takeLast();
    return lead + QStringLiteral(" en ") +
           (names.isEmpty() ? last
                            : names.join(QStringLiteral(", ")) + QStringLiteral(" y ") + last);
}

using display::withoutPeriod;

bool movingTransfer(const Task& task) {
    return task.state == TaskState::Downloading &&
           (native(task) || task.enginePhase == u"transferring");
}

int percentInt(double fraction) {
    return std::clamp(static_cast<int>(std::lround(fraction * 100.0)), 0, 99);
}

// Whether it is to download without the person: now, at its turn, or at an hour that is known. What
// waits for its disk does once they connect it.
bool goesByItself(const Task& task, const downloads::DownloadManager& manager) {
    return task.issue != downloads::TaskIssue::DiskAway &&
           (manager.goes(task) ||
            ((task.state == TaskState::Queued || task.state == TaskState::Waiting) &&
             manager.queueRunning() && manager.nextScheduleStart().isValid()));
}

// What a series, or the whole line, still has to download of what goes on by itself: what is
// paused, or held by the queue, is not on its way.
struct Left {
    Left& operator+=(const Left& other) {
        bytes += other.bytes;
        unsized += other.unsized;
        guess += other.guess;
        unknown = unknown || other.unknown;
        stopped = stopped || other.stopped;
        waits = waits || other.waits;
        byHours = byHours || other.byHours;
        jdWaits = jdWaits || other.jdWaits;
        jdMoves = jdMoves || other.jdMoves;
        return *this;
    }
    [[nodiscard]] bool any() const {
        return bytes > 0 || unsized > 0;
    }

    qint64 bytes = 0;     // of the episodes whose size is known
    int unsized = 0;      // episodes whose size is not known yet
    qint64 guess = 0;     // of those, each as its series' others
    bool unknown = false; // or cannot be guessed: nothing is known of its series
    bool stopped = false; // beside all that, something in line that does not go on by itself
    // Of what goes on by itself, some waits for an hour or a limit: the speed there is now says
    // nothing of when it ends.
    bool waits = false;
    bool byHours = false; // some stops when the hours of the schedule end
    // JDownloader does not say what one of its own waits for: its turn, while it moves another.
    bool jdWaits = false;
    bool jdMoves = false;
};

Left leftOf(const QList<Task>& tasks, const downloads::DownloadManager& manager) {
    qint64 sizes = 0;
    int sized = 0;
    for (const auto& task : tasks) {
        if (task.bytesTotal > 0) {
            sizes += task.bytesTotal;
            ++sized;
        }
    }
    Left left;
    for (const auto& task : tasks) {
        if (!inLine(task.state)) {
            continue;
        }
        if (!goesByItself(task, manager)) {
            left.stopped = true;
            continue;
        }
        left.waits = left.waits || task.state == TaskState::Waiting || !manager.goes(task);
        left.byHours = left.byHours || !(task.forced || task.handedOver());
        left.jdWaits = left.jdWaits || (!native(task) && task.enginePhase == u"waiting");
        left.jdMoves = left.jdMoves || (!native(task) && movingTransfer(task));
        if (task.bytesTotal > 0) {
            left.bytes += std::max<qint64>(0, task.bytesTotal - downloadedBytes(task));
            continue;
        }
        ++left.unsized;
        if (sized > 0) {
            left.guess += std::max<qint64>(0, sizes / sized - downloadedBytes(task));
        } else {
            left.unknown = true;
        }
    }
    return left;
}

// "quedan 4 min", or "quedan aprox. 25 min" when some of it is guessed. Nothing without a speed,
// with something that cannot be told, or with something that waits for more than its turn.
QString timeLeft(const Left& left, qint64 speed, const downloads::DownloadManager& manager) {
    const auto bytes = left.bytes + left.guess;
    if (left.unknown || left.waits || (left.jdWaits && !left.jdMoves) || bytes <= 0 || speed <= 0) {
        return {};
    }
    const auto seconds = std::max<qint64>(1, bytes / speed);
    if (left.byHours && manager.scheduleStopsWithin(seconds)) {
        return {};
    }
    auto text = display::shortRemainingPhrase(seconds);
    if (left.unsized > 0 && !text.isEmpty()) {
        text.insert(text.indexOf(QLatin1Char(' ')) + 1, QStringLiteral("aprox. "));
    }
    return text;
}

QString stateGroupOf(TaskState state) {
    switch (state) {
    case TaskState::Completed:
        return QStringLiteral("completed");
    case TaskState::Resolving:
    case TaskState::Downloading:
    case TaskState::Verifying:
        return QStringLiteral("running");
    case TaskState::Queued:
    case TaskState::Waiting:
        return QStringLiteral("queued");
    case TaskState::Paused:
        return QStringLiteral("paused");
    case TaskState::Failed:
        return QStringLiteral("failed");
    case TaskState::Cancelled:
        return QStringLiteral("cancelled");
    }
    return QStringLiteral("queued");
}

// Why the video of a finished download is not there; empty when it is.
const auto kDeleted = QStringLiteral("Archivo eliminado");

QString stateTextOf(const Task& task, const QString& gone, bool queue_running,
                    bool schedule_blocked, const QDateTime& next_schedule_start,
                    bool disconnected) {
    switch (task.state) {
    case TaskState::Completed:
        return gone.isEmpty() ? QStringLiteral("Completado") : gone;
    case TaskState::Downloading:
        if (!movingTransfer(task)) {
            return phaseName(task);
        }
        if (disconnected) {
            return QStringLiteral("Sin conexión");
        }
        return task.forced ? QStringLiteral("Descargando · Forzada")
                           : QStringLiteral("Descargando");
    case TaskState::Resolving:
        return task.enginePhase == u"launching" ? QStringLiteral("Abriendo JDownloader")
                                                : QStringLiteral("Buscando");
    case TaskState::Verifying:
        return QStringLiteral("Comprobando");
    case TaskState::Queued:
        if (!task.forced && !queue_running) {
            return QStringLiteral("Cola en pausa");
        }
        if (!task.forced && schedule_blocked) {
            return next_schedule_start.isValid()
                       ? QStringLiteral("Esperando horario · ") + display::time(next_schedule_start)
                       : QStringLiteral("Esperando horario");
        }
        return QStringLiteral("En cola");
    case TaskState::Waiting:
        return QStringLiteral("En espera");
    case TaskState::Paused:
        return QStringLiteral("En pausa");
    case TaskState::Failed:
        return QStringLiteral("Error");
    case TaskState::Cancelled:
        return QStringLiteral("Cancelado");
    }
    return {};
}

QString percentTextOf(const Task& task, bool queue_running, bool schedule_blocked) {
    switch (task.state) {
    case TaskState::Completed:
        return QStringLiteral("100 %");
    case TaskState::Downloading:
        if (movingTransfer(task)) {
            return task.bytesTotal > 0
                       ? QStringLiteral("%1 %").arg(percentInt(downloadedShare(task)))
                       : QStringLiteral("—");
        }
        return phaseName(task);
    case TaskState::Verifying:
        return QStringLiteral("Comprobando");
    case TaskState::Resolving:
        return QStringLiteral("Buscando");
    case TaskState::Queued:
        if (!task.forced && !queue_running) {
            return QStringLiteral("En pausa");
        }
        if (!task.forced && schedule_blocked) {
            return QStringLiteral("Programado");
        }
        return QStringLiteral("En cola");
    case TaskState::Waiting:
        return QStringLiteral("En espera");
    case TaskState::Paused:
        return task.bytesTotal > 0 ? QStringLiteral("%1 %").arg(percentInt(downloadedShare(task)))
                                   : QStringLiteral("En pausa");
    case TaskState::Failed:
        return QStringLiteral("Error");
    case TaskState::Cancelled:
        return QStringLiteral("Cancelado");
    }
    return {};
}

QString sizeTextOf(const Task& task, const QString& gone, qint64 disk_size) {
    if (task.state == TaskState::Completed) {
        const qint64 sz = task.bytesTotal > 0 ? task.bytesTotal : disk_size;
        if (gone.isEmpty()) {
            return sz > 0 ? display::bytes(sz) + QStringLiteral(" · En disco")
                          : QStringLiteral("En disco");
        }
        if (gone != kDeleted) {
            return sz > 0 ? display::bytes(sz) + QStringLiteral(" · ") + gone : gone;
        }
        return sz > 0 ? display::bytes(sz) + QStringLiteral(" · Eliminado") : gone;
    }
    // Being checked, there is nothing of it left to come.
    if (task.state == TaskState::Verifying) {
        return QStringLiteral("—");
    }
    if (task.bytesTotal > 0) {
        return display::amount(downloadedBytes(task), task.bytesTotal);
    }
    if (display::begun(downloadedBytes(task))) {
        return display::bytes(downloadedBytes(task));
    }
    return QStringLiteral("—");
}

QString etaTextOf(const Task& task, const downloads::DownloadManager& manager) {
    return task.state == TaskState::Downloading && task.bytesTotal > 0
               ? timeLeft(leftOf({task}, manager), task.bytesPerSecond, manager)
               : QString();
}

QString providerTextOf(const Task& task) {
    if (task.provider) {
        return display::provider(*task.provider);
    }
    return native(task) ? QString() : QStringLiteral("JDownloader");
}

// "42 %". Nothing for what has not begun, nor for what is all here and only being checked: 100 %
// stays for what is completed.
QString percentText(double progress) {
    return progress > 0 && progress < 1 ? QStringLiteral("%1 %").arg(percentInt(progress))
                                        : QString();
}

// The figures of the series on view, all of them of the whole series:
// "15 % · 12,5 MB/s · 2 de 10 descargados · 629 MB de 2,1 GB · quedan 3 min"; stopped, the same
// ones but for the speed and the time. With an episode of it stopped no time is said: that of the
// others is not the series'.
QString seriesFigures(const DownloadSeriesRow& row, const QList<Task>& tasks,
                      const downloads::DownloadManager& manager) {
    const auto done = std::ranges::count(tasks, TaskState::Completed, &Task::state);
    qint64 speed = 0;
    for (const auto& task : tasks) {
        speed += task.bytesPerSecond;
    }
    QStringList parts{row.percentText, row.runningSpeedText};
    if (done == 0 && tasks.size() > 1) {
        parts.append(QStringLiteral("0 de %1 descargados").arg(display::count(tasks.size())));
    }
    parts.append(row.amountText);
    if (const auto left = leftOf(tasks, manager); !left.stopped) {
        parts.append(timeLeft(left, speed, manager));
    }
    parts.removeAll(QString());
    return parts.join(QStringLiteral(" · "));
}

// "Ep. 1", "Ep. 1 y 2", "Ep. 1, 3 y 5", "Ep. 1 a 9"; past three that do not follow one another,
// how many.
QString episodesText(QList<double> numbers) {
    std::ranges::sort(numbers);
    if (numbers.isEmpty()) {
        return {};
    }
    constexpr qsizetype kNamed = 3;
    const auto count = numbers.size();
    const bool run =
        numbers.last() - numbers.first() == static_cast<double>(count - 1) &&
        std::ranges::all_of(numbers, [](double number) { return number == std::trunc(number); });
    if (run && count >= kNamed) {
        return display::shortEpisode(numbers.first()) + QStringLiteral(" a ") +
               display::episodeNumber(numbers.last());
    }
    if (count > kNamed) {
        return QStringLiteral("%1 episodios").arg(display::count(count));
    }
    auto text = display::shortEpisode(numbers.first());
    for (qsizetype index = 1; index < count; ++index) {
        text += (index + 1 == count ? QStringLiteral(" y ") : QStringLiteral(", ")) +
                display::episodeNumber(numbers[index]);
    }
    return text;
}

// The same inside a sentence: "Descargando ep. 9".
QString episodesInText(const QList<double>& numbers) {
    auto text = episodesText(numbers);
    return text.isEmpty() ? text : text.first(1).toLower() + text.sliced(1);
}

// How often JDownloader is asked how far it is.
constexpr std::chrono::milliseconds kJdownloaderLook = std::chrono::seconds(5);

ConnectionPace::Time steadyNow() {
    return std::chrono::duration_cast<ConnectionPace::Time>(
        std::chrono::steady_clock::now().time_since_epoch());
}

// What transfers and gets nothing for want of connection says; the transfers wait for it on their
// own.
const auto kDisconnected = QStringLiteral("Sin conexión · se reanuda al volver");

// What a series does now, and with which of its episodes: "Descargando" the 3 and the 4.
struct Doing {
    QString verb;
    QList<double> numbers;
    bool phase = false; // what JDownloader does before and after a transfer
    bool transfers = false;

    [[nodiscard]] QString text() const {
        return phase ? verb + QStringLiteral(" · ") + episodesText(numbers)
                     : verb + QLatin1Char(' ') + episodesInText(numbers);
    }
};

// Every episode of it that runs is in one of them, what matters most first; none while nothing
// does.
QList<Doing> doingOf(const QList<Task>& tasks) {
    Doing transferring{.verb = QStringLiteral("Descargando"), .transfers = true};
    Doing checking{.verb = QStringLiteral("Comprobando")};
    QList<Doing> phased;
    Doing looking{.verb = QStringLiteral("Buscando")};
    for (const auto& task : tasks) {
        if (movingTransfer(task)) {
            transferring.numbers.append(task.number);
        } else if (task.state == TaskState::Verifying) {
            checking.numbers.append(task.number);
        } else if (task.state == TaskState::Resolving) {
            looking.numbers.append(task.number);
        } else if (task.state == TaskState::Downloading) {
            const auto verb = phaseName(task);
            auto known = std::ranges::find(phased, verb, &Doing::verb);
            if (known == phased.end()) {
                known = phased.insert(phased.end(), Doing{.verb = verb, .phase = true});
            }
            known->numbers.append(task.number);
        }
    }
    auto all = QList{transferring, checking} + phased + QList{looking};
    all.removeIf([](const Doing& doing) { return doing.numbers.isEmpty(); });
    return all;
}

// What a series in line does, in one line, without what goes wrong (DownloadSeriesRow::problems):
// "Descargando ep. 9 · 2 en cola", "Cola en pausa · Ep. 1 y 2". Every episode in line is in it,
// by its number or counted; one with a problem, here while nothing of the series runs, and counted
// among the problems while something does.
QString lineSummary(const QList<Task>& tasks, bool queue_running, bool schedule_blocked,
                    const QDateTime& next_start, bool disconnected) {
    QList<double> queued; // with the queue paused, those it stopped too: they go on with it
    QList<double> paused;
    QList<double> troubled; // failed, or waiting to try again
    bool stopped = false;   // some of those in line do not wait for their turn alone
    qsizetype unexplained = 0;
    for (const auto& task : tasks) {
        if (task.state == TaskState::Queued ||
            (!queue_running && task.state == TaskState::Paused && task.pausedWithAll)) {
            queued.append(task.number);
            stopped = stopped || !task.forced;
        } else if (task.state == TaskState::Paused) {
            paused.append(task.number);
        } else if (task.state == TaskState::Waiting || task.state == TaskState::Failed) {
            troubled.append(task.number);
            unexplained +=
                task.state == TaskState::Waiting && task.issue == downloads::TaskIssue::None ? 1
                                                                                             : 0;
        }
    }
    QStringList parts;
    bool lead = true; // nothing said yet of what waits its turn or is paused
    if (const auto doing = doingOf(tasks); !doing.isEmpty()) {
        const bool cut = disconnected && doing.first().transfers; // it says so among its problems
        if (cut && std::ranges::all_of(tasks, [](const Task& task) {
                return movingTransfer(task) || !inLine(task.state);
            })) {
            return {};
        }
        for (const auto& each : doing) {
            const auto text = cut && each.transfers ? episodesText(each.numbers) : each.text();
            parts.append(parts.isEmpty() ? text : text.first(1).toLower() + text.sliced(1));
        }
        if (unexplained > 0) {
            parts.append(QStringLiteral("%1 en espera").arg(display::count(unexplained)));
        }
    } else if (!troubled.isEmpty()) {
        parts.append(episodesText(troubled));
    } else {
        lead = false;
        const auto& held = queued.isEmpty() ? paused : queued;
        QString state = QStringLiteral("En pausa");
        if (!queued.isEmpty()) {
            state = !stopped || (queue_running && !schedule_blocked) ? QStringLiteral("En cola")
                    : !queue_running ? QStringLiteral("Cola en pausa")
                    : next_start.isValid()
                        ? QStringLiteral("Esperando horario · ") + display::time(next_start)
                        : QStringLiteral("Esperando horario");
        }
        parts.append(state + QStringLiteral(" · ") + episodesText(held));
    }
    if (lead && !queued.isEmpty()) {
        parts.append(QStringLiteral("%1 en cola").arg(display::count(queued.size())));
    }
    if (!paused.isEmpty() && (lead || !queued.isEmpty())) {
        parts.append(QStringLiteral("%1 en pausa").arg(display::count(paused.size())));
    }
    return parts.join(QStringLiteral(" · "));
}

bool waitsForConnection(const Task& task) {
    return task.state == TaskState::Waiting && task.issue == downloads::TaskIssue::Network;
}

bool waitsForTransferIt(const Task& task) {
    return task.state == TaskState::Waiting && task.issue == downloads::TaskIssue::Quota &&
           task.issueDetail == downloads::kTransferItQuota;
}

// Why an episode does not go as it should while MEGA's quota lasts, and what it does meanwhile.
QString noticeFor(const Task& task,
                  const std::optional<downloads::DownloadManager::MegaQuota>& quota) {
    using downloads::TaskIssue;
    // A wait for transfer.it's own quota says so in its row: MEGA's time is not its time.
    if (!quota || !task.active() || waitsForTransferIt(task)) {
        return {};
    }
    QStringList meanwhile;
    if (task.jdUnreachable) {
        meanwhile.append(QStringLiteral("JDownloader no responde"));
    }
    if (task.state == TaskState::Waiting && task.issue == TaskIssue::Quota) {
        if (!quota->known) {
            meanwhile.append(QStringLiteral("se reintenta a las ") + display::time(task.retryAt));
        }
    } else if (task.detour != TaskIssue::Quota) {
        return {};
    } else if (!native(task)) {
        meanwhile.append(QStringLiteral("enviado a JDownloader"));
    } else if (task.provider && *task.provider != api::Provider::Mega) {
        meanwhile.append(QStringLiteral("sigue con ") + display::provider(*task.provider));
    }
    return display::megaQuota(quota->until, quota->known, meanwhile.join(QStringLiteral(" · ")));
}

// A hand-over that never got to JDownloader: closed, or not connected.
bool unreachedJdownloader(const Task& task) {
    return task.state == TaskState::Failed && task.issue == downloads::TaskIssue::Engine &&
           !native(task) && !task.handedOver();
}

// JDownloader's own failure, with its reason.
bool failedInJdownloader(const Task& task) {
    using downloads::TaskIssue;
    return !native(task) && task.state == TaskState::Failed && !task.issueDetail.isEmpty() &&
           task.issue != TaskIssue::NoSource && task.issue != TaskIssue::Network;
}

// What the button of a problem says. `unused`: JDownloader is not used yet.
QString actionText(const QString& action, bool unused) {
    if (action == u"wait") {
        return QStringLiteral("Reintentar ahora");
    }
    if (action == u"jdownloader") {
        return unused ? QStringLiteral("Usar JDownloader") : QStringLiteral("Conectar JDownloader");
    }
    if (action == u"servers") {
        return QStringLiteral("Activar y reintentar");
    }
    if (action == u"disk") {
        return QStringLiteral("Usar este disco");
    }
    return action == u"remove" ? QStringLiteral("Quitar de la lista")
                               : QStringLiteral("Reintentar");
}

// All of a series' problems in one line; past three, how many more episodes have one.
QString problemText(const QList<DownloadProblem>& problems,
                    QString DownloadProblem::* text = &DownloadProblem::text) {
    constexpr qsizetype kShown = 3;
    QStringList texts;
    int more = 0;
    for (const auto& problem : problems) {
        if (texts.size() < kShown) {
            texts.append(problem.*text);
        } else {
            more += problem.count;
        }
    }
    if (more > 0) {
        texts.append(QStringLiteral("%1 más").arg(display::count(more)));
    }
    return texts.join(QStringLiteral(" · "));
}

// How an episode that waits for the connection says it under the band that already says why.
QString waitText(const QDateTime& until) {
    return until.isValid()
               ? QStringLiteral("En espera · se reintenta a las ") + display::time(until)
               : QStringLiteral("En espera");
}

// Which series of the line have no further to go up or down: a place in it only matters among the
// episodes that still wait, and among those transferring, whose first one is the one on view.
void sayEnds(QList<DownloadSeriesRow>& line) {
    const auto say = [&line](bool DownloadSeriesRow::* end, const auto& order) {
        bool waits = false; // of those already gone through
        bool runs = false;
        for (const auto index : order) {
            auto& row = line[index];
            const bool has_waiting = row.cancelCount > row.activeCount;
            row.*end = !(has_waiting && waits) && !(row.running && runs);
            waits = waits || has_waiting;
            runs = runs || row.running;
        }
    };
    const auto places = std::views::iota(qsizetype{0}, line.size());
    say(&DownloadSeriesRow::first, places);
    say(&DownloadSeriesRow::last, places | std::views::reverse);
}

// Where the series' episodes end up, whoever downloads them: JDownloader's own folder goes once
// its videos are moved there.
QString folderOf(const QList<Task>& tasks) {
    for (const auto& task : tasks) {
        const auto folder = QFileInfo(task.targetPath).absolutePath();
        if (QFileInfo(folder).isDir()) {
            return folder;
        }
    }
    return {};
}

} // namespace

DownloadsView::DownloadsView(downloads::DownloadManager& manager, library::LibraryService& library,
                             playback::Player& player, AppSettings& settings, QObject* parent,
                             Shell shell)
    : QObject(parent), manager_(manager), library_(library), player_(player), settings_(settings),
      shell_(std::move(shell)), requests_(manager, library),
      notifier_(staticMetaObject,
                {"speedChanged", "totalChanged", "offerChanged", "windowShownChanged"}) {
    rebuild_timer_.setSingleShot(true);
    rebuild_timer_.setInterval(60);
    connect(&rebuild_timer_, &QTimer::timeout, this, &DownloadsView::rebuild);
    const auto full_later = [this] { lookAgain(); };
    // A task's file and folder are looked at again when that task changes, not on every change.
    const auto task_later = [this](qint64 id) {
        if (const auto task = manager_.task(id)) {
            invalidateTask(*task);
        }
        completed_dirty_ = true;
        rebuildLater();
    };
    connect(&manager_, &downloads::DownloadManager::loaded, this, full_later);
    connect(&library_, &library::LibraryService::absencesChanged, this, full_later);
    connect(&manager_, &downloads::DownloadManager::taskAdded, this, [this, task_later](qint64 id) {
        if (!line_moves_) {
            finished_.clear(); // the line starts over with it
            ended_.clear();
        }
        if (const auto task = manager_.task(id)) {
            seen_.insert(id, {.state = task->state, .bytes = task->bytesDone});
        }
        task_later(id);
    });
    connect(&manager_, &downloads::DownloadManager::taskRemoved, this, [this](qint64 id) {
        seen_.remove(id);
        completed_dirty_ = true;
        rebuildLater();
    });
    connect(&manager_, &downloads::DownloadManager::taskChanged, this, &DownloadsView::taskChanged);
    // The library has the video now, maybe long after the episode finished (recordPending()):
    // what is known of the series is from before.
    connect(&manager_, &downloads::DownloadManager::taskCompleted, this, [this](qint64 id) {
        if (const auto task = manager_.task(id)) {
            invalidateSeries(task->slug);
        }
        completed_dirty_ = true;
        rebuildLater();
    });
    connect(&manager_, &downloads::DownloadManager::megaQuotaChanged, this, [this] {
        completed_dirty_ = true;
        rebuildLater();
    });
    connect(&manager_, &downloads::DownloadManager::actionNotSaved, this, [this] {
        emit message(QStringLiteral("No se pudo guardar la cola de descargas."), true);
    });
    connect(&manager_, &downloads::DownloadManager::queueStateChanged, this,
            &DownloadsView::reorderNow);
    connect(&manager_, &downloads::DownloadManager::scheduleStateChanged, this,
            &DownloadsView::reorderNow);
    connect(&manager_, &downloads::DownloadManager::oneShotScheduleExpired, this, [this] {
        settings_.clearOneShotSchedule();
        reorderNow();
    });
    connect(&manager_, &downloads::DownloadManager::taskFailed, this, [this](qint64 id) {
        if (const auto task = manager_.task(id)) {
            invalidateTask(*task);
        }
        completed_dirty_ = true;
        considerOffer();
    });
    const auto on_queue_settings = [this] {
        const auto next_schedule = settings_.downloadSchedule();
        const bool schedule_changed = (next_schedule != last_schedule_);
        const bool concurrent_changed = (max_concurrent_ != settings_.maxConcurrent());
        if (schedule_changed) {
            last_schedule_ = next_schedule;
            manager_.evaluateSchedule();
        }
        if (schedule_changed || concurrent_changed) {
            reorderNow();
        }
    };
    connect(&settings_, &AppSettings::scheduleChanged, this, on_queue_settings);
    connect(&settings_, &AppSettings::maxConcurrentChanged, this, on_queue_settings);
    // Only a series on this page matters; the list's shape (franchises, archive) does not.
    connect(&library_, &library::LibraryService::animeChanged, this, [this](const QString& slug) {
        const auto tasks = tasksOf({slug});
        invalidateSeries(slug);
        if (tasks.isEmpty()) {
            return;
        }
        if (std::ranges::any_of(tasks, [](const Task& task) { return !inLine(task.state); })) {
            completed_dirty_ = true;
        }
        rebuildLater();
    });

    ended_timer_.setSingleShot(true);
    ended_timer_.setInterval(std::chrono::seconds(8));
    connect(&ended_timer_, &QTimer::timeout, this, [this] {
        ended_.clear();
        rebuildLater();
    });
    quiet_timer_.setSingleShot(true);
    connect(&quiet_timer_, &QTimer::timeout, this, &DownloadsView::askConnection);

    last_schedule_ = settings_.downloadSchedule();
    sample_timer_.setInterval(SpeedHistory::kInterval);
    connect(&sample_timer_, &QTimer::timeout, this, [this] {
        const auto tasks = this->tasks();
        hearSpeeds(tasks);
        lookAtSpeed(tasks);
        reorderNow(); // in the same frame, what each series says of it
    });
    rebuild();
}

library::FileState DownloadsView::stateOf(const QString& path) const {
    return path.isEmpty() ? library::FileState::Deleted : library_.absence(path);
}

void DownloadsView::setConnectionProbe(ConnectionProbe probe, ConnectionPace::Times times) {
    connection_probe_ = std::move(probe);
    pace_ = ConnectionPace(times);
}

void DownloadsView::waitForSilence() {
    quiet_timer_.start(
        pace_.wait(steadyNow(), silent_since_,
                   native_transfers_ ? ConnectionPace::Time::zero() : kJdownloaderLook));
}

void DownloadsView::askConnection() {
    pace_.asked(steadyNow(), silent_since_);
    if (pace_.checking()) {
        waitForSilence(); // the bytes may stop before the answer
    }
    connection_probe_([this, question = ++question_](bool online) {
        if (question != question_) {
            return;
        }
        const bool cut = pace_.answered(steadyNow(), online);
        if (transfers_) {
            waitForSilence();
        }
        if (std::exchange(disconnected_, cut) != cut) {
            reorderNow();
        }
    });
}

void DownloadsView::connectionGoesOn(bool transfers) {
    if (!pace_.checking()) {
        ++question_;
    }
    silent_since_ = steadyNow();
    if (transfers) {
        waitForSilence();
    } else {
        quiet_timer_.stop();
    }
    // What starts again without a connection has none either.
    const bool cut = transfers && pace_.offline(silent_since_);
    if (std::exchange(disconnected_, cut) != cut) {
        rebuildLater();
    }
}

void DownloadsView::lookAgain() {
    worded_.clear();
    completed_dirty_ = true;
    rebuildLater();
}

void DownloadsView::invalidateSeries(const QString& slug) {
    worded_.remove(slug);
    infos_.remove(slug);
}

void DownloadsView::invalidateTask(const Task& task) {
    if (const auto worded = worded_.find(task.slug); worded != worded_.end()) {
        const auto known = std::ranges::find(worded->tasks, task.id, &Task::id);
        if (known != worded->tasks.end()) {
            *known = {}; // only this one is worded again
        }
    }
}

bool DownloadsView::computeJdActive() const {
    return jd_downloading_ || shown_speed_.total > shown_speed_.native;
}

const DownloadsView::SeriesInfo& DownloadsView::info(const QString& slug) {
    if (const auto it = infos_.constFind(slug); it != infos_.cend()) {
        return *it;
    }
    SeriesInfo info;
    const auto& repository = library_.repository();
    if (const auto entry = repository.entry(slug); entry && *entry) {
        const auto& anime = **entry;
        info.backdrop = anime.backdropUrl != anime.posterUrl ? anime.backdropUrl : QUrl();
        info.poster = anime.posterUrl;
        info.single = anime.episodeCount.value_or(0) == 1 ||
                      (!anime.episodeCount && anime.knownEpisodes == 1 &&
                       anime.status == api::AnimeStatus::Finished);
        info.resumeNumber = anime.resumeNumber;
    }
    if (const auto episodes = repository.episodes(slug)) {
        for (const auto& episode : *episodes) {
            info.episodes.insert(episode.number, episode);
        }
    }
    return *infos_.insert(slug, std::move(info));
}

// The episode "Continuar" would play if it is downloaded, else the first downloaded one not
// watched yet, else the first completed episode still on disk (for "Volver a ver").
std::optional<double> DownloadsView::nextToWatch(const QString& slug, const QList<Task>& tasks) {
    const auto& series = info(slug);
    const auto on_disk = [this, &series](double number) {
        const auto it = series.episodes.constFind(number);
        return it != series.episodes.cend() && library::isThere(stateOf(it->filePath));
    };
    if (series.resumeNumber && on_disk(*series.resumeNumber)) {
        return series.resumeNumber;
    }
    QList<double> numbers;
    for (const auto& task : tasks) {
        if (task.state == TaskState::Completed) {
            numbers.append(task.number);
        }
    }
    std::ranges::sort(numbers);
    for (const auto number : numbers) {
        if (on_disk(number) &&
            series.episodes.value(number).state != library::WatchState::Watched) {
            return number;
        }
    }
    for (const auto number : numbers) {
        if (on_disk(number)) {
            return number;
        }
    }
    return std::nullopt;
}

DownloadsView::Worded DownloadsView::word(const QList<Task>& tasks, const QString& title,
                                          bool in_line, const Context& context) {
    const auto& slug = tasks.first().slug;
    const auto& series = info(slug);
    const bool queue_running = context.queueRunning;
    const bool schedule_blocked = context.scheduleBlocked;
    const auto& next_schedule_start = context.nextStart;
    std::optional<downloads::DownloadManager::MegaQuota> quota;
    if (context.quotaUntil.isValid()) {
        quota = {.until = context.quotaUntil, .known = context.quotaKnown};
    }
    // The episodes already worded whose download did not change since.
    const auto before = worded_.value(slug);
    QHash<qint64, qsizetype> known;
    known.reserve(before.tasks.size());
    for (qsizetype index = 0; index < before.tasks.size(); ++index) {
        known.insert(before.tasks.at(index).id, index);
    }
    Worded worded{.tasks = tasks};
    int done = 0;
    int failed = 0;
    int active = 0;
    qint64 bytes = 0;
    qint64 done_bytes = 0;
    qint64 total = 0;
    qint64 partial = 0;
    qint64 series_speed = 0;
    QList<double> partial_numbers; // episodes cancelling would delete bytes of
    QStringList jd_folders;        // where JDownloader puts the episodes it downloads
    bool totals_known = true;
    double fraction = 0;
    int files = 0;
    int gone = 0;
    int lost = 0;     // of those
    int away = 0;     // with their disk
    int replaced = 0; // of those, with another one in its place
    qint64 file_bytes = 0;
    qsizetype last_in_line = -1;
    QDateTime finished_at; // the last episode that finished
    DownloadSeriesRow row{.slug = slug,
                          .title = title,
                          .poster = series.poster,
                          .backdrop = series.backdrop.toString()};

    for (const auto& task : tasks) {
        const auto episode = series.episodes.constFind(task.number);
        const auto state =
            task.state == TaskState::Completed
                ? stateOf(episode != series.episodes.cend() ? episode->filePath : QString())
                : library::FileState::Deleted;
        const bool on_disk = library::isThere(state);
        // Why it is not, once the library has it.
        const auto absence =
            on_disk || task.state != TaskState::Completed || manager_.recordPending(task.id)
                ? library::FileState::Here
                : state;
        const QString file_gone = absence == library::FileState::Here ? QString()
                                  : absence == library::FileState::Deleted
                                      ? kDeleted
                                      : withoutPeriod(display::absence(absence));
        switch (task.state) {
        case TaskState::Completed:
            ++done;
            done_bytes += downloadedBytes(task);
            if (!finished_at.isValid() || task.finishedAt > finished_at) {
                finished_at = task.finishedAt;
            }
            break;
        case TaskState::Failed:
            ++failed;
            break;
        case TaskState::Paused:
        case TaskState::Queued:
        case TaskState::Waiting:
            break;
        default:
            ++active;
            break;
        }
        // An episode that has just ended still counts, until the speed is looked at again.
        series_speed += task.bytesPerSecond;
        if (inLine(task.state)) {
            ++row.cancelCount;
            if (task.forced) {
                ++row.forcedCount;
            }
        }
        if (row.notice.isEmpty()) {
            row.notice = noticeFor(task, quota);
        }
        bytes += downloadedBytes(task);
        total += task.bytesTotal;
        totals_known = totals_known && task.bytesTotal > 0;
        fraction += downloadedShare(task);
        if (native(task) && task.state != TaskState::Completed &&
            display::begun(downloadedBytes(task))) {
            partial += downloadedBytes(task);
            partial_numbers.append(task.number);
        }
        away += library::isAway(absence) ? 1 : 0;
        replaced += absence == library::FileState::Replaced ? 1 : 0;
        lost += absence == library::FileState::Lost ? 1 : 0;
        gone +=
            absence == library::FileState::Deleted || absence == library::FileState::Lost ? 1 : 0;
        if (on_disk) {
            ++files;
            file_bytes += episode->fileSize;
        }
        const auto folder = jdFolder(task);
        if (!folder.isEmpty() && !jd_folders.contains(folder)) {
            jd_folders.append(folder);
        }
        const bool can_force = forceable(task);
        const bool waits_offline = context.offline && waitsForConnection(task);
        if (inLine(task.state)) {
            last_in_line = row.episodes.size();
        }
        row.canPause = row.canPause || pausable(task, queue_running, schedule_blocked);
        row.canResume = row.canResume || task.state == TaskState::Paused;
        row.canRetry = row.canRetry || retryable(task);
        row.canRetryNow = row.canRetryNow || retryableNow(task);
        row.canMoveToLater = row.canMoveToLater || downloads::DownloadManager::canMoveToLater(task);
        row.hasForceable = row.hasForceable || can_force;
        const auto same = known.constFind(task.id);
        if (same != known.cend() && before.tasks.at(*same) == task) {
            row.episodes.append(before.row.episodes.at(*same));
            row.episodes.last().canMoveUp = false;
            row.episodes.last().canMoveDown = false;
            continue;
        }
        row.episodes.append(
            {.id = task.id,
             .number = task.number,
             .episode = display::episodeNumber(task.number),
             .label = display::episode(task.number),
             .title = episode != series.episodes.cend() ? episode->title : QString(),
             .image = episode != series.episodes.cend() ? episode->imageUrl : QUrl(),
             .stateGroup = stateGroupOf(task.state),
             .stateText = stateTextOf(task, file_gone, queue_running, schedule_blocked,
                                      next_schedule_start, context.disconnected),
             .progress = downloadedShare(task),
             .percentText = percentTextOf(task, queue_running, schedule_blocked),
             .speedText = task.state == TaskState::Downloading && task.bytesPerSecond > 0
                              ? display::speed(task.bytesPerSecond)
                              : QStringLiteral("—"),
             .sizeText = sizeTextOf(task, file_gone,
                                    episode != series.episodes.cend() ? episode->fileSize : 0),
             .etaText = etaTextOf(task, manager_),
             .provider = providerTextOf(task),
             .filePath = on_disk ? episode->filePath : QString(),
             .detail = waits_offline           ? waitText(task.retryAt)
                       : file_gone.isEmpty()   ? taskDetail(task)
                       : file_gone == kDeleted ? file_gone
                                               : display::absence(absence),
             .problem = task.state == TaskState::Failed,
             .hasFile = on_disk,
             .canPause = pausable(task, queue_running, schedule_blocked),
             .canResume = task.state == TaskState::Paused,
             .canRetry = retryable(task),
             .canRetryNow = retryableNow(task),
             .waitsOffline = waits_offline,
             .canCancel = inLine(task.state) && task.state != TaskState::Failed,
             .forced = task.forced,
             .canForce = can_force,
             .partial = native(task) && task.state != TaskState::Completed &&
                                display::begun(downloadedBytes(task))
                            ? display::bytes(downloadedBytes(task))
                            : QString()});
        if (!row.episodes.last().partial.isEmpty()) {
            row.episodes.last().partialBytes = downloadedBytes(task);
        }
    }
    // What is still in line moves among itself.
    bool line_started = false;
    for (qsizetype index = 0; index <= last_in_line; ++index) {
        if (inLine(tasks.at(index).state)) {
            row.episodes[index].canMoveUp = line_started;
            row.episodes[index].canMoveDown = index < last_in_line;
            line_started = true;
        }
    }
    if (in_line) {
        row.summary = lineSummary(tasks, queue_running, schedule_blocked, next_schedule_start,
                                  context.disconnected);
    }
    row.problems = problemsOf(tasks, context.offline, active > 0);
    if (context.disconnected && std::ranges::any_of(tasks, movingTransfer)) {
        row.problems.prepend({.text = kDisconnected, .whole = kDisconnected, .count = active});
    }
    row.problemText = problemText(row.problems);
    row.problemWhole = problemText(row.problems, &DownloadProblem::whole);
    row.engineLine = engineLine(jd_folders);
    row.running = active > 0;
    row.activeCount = active;
    row.runningSpeedText =
        active > 0 && series_speed > 0 ? display::speed(series_speed) : QString();
    row.goneCount = gone;
    row.filesGone = !in_line && done > 0 && gone == done;

    const auto episodes = tasks.size();
    // Beside how many are finished, their size; what is half done only shows in the proportion of
    // the whole.
    QString size;
    if (in_line && totals_known && total > 0) {
        size = bytes < total ? display::amount(bytes, total) : display::bytes(total);
    } else if (done_bytes > 0) {
        size = display::bytes(done_bytes);
    }
    if (in_line) {
        if (done > 0) {
            row.amountText = QStringLiteral("%1 de %2 descargados")
                                 .arg(display::count(done), display::count(episodes)) +
                             (size.isEmpty() ? QString() : QStringLiteral(" · "));
        }
        row.amountText += size;
    } else {
        // A finished series says how many episodes it brought and when, as Steam's completed list.
        QStringList summary;
        if (row.filesGone) {
            summary.append(lost == 0   ? QStringLiteral("Archivos eliminados")
                           : lost == 1 ? withoutPeriod(display::absence(library::FileState::Lost))
                                       : QStringLiteral("Los archivos no están en su carpeta"));
        } else if (replaced > 0) {
            const auto why = display::absence(library::FileState::Replaced);
            row.problems = {{.text = withoutPeriod(why),
                             .whole = withoutPeriod(why),
                             .count = replaced,
                             .action = QStringLiteral("disk"),
                             .actionText = actionText(QStringLiteral("disk"), false)}};
            row.problemText = row.problemWhole = row.problems.first().text;
        } else if (done > 0 && away == done) {
            summary.append(withoutPeriod(display::absence(library::FileState::Away)));
        }
        summary.append(count(done, QStringLiteral("1 episodio"), QStringLiteral("%1 episodios")));
        if (!size.isEmpty()) {
            summary.append(size);
        }
        if (finished_at.isValid()) {
            summary.append(display::date(finished_at));
        }
        row.summary = summary.join(QStringLiteral(" · "));
    }
    row.progress =
        display::begun(bytes) || fraction >= 1 ? fraction / static_cast<double>(episodes) : 0.0;
    if (in_line) {
        row.percentText = percentText(row.progress);
    }
    row.failed = failed;

    if (partial > 0) {
        row.cancelText = display::lostWithCancel(
            partial, static_cast<int>(partial_numbers.size()),
            QStringLiteral("episodio ") + display::episodeNumber(partial_numbers.first()), done);
    }
    row.filesOnDisk = files;
    row.diskBytes = file_bytes;
    row.diskText =
        files > 0 ? count(files, QStringLiteral("1 episodio"), QStringLiteral("%1 episodios")) +
                        QStringLiteral(" · ") + display::bytes(file_bytes)
                  : QString();
    // Without its files there is nothing to watch.
    if (const auto next = row.filesGone ? std::nullopt : nextToWatch(slug, tasks)) {
        const auto episode = series.episodes.value(*next);
        if (episode.state == library::WatchState::Watched) {
            row.watchText = QStringLiteral("Volver a ver");
        } else if (series.single) {
            row.watchText =
                episode.positionMs > 0 ? QStringLiteral("Continuar") : QStringLiteral("Ver");
        } else if (episode.positionMs > 0 ||
                   std::ranges::any_of(series.episodes, [](const library::EpisodeRecord& item) {
                       return item.state == library::WatchState::Watched || item.positionMs > 0;
                   })) {
            row.watchText = QStringLiteral("Continuar ep. ") + display::episodeNumber(*next);
        } else {
            row.watchText = QStringLiteral("Ver ep. ") + display::episodeNumber(*next);
        }
    }
    row.hasFolder = files > 0;
    worded.row = std::move(row);
    return worded;
}

void DownloadsView::rebuild() {
    struct Group {
        QString slug;
        QString title;
        QList<Task> tasks;
        bool inLine = false;
    };
    // Queue order first, then the finished ones, newest first: a series takes the place of its
    // first task in that order.
    auto tasks = this->tasks();
    const bool transfers = connection_probe_ && std::ranges::any_of(tasks, movingTransfer);
    native_transfers_ = std::ranges::any_of(
        tasks, [](const Task& task) { return native(task) && movingTransfer(task); });
    if (transfers != transfers_) {
        transfers_ = transfers;
        connectionGoesOn(transfers);
    }
    hearSpeeds(tasks);
    if (speedIsOld(tasks)) {
        lookAtSpeed(tasks);
    }
    // Every speed on view is of the same look: the ones of the series add up to the total.
    for (auto& task : tasks) {
        task.bytesPerSecond = task_speeds_.value(task.id);
    }
    const auto quota = manager_.megaQuota();
    const bool queue_running = manager_.queueRunning();
    const bool schedule_blocked = manager_.scheduleBlocked();
    const bool schedule_overridden = manager_.scheduleOverridden();
    const QDateTime next_schedule_start = manager_.nextScheduleStart();
    const auto current_schedule = settings_.downloadSchedule();
    const QString schedule_summary =
        scheduleSummaryOf(current_schedule, schedule_blocked, next_schedule_start);
    const QString schedule_wait_text = scheduleWaitTextOf(schedule_blocked, next_schedule_start);
    const int max_concurrent = settings_.maxConcurrent();
    last_schedule_ = current_schedule;
    Context context{.queueRunning = queue_running,
                    .scheduleBlocked = schedule_blocked,
                    .nextStart = next_schedule_start,
                    .quotaUntil = quota ? quota->until : QDateTime(),
                    .quotaKnown = quota && quota->known,
                    .jdownloader = settings_.jdownloader() != AppSettings::JDownloader::Off,
                    .disabledServers = settings_.disabledProviders(),
                    .today = QDate::currentDate(),
                    .disconnected = disconnected_,
                    .offline = std::ranges::any_of(tasks, waitsForConnection) &&
                               std::ranges::none_of(tasks, running, &Task::state)};
    if (context != context_) {
        context_ = std::move(context);
        worded_.clear();
    }
    QList<Group> groups;
    QHash<QString, qsizetype> places;
    for (const auto& task : tasks) {
        if (task.state == TaskState::Cancelled) {
            continue;
        }
        auto place = places.constFind(task.slug);
        if (place == places.cend()) {
            place = places.insert(task.slug, groups.size());
            groups.append({.slug = task.slug, .title = task.animeTitle});
        }
        auto& group = groups[*place];
        group.tasks.append(task);
        group.inLine = group.inLine || inLine(task.state);
    }

    const auto prev_bar_speed = barSpeedText();
    const bool rebuild_completed = completed_dirty_;
    completed_dirty_ = false;
    QList<DownloadSeriesRow> queue;
    QList<DownloadSeriesRow> completed;
    double line_done = 0; // in episodes, with the part of each that is downloaded
    qsizetype line_episodes = 0;
    for (auto& group : groups) {
        if (group.inLine) {
            finished_.remove(group.slug);
        } else if (line_order_.contains(group.slug)) {
            finished_.insert(group.slug, group.tasks.size());
        }
        if (!group.inLine && !rebuild_completed) {
            continue;
        }
        arrange(group.tasks);
        auto worded = worded_.constFind(group.slug);
        if (worded == worded_.cend() || worded->tasks != group.tasks) {
            worded =
                worded_.insert(group.slug, word(group.tasks, group.title, group.inLine, context_));
        }
        if (group.inLine) {
            line_done += worded->row.progress * static_cast<double>(group.tasks.size());
            line_episodes += group.tasks.size();
        }
        (group.inLine ? queue : completed).append(worded->row);
    }
    // What the line finished counts until it starts over: its figures never go back for it.
    for (const auto episodes : std::as_const(finished_)) {
        line_done += static_cast<double>(episodes);
        line_episodes += episodes;
    }
    const double line_progress =
        line_episodes > 0 ? line_done / static_cast<double>(line_episodes) : 0;
    worded_.removeIf([&places](const auto& entry) { return !places.contains(entry.key()); });
    sayEnds(queue);
    line_order_.clear();
    for (const auto& row : queue) {
        line_order_.append(row.slug);
    }

    // What the top of the page and the bar show: something running, else what the pause of the
    // queue stopped, which was there, else what will start by itself, else what waits for the
    // user, else the failures.
    int queued = 0;
    int waiting = 0;
    int paused = 0;
    int failed = 0;
    int pending_count = 0;
    int active_native_count = 0;
    bool jd_downloading = false;
    bool can_pause = false;
    bool can_retry = false;
    bool unconnected = false;
    QString notice; // the first episode's held back by MEGA's quota, for the bar
    QList<const Task*> running_tasks;
    const Task* shown = nullptr;
    const Task* stopped = nullptr;
    const Task* next = nullptr;
    const Task* held = nullptr;
    const Task* broken = nullptr;
    for (const auto& task : tasks) {
        if (inLine(task.state)) {
            ++pending_count;
            if (!seen_.contains(task.id)) {
                seen_.insert(task.id, {.state = task.state, .bytes = task.bytesDone});
            }
        }
        can_pause = can_pause || pausable(task, queue_running, schedule_blocked);
        can_retry = can_retry || worthRetrying(task);
        if (notice.isEmpty()) {
            notice = noticeFor(task, quota);
        }
        if (running(task.state)) {
            running_tasks.append(&task);
            if (native(task)) {
                ++active_native_count;
            }
            if (!shown) {
                shown = &task;
            }
            if (task.state == TaskState::Downloading && !native(task)) {
                jd_downloading = true;
            }
        } else if (task.state == TaskState::Queued || task.state == TaskState::Waiting) {
            if (task.state == TaskState::Queued) {
                ++queued;
            } else {
                ++waiting;
                unconnected = unconnected || waitsForConnection(task);
            }
            if (!next) {
                next = &task;
            }
        } else if (task.state == TaskState::Paused) {
            ++paused;
            if (!held) {
                held = &task;
            }
            if (!stopped && !queue_running && task.pausedWithAll) {
                stopped = &task;
            }
        } else if (task.state == TaskState::Failed) {
            ++failed;
            if (!broken)
                broken = &task;
        }
    }
    Header header;
    Bar bar;
    const auto* subject = shown ? shown : stopped ? stopped : next ? next : held ? held : broken;
    const QList<Task>* hero = nullptr; // the episodes of the series on view
    if (subject) {
        hero = &groups[places.value(subject->slug)].tasks;
        const auto mode = shown                                 ? Mode::Active
                          : stopped || (next && !queue_running) ? Mode::Paused
                          : next                                ? Mode::Waiting
                          : held                                ? Mode::Paused
                                                                : Mode::Failed;
        const auto& series_info = info(subject->slug);
        header = {.mode = mode,
                  .slug = subject->slug,
                  .title = subject->animeTitle,
                  .backdrop = series_info.backdrop.toString(),
                  .poster = series_info.poster};
    } else {
        header.title = QStringLiteral("Nada descargando");
    }

    // The series on view leaves the line under it, and so do the others transferring: what
    // runs is not "next".
    QList<DownloadSeriesRow> current;
    QList<DownloadSeriesRow> active;
    for (auto it = queue.begin(); it != queue.end();) {
        if (subject && it->slug == subject->slug) {
            header.progress = it->progress;
            header.figures = seriesFigures(*it, *hero, manager_);
            current.append(std::move(*it));
        } else if (it->running) {
            active.append(std::move(*it));
        } else {
            ++it;
            continue;
        }
        it = queue.erase(it);
    }
    for (auto* section : {&queue, &active}) {
        for (qsizetype index = 0; index < section->size(); ++index) {
            (*section)[index].canMoveUp = index > 0;
            (*section)[index].canMoveDown = index + 1 < section->size();
        }
    }
    const int active_series_count = (shown ? 1 : 0) + static_cast<int>(active.size());
    const int active_task_count = static_cast<int>(running_tasks.size());
    header_tasks_.setRows(current.isEmpty() ? QList<DownloadEpisodeRow>{}
                                            : current.first().episodes);
    queue_.setRows(std::move(queue));
    if (rebuild_completed) {
        completed_.setRows(std::move(completed));
    }
    current_.setRows(std::move(current));
    active_.setRows(std::move(active));

    if (shown) {
        // As the row of its series says it, and how many more go on at the same time.
        const auto doing = doingOf(*hero).constFirst();
        QStringList tail{episodesText(doing.numbers)};
        if (active_series_count > 1) {
            tail.append(count(active_series_count - 1, QStringLiteral("1 anime más"),
                              QStringLiteral("%1 animes más")));
        }
        bar = {.mode = Mode::Active,
               .text = doing.verb + (doing.phase ? QStringLiteral(" · ") : QStringLiteral(" ")) +
                       subject->animeTitle,
               .tail = QStringLiteral(" · ") + tail.join(QStringLiteral(" · ")),
               .percent = percentText(line_progress)};
        if (disconnected_ && doing.transfers) {
            bar.text = kDisconnected;
            bar.tail.clear();
        }
    } else if (!queue_running && (paused > 0 || queued > 0 || waiting > 0)) {
        const int held_count = queued + paused + waiting;
        const QString banner =
            QStringLiteral("Cola en pausa · %1 en cola").arg(display::count(held_count));
        bar = {.mode = Mode::Paused, .text = banner, .bannerText = banner, .queuePaused = true};
    } else if (schedule_blocked && (queued > 0 || waiting > 0)) {
        const int waiting_count = queued + waiting;
        const QString banner =
            next_schedule_start.isValid()
                ? QStringLiteral("Esperando horario (%1) · %2 en cola")
                      .arg(display::time(next_schedule_start), display::count(waiting_count))
                : QStringLiteral("Esperando horario · %1 en cola")
                      .arg(display::count(waiting_count));
        bar = {
            .mode = Mode::Waiting, .text = banner, .bannerText = banner, .waitingSchedule = true};
    } else if (paused > 0) {
        bar = {.mode = (queued > 0 || waiting > 0) ? Mode::Waiting : Mode::Paused,
               .text = (paused > 0 ? QStringLiteral("En pausa · ") : QStringLiteral("En cola · ")) +
                       count(pending_count, QStringLiteral("1 episodio pendiente"),
                             QStringLiteral("%1 episodios pendientes"))};
    } else if (queued > 0) {
        bar = {.mode = Mode::Waiting,
               .text = QStringLiteral("En cola · ") + count(queued + waiting,
                                                            QStringLiteral("1 episodio"),
                                                            QStringLiteral("%1 episodios")),
               .moves = true};
    } else if (next) {
        // All of what waits, and until when for the soonest; MEGA's time is in the notice.
        QList<double> numbers;
        QDateTime at;
        bool one_series = true;
        bool noticed = !notice.isEmpty();
        bool timed = true; // JDownloader's own waits have no time
        bool away = true;  // for a disk, which has none either
        for (const auto& task : tasks) {
            if (task.state != TaskState::Waiting) {
                continue;
            }
            numbers.append(task.number);
            one_series = one_series && task.slug == next->slug;
            noticed = noticed && !noticeFor(task, quota).isEmpty();
            timed = timed && native(task);
            away = away && task.issue == downloads::TaskIssue::DiskAway;
            if (task.retryAt.isValid() && (!at.isValid() || task.retryAt < at)) {
                at = task.retryAt;
            }
        }
        QStringList tail;
        if (one_series) {
            tail.append(episodesText(numbers));
        }
        tail.append(away                                 ? withoutPeriod(display::issue(*next))
                    : noticed || !timed || !at.isValid() ? QStringLiteral("En espera")
                                                         : display::retry(at));
        QString text = one_series
                           ? next->animeTitle
                           : QStringLiteral("%1 episodios").arg(display::count(numbers.size()));
        if (unconnected) {
            text.prepend(QStringLiteral("Sin conexión · "));
        }
        bar = {.mode = Mode::Waiting,
               .text = text,
               .tail = QStringLiteral(" · ") + tail.join(QStringLiteral(" · ")),
               .moves = true};
    } else if (failed > 0) {
        bar = {.mode = Mode::Failed,
               .text = count(failed, QStringLiteral("1 descarga con error"),
                             QStringLiteral("%1 descargas con error"))};
    }
    if (subject && bar.mode != Mode::Failed) {
        bar.progress = line_progress;
    }
    line_moves_ = shown || next;
    if (!subject) {
        finished_.clear();
        if (ended_.isEmpty()) {
            bar = {
                .text = bar_.text, .tail = bar_.tail, .done = bar_.done, .progress = bar_.progress};
        } else {
            QList<double> numbers;
            for (const auto& ended : std::as_const(ended_)) {
                numbers.append(ended.number);
            }
            const auto& first = ended_.first();
            const bool one_series = std::ranges::all_of(
                ended_, [&first](const Ended& ended) { return ended.slug == first.slug; });
            bar = {.mode = Mode::Done,
                   .text = one_series ? first.title
                                      : QStringLiteral("%1 episodios descargados")
                                            .arg(display::count(ended_.size())),
                   .tail = !one_series ? QString()
                                       : QStringLiteral(" · ") + episodesText(numbers) +
                                             (ended_.size() == 1 ? QStringLiteral(" descargado")
                                                                 : QStringLiteral(" descargados")),
                   .done = true,
                   .progress = 1};
            if (!ended_timer_.isActive()) {
                ended_timer_.start();
            }
        }
    } else {
        ended_timer_.stop();
        if (!line_moves_) {
            ended_.clear(); // by the time the rest goes on, that was a while ago
        }
    }
    bar.activeSeriesCount = active_series_count;
    bar.activeTaskCount = active_task_count;
    bar.pendingTaskCount = pending_count;
    if (bar.mode != Mode::Failed && failed > 0) {
        bar.problem = QStringLiteral("%1 con error").arg(display::count(failed));
    }
    bar.notice = notice;

    const QString active_slots_text =
        QStringLiteral("En curso: %1/%2").arg(active_native_count).arg(max_concurrent);

    jd_downloading_ = jd_downloading;
    const bool jd_active = computeJdActive();
    const bool can_resume = paused > 0 || (!queue_running && queued > 0);
    // With one series on its way, the figures under its title say it.
    line_left_text_.clear();
    if (line_order_.size() > 1) {
        Left left;
        int series = 0;
        for (const auto& group : groups) {
            if (!group.inLine) {
                continue;
            }
            const auto its = leftOf(group.tasks, manager_);
            left += its;
            series += its.any() ? 1 : 0;
        }
        if (series > 1 && left.bytes > 0) {
            line_left_text_ = QStringLiteral("Quedan en total ") + display::bytes(left.bytes);
            if (left.unsized > 0) {
                line_left_text_ += QStringLiteral(" y %1 ep. de tamaño desconocido")
                                       .arg(display::count(left.unsized));
            }
            if (const auto time = timeLeft(left, shown_speed_.total, manager_); !time.isEmpty()) {
                line_left_text_ += QStringLiteral(" · ") + time.section(QLatin1Char(' '), 1);
            }
        }
    }
    header_ = std::move(header);
    bar_ = std::move(bar);
    can_pause_all_ = can_pause;
    can_resume_all_ = can_resume;
    can_retry_failed_ = can_retry;
    queue_action_ = bar_.mode == Mode::Failed && can_retry    ? QueueAction::Retry
                    : !queue_running                          ? QueueAction::Resume
                    : schedule_blocked                        ? QueueAction::Now
                    : bar_.mode != Mode::Active && can_resume ? QueueAction::All
                                                              : QueueAction::Pause;
    queue_running_ = queue_running;
    schedule_blocked_ = schedule_blocked;
    schedule_overridden_ = schedule_overridden;
    schedule_summary_ = schedule_summary;
    schedule_wait_text_ = schedule_wait_text;
    max_concurrent_ = max_concurrent;
    active_slots_text_ = active_slots_text;
    offline_ = context_.offline;
    jd_active_ = jd_active;
    notifier_.emitChanges(*this);
    if (barSpeedText() != prev_bar_speed) {
        emit speedChanged();
    }
    updateOffer();
}

QString DownloadsView::actionFor(const Task& task) const {
    if (task.state == TaskState::Waiting) {
        if (task.waitsForAnotherDisk()) {
            return QStringLiteral("disk");
        }
        // Without JDownloader's answer it cannot be sent again.
        return task.unconfirmed() ? QStringLiteral("jdownloader") : QStringLiteral("wait");
    }
    if (task.unconfirmed()) {
        return QStringLiteral("remove");
    }
    switch (elsewhere(task).first) {
    case Offer::JDownloader:
        return QStringLiteral("jdownloader");
    case Offer::Servers:
        return QStringLiteral("servers");
    case Offer::None:
        break;
    }
    if (unreachedJdownloader(task)) {
        return QStringLiteral("jdownloader");
    }
    return native(task) && task.issue == downloads::TaskIssue::SourceRemoved
               ? QStringLiteral("remove")
               : QStringLiteral("retry");
}

// One per reason, whatever how many episodes share it: the failures first, then the most shared.
// `offline`: that there is no connection is said over them, with its «Reintentar». `counted_all`:
// a single reason says how many too, for nothing else in the line tells of them.
QList<DownloadProblem> DownloadsView::problemsOf(const QList<Task>& tasks, bool offline,
                                                 bool counted_all) const {
    using downloads::TaskIssue;
    struct Reason {
        const Task* task = nullptr; // the first that has it
        QString kind;
        QString action;
        QString detail;
        bool sameDetail = true;
        int count = 0;
        QDateTime at; // the soonest of a wait
        Offer offer = Offer::None;
        QList<api::Provider> servers;
    };
    const auto unconnected = [offline](const Task& task) {
        return offline && waitsForConnection(task);
    };
    // The reason after a count, without a time.
    const auto counted = [&unconnected](const Reason& reason, bool whole = false) {
        const auto& task = *reason.task;
        const auto number = display::count(reason.count);
        if (unconnected(task)) {
            return number + QStringLiteral(" en espera");
        }
        if (task.unconfirmed() && task.state == TaskState::Failed) {
            return number + QStringLiteral(" sin confirmar en JDownloader");
        }
        if (!native(task) && task.issue == TaskIssue::Engine) {
            return number + QStringLiteral(" sin conexión con JDownloader");
        }
        if (reason.offer == Offer::JDownloader) {
            return number + QStringLiteral(" solo con JDownloader");
        }
        if (reason.offer == Offer::Servers) {
            return number + QStringLiteral(" solo en servidores desactivados");
        }
        if (failedInJdownloader(task)) {
            return number + QStringLiteral(" con error en JDownloader");
        }
        if (reason.action == u"disk") {
            return number + QStringLiteral(" con otro disco en la carpeta");
        }
        const auto server =
            task.issue == TaskIssue::Quota
                ? (waitsForTransferIt(task) ? api::Provider::TransferIt : api::Provider::Mega)
                : (task.issueProvider ? task.issueProvider : task.provider);
        return display::issueCount(task.issue, reason.count, server, whole);
    };
    QList<Reason> reasons;
    for (const auto& task : tasks) {
        const bool waits = task.state == TaskState::Waiting && task.issue != TaskIssue::None;
        if (task.state != TaskState::Failed && !waits) {
            continue;
        }
        const auto [offer, servers] = elsewhere(task);
        Reason reason{.task = &task,
                      .action = unconnected(task) ? QString() : actionFor(task),
                      .detail = withoutPeriod(taskDetail(task)),
                      .count = 2, // the same words whatever how many
                      .at = task.retryAt,
                      .offer = offer,
                      .servers = servers};
        reason.kind = downloads::stateKey(task.state) + reason.action + counted(reason);
        reason.count = 1;
        const auto known = std::ranges::find(reasons, reason.kind, &Reason::kind);
        if (known == reasons.end()) {
            reasons.append(std::move(reason));
            continue;
        }
        ++known->count;
        known->sameDetail = known->sameDetail && known->detail == reason.detail;
        if (!known->at.isValid() || (reason.at.isValid() && reason.at < known->at)) {
            known->at = reason.at;
        }
        for (const auto server : servers) {
            if (!known->servers.contains(server)) {
                known->servers.append(server);
            }
        }
    }
    std::ranges::stable_sort(reasons, [](const Reason& a, const Reason& b) {
        const bool a_failed = a.task->state == TaskState::Failed;
        const bool b_failed = b.task->state == TaskState::Failed;
        return a_failed != b_failed ? a_failed : a.count > b.count;
    });
    const bool several = reasons.size() > 1 || counted_all;
    const auto quota = manager_.megaQuota();
    QList<DownloadProblem> problems;
    for (const auto& reason : std::as_const(reasons)) {
        const auto& task = *reason.task;
        const bool one = reason.count == 1;
        const bool waits = task.state == TaskState::Waiting;
        const bool mega = waits && task.issue == TaskIssue::Quota && !waitsForTransferIt(task);
        // MEGA's own time, when it gave one: every episode waits for the same.
        const bool frees =
            mega && (quota ? quota->known : task.issueDetail == downloads::kMegaStatedTime);
        const auto at = mega && quota ? quota->until : reason.at;
        QString text;
        QString whole;
        if (several) {
            text = counted(reason);
            whole = counted(reason, true);
            if (waits && at.isValid()) {
                const auto until =
                    (task.issue == TaskIssue::Quota || task.issue == TaskIssue::RateLimited
                         ? QStringLiteral(" hasta las ")
                     : one ? QStringLiteral(", se reintenta a las ")
                           : QStringLiteral(", se reintentan a las ")) +
                    display::time(at);
                text += until;
                whole += until;
            }
        } else if (reason.offer != Offer::None) {
            const bool single = reason.servers.size() == 1;
            text = onlyIn(one ? QStringLiteral("Solo está") : QStringLiteral("Solo están"),
                          reason.servers) +
                   (reason.offer == Offer::Servers
                        ? (single ? QStringLiteral(", desactivado en Ajustes")
                                  : QStringLiteral(", desactivados en Ajustes"))
                        : (single ? QStringLiteral(", que se descarga con JDownloader")
                                  : QStringLiteral(", que se descargan con JDownloader")));
        } else if (waits && (native(task) || task.issue != TaskIssue::Engine)) {
            text = unconnected(task) ? waitText(at) : withoutPeriod(display::issue(task));
            if (at.isValid() && !unconnected(task)) {
                text += (frees ? QStringLiteral(" · se libera a las ")
                               : QStringLiteral(" · se reintenta a las ")) +
                        display::time(at);
            }
        } else if (!one && (!reason.sameDetail || task.issue == TaskIssue::SourceRemoved ||
                            task.issue == TaskIssue::Integrity)) {
            text = counted(reason);
            whole = counted(reason, true);
        } else {
            text = reason.detail;
        }
        problems.append(
            {.text = text,
             .whole = whole.isEmpty() ? text : whole,
             .count = reason.count,
             .action = reason.action,
             .actionText = reason.action.isEmpty()
                               ? QString()
                               : actionText(reason.action, reason.offer != Offer::None)});
    }
    return problems;
}

void DownloadsView::rebuildLater() {
    // Not started again by each of a thousand episodes: on Windows that costs more than the rest.
    if (!rebuild_timer_.isActive()) {
        rebuild_timer_.start();
    }
}

// Counts the bytes the session downloads: what a transfer adds between two looks at it, and
// the rest of the file when it ends. Decrypting a MEGA file is not downloading.
void DownloadsView::taskChanged(qint64 id) {
    rebuildLater();
    const auto task = manager_.task(id);
    if (!task) {
        lookAgain();
        return;
    }
    const auto last = seen_.constFind(id);
    const bool state_changed = (last == seen_.cend() || last->state != task->state);
    if (state_changed) {
        invalidateTask(*task);
        completed_dirty_ = true;
        if (task->state == TaskState::Completed && last != seen_.cend()) {
            ended_.append({.slug = task->slug, .title = task->animeTitle, .number = task->number});
            finished_some_ = true;
        }
    } else if (task->state != TaskState::Downloading) {
        completed_dirty_ = true;
    }
    if (last != seen_.cend() && last->state == TaskState::Downloading) {
        qint64 now = -1;
        if (task->state == TaskState::Downloading || task->state == TaskState::Completed) {
            now = task->bytesDone;
        } else if (task->state == TaskState::Verifying) {
            now = task->bytesTotal;
        }
        if (now > last->bytes) {
            session_bytes_ += now - last->bytes;
            if (connection_probe_) {
                pace_.arrived();
                connectionGoesOn(true);
            }
            emit totalChanged();
        }
    }
    seen_.insert(id, {.state = task->state, .bytes = task->bytesDone});
}

namespace {

// How long the last speed is said with nothing new: what an episode takes to begin after another,
// or after a pause. It is over before a cut is said (ConnectionPace).
constexpr std::chrono::milliseconds kSpeedHeld = std::chrono::seconds(3);

// On its way to bring bytes: what is checked, or waits in JDownloader, brings none.
bool downloading(const Task& task) {
    return task.state == TaskState::Resolving || movingTransfer(task);
}

} // namespace

qint64 DownloadsView::speedOf(const Task& task) const {
    return task.state == TaskState::Downloading && !disconnected_ &&
                   display::begun(task.bytesPerSecond)
               ? task.bytesPerSecond
               : 0;
}

void DownloadsView::hearSpeeds(const QList<Task>& tasks) {
    const auto now = std::chrono::steady_clock::now();
    QHash<QString, bool> going; // the series that download, and whether one of theirs has a speed
    bool any = false;
    for (const auto& task : tasks) {
        if (downloading(task)) {
            const bool heard = speedOf(task) > 0;
            auto& series = going[task.slug];
            series = series || heard;
            any = any || heard;
        }
    }
    const auto follow = [now](LastSpeed& last, bool goes, bool heard) {
        if (heard) {
            last.left = kSpeedHeld;
        } else if (last.since) {
            last.left -= std::chrono::ceil<std::chrono::milliseconds>(now - *last.since);
        }
        last.since = goes ? std::optional(now) : std::nullopt;
    };
    follow(last_total_, !going.isEmpty(), any);
    last_speeds_.removeIf(
        [](const auto& entry) { return entry->left <= std::chrono::milliseconds::zero(); });
    for (auto entry = last_speeds_.begin(); entry != last_speeds_.end(); ++entry) {
        follow(*entry, going.contains(entry.key()), going.value(entry.key()));
    }
}

// The speed is looked at every two seconds, and before that when what it says is not so any more:
// something downloads and it says nothing, or the last one there was when there is a new one,
// whichever episode it is of, or what stopped, or was taken out, is still in it. An episode that
// ends in a series that goes on keeps its part until the next look: the series does not slow down
// for it.
bool DownloadsView::speedIsOld(const QList<Task>& tasks) const {
    if (std::ranges::any_of(tasks, [this](const Task& task) {
            return (shown_speed_.total == 0 || held_speeds_.contains(task.id) ||
                    (!held_speeds_.isEmpty() && !task_speeds_.contains(task.id))) &&
                   speedOf(task) > 0;
        })) {
        return true;
    }
    if (shown_speed_.total == 0) {
        return last_total_.holds() && std::ranges::any_of(tasks, downloading) && !disconnected_;
    }
    if (disconnected_) {
        return true;
    }
    QSet<QString> going;
    for (const auto& task : tasks) {
        if (running(task.state)) {
            going.insert(task.slug);
        }
    }
    qsizetype right = 0;
    for (const auto& task : tasks) {
        right += (running(task.state) || task.state == TaskState::Completed) &&
                         going.contains(task.slug) && task_speeds_.contains(task.id)
                     ? 1
                     : 0;
    }
    return right < task_speeds_.size();
}

// The graph's newest reading, every figure and «Máx.» are one look at the speed. It stops once
// there is nothing to look at.
void DownloadsView::lookAtSpeed(const QList<Task>& tasks) {
    SpeedReading reading{.at = QDateTime::currentMSecsSinceEpoch()};
    QHash<qint64, qint64> speeds;
    const auto say = [&](const Task& task, qint64 speed) {
        speeds.insert(task.id, speed);
        reading.total += speed;
        reading.native += native(task) ? speed : 0;
    };
    QHash<QString, qint64> heard; // of each series
    QList<const Task*> silent;    // the first of each that goes on without one
    for (const auto& task : tasks) {
        if (const auto speed = speedOf(task); speed > 0) {
            say(task, speed);
            heard[task.slug] += speed;
        }
    }
    for (const auto& task : tasks) {
        if (!disconnected_ && downloading(task) && !heard.contains(task.slug) &&
            std::ranges::none_of(silent,
                                 [&task](const Task* one) { return one->slug == task.slug; })) {
            silent.append(&task);
        }
    }
    for (auto entry = heard.cbegin(); entry != heard.cend(); ++entry) {
        last_speeds_.insert(entry.key(), {.speed = entry.value(),
                                          .left = kSpeedHeld,
                                          .since = std::chrono::steady_clock::now()});
    }
    // Never more between all of them than there was: what the others gained is not counted twice.
    qint64 rest = last_total_.holds() ? std::max<qint64>(0, last_total_.speed - reading.total) : 0;
    held_speeds_.clear();
    auto held = std::chrono::milliseconds::zero(); // how long it may be said
    const auto hold = [&](const Task& task, const LastSpeed& last) {
        const auto speed = std::min(rest, last.speed);
        if (speed > 0 && last.holds()) {
            say(task, speed);
            rest -= speed;
            held_speeds_.insert(task.id);
            held = held > std::chrono::milliseconds::zero() ? std::min(held, last.left) : last.left;
        }
    };
    for (const auto* task : std::as_const(silent)) {
        hold(*task, last_speeds_.value(task->slug));
    }
    if (reading.total == 0 && !silent.isEmpty()) {
        hold(*silent.first(), last_total_); // another series takes its turn
    }
    if (reading.total > 0) {
        last_total_.speed = reading.total;
    }
    if (reading.total == 0 && shown_speed_.total == 0) {
        sample_timer_.stop();
    } else {
        // Nothing was read since it stopped, for nothing downloaded: it rises from there.
        const qint64 before = reading.at - SpeedHistory::kInterval.count();
        if (const auto& past = speed_history_.readings();
            !sample_timer_.isActive() && (past.isEmpty() || past.last().at < before)) {
            speed_history_.record({.at = before});
        }
        sample_timer_.start(held > std::chrono::milliseconds::zero()
                                ? std::min(SpeedHistory::kInterval, held)
                                : SpeedHistory::kInterval);
    }
    task_speeds_ = std::move(speeds);
    recordSpeed(reading);
}

void DownloadsView::recordSpeed(const SpeedReading& reading) {
    speed_history_.record(reading);
    shown_speed_ = reading;
    peak_ = std::max(peak_, reading.total);
    emit speedChanged();
    const bool jd_active = computeJdActive();
    if (jd_active_ != jd_active) {
        jd_active_ = jd_active;
        notifier_.emitChanges(*this);
    }
}

QString DownloadsView::barState() const {
    switch (bar_.mode) {
    case Mode::Idle:
        return QStringLiteral("idle");
    case Mode::Active:
        return QStringLiteral("active");
    case Mode::Waiting:
    case Mode::Paused:
        return barPaused() ? QStringLiteral("paused") : QStringLiteral("queued");
    case Mode::Failed:
        return QStringLiteral("error");
    case Mode::Done:
        return QStringLiteral("done");
    }
    return QStringLiteral("idle");
}

QString DownloadsView::barSpeedText() const {
    if (bar_.mode != Mode::Active) {
        return {};
    }
    return shown_speed_.total > 0 ? display::speed(shown_speed_.total) : QString();
}

QString DownloadsView::speedText() const {
    return display::speed(shown_speed_.total);
}

QString DownloadsView::totalSpeedText() const {
    return speedText();
}

QString DownloadsView::nativeSpeedText() const {
    return display::speed(std::max<qint64>(0, shown_speed_.native));
}

QString DownloadsView::jdSpeedText() const {
    return display::speed(std::max<qint64>(0, shown_speed_.total - shown_speed_.native));
}

QString DownloadsView::peakText() const {
    return display::speed(peak_);
}

QString DownloadsView::totalText() const {
    return display::bytes(session_bytes_);
}

QString DownloadsView::offer() const {
    switch (offer_) {
    case Offer::JDownloader:
        return QStringLiteral("jdownloader");
    case Offer::Servers:
        return QStringLiteral("servers");
    case Offer::None:
        break;
    }
    return {};
}

// JDownloader is offered for the servers only it downloads while it is not used; turning on, for
// the servers the user turned off.
std::pair<DownloadsView::Offer, QList<api::Provider>>
DownloadsView::elsewhere(const Task& task) const {
    if (task.state != TaskState::Failed || (task.issue != downloads::TaskIssue::NoSource &&
                                            task.issue != downloads::TaskIssue::SourceRemoved)) {
        return {Offer::None, {}};
    }
    const bool jd = settings_.jdownloader() != AppSettings::JDownloader::Off;
    const auto disabled = settings_.disabledProviders();
    QList<api::Provider> off;
    QList<api::Provider> jd_only;
    for (const auto server : task.excludedServers) {
        if (!jd && !downloads::DownloadManager::isNative(server)) {
            jd_only.append(server);
        } else if (disabled.contains(api::providerKey(server))) {
            off.append(server);
        }
    }
    if (!off.isEmpty()) {
        return {Offer::Servers, off};
    }
    if (!jd_only.isEmpty()) {
        return {Offer::JDownloader, jd_only};
    }
    return {Offer::None, {}};
}

std::pair<DownloadsView::Offer, QList<api::Provider>>
DownloadsView::offerFor(const Task& task) const {
    return task.issue == downloads::TaskIssue::NoSource
               ? elsewhere(task)
               : std::pair<Offer, QList<api::Provider>>{Offer::None, {}};
}

DownloadsView::OfferMatch DownloadsView::offerMatch(Offer kind) const {
    OfferMatch match;
    for (const auto& task : tasks()) {
        const auto [offer, servers] = offerFor(task);
        if (offer != kind) {
            continue;
        }
        match.tasks.append(task);
        for (const auto server : servers) {
            if (!match.servers.contains(server)) {
                match.servers.append(server);
            }
        }
    }
    return match;
}

bool DownloadsView::offerHidden(Offer kind) const {
    return kind == Offer::JDownloader ? settings_.jdownloaderOfferHidden()
                                      : settings_.serversOfferHidden();
}

void DownloadsView::considerOffer() {
    if (offer_ != Offer::None || !window_shown_) {
        return;
    }
    for (const auto kind : {Offer::JDownloader, Offer::Servers}) {
        if (offered_.contains(kind) || offerHidden(kind)) {
            continue;
        }
        if (const auto match = offerMatch(kind); !match.tasks.isEmpty()) {
            offered_.append(kind);
            presentOffer(kind, match);
            return;
        }
    }
}

// An open offer follows the episodes it is about, and closes once none is left.
void DownloadsView::updateOffer() {
    if (offer_ == Offer::None || offer_preview_) {
        return;
    }
    const auto match = offerMatch(offer_);
    if (match.tasks.isEmpty()) {
        closeOffer(false);
        return;
    }
    presentOffer(offer_, match);
}

void DownloadsView::presentOffer(Offer kind, const OfferMatch& match) {
    QStringList slugs;
    for (const auto& task : match.tasks) {
        if (!slugs.contains(task.slug)) {
            slugs.append(task.slug);
        }
    }
    const auto episodes = match.tasks.size();
    const auto& first = match.tasks.first();
    const auto title =
        slugs.size() > 1
            ? QStringLiteral("%1 episodios").arg(display::count(episodes))
            : first.animeTitle + QStringLiteral(" · ") +
                  (episodes == 1 ? display::episode(first.number)
                                 : QStringLiteral("%1 episodios").arg(display::count(episodes)));
    const bool one = match.servers.size() == 1;
    auto text = onlyIn(episodes == 1 ? QStringLiteral("Este episodio solo está")
                                     : QStringLiteral("Estos episodios solo están"),
                       match.servers);
    if (kind == Offer::Servers) {
        text += one ? QStringLiteral(", desactivado en Ajustes.")
                    : QStringLiteral(", desactivados en Ajustes.");
    } else {
        text += one ? QStringLiteral(", que se descarga con JDownloader.")
                    : QStringLiteral(", que se descargan con JDownloader.");
    }
    if (kind == offer_ && title == offer_title_ && text == offer_text_) {
        return;
    }
    offer_ = kind;
    offer_title_ = title;
    offer_text_ = text;
    emit offerChanged();
}

void DownloadsView::closeOffer(bool never) {
    if (offer_ == Offer::None) {
        return;
    }
    if (never && offer_ == Offer::JDownloader) {
        settings_.hideJdownloaderOffer();
    } else if (never) {
        settings_.hideServersOffer();
    }
    offer_ = Offer::None;
    offer_preview_ = false;
    offer_title_.clear();
    offer_text_.clear();
    emit offerChanged();
}

void DownloadsView::setWindowShown(bool shown) {
    if (window_shown_ == shown) {
        return;
    }
    window_shown_ = shown;
    if (shown) {
        library_.verifyFilesAsync(); // the person may have moved files meanwhile
        lookAgain();
    }
    emit windowShownChanged();
    tellBinned();
    considerOffer(); // what failed while it was hidden, if it still applies
}

void DownloadsView::dismissOffer(bool never) {
    closeOffer(never);
    considerOffer();
}

void DownloadsView::acceptOffer(bool never) {
    const auto kind = offer_;
    const auto match = offer_preview_ ? OfferMatch{} : offerMatch(kind);
    closeOffer(never);
    if (kind != Offer::Servers) {
        return;
    }
    for (const auto server : match.servers) {
        settings_.setProviderEnabled(api::providerKey(server), true);
    }
    QList<qint64> ids;
    for (const auto& task : match.tasks) {
        ids.append(task.id);
    }
    manager_.retryAll(ids);
}

void DownloadsView::retryWithJdownloader() {
    QList<qint64> retried;
    for (const auto& task : tasks()) {
        const bool only_there = task.state == TaskState::Failed &&
                                (task.issue == downloads::TaskIssue::NoSource ||
                                 task.issue == downloads::TaskIssue::SourceRemoved) &&
                                std::ranges::any_of(task.excludedServers, [](api::Provider server) {
                                    return !downloads::DownloadManager::isNative(server);
                                });
        if (only_there || unreachedJdownloader(task)) {
            retried.append(task.id);
        }
    }
    manager_.retryAll(retried);
    emit message(retried.isEmpty() ? QStringLiteral("JDownloader conectado")
                                   : QStringLiteral("JDownloader conectado · ") +
                                         count(retried.size(), QStringLiteral("1 episodio en cola"),
                                               QStringLiteral("%1 episodios en cola")),
                 false);
}

void DownloadsView::previewOffer(Offer kind, const QString& title, double number,
                                 const QList<api::Provider>& servers) {
    Task task;
    task.animeTitle = title;
    task.number = number;
    presentOffer(kind, {.tasks = {task}, .servers = servers});
    offer_preview_ = true;
}

QList<Task> DownloadsView::tasks() const {
    auto tasks = manager_.tasks();
    tasks.removeIf([](const Task& task) { return task.held; });
    return tasks;
}

QList<Task> DownloadsView::tasksOf(const QStringList& slugs) const {
    const QSet<QString> asked(slugs.cbegin(), slugs.cend());
    auto tasks = this->tasks();
    tasks.removeIf([&asked](const Task& task) { return !asked.contains(task.slug); });
    return tasks;
}

void DownloadsView::pauseAll() {
    manager_.pauseAll();
    settings_.setQueueRunning(manager_.queueRunning());
}

void DownloadsView::resumeAll() {
    manager_.resumeAll();
    // As toggleQueueRunning(): what the queue did, not what was asked.
    settings_.setQueueRunning(manager_.queueRunning());
}

void DownloadsView::retryAllFailed() {
    const auto tasks = this->tasks();
    QSet<QString> slugs;
    for (const auto& task : tasks) {
        if (worthRetrying(task)) {
            slugs.insert(task.slug);
        }
    }
    QList<qint64> ids;
    for (const auto& task : tasks) {
        if (slugs.contains(task.slug) && (task.state != TaskState::Failed || worthRetrying(task))) {
            ids.append(task.id);
        }
    }
    manager_.retryAll(ids);
}

QString DownloadsView::queueActionText() const {
    switch (queue_action_) {
    case QueueAction::Resume:
        return QStringLiteral("Reanudar cola");
    case QueueAction::Now:
        return QStringLiteral("Iniciar ahora");
    case QueueAction::All:
        return QStringLiteral("Reanudar todo");
    case QueueAction::Retry:
        return QStringLiteral("Reintentar fallidos");
    case QueueAction::Pause:
        break;
    }
    return QStringLiteral("Pausar cola");
}

void DownloadsView::toggleQueueRunning() {
    if (queue_action_ == QueueAction::All) {
        resumeAll();
        reorderNow();
        return;
    }
    if (queue_action_ == QueueAction::Retry) {
        retryAllFailed();
        reorderNow();
        return;
    }
    if (manager_.queueRunning() && !manager_.scheduleBlocked()) {
        manager_.setQueueRunning(false);
    } else {
        manager_.setQueueRunning(true, manager_.scheduleBlocked());
    }
    // What the queue did, not what was asked: resuming stays undone if it could not be saved.
    settings_.setQueueRunning(manager_.queueRunning());
    reorderNow();
}

void DownloadsView::pauseQueue() {
    manager_.setQueueRunning(false);
    settings_.setQueueRunning(manager_.queueRunning());
    reorderNow();
}

void DownloadsView::forceTask(qint64 id) {
    manager_.forceTask(id);
    reorderNow();
}

void DownloadsView::forceSeries(const QString& slug) {
    forceSeries(QStringList{slug});
}

void DownloadsView::forceSeries(const QStringList& slugs) {
    manager_.forceSeries(slugs);
    reorderNow();
}

qint64 DownloadsView::nextStart(int minute, qint64 now) {
    return downloads::nextAt(minute, QDateTime::fromMSecsSinceEpoch(now)).toMSecsSinceEpoch();
}

int DownloadsView::startMinute(qint64 at) {
    const auto time = QDateTime::fromMSecsSinceEpoch(at).time();
    return time.hour() * 60 + time.minute();
}

QString DownloadsView::startText(qint64 at, qint64 now) {
    return display::singleStart(QDateTime::fromMSecsSinceEpoch(at),
                                QDateTime::fromMSecsSinceEpoch(now));
}

void DownloadsView::clearScheduleOverride() {
    manager_.clearScheduleOverride();
    reorderNow();
}

void DownloadsView::pauseSeries(const QString& slug) {
    manager_.pauseSeries(slug);
}

void DownloadsView::pauseSeries(const QStringList& slugs) {
    manager_.pauseSeries(slugs);
}

void DownloadsView::resumeSeries(const QString& slug) {
    manager_.resumeSeries(slug);
}

void DownloadsView::resumeSeries(const QStringList& slugs) {
    manager_.resumeSeries(slugs);
}

QList<qint64> DownloadsView::movableToLater(const QStringList& slugs, qint64 only) const {
    QList<qint64> ids;
    for (const auto& task : tasksOf(slugs)) {
        if ((only == 0 || task.id == only) && downloads::DownloadManager::canMoveToLater(task)) {
            ids.append(task.id);
        }
    }
    return ids;
}

bool DownloadsView::canMoveToLater(const QString& slug, qint64 only) const {
    return !movableToLater({slug}, only).isEmpty();
}

void DownloadsView::moveToLater(const QString& slug, qint64 only) {
    requests_.moveToLater(movableToLater({slug}, only));
}

void DownloadsView::moveToLater(const QStringList& slugs) {
    requests_.moveToLater(movableToLater(slugs));
}

void DownloadsView::retryFailed(const QString& slug) {
    manager_.retryFailed(slug);
}

void DownloadsView::retryFailed(const QStringList& slugs) {
    manager_.retryFailed(slugs);
}

void DownloadsView::retryWaiting(const QString& slug) {
    manager_.retryWaiting(slug);
}

void DownloadsView::retryWaiting(const QStringList& slugs) {
    manager_.retryWaiting(slugs);
}

void DownloadsView::retryOffline() {
    QList<qint64> ids;
    for (const auto& task : tasks()) {
        if (waitsForConnection(task)) {
            ids.append(task.id);
        }
    }
    manager_.retryAll(ids);
}

// The page shows the new order at once, so a dropped row lands where it was let go.
void DownloadsView::reorderNow() {
    rebuild_timer_.stop();
    rebuild();
}

void DownloadsView::catchUp() {
    if (rebuild_timer_.isActive()) {
        reorderNow();
    }
}

void DownloadsView::move(const QString& slug, Move where) {
    auto order = line_order_;
    const auto from = order.indexOf(slug);
    if (from < 0) {
        return;
    }
    qsizetype to = where == Move::First ? 0 : order.size() - 1;
    if (where == Move::Up || where == Move::Down) {
        QStringList section;
        for (const auto* model : {&queue_, &active_}) {
            if (model->row(slug)) {
                for (const auto& row : model->rows()) {
                    section.append(row.slug);
                }
            }
        }
        const auto next = section.indexOf(slug) + (where == Move::Up ? -1 : 1);
        if (section.isEmpty() || next < 0 || next >= section.size()) {
            return;
        }
        // The other section's keep their places in line.
        order.swapItemsAt(from, order.indexOf(section[next]));
    } else if (from == to) {
        return;
    } else {
        order.move(from, to);
    }
    manager_.reorder(order);
    reorderNow();
}

bool DownloadsView::canMove(const QStringList& slugs, Move end) const {
    const QSet<QString> chosen(slugs.cbegin(), slugs.cend());
    QHash<QString, const DownloadSeriesRow*> rows;
    for (const auto* model : {&current_, &active_, &queue_}) {
        for (const auto& row : model->rows()) {
            rows.insert(row.slug, &row);
        }
    }
    auto line = line_order_;
    if (end == Move::Last) {
        std::ranges::reverse(line);
    }
    // As sayEnds(), past those that go along.
    bool waits = false;
    bool runs = false;
    for (const auto& slug : std::as_const(line)) {
        const auto* row = rows.value(slug);
        if (row == nullptr) {
            continue;
        }
        const bool has_waiting = row->cancelCount > row->activeCount;
        if (!chosen.contains(slug)) {
            waits = waits || has_waiting;
            runs = runs || row->running;
        } else if ((has_waiting && waits) || (row->running && runs)) {
            return true;
        }
    }
    return false;
}

void DownloadsView::move(const QStringList& slugs, Move end) {
    const QSet<QString> chosen(slugs.cbegin(), slugs.cend());
    QStringList moved;
    QStringList rest;
    for (const auto& slug : std::as_const(line_order_)) {
        (chosen.contains(slug) ? moved : rest).append(slug);
    }
    const auto order = end == Move::First ? moved + rest : rest + moved;
    if (order == line_order_) {
        return;
    }
    manager_.reorder(order);
    reorderNow();
}

void DownloadsView::moveEpisode(qint64 id, Move where) {
    const auto moved = manager_.task(id);
    if (!moved || !moved->inQueue()) {
        return;
    }
    QList<qint64> order;
    for (const auto& task : manager_.tasks()) {
        if (task.slug == moved->slug && task.inQueue()) {
            order.append(task.id);
        }
    }
    const auto from = order.indexOf(id);
    const auto to = where == Move::First  ? 0
                    : where == Move::Up   ? from - 1
                    : where == Move::Down ? from + 1
                                          : order.size() - 1;
    if (to < 0 || to >= order.size() || to == from) {
        return;
    }
    order.move(from, to);
    manager_.reorderEpisodes(moved->slug, order);
    reorderNow();
}

void DownloadsView::useDisk(const QStringList& files, const QStringList& targets) {
    manager_.useDisks(files, targets, this, [this] { // it went meanwhile
        emit message(display::absence(library::FileState::Away), true);
    });
}

void DownloadsView::useDiskOf(const QString& file) {
    useDisk({file}, {});
}

void DownloadsView::fixProblem(const QString& slug, const QString& action) {
    if (action == u"disk") {
        const auto episodes = info(slug).episodes;
        QStringList files;
        QStringList targets;
        for (const auto& task : tasksOf({slug})) {
            const auto file = episodes.value(task.number).filePath;
            if (task.waitsForAnotherDisk()) {
                targets.append(task.targetPath);
            } else if (task.state == TaskState::Completed &&
                       library_.absence(file) == library::FileState::Replaced) {
                files.append(file);
            }
        }
        useDisk(files, targets);
        return;
    }
    QList<qint64> ids;
    QList<api::Provider> servers;
    for (const auto& task : tasksOf({slug})) {
        if ((task.state == TaskState::Failed || task.state == TaskState::Waiting) &&
            actionFor(task) == action) {
            ids.append(task.id);
            servers += elsewhere(task).second;
        }
    }
    if (ids.isEmpty()) {
        return;
    }
    if (action == u"jdownloader") {
        emit jdownloaderRequested(); // connected, retryWithJdownloader() goes on
    } else if (action == u"remove") {
        remove(ids);
    } else {
        if (action == u"servers") {
            for (const auto server : std::as_const(servers)) {
                settings_.setProviderEnabled(api::providerKey(server), true);
            }
        }
        manager_.retryAll(ids);
    }
}

void DownloadsView::moveSeries(int from, int to) {
    QStringList shown;
    for (const auto& row : queue_.rows()) {
        shown.append(row.slug);
    }
    if (from < 0 || to < 0 || from >= shown.size() || to >= shown.size() || from == to) {
        return;
    }
    shown.move(from, to);
    const QSet<QString> moves(shown.cbegin(), shown.cend());
    // The series on view and the ones transferring keep their places in line.
    auto order = line_order_;
    qsizetype next = 0;
    for (auto& slug : order) {
        if (moves.contains(slug)) {
            slug = shown[next++];
        }
    }
    manager_.reorder(order);
    reorderNow();
}

QList<Task> DownloadsView::takeOut(const QList<qint64>& ids) {
    auto removed = manager_.removeAll(ids);
    // A cancelled one was not on the page.
    removed.removeIf([](const Task& task) { return task.state == TaskState::Cancelled; });
    return removed;
}

void DownloadsView::remove(const QList<qint64>& ids) {
    auto removed = takeOut(ids);
    if (removed.isEmpty()) {
        return;
    }
    const auto text = removedText(removed);
    undo_ = [this, removed = std::move(removed)] { putBack(removed); };
    emit undoable(text);
}

void DownloadsView::putBack(const QList<Task>& tasks) {
    manager_.putBack(tasks);
    // Without a queue that takes writes the manager says so.
    const auto missing = std::ranges::count_if(tasks, [this](const Task& task) {
        const auto now = manager_.task(task.id);
        return now && task.handedOver() && now->enginePhase.startsWith(u"cancel");
    });
    if (missing > 0) {
        emit message(count(missing,
                           QStringLiteral("JDownloader ya está cancelando una descarga: vuelve a "
                                          "añadirla cuando termine."),
                           QStringLiteral("JDownloader ya está cancelando %1 descargas: vuelve a "
                                          "añadirlas cuando termine.")),
                     true);
    }
}

// Cancelled episodes are not history worth keeping: they leave the list with the rest.
void DownloadsView::cancelSeries(const QString& slug) {
    cancelEpisodes(unfinishedOf(slug));
}

QList<qint64> DownloadsView::unfinishedOf(const QString& slug) const {
    QList<qint64> ids;
    for (const auto& task : tasksOf({slug})) {
        if (task.state != TaskState::Completed) {
            ids.append(task.id);
        }
    }
    return ids;
}

void DownloadsView::cancelEpisodes(const QList<qint64>& ids) {
    auto unfinished = ids;
    unfinished.removeIf([this](qint64 id) {
        const auto task = manager_.task(id);
        return !task || task->state == TaskState::Completed || task->held;
    });
    remove(unfinished);
}

void DownloadsView::forgetSeries(const QString& slug) {
    forgetEpisodes(finishedOf(slug));
}

void DownloadsView::forgetEpisodes(const QList<qint64>& ids) {
    auto finished = ids;
    finished.removeIf([this](qint64 id) {
        const auto task = manager_.task(id);
        return !task || task->active();
    });
    remove(finished);
}

QList<qint64> DownloadsView::finishedOf(const QString& slug) const {
    QList<qint64> ids;
    for (const auto& task : tasksOf({slug})) {
        if (!task.active()) {
            ids.append(task.id);
        }
    }
    return ids;
}

void DownloadsView::trashSeries(const QString& slug) {
    trashEpisodes(finishedOf(slug));
}

void DownloadsView::trashEpisodes(const QList<qint64>& ids) {
    QSet<QString> works;
    QStringList named;
    for (const auto id : ids) {
        if (const auto task = manager_.task(id)) {
            works.insert(task->slug);
        }
        named.append(QString::number(id));
    }
    QStringList files;
    for (const auto& slug : std::as_const(works)) {
        files += library_.repository().filesOf(slug).value_or(QStringList());
    }
    library_.ask({.who = this,
                  .what = QStringLiteral("trash ") + named.join(u','),
                  .paths = {.files = files},
                  .act = [this, ids] { trashNow(ids); },
                  .asked = true});
}

void DownloadsView::trashNow(const QList<qint64>& ids) {
    QStringList slugs;
    QHash<QString, QList<Task>> finished;
    for (const auto id : ids) {
        const auto task = manager_.task(id);
        if (!task || task->active()) {
            continue;
        }
        auto& tasks = finished[task->slug];
        if (tasks.isEmpty()) {
            slugs.append(task->slug);
        }
        tasks.append(*task);
    }
    int moved = 0;
    qint64 bytes = 0;
    std::map<library::Kept, int> left;
    QList<std::pair<QString, QList<library::TrashedFile>>> binned;
    QList<qint64> emptied; // nothing of their series stayed on disk: they leave the list
    QString refused;
    QList<library::LibraryService::Numbers> works;
    for (const auto& slug : std::as_const(slugs)) {
        QList<double> numbers;
        for (const auto& task : std::as_const(finished[slug])) {
            if (task.state == TaskState::Completed) {
                numbers.append(task.number);
            }
        }
        works.append({slug, numbers});
    }
    const auto all = library_.trashFiles(works);
    for (qsizetype at = 0; at < works.size(); ++at) {
        const auto& slug = works[at].first;
        const auto& trashed = all[at];
        if (!trashed) {
            refused = display::storageError(trashed.error().message);
            continue;
        }
        moved += library::episodesIn(trashed->files);
        bytes += trashed->bytes;
        for (const auto& [reason, files] : trashed->kept) {
            left[reason] += files;
        }
        if (!trashed->files.isEmpty()) {
            binned.append({slug, trashed->files});
        }
        if (trashed->kept.empty()) {
            for (const auto& task : std::as_const(finished[slug])) {
                emptied.append(task.id);
            }
        }
    }
    // Why something is still where it was.
    QStringList why{display::leftOnDisk(left), refused};
    why.removeAll(QString());
    if (!binned.isEmpty() || !emptied.isEmpty()) {
        lookAgain();
    }
    // What did go can come back, also when something stayed. Without a video left to move, what
    // goes is the row.
    const auto rows = takeOut(emptied);
    if (binned.isEmpty() && rows.isEmpty()) {
        if (!why.isEmpty()) {
            emit message(why.join(QLatin1Char(' ')), true);
        }
        return;
    }
    const auto summary = binned.isEmpty()
                             ? removedText(rows)
                             : count(moved, QStringLiteral("1 episodio movido a la Papelera"),
                                     QStringLiteral("%1 episodios movidos a la Papelera")) +
                                   QStringLiteral(" · ") + display::bytes(bytes);
    const auto text =
        summary + (why.isEmpty() ? QString() : QStringLiteral(". ") + why.join(QLatin1Char(' ')));
    QList<library::TrashedFile> gone;
    for (const auto& [slug, files] : std::as_const(binned)) {
        gone += files;
    }
    undo_ = [this, summary, rows, gone = std::move(gone), binned = std::move(binned)] {
        bringBack(summary, gone, [this, rows, binned](bool late) {
            qsizetype missing = 0;
            int restored_total = 0;
            int already_total = 0;
            QStringList refused; // still in the bin
            QString problem;
            for (const auto& [slug, files] : binned) {
                int already = 0;
                const auto restored = library_.restore(slug, files, &already);
                if (!restored) {
                    problem = display::storageError(restored.error().message);
                    refused.append(slug);
                    continue;
                }
                restored_total += *restored;
                already_total += already;
                missing += library::filesIn(files) - *restored;
            }
            lookAgain();
            auto listed = rows;
            listed.removeIf([&refused](const Task& task) { return refused.contains(task.slug); });
            const int put_back = manager_.putBack(listed);
            if (!problem.isEmpty()) {
                emit message(QStringLiteral("No se pudo guardar el cambio: ") + problem, true);
                return false;
            }
            if (!sayMissingInBin(missing)) {
                return false;
            }
            if (restored_total == already_total && put_back == 0) {
                if (!late) {
                    emit undoDeclined();
                }
                return false;
            }
            return true;
        });
    };
    emit undoable(text);
}

void DownloadsView::bringBack(const QString& text, const QList<library::TrashedFile>& files,
                              std::function<bool(bool late)> back) {
    const auto late = std::make_shared<bool>(false);
    library_.undos().bringBack({.who = this,
                                .text = text,
                                .files = library::pathsOf(files),
                                .back = [late, back = std::move(back)] { return back(*late); }});
    *late = true;
}

bool DownloadsView::sayMissingInBin(qsizetype missing) {
    if (missing > 0) {
        emit message(count(missing, QStringLiteral("Un archivo ya no está en la Papelera."),
                           QStringLiteral("%1 archivos ya no están en la Papelera.")),
                     true);
    }
    return missing <= 0;
}

void DownloadsView::setKeepAhead(downloads::KeepAhead& keep_ahead) {
    keep_ahead_ = &keep_ahead;
    connect(&keep_ahead, &downloads::KeepAhead::binned, this,
            [this](const downloads::BinnedEpisodes&) {
                lookAgain();
                tellBinned();
            });
    if (auto* application = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(application, &QGuiApplication::applicationStateChanged, this,
                &DownloadsView::tellBinned);
    }
}

// It happens as an episode ends, with the player in front: the notice waits for the window, also
// that of the next session, so that its undo can be used.
void DownloadsView::tellBinned() {
    const auto* application = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (!keep_ahead_ || !window_shown_ ||
        (application && QGuiApplication::applicationState() != Qt::ApplicationActive)) {
        return;
    }
    auto told = keep_ahead_->takeUntold();
    if (told.isEmpty()) {
        return;
    }
    int episodes = 0;
    qint64 bytes = 0;
    bool can_undo = false;
    bool one_series = true;
    for (const auto& binned : std::as_const(told)) {
        episodes += binned.count;
        bytes += binned.bytes;
        can_undo = can_undo || !binned.files.isEmpty();
        one_series = one_series && binned.slug == told.first().slug;
    }
    const auto of = one_series ? QStringLiteral(" de ") + told.first().title : QString();
    const auto text =
        (episodes == 1
             ? QStringLiteral("1 episodio visto") + of + QStringLiteral(" movido a la Papelera")
             : display::count(episodes) + QStringLiteral(" episodios vistos") + of +
                   QStringLiteral(" movidos a la Papelera")) +
        QStringLiteral(" · ") + display::bytes(bytes);
    if (!can_undo) {
        emit message(text, false);
        return;
    }
    undo_ = [this, text, told = std::move(told)] {
        QList<library::TrashedFile> files;
        for (const auto& binned : told) {
            files += binned.files;
        }
        bringBack(text, files, [this, told](bool late) {
            qsizetype missing = 0;
            int restored_total = 0;
            int already_total = 0;
            bool whole = true;
            for (const auto& binned : told) {
                int already = 0;
                const auto restored = keep_ahead_->bringBack(binned, true, &already);
                if (!restored) {
                    emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                                     display::storageError(restored.error().message),
                                 true);
                    whole = false;
                    continue;
                }
                restored_total += *restored;
                already_total += already;
                missing += library::filesIn(binned.files) - *restored;
            }
            lookAgain();
            if (!sayMissingInBin(missing) || !whole) {
                return false;
            }
            if (restored_total == already_total) {
                if (!late) {
                    emit undoDeclined();
                }
                return false;
            }
            return true;
        });
    };
    emit undoable(text);
}

void DownloadsView::undo() {
    if (auto action = std::exchange(undo_, {})) {
        action();
    }
}

void DownloadsView::downloadAgain(const QString& slug) {
    lookAgain();
    const auto& series = info(slug);
    QList<double> numbers;
    QString title;
    for (const auto& task : tasksOf({slug})) {
        const auto episode = series.episodes.constFind(task.number);
        const auto path = episode != series.episodes.cend() ? episode->filePath : QString();
        if (task.state != TaskState::Completed || manager_.recordPending(task.id)) {
            continue;
        }
        if (const auto state = stateOf(path); !library::isThere(state) && !library::isAway(state)) {
            numbers.append(task.number);
            title = task.animeTitle; // its new download takes the row
        }
    }
    if (numbers.isEmpty()) {
        return;
    }
    requests_.ask({{.slug = slug, .title = title, .numbers = numbers, .join = [this, slug] {
                        return library_.follow(slug);
                    }}});
}

void DownloadsView::clearCompleted() {
    QSet<QString> slugs;
    for (const auto& row : completed_.rows()) {
        slugs.insert(row.slug);
    }
    QList<qint64> ids;
    for (const auto& task : tasks()) {
        if (slugs.contains(task.slug) || task.state == TaskState::Cancelled) {
            ids.append(task.id);
        }
    }
    remove(ids);
}

void DownloadsView::openSeriesFolder(const QString& slug) {
    if (settings_.isolated()) {
        return;
    }
    const auto tasks = tasksOf({slug});
    if (tasks.isEmpty()) {
        return;
    }
    const auto& episodes = info(slug).episodes;
    QStringList files;
    QStringList folders;
    for (const auto& task : tasks) {
        if (const auto file = episodes.value(task.number).filePath;
            library::isThere(stateOf(file))) {
            files.append(file);
        }
        folders.append(QFileInfo(task.targetPath).absolutePath());
    }
    folders.removeDuplicates();
    library_.ask(
        {.who = this,
         .what = QStringLiteral("show"),
         .paths = {.files = files, .folders = folders},
         .act =
             [this, tasks, files, folders] {
                 auto& disks = manager_.disks();
                 disks.lookAgain();
                 // One whose video is there now goes before.
                 const auto there = std::ranges::find_if(files, [&disks](const QString& file) {
                     return library::isThere(disks.file(file));
                 });
                 const auto folder =
                     there != files.end() ? QFileInfo(*there).absolutePath() : folderOf(tasks);
                 const auto state = disks.folder(folder.isEmpty() ? folders.first() : folder);
                 if (library::isAway(state) || !QFileInfo(folder).isDir()) {
                     emit message(display::folderAbsence(state), true);
                 } else if (shell_.open) {
                     shell_.open(folder);
                 } else {
                     shell::open(folder);
                 }
             },
         .asked = true});
}

QList<QUrl> DownloadsView::files(const QString& slug, qint64 only) const {
    QList<QUrl> files;
    for (const auto* section : {&current_, &active_, &queue_, &completed_}) {
        const auto* row = section->row(slug);
        if (!row) {
            continue;
        }
        for (const auto& episode : row->episodes) {
            if (!episode.filePath.isEmpty() && (only == 0 || episode.id == only)) {
                files.append(QUrl::fromLocalFile(episode.filePath));
            }
        }
    }
    return files;
}

void DownloadsView::watchNext(const QString& slug) {
    const auto tasks = tasksOf({slug});
    if (tasks.isEmpty()) {
        return;
    }
    if (const auto number = nextToWatch(slug, tasks)) {
        playEpisode(slug, *number, tasks.first().animeTitle);
    }
}

void DownloadsView::pause(qint64 id) {
    manager_.pause(id);
}

void DownloadsView::resume(qint64 id) {
    manager_.resume(id);
}

void DownloadsView::retry(qint64 id) {
    manager_.retry(id);
}

void DownloadsView::cancel(qint64 id) {
    cancelEpisodes({id});
}

void DownloadsView::forget(qint64 id) {
    remove({id});
}

void DownloadsView::play(qint64 id) {
    if (const auto task = manager_.task(id)) {
        playEpisode(task->slug, task->number, task->animeTitle);
    }
}

void DownloadsView::playEpisode(const QString& slug, double number, const QString& title) {
    const auto episode = library_.repository().episode(slug, number);
    if (!episode || !*episode || (*episode)->filePath.isEmpty()) {
        emit message(display::absence(library::FileState::Deleted), true);
        return;
    }
    const auto& record = **episode;
    const playback::PlayRequest request{.slug = slug,
                                        .number = number,
                                        .filePath = record.filePath,
                                        .title = title + QStringLiteral(" · ") +
                                                 display::episode(number),
                                        .startMs = record.positionMs};
    library_.ask({.who = &player_, // AnimeView::play
                  .what = QStringLiteral("play"),
                  .paths = {.files = {request.filePath}},
                  .stands = [self = QPointer(this)] { return !self.isNull(); },
                  .act =
                      [this, request] {
                          if (const auto started = player_.play(request); !started) {
                              emit message(display::notPlayed(library_.missed(request.filePath),
                                                              started.error()),
                                           true);
                              return;
                          }
                          follow(request.slug);
                      },
                  .asked = true});
}

// Playing or downloading a work saved for later starts it.
void DownloadsView::follow(const QString& slug) {
    if (const auto followed = library_.follow(slug); !followed) {
        qWarning("library change: %s", qPrintable(followed.error().message));
    }
}

void DownloadsView::showFile(qint64 id) {
    if (settings_.isolated()) {
        return;
    }
    const auto task = manager_.task(id);
    if (!task) {
        return;
    }
    library_.ask({.who = this,
                  .what = QStringLiteral("show"),
                  .paths = {.files = {task->targetPath}},
                  .act =
                      [this, file = task->targetPath] {
                          if (const auto state = library_.missed(file); !library::isThere(state)) {
                              emit message(display::absence(state), true);
                          } else if (shell_.reveal) {
                              shell_.reveal(file);
                          } else {
                              shell::reveal(file);
                          }
                      },
                  .asked = true});
}

} // namespace animehub::app
