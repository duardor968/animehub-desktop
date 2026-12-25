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

// Two minutes of total speed, one bar every two seconds.
constexpr int kSamples = 60;
constexpr auto kSampleInterval = std::chrono::seconds(2);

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
            return QStringLiteral("Inicia ") + display::time(schedule.startAtUtc);
        }
        if (next_start.isValid()) {
            return QStringLiteral("Inicia ") + display::time(next_start);
        }
        return QStringLiteral("Programar");
    case downloads::ScheduleMode::Always:
        if (schedule_blocked && next_start.isValid()) {
            return QStringLiteral("Inicia ") + display::time(next_start);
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
        return QStringLiteral("Esperando horario · inicia a las ") + hhmm;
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
    if (task.enginePhase == u"cancelling" || task.enginePhase == u"cancel_requested")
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

// Bytes on disk: a MEGA file being checked was already downloaded whole.
qint64 bytesOf(const Task& task) {
    return task.state == TaskState::Completed || task.state == TaskState::Verifying
               ? task.bytesTotal
               : task.bytesDone;
}

double fractionOf(const Task& task) {
    if (task.state == TaskState::Completed) {
        return 1.0;
    }
    return task.bytesTotal > 0
               ? std::clamp(static_cast<double>(task.bytesDone) / task.bytesTotal, 0.0, 1.0)
               : 0.0;
}

QString count(qsizetype n, const QString& one, const QString& many) {
    return n == 1 ? one : many.arg(n);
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

QString shortTitle(const QString& title) {
    const auto trimmed = title.trimmed();
    constexpr qsizetype kMaxLen = 24;
    if (trimmed.size() <= kMaxLen) {
        return trimmed;
    }
    for (const QStringView sep :
         {QStringView(u": "), QStringView(u" - "), QStringView(u" – "), QStringView(u" — ")}) {
        if (const auto idx = trimmed.indexOf(sep); idx >= 3 && idx <= kMaxLen) {
            return trimmed.left(idx).trimmed();
        }
    }
    auto cut = trimmed.left(kMaxLen - 1);
    if (const auto space = cut.lastIndexOf(QLatin1Char(' ')); space >= 6) {
        cut.truncate(space);
    }
    return cut.trimmed() + QChar(0x2026);
}

bool movingTransfer(const Task& task) {
    return task.state == TaskState::Downloading &&
           (native(task) || task.enginePhase == u"transferring");
}

int percentInt(double fraction) {
    return std::clamp(static_cast<int>(std::lround(fraction * 100.0)), 0, 99);
}

double combinedProgress(const QList<const Task*>& tasks) {
    if (tasks.isEmpty()) {
        return 0.0;
    }
    if (tasks.size() == 1) {
        return fractionOf(*tasks.first());
    }
    bool all_totals = true;
    qint64 done_sum = 0;
    qint64 total_sum = 0;
    double fraction_sum = 0.0;
    for (const auto* task : tasks) {
        if (task->bytesTotal > 0) {
            done_sum += std::clamp<qint64>(bytesOf(*task), 0, task->bytesTotal);
            total_sum += task->bytesTotal;
        } else {
            all_totals = false;
        }
        fraction_sum += task->state == TaskState::Verifying ? 1.0 : fractionOf(*task);
    }
    if (all_totals && total_sum > 0) {
        return std::clamp(static_cast<double>(done_sum) / static_cast<double>(total_sum), 0.0, 1.0);
    }
    return std::clamp(fraction_sum / static_cast<double>(tasks.size()), 0.0, 1.0);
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
                    bool schedule_blocked, const QDateTime& next_schedule_start) {
    switch (task.state) {
    case TaskState::Completed:
        return gone.isEmpty() ? QStringLiteral("Completado") : gone;
    case TaskState::Downloading:
        if (!movingTransfer(task)) {
            return phaseName(task);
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
            return task.bytesTotal > 0 ? QStringLiteral("%1 %").arg(percentInt(fractionOf(task)))
                                       : QStringLiteral("—");
        }
        return phaseName(task);
    case TaskState::Verifying:
        return task.bytesTotal > 0 ? QStringLiteral("%1 %").arg(percentInt(fractionOf(task)))
                                   : QStringLiteral("Comprobando");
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
        return task.bytesTotal > 0 ? QStringLiteral("%1 %").arg(percentInt(fractionOf(task)))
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
    if (task.bytesTotal > 0) {
        return display::amount(bytesOf(task), task.bytesTotal);
    }
    if (display::begun(bytesOf(task))) {
        return display::bytes(bytesOf(task));
    }
    return QStringLiteral("—");
}

QString etaTextOf(const Task& task) {
    if (task.state == TaskState::Downloading && task.bytesPerSecond > 0 &&
        task.bytesTotal > task.bytesDone) {
        return display::shortRemainingPhrase(
            std::max<qint64>(1, (task.bytesTotal - task.bytesDone) / task.bytesPerSecond));
    }
    return {};
}

QString providerTextOf(const Task& task) {
    if (task.provider) {
        return display::provider(*task.provider);
    }
    return native(task) ? QString() : QStringLiteral("JDownloader");
}

// The figures of the series on view while it runs, under its line: of its only episode, or each of
// several by its number. Empty while there are none.
QString headerFigures(const QList<const Task*>& hero_running, int hero_done, int hero_total,
                      qint64 hero_speed) {
    if (hero_running.isEmpty()) {
        return {};
    }
    QStringList parts;
    if (hero_running.size() == 1) {
        const auto& task = *hero_running.first();
        const bool moves = movingTransfer(task);
        if (task.bytesTotal > 0 && (moves || task.state == TaskState::Verifying)) {
            parts.append(QStringLiteral("%1 %").arg(percentInt(fractionOf(task))));
        }
        if (moves && task.bytesPerSecond > 0) {
            parts.append(display::speed(task.bytesPerSecond));
        }
        if (task.bytesTotal > 0 && task.state == TaskState::Downloading) {
            parts.append(display::amount(task.bytesDone, task.bytesTotal));
        }
        if (const auto left = moves ? etaTextOf(task) : QString(); !left.isEmpty()) {
            parts.append(left);
        }
        return parts.join(QStringLiteral(" · "));
    }
    constexpr qsizetype kShown = 3;
    QStringList names;
    for (const auto* task : hero_running) {
        auto name = display::shortEpisode(task->number);
        if (movingTransfer(*task) && task->bytesTotal > 0) {
            name += QStringLiteral(" (%1 %)").arg(percentInt(fractionOf(*task)));
        } else if (task->state == TaskState::Verifying) {
            name += QStringLiteral(" (comprobando)");
        } else if (task->state == TaskState::Resolving) {
            name += QStringLiteral(" (buscando)");
        }
        names.append(name);
    }
    if (names.size() > kShown) {
        const auto more = names.size() - kShown + 1;
        names = names.first(kShown - 1);
        names.append(QStringLiteral("%1 más").arg(more));
    }
    const auto last = names.takeLast();
    parts.append(names.join(QStringLiteral(", ")) + QStringLiteral(" y ") + last);
    if (hero_speed > 0) {
        parts.append(display::speed(hero_speed));
    }
    parts.append(QStringLiteral("%1 de %2 descargados").arg(hero_done).arg(hero_total));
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
        return QStringLiteral("%1 episodios").arg(count);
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

// What a series in line does, in one line, without what goes wrong (DownloadSeriesRow::problems):
// "Descargando ep. 9 · 2 en cola", "Cola en pausa · Ep. 1 y 2".
QString lineSummary(const QList<Task>& tasks, bool queue_running, bool schedule_blocked,
                    const QDateTime& next_start) {
    QList<double> transferring;
    QList<double> looking;
    QList<double> checking;
    QList<double> queued;
    QList<double> paused;
    QList<double> troubled; // failed, or waiting to try again
    QString phase;          // what JDownloader does before and after a transfer
    QList<double> phased;
    for (const auto& task : tasks) {
        switch (task.state) {
        case TaskState::Downloading:
            if (movingTransfer(task)) {
                transferring.append(task.number);
            } else if (phase.isEmpty() || phase == phaseName(task)) {
                phase = phaseName(task);
                phased.append(task.number);
            }
            break;
        case TaskState::Resolving:
            looking.append(task.number);
            break;
        case TaskState::Verifying:
            checking.append(task.number);
            break;
        case TaskState::Queued:
            queued.append(task.number);
            break;
        case TaskState::Paused:
            paused.append(task.number);
            break;
        case TaskState::Waiting:
        case TaskState::Failed:
            troubled.append(task.number);
            break;
        case TaskState::Completed:
        case TaskState::Cancelled:
            break;
        }
    }
    QStringList parts;
    bool lead = true; // nothing said yet of what waits its turn or is paused
    if (!transferring.isEmpty()) {
        parts.append(QStringLiteral("Descargando ") + episodesInText(transferring));
    } else if (!checking.isEmpty()) {
        parts.append(QStringLiteral("Comprobando ") + episodesInText(checking));
    } else if (!phased.isEmpty()) {
        parts.append(phase + QStringLiteral(" · ") + episodesText(phased));
    } else if (!looking.isEmpty()) {
        parts.append(QStringLiteral("Buscando ") + episodesInText(looking));
    } else if (!troubled.isEmpty()) {
        parts.append(episodesText(troubled));
    } else {
        lead = false;
        const auto& held = queued.isEmpty() ? paused : queued;
        QString state = QStringLiteral("En pausa");
        if (!queue_running) {
            state = QStringLiteral("Cola en pausa");
        } else if (!queued.isEmpty()) {
            state = !schedule_blocked ? QStringLiteral("En cola")
                    : next_start.isValid()
                        ? QStringLiteral("Esperando horario · ") + display::time(next_start)
                        : QStringLiteral("Esperando horario");
        }
        parts.append(state + QStringLiteral(" · ") + episodesText(held));
    }
    if (lead && !queued.isEmpty()) {
        parts.append(QStringLiteral("%1 en cola").arg(queued.size()));
    }
    if (!paused.isEmpty() && (lead || !queued.isEmpty())) {
        parts.append(QStringLiteral("%1 en pausa").arg(paused.size()));
    }
    return parts.join(QStringLiteral(" · "));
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
QString problemText(const QList<DownloadProblem>& problems) {
    constexpr qsizetype kShown = 3;
    QStringList texts;
    int more = 0;
    for (const auto& problem : problems) {
        if (texts.size() < kShown) {
            texts.append(problem.text);
        } else {
            more += problem.count;
        }
    }
    if (more > 0) {
        texts.append(QStringLiteral("%1 más").arg(more));
    }
    return texts.join(QStringLiteral(" · "));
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
      shell_(std::move(shell)), disk_probe_([](const QString& path, bool directory) {
          const QFileInfo file(path);
          return directory ? file.isDir() : file.isFile();
      }),
      notifier_(staticMetaObject,
                {"speedChanged", "totalChanged", "offerChanged", "windowShownChanged"}) {
    rebuild_timer_.setSingleShot(true);
    rebuild_timer_.setInterval(60);
    connect(&rebuild_timer_, &QTimer::timeout, this, &DownloadsView::rebuild);
    const auto full_later = [this] {
        invalidateDiskCache();
        completed_dirty_ = true;
        rebuildLater();
    };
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
    connect(&manager_, &downloads::DownloadManager::taskAdded, this, task_later);
    connect(&manager_, &downloads::DownloadManager::taskRemoved, this, [this](qint64 id) {
        seen_.remove(id);
        // Cancelling may take an empty folder with it; the folders are few, the files many.
        dir_exists_cache_.clear();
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
        const auto tasks = tasksOf(slug);
        invalidateSeries(slug);
        if (tasks.isEmpty()) {
            return;
        }
        if (std::ranges::any_of(tasks, [](const Task& task) { return !inLine(task.state); })) {
            completed_dirty_ = true;
        }
        rebuildLater();
    });

    last_schedule_ = settings_.downloadSchedule();
    samples_.fill(0.0, kSamples);
    native_samples_.fill(0.0, kSamples);
    sample_timer_.setInterval(kSampleInterval);
    connect(&sample_timer_, &QTimer::timeout, this, &DownloadsView::sample);
    rebuild();
}

void DownloadsView::setDiskProbe(DiskProbe probe) {
    disk_probe_ = std::move(probe);
    invalidateDiskCache();
}

bool DownloadsView::fileExists(const QString& path) {
    if (path.isEmpty()) {
        return false;
    }
    if (const auto it = file_exists_cache_.constFind(path); it != file_exists_cache_.cend()) {
        return *it;
    }
    const bool exists = disk_probe_(path, false);
    file_exists_cache_.insert(path, exists);
    return exists;
}

bool DownloadsView::dirExists(const QString& path) {
    if (path.isEmpty()) {
        return false;
    }
    if (const auto it = dir_exists_cache_.constFind(path); it != dir_exists_cache_.cend()) {
        return *it;
    }
    const bool exists = disk_probe_(path, true);
    dir_exists_cache_.insert(path, exists);
    return exists;
}

bool DownloadsView::hasExistingFolder(const QList<Task>& tasks) {
    for (const auto& task : tasks) {
        if (dirExists(QFileInfo(task.targetPath).absolutePath())) {
            return true;
        }
    }
    return false;
}

library::FileState DownloadsView::absenceOf(const QString& path) {
    if (path.isEmpty()) {
        return library::FileState::Deleted;
    }
    const auto why = library_.absence(path);
    if (why != library::FileState::Here) {
        return why;
    }
    // Gone since the library looked: it looks again, once, and says it.
    if (!std::exchange(asked_library_, true)) {
        library_.verifyFilesAsync();
    }
    return library::FileState::Lost;
}

void DownloadsView::invalidateDiskCache() {
    asked_library_ = false;
    worded_.clear();
    file_exists_cache_.clear();
    dir_exists_cache_.clear();
}

void DownloadsView::invalidateSeries(const QString& slug) {
    worded_.remove(slug);
    if (const auto known = infos_.constFind(slug); known != infos_.cend()) {
        for (const auto& episode : known->episodes) {
            file_exists_cache_.remove(episode.filePath);
        }
        infos_.erase(known);
    }
    for (const auto& task : manager_.tasks()) {
        if (task.slug == slug) {
            dir_exists_cache_.remove(QFileInfo(task.targetPath).absolutePath());
        }
    }
}

void DownloadsView::invalidateTask(const Task& task) {
    if (const auto worded = worded_.find(task.slug); worded != worded_.end()) {
        const auto known = std::ranges::find(worded->tasks, task.id, &Task::id);
        if (known != worded->tasks.end()) {
            *known = {}; // only this one is worded again
        }
    }
    dir_exists_cache_.remove(QFileInfo(task.targetPath).absolutePath());
    if (const auto known = infos_.constFind(task.slug); known != infos_.cend()) {
        if (const auto episode = known->episodes.constFind(task.number);
            episode != known->episodes.cend()) {
            file_exists_cache_.remove(episode->filePath);
        }
    }
}

bool DownloadsView::computeJdActive() const {
    const qint64 latest_native =
        native_samples_.isEmpty() ? 0 : static_cast<qint64>(native_samples_.last());
    return jd_downloading_ || shown_speed_ > latest_native;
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
        return it != series.episodes.cend() && !it->filePath.isEmpty() && fileExists(it->filePath);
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
        const bool on_disk = task.state == TaskState::Completed &&
                             episode != series.episodes.cend() && fileExists(episode->filePath);
        auto absence = library::FileState::Here;
        if (on_disk) {
            absence = library_.absence(episode->filePath); // there, on another disk
        } else if (task.state == TaskState::Completed && !manager_.recordPending(task.id)) {
            absence = absenceOf(episode != series.episodes.cend() ? episode->filePath : QString());
        }
        const QString file_gone = absence == library::FileState::Here ? QString()
                                  : absence == library::FileState::Deleted
                                      ? kDeleted
                                      : withoutPeriod(display::absence(absence));
        switch (task.state) {
        case TaskState::Completed:
            ++done;
            done_bytes += bytesOf(task);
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
            if (task.state == TaskState::Downloading) {
                series_speed += task.bytesPerSecond;
            }
            break;
        }
        if (inLine(task.state)) {
            ++row.cancelCount;
            if (task.forced) {
                ++row.forcedCount;
            }
        }
        if (row.notice.isEmpty()) {
            row.notice = noticeFor(task, quota);
        }
        bytes += bytesOf(task);
        total += task.bytesTotal;
        totals_known = totals_known && task.bytesTotal > 0;
        fraction += task.state == TaskState::Verifying ? 1.0 : fractionOf(task);
        if (native(task) && task.state != TaskState::Completed && display::begun(bytesOf(task))) {
            partial += bytesOf(task);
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
        if (inLine(task.state)) {
            last_in_line = row.episodes.size();
        }
        row.canPause = row.canPause || pausable(task, queue_running, schedule_blocked);
        row.canResume = row.canResume || task.state == TaskState::Paused;
        row.canRetry = row.canRetry || retryable(task);
        row.canRetryNow = row.canRetryNow || retryableNow(task);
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
             .stateText =
                 stateTextOf(task, file_gone, queue_running, schedule_blocked, next_schedule_start),
             .progress = fractionOf(task),
             .percentText = percentTextOf(task, queue_running, schedule_blocked),
             .speedText = task.state == TaskState::Downloading && task.bytesPerSecond > 0
                              ? display::speed(task.bytesPerSecond)
                              : QStringLiteral("—"),
             .sizeText = sizeTextOf(task, file_gone,
                                    episode != series.episodes.cend() ? episode->fileSize : 0),
             .etaText = etaTextOf(task),
             .provider = providerTextOf(task),
             .filePath = on_disk ? episode->filePath : QString(),
             .detail = file_gone.isEmpty()     ? taskDetail(task)
                       : file_gone == kDeleted ? file_gone
                                               : display::absence(absence),
             .problem = task.state == TaskState::Failed,
             .hasFile = on_disk,
             .canPause = pausable(task, queue_running, schedule_blocked),
             .canResume = task.state == TaskState::Paused,
             .canRetry = retryable(task),
             .canRetryNow = retryableNow(task),
             .canCancel = inLine(task.state) && task.state != TaskState::Failed,
             .forced = task.forced,
             .canForce = can_force,
             .partial =
                 native(task) && task.state != TaskState::Completed && display::begun(bytesOf(task))
                     ? display::bytes(bytesOf(task))
                     : QString()});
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
    row.problems = problemsOf(tasks);
    row.problemText = problemText(row.problems);
    row.engineLine = engineLine(jd_folders);
    row.running = active > 0;
    row.activeCount = active;
    row.runningSpeedText = series_speed > 0 ? display::speed(series_speed) : QString();
    row.goneCount = gone;
    row.filesGone = !in_line && done > 0 && gone == done;

    const auto episodes = tasks.size();
    // Beside how many are finished, their size; what is half done only shows in the proportion of
    // the whole.
    QString size;
    if (in_line && totals_known && total > 0) {
        size = display::amount(bytes, total);
    } else if (done_bytes > 0) {
        size = display::bytes(done_bytes);
    }
    if (in_line) {
        row.summary = lineSummary(tasks, queue_running, schedule_blocked, next_schedule_start);
        if (done > 0) {
            row.amountText = QStringLiteral("%1 de %2 descargados").arg(done).arg(episodes) +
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
                             .count = replaced,
                             .action = QStringLiteral("disk"),
                             .actionText = actionText(QStringLiteral("disk"), false)}};
            row.problemText = row.problems.first().text;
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
    row.failed = failed;

    if (partial > 0) {
        row.cancelText =
            partial_numbers.size() == 1
                ? QStringLiteral("Se borrarán los %1 descargados del episodio %2.")
                      .arg(display::bytes(partial), display::episodeNumber(partial_numbers.first()))
                : QStringLiteral("Se borrarán los %1 descargados de %2 episodios.")
                      .arg(display::bytes(partial))
                      .arg(partial_numbers.size());
        if (done > 0) {
            row.cancelText +=
                done == 1 ? QStringLiteral(" El episodio completo se queda.")
                          : QStringLiteral(" Los %1 episodios completos se quedan.").arg(done);
        }
    }
    row.filesOnDisk = files;
    row.diskText =
        files > 0 ? count(files, QStringLiteral("1 episodio"), QStringLiteral("%1 episodios")) +
                        QStringLiteral(" · ") + display::bytes(file_bytes)
                  : QString();
    // Without its files there is nothing to watch.
    if (const auto next = row.filesGone ? std::nullopt : nextToWatch(slug, tasks)) {
        const auto episode = series.episodes.value(*next);
        if (episode.state == library::WatchState::Watched) {
            row.watchText = QStringLiteral("Volver a ver");
        } else if (episode.positionMs > 0) {
            row.watchText = QStringLiteral("Continuar ep. ") + display::episodeNumber(*next);
        } else {
            row.watchText = QStringLiteral("Ver ep. ") + display::episodeNumber(*next);
        }
    }
    row.hasFolder = files > 0 && hasExistingFolder(tasks);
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
    const auto tasks = manager_.tasks();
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
                    .today = QDate::currentDate()};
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
    for (auto& group : groups) {
        if (!group.inLine && !rebuild_completed) {
            continue;
        }
        arrange(group.tasks);
        auto worded = worded_.constFind(group.slug);
        if (worded == worded_.cend() || worded->tasks != group.tasks) {
            worded =
                worded_.insert(group.slug, word(group.tasks, group.title, group.inLine, context_));
        }
        (group.inLine ? queue : completed).append(worded->row);
    }
    worded_.removeIf([&places](const auto& entry) { return !places.contains(entry.key()); });
    sayEnds(queue);
    line_order_.clear();
    for (const auto& row : queue) {
        line_order_.append(row.slug);
    }

    // What the top of the page and the bar show: something running, else what will start by
    // itself, else what waits for the user, else the failures.
    int queued = 0;
    int waiting = 0;
    int paused = 0;
    int failed = 0;
    int pending_count = 0;
    int active_native_count = 0;
    qint64 speed = 0;
    qint64 native_speed = 0;
    bool jd_downloading = false;
    bool can_pause = false;
    bool can_retry = false;
    bool unconnected = false;
    QString notice; // the first episode's held back by MEGA's quota, for the bar
    QList<const Task*> running_tasks;
    const Task* shown = nullptr;
    const Task* next = nullptr;
    const Task* held = nullptr;
    const Task* broken = nullptr;
    for (const auto& task : tasks) {
        if (inLine(task.state)) {
            ++pending_count;
        }
        can_pause = can_pause || pausable(task, queue_running, schedule_blocked);
        can_retry = can_retry || retryable(task);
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
            if (task.state == TaskState::Downloading) {
                speed += task.bytesPerSecond;
                if (native(task)) {
                    native_speed += task.bytesPerSecond;
                } else {
                    jd_downloading = true;
                }
            }
        } else if (task.state == TaskState::Queued || task.state == TaskState::Waiting) {
            if (task.state == TaskState::Queued) {
                ++queued;
            } else {
                ++waiting;
                unconnected = unconnected || task.issue == downloads::TaskIssue::Network;
            }
            if (!next) {
                next = &task;
            }
        } else if (task.state == TaskState::Paused) {
            ++paused;
            if (!held) {
                held = &task;
            }
        } else if (task.state == TaskState::Failed) {
            ++failed;
            if (!broken)
                broken = &task;
        }
    }
    Header header;
    Bar bar;
    const auto* subject = shown ? shown : next ? next : held ? held : broken;
    if (subject) {
        const auto mode = shown                      ? Mode::Active
                          : (next && !queue_running) ? Mode::Paused
                          : next                     ? Mode::Waiting
                          : held                     ? Mode::Paused
                                                     : Mode::Failed;
        QList<const Task*> hero_running;
        int hero_done = 0;
        int hero_total = 0;
        qint64 hero_speed = 0;
        if (const auto place = places.constFind(subject->slug); place != places.cend()) {
            const auto& hero_group = groups[*place];
            hero_total = static_cast<int>(hero_group.tasks.size());
            for (const auto& task : hero_group.tasks) {
                if (task.state == TaskState::Completed) {
                    ++hero_done;
                } else if (running(task.state)) {
                    hero_running.append(&task);
                    if (task.state == TaskState::Downloading) {
                        hero_speed += task.bytesPerSecond;
                    }
                }
            }
        }
        const auto& series_info = info(subject->slug);
        header = {.mode = mode,
                  .slug = subject->slug,
                  .title = subject->animeTitle,
                  .activeSummary = headerFigures(hero_running, hero_done, hero_total, hero_speed),
                  .progress = combinedProgress(hero_running),
                  .backdrop = series_info.backdrop.toString(),
                  .poster = series_info.poster,
                  .taskCount = hero_total};
    } else {
        header.title = QStringLiteral("Nada descargando");
    }

    // The series on view leaves the line under it, and so do the others transferring: what
    // runs is not "next".
    QList<DownloadSeriesRow> current;
    QList<DownloadSeriesRow> active;
    for (auto it = queue.begin(); it != queue.end();) {
        if (subject && it->slug == subject->slug) {
            // The figures under the bar are then the ones of the series, and so is it; one that
            // starts from nothing goes without any.
            if (header.activeSummary.isEmpty() &&
                (header.mode != Mode::Active || header.progress > 0)) {
                header.progress = it->progress;
            }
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
        const double progress = combinedProgress(running_tasks);
        const bool any_moving_with_total = std::ranges::any_of(running_tasks, [](const Task* task) {
            return movingTransfer(*task) && task->bytesTotal > 0;
        });
        const auto active_eps = count(active_task_count, QStringLiteral("1 ep. activo"),
                                      QStringLiteral("%1 ep. activos"));
        QString text;
        if (active_series_count >= 2) {
            text = QStringLiteral("Descargando %1 animes · %2 · %3 ep. %4")
                       .arg(active_series_count)
                       .arg(active_eps, shortTitle(subject->animeTitle),
                            display::episodeNumber(subject->number));
        } else if (active_task_count >= 2) {
            text =
                QStringLiteral("Descargando %1 · %2 · Ep. %3")
                    .arg(subject->animeTitle, active_eps, display::episodeNumber(subject->number));
        } else {
            text = QStringLiteral("Descargando %1 · Ep. %2")
                       .arg(subject->animeTitle, display::episodeNumber(subject->number));
        }
        // A percentage only while bytes move and a total size is known; 100 % stays for completed.
        bar = {.mode = Mode::Active,
               .text = text,
               .progress = progress,
               .percent = any_moving_with_total ? QStringLiteral("%1 %").arg(percentInt(progress))
                                                : QString()};
    } else if (!queue_running && (paused > 0 || queued > 0 || waiting > 0)) {
        const int held_count = queued + paused + waiting;
        const QString banner = QStringLiteral("Cola en pausa · %1 en cola").arg(held_count);
        bar = {.mode = Mode::Paused, .text = banner, .bannerText = banner, .queuePaused = true};
    } else if (schedule_blocked && (queued > 0 || waiting > 0)) {
        const int waiting_count = queued + waiting;
        const QString banner =
            next_schedule_start.isValid()
                ? QStringLiteral("Esperando horario (%1) · %2 en cola")
                      .arg(display::time(next_schedule_start))
                      .arg(waiting_count)
                : QStringLiteral("Esperando horario · %1 en cola").arg(waiting_count);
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
        const auto ep = display::episodeNumber(next->number);
        QString text;
        if (next->issue == downloads::TaskIssue::DiskAway) {
            text = next->animeTitle + QStringLiteral(" · Ep. ") + ep + QStringLiteral(" · ") +
                   withoutPeriod(display::issue(*next));
        } else if (native(*next)) {
            text = next->issue == downloads::TaskIssue::Quota
                       ? next->animeTitle + QStringLiteral(" · Ep. ") + ep +
                             QStringLiteral(" · En espera")
                       : next->animeTitle + QStringLiteral(" · Ep. ") + ep + QStringLiteral(" · ") +
                             display::retry(next->retryAt);
        } else {
            text = QStringLiteral("En espera · ") +
                   count(pending_count, QStringLiteral("1 episodio pendiente"),
                         QStringLiteral("%1 episodios pendientes"));
        }
        bar = {.mode = Mode::Waiting, .text = text, .moves = true};
    } else if (failed > 0) {
        bar = {.mode = Mode::Failed,
               .text = count(failed, QStringLiteral("1 descarga con error"),
                             QStringLiteral("%1 descargas con error"))};
    }
    bar.activeSeriesCount = active_series_count;
    bar.activeTaskCount = active_task_count;
    bar.pendingTaskCount = pending_count;
    if (bar.mode != Mode::Failed && failed > 0) {
        bar.problem = QStringLiteral("%1 con error").arg(failed);
    }
    bar.notice = notice;

    const QString active_slots_text =
        QStringLiteral("En curso: %1/%2").arg(active_native_count).arg(max_concurrent);

    jd_downloading_ = jd_downloading;
    const bool jd_active = computeJdActive();
    const bool can_resume = paused > 0 || (!queue_running && queued > 0);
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
    offline_ = unconnected && running_tasks.isEmpty();
    jd_active_ = jd_active;
    speed_ = speed;
    native_speed_ = native_speed;
    notifier_.emitChanges(*this);

    bool sampled = false;
    if (speed_ > 0 && !sample_timer_.isActive()) {
        sample_timer_.start();
        sample(); // the graph and "Actual" start together
        sampled = true;
    }
    if (!sampled && barSpeedText() != prev_bar_speed) {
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
QList<DownloadProblem> DownloadsView::problemsOf(const QList<Task>& tasks) const {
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
    // The reason after a count, without a time.
    const auto counted = [](const Reason& reason) {
        const auto& task = *reason.task;
        const auto number = QString::number(reason.count);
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
        return display::issueCount(task.issue, reason.count, server);
    };
    QList<Reason> reasons;
    for (const auto& task : tasks) {
        const bool waits = task.state == TaskState::Waiting && task.issue != TaskIssue::None;
        if (task.state != TaskState::Failed && !waits) {
            continue;
        }
        const auto [offer, servers] = elsewhere(task);
        Reason reason{.task = &task,
                      .action = actionFor(task),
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
    const bool several = reasons.size() > 1;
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
        if (several) {
            text = counted(reason);
            if (waits && at.isValid()) {
                text += task.issue == TaskIssue::Quota || task.issue == TaskIssue::RateLimited
                            ? QStringLiteral(" hasta las ")
                        : one ? QStringLiteral(", se reintenta a las ")
                              : QStringLiteral(", se reintentan a las ");
                text += display::time(at);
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
            text = withoutPeriod(display::issue(task));
            if (at.isValid()) {
                text += (frees ? QStringLiteral(" · se libera a las ")
                               : QStringLiteral(" · se reintenta a las ")) +
                        display::time(at);
            }
        } else if (!one && (!reason.sameDetail || task.issue == TaskIssue::SourceRemoved ||
                            task.issue == TaskIssue::Integrity)) {
            text = counted(reason);
        } else {
            text = reason.detail;
        }
        problems.append({.text = text,
                         .count = reason.count,
                         .action = reason.action,
                         .actionText = actionText(reason.action, reason.offer != Offer::None)});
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
        invalidateDiskCache();
        completed_dirty_ = true;
        return;
    }
    const auto last = seen_.constFind(id);
    const bool state_changed = (last == seen_.cend() || last->state != task->state);
    if (state_changed) {
        invalidateTask(*task);
        completed_dirty_ = true;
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
            emit totalChanged();
        }
    }
    seen_.insert(id, {.state = task->state, .bytes = task->bytesDone});
}

// The graph's newest bar, "Actual" and "Máximo" are one reading of the total speed.
void DownloadsView::sample() {
    recordSpeedSample(speed_, native_speed_);
    if (speed_ == 0 && std::ranges::all_of(samples_, [](qreal value) { return value == 0; })) {
        sample_timer_.stop();
    }
}

void DownloadsView::recordSpeedSample(qint64 total, qint64 native) {
    samples_.removeFirst();
    samples_.append(static_cast<qreal>(total));
    native_samples_.removeFirst();
    native_samples_.append(static_cast<qreal>(native));
    shown_speed_ = total;
    peak_ = std::max(peak_, total);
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
    }
    return QStringLiteral("idle");
}

QString DownloadsView::barSpeedText() const {
    if (bar_.mode != Mode::Active) {
        return {};
    }
    const qint64 effective = shown_speed_ > 0 ? shown_speed_ : speed_;
    return effective > 0 ? display::speed(effective) : QString();
}

QString DownloadsView::speedText() const {
    return display::speed(shown_speed_);
}

QString DownloadsView::totalSpeedText() const {
    return speedText();
}

QString DownloadsView::nativeSpeedText() const {
    const qint64 latest =
        native_samples_.isEmpty() ? 0 : static_cast<qint64>(native_samples_.last());
    return display::speed(std::max<qint64>(0, latest));
}

QString DownloadsView::jdSpeedText() const {
    const qint64 latest =
        native_samples_.isEmpty() ? 0 : static_cast<qint64>(native_samples_.last());
    return display::speed(std::max<qint64>(0, shown_speed_ - latest));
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
    for (const auto& task : manager_.tasks()) {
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
    const auto title = slugs.size() > 1
                           ? QStringLiteral("%1 episodios").arg(episodes)
                           : first.animeTitle + QStringLiteral(" · ") +
                                 (episodes == 1 ? display::episode(first.number)
                                                : QStringLiteral("%1 episodios").arg(episodes));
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
        invalidateDiskCache();
        completed_dirty_ = true;
        rebuildLater();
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
    for (const auto& task : manager_.tasks()) {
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

QList<Task> DownloadsView::tasksOf(const QString& slug) const {
    auto tasks = manager_.tasks();
    tasks.removeIf([&slug](const Task& task) { return task.slug != slug; });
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
    QSet<QString> slugs;
    for (const auto& task : manager_.tasks()) {
        if (task.state == TaskState::Failed) {
            slugs.insert(task.slug);
        }
    }
    QList<qint64> ids;
    for (const auto& task : manager_.tasks()) {
        if (slugs.contains(task.slug)) {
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
    manager_.forceSeries(slug);
    reorderNow();
}

void DownloadsView::clearScheduleOverride() {
    manager_.clearScheduleOverride();
    reorderNow();
}

void DownloadsView::pauseSeries(const QString& slug) {
    manager_.pauseSeries(slug);
}

void DownloadsView::resumeSeries(const QString& slug) {
    manager_.resumeSeries(slug);
}

void DownloadsView::retryFailed(const QString& slug) {
    manager_.retryFailed(slug);
}

void DownloadsView::retryWaiting(const QString& slug) {
    manager_.retryWaiting(slug);
}

void DownloadsView::retryOffline() {
    QList<qint64> ids;
    for (const auto& task : manager_.tasks()) {
        if (task.state == TaskState::Waiting && task.issue == downloads::TaskIssue::Network) {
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

void DownloadsView::moveEpisode(qint64 id, Move where) {
    const auto moved = manager_.task(id);
    if (!moved || !inLine(moved->state)) {
        return;
    }
    QList<qint64> order;
    for (const auto& task : manager_.tasks()) {
        if (task.slug == moved->slug && inLine(task.state)) {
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

void DownloadsView::useDisk(const QStringList& folders) {
    if (!manager_.useDisks(folders)) { // it may have gone meanwhile
        emit message(display::absence(library::FileState::Away), true);
    }
}

void DownloadsView::useDiskOf(const QString& file) {
    useDisk({QFileInfo(file).absolutePath()});
}

void DownloadsView::fixProblem(const QString& slug, const QString& action) {
    if (action == u"disk") {
        const auto episodes = info(slug).episodes;
        QStringList folders;
        for (const auto& task : tasksOf(slug)) {
            const auto file = episodes.value(task.number).filePath;
            if (task.waitsForAnotherDisk()) {
                folders.append(QFileInfo(task.targetPath).absolutePath());
            } else if (task.state == TaskState::Completed &&
                       library_.absence(file) == library::FileState::Replaced) {
                folders.append(QFileInfo(file).absolutePath());
            }
        }
        useDisk(folders);
        return;
    }
    QList<qint64> ids;
    QList<api::Provider> servers;
    for (const auto& task : tasksOf(slug)) {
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

void DownloadsView::remove(const QList<qint64>& ids) {
    auto removed = manager_.removeAll(ids);
    // A cancelled one was not on the page.
    removed.removeIf([](const Task& task) { return task.state == TaskState::Cancelled; });
    if (removed.isEmpty()) {
        return;
    }
    const auto text = count(removed.size(), QStringLiteral("Descarga quitada"),
                            QStringLiteral("%1 descargas quitadas"));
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
    QList<qint64> ids;
    for (const auto& task : tasksOf(slug)) {
        if (task.state != TaskState::Completed) {
            ids.append(task.id);
        }
    }
    remove(ids);
}

void DownloadsView::forgetSeries(const QString& slug) {
    remove(finishedOf(slug));
}

QList<qint64> DownloadsView::finishedOf(const QString& slug) const {
    QList<qint64> ids;
    for (const auto& task : tasksOf(slug)) {
        if (!task.active()) {
            ids.append(task.id);
        }
    }
    return ids;
}

void DownloadsView::trashSeries(const QString& slug) {
    QList<double> numbers;
    for (const auto& task : tasksOf(slug)) {
        if (task.state == TaskState::Completed) {
            numbers.append(task.number);
        }
    }
    const auto trashed = library_.trashFiles(slug, numbers);
    if (!trashed) {
        emit message(display::storageError(trashed.error().message), true);
        return;
    }
    const auto kept = display::leftOnDisk(trashed->kept);
    if (trashed->count == 0 && !kept.isEmpty()) {
        emit message(kept, true);
        return;
    }
    invalidateDiskCache();
    completed_dirty_ = true;
    // What did go can come back, also when something stayed.
    const auto rows = kept.isEmpty() ? manager_.removeAll(finishedOf(slug)) : QList<Task>();
    const auto text = count(trashed->count, QStringLiteral("1 episodio movido a la Papelera"),
                            QStringLiteral("%1 episodios movidos a la Papelera")) +
                      QStringLiteral(" · ") + display::bytes(trashed->bytes) +
                      (kept.isEmpty() ? QString() : QStringLiteral(". ") + kept);
    auto files = trashed->files;
    if (files.isEmpty()) {
        emit message(text, false);
        return;
    }
    undo_ = [this, slug, rows, files = std::move(files)] {
        const auto restored = library_.restore(slug, files);
        invalidateDiskCache();
        completed_dirty_ = true;
        if (!restored) {
            emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                             display::storageError(restored.error().message),
                         true);
            return;
        }
        manager_.putBack(rows);
        sayMissingInBin(files.size() - *restored);
    };
    emit undoable(text);
}

void DownloadsView::sayMissingInBin(qsizetype missing) {
    if (missing > 0) {
        emit message(count(missing, QStringLiteral("Un archivo ya no está en la Papelera."),
                           QStringLiteral("%1 archivos ya no están en la Papelera.")),
                     true);
    }
}

void DownloadsView::setKeepAhead(downloads::KeepAhead& keep_ahead) {
    keep_ahead_ = &keep_ahead;
    connect(&keep_ahead, &downloads::KeepAhead::binned, this,
            [this](const downloads::BinnedEpisodes&) {
                invalidateDiskCache();
                completed_dirty_ = true;
                rebuildLater();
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
             : QString::number(episodes) + QStringLiteral(" episodios vistos") + of +
                   QStringLiteral(" movidos a la Papelera")) +
        QStringLiteral(" · ") + display::bytes(bytes);
    if (!can_undo) {
        emit message(text, false);
        return;
    }
    undo_ = [this, told = std::move(told)] {
        qsizetype missing = 0;
        for (const auto& binned : told) {
            const auto restored = keep_ahead_->bringBack(binned);
            if (!restored) {
                emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                                 display::storageError(restored.error().message),
                             true);
                continue;
            }
            missing += binned.files.size() - *restored;
        }
        invalidateDiskCache();
        completed_dirty_ = true;
        rebuildLater();
        sayMissingInBin(missing);
    };
    emit undoable(text);
}

void DownloadsView::undo() {
    if (auto action = std::exchange(undo_, {})) {
        action();
    }
}

void DownloadsView::downloadAgain(const QString& slug) {
    invalidateDiskCache();
    completed_dirty_ = true;
    const auto& series = info(slug);
    QList<double> numbers;
    QString title;
    for (const auto& task : tasksOf(slug)) {
        const auto episode = series.episodes.constFind(task.number);
        const auto path = episode != series.episodes.cend() ? episode->filePath : QString();
        const bool on_disk = !path.isEmpty() && QFileInfo(path).isFile();
        if (task.state == TaskState::Completed && !on_disk && !manager_.recordPending(task.id) &&
            !library::isAway(absenceOf(path))) {
            numbers.append(task.number);
            title = task.animeTitle; // its new download takes the row
        }
    }
    if (numbers.isEmpty()) {
        return;
    }
    const auto queued = manager_.enqueueMany(slug, numbers, title, downloads::TaskOrigin::Manual);
    if (!queued) {
        emit message(display::storageError(queued.error()), true);
        return;
    }
    follow(slug);
    emit message(count(numbers.size(), QStringLiteral("1 episodio en cola"),
                       QStringLiteral("%1 episodios en cola")),
                 false);
}

void DownloadsView::clearCompleted() {
    QSet<QString> slugs;
    for (const auto& row : completed_.rows()) {
        slugs.insert(row.slug);
    }
    QList<qint64> ids;
    for (const auto& task : manager_.tasks()) {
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
    const auto folder = folderOf(tasksOf(slug));
    if (QFileInfo(folder).isDir()) {
        if (shell_.open) {
            shell_.open(folder);
        } else {
            shell::open(folder);
        }
    }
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
    const auto tasks = tasksOf(slug);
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
    remove({id});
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
    const auto started =
        player_.play({.slug = slug,
                      .number = number,
                      .filePath = record.filePath,
                      .title = title + QStringLiteral(" · ") + display::episode(number),
                      .startMs = record.positionMs});
    if (!started) {
        emit message(QFileInfo::exists(record.filePath)
                         ? display::storageError(started.error())
                         : display::absence(library_.missed(record.filePath)),
                     true);
        return;
    }
    follow(slug);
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
    if (task && QFileInfo::exists(task->targetPath)) {
        if (shell_.reveal) {
            shell_.reveal(task->targetPath);
        } else {
            shell::reveal(task->targetPath);
        }
    }
}

} // namespace animehub::app
