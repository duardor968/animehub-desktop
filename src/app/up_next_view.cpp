#include "up_next_view.h"

#include "display.h"
#include "row_reconcile.h"
#include "util/in_pool.h"

#include <QSet>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace animehub::app {
namespace {

using downloads::TaskState;
using library::EpisodeKey;
using library::UpNext;
using library::UpNextEpisode;
using library::WatchState;

const auto kPlay = QStringLiteral("play");
const auto kDownload = QStringLiteral("download");

// What nobody timed, nor any other episode of the work, takes about.
constexpr qint64 kEpisodeMs = 24LL * 60 * 1000;
constexpr qint64 kFilmMs = 90LL * 60 * 1000;

QString joined(const QStringList& parts) {
    QStringList said;
    for (const auto& part : parts) {
        if (!part.isEmpty()) {
            said.append(part);
        }
    }
    return said.join(QStringLiteral(" · "));
}

// Where a download is, in the few words of a row; Descargas has the rest.
QString downloadText(const downloads::Task& task) {
    const auto done =
        QStringLiteral("%1 %").arg(static_cast<int>(downloads::downloadedShare(task) * 100));
    switch (task.state) {
    case TaskState::Downloading:
        return joined({QStringLiteral("Descargando"), task.bytesTotal > 0 ? done : QString()});
    case TaskState::Paused:
        return task.held
                   ? display::download(task)
                   : joined({QStringLiteral("En pausa"), task.bytesTotal > 0 ? done : QString()});
    case TaskState::Failed:
        return joined({QStringLiteral("No se pudo descargar"), display::issue(task)});
    default:
        return display::download(task);
    }
}

// What its state calls for, by PlayDisc's names; nothing when only waiting is left.
QString downloadAction(const downloads::Task& task) {
    switch (task.state) {
    case TaskState::Failed:
        return QStringLiteral("retry");
    case TaskState::Paused:
        return task.held ? QStringLiteral("start") : QStringLiteral("resume");
    case TaskState::Queued:
    case TaskState::Resolving:
    case TaskState::Downloading:
    case TaskState::Waiting:
        // JDownloader has it: from here it cannot be paused.
        return task.handedOver() ? QString() : QStringLiteral("pause");
    default:
        return {};
    }
}

QString actionText(const QString& action, bool again, bool later) {
    if (action == kPlay) {
        return QStringLiteral("Ver");
    }
    if (action == kDownload) {
        return again && !later ? QStringLiteral("Volver a descargar")
                               : display::downloadLabel(later);
    }
    if (action == u"start") {
        return display::downloadLabel(false);
    }
    if (action == u"retry") {
        return QStringLiteral("Reintentar");
    }
    if (action == u"resume") {
        return QStringLiteral("Reanudar");
    }
    return action == u"pause" ? QStringLiteral("Pausar") : QString();
}

// "Frieren · Episodio 4", as every player is told it.
QString playerTitle(const UpNextEpisode& episode) {
    return episode.single ? episode.title
                          : joined({episode.title, display::episode(episode.key.number)});
}

QString noticeTitle(const UpNextEpisode& episode) {
    return episode.single ? episode.title
                          : joined({episode.title, display::shortEpisode(episode.key.number)});
}

} // namespace

UpNextView::UpNextView(library::LibraryService& library, downloads::DownloadManager& downloads,
                       playback::Player& player, QObject* parent)
    : QAbstractListModel(parent), library_(library), downloads_(downloads), player_(player),
      requests_(downloads, library) {
    change_timer_.setSingleShot(true);
    change_timer_.setInterval(0);
    connect(&change_timer_, &QTimer::timeout, this, &UpNextView::applyChanges);
    connect(&library_, &library::LibraryService::animeChanged, this, [this](const QString& slug) {
        changed_.insert(slug);
        change_timer_.start();
    });
    connect(&library_, &library::LibraryService::absencesChanged, this,
            [this] { lookAtFiles(true); }); // a disk went, or came back
    connect(&downloads_, &downloads::DownloadManager::loaded, this, &UpNextView::reload);
    connect(&requests_, &DownloadRequests::laterChanged, this, &UpNextView::reload);
    for (const auto signal :
         {&downloads::DownloadManager::taskAdded, &downloads::DownloadManager::taskChanged}) {
        connect(&downloads_, signal, this, &UpNextView::taskChanged);
    }
    // What it was is already gone from the queue: the rows with a download look again.
    connect(&downloads_, &downloads::DownloadManager::taskRemoved, this, [this](qint64 id) {
        const auto row = std::ranges::find_if(
            rows_, [id](const Row& each) { return each.task && each.task->id == id; });
        if (row != rows_.end()) {
            show(static_cast<int>(row - rows_.begin()), row->episode);
            summarize();
        }
    });
    reload();
}

void UpNextView::setActive(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    if (active) {
        lookAtFiles(true);
    }
    emit activeChanged();
}

int UpNextView::find(const EpisodeKey& key) const {
    const auto row =
        std::ranges::find_if(rows_, [&key](const Row& each) { return each.episode.key == key; });
    return row == rows_.end() ? -1 : static_cast<int>(row - rows_.begin());
}

QString UpNextView::fileOf(const UpNextEpisode& episode) const {
    const auto file = std::ranges::find_if(
        episode.files, [this](const QString& path) { return on_disk_.value(path, true); });
    return file == episode.files.end() ? QString() : *file;
}

UpNextView::Row UpNextView::rowOf(UpNextEpisode episode) const {
    Row row;
    row.task = downloads_.activeTaskFor(episode.key.slug, episode.key.number);
    const bool there = !fileOf(episode).isEmpty();
    const bool lost = !there && !row.task && !episode.files.isEmpty();
    const bool started = episode.state != WatchState::Watched && episode.positionMs > 0;
    const auto left = (episode.durationMs - episode.positionMs) / 1000;
    if (there) {
        row.action = kPlay;
        row.detail =
            !started
                ? joined(
                      {episode.state == WatchState::Watched ? QStringLiteral("Visto") : QString(),
                       episode.durationMs > 0 ? display::duration(episode.durationMs) : QString()})
            : left > 0 ? display::remainingPhrase(left, true)
                       : display::clock(episode.positionMs);
    } else if (row.task) {
        row.action = downloadAction(*row.task);
        row.detail = downloadText(*row.task);
        row.problem = row.task->state == TaskState::Failed;
    } else {
        row.action = kDownload;
        const auto why = lost ? library_.absence(episode.files.first()) : library::FileState::Here;
        row.detail = library::isAway(why) ? display::withoutPeriod(display::absence(why))
                     : lost ? display::withoutPeriod(display::absence(library::FileState::Lost))
                            : QStringLiteral("Sin descargar");
        row.problem = lost;
    }
    if (row.task && !there) {
        row.progress = downloads::downloadedShare(*row.task);
    } else if (started && episode.durationMs > 0) {
        row.progress = std::min(1.0, static_cast<double>(episode.positionMs) /
                                         static_cast<double>(episode.durationMs));
    }
    row.actionText = actionText(row.action, lost, requests_.later());
    if (!episode.single) {
        row.label = joined({display::episode(episode.key.number), episode.episodeTitle});
    } else if (episode.film) {
        row.label = QStringLiteral("Película");
    }
    row.caption =
        joined({episode.single ? row.label : display::shortEpisode(episode.key.number),
                there && started && left > 0 ? display::remainingPhrase(left) : row.detail});
    row.episode = std::move(episode);
    return row;
}

QList<int> UpNextView::changedRoles(const Row& before, const Row& now) {
    QList<int> roles;
    const auto differs = [&roles](bool different, int role) {
        if (different) {
            roles.append(role);
        }
    };
    differs(before.episode.title != now.episode.title, TitleRole);
    differs(before.label != now.label, LabelRole);
    differs(before.detail != now.detail, DetailRole);
    differs(before.caption != now.caption, CaptionRole);
    differs(before.episode.imageUrl != now.episode.imageUrl ||
                before.episode.posterUrl != now.episode.posterUrl,
            StillRole);
    differs(before.progress != now.progress, ProgressRole);
    differs(before.problem != now.problem, ProblemRole);
    differs(before.action != now.action, ActionRole);
    differs(before.actionText != now.actionText, ActionTextRole);
    return roles;
}

void UpNextView::show(int row, UpNextEpisode episode) {
    auto now = rowOf(std::move(episode));
    const auto roles = changedRoles(rows_.at(row), now);
    rows_[row] = std::move(now);
    if (!roles.isEmpty()) {
        emit dataChanged(index(row), index(row), roles);
    }
}

void UpNextView::reload() {
    changed_.clear();
    auto episodes = library_.repository().upNext().episodes();
    if (!episodes) {
        qWarning("playlist: %s", qPrintable(episodes.error().message));
        return; // what is on view stays
    }
    QList<Row> next;
    next.reserve(episodes->size());
    for (auto& episode : *episodes) {
        next.append(rowOf(std::move(episode)));
    }
    const auto before = rows_.size();
    RowReconcile::apply(
        *this, rows_, next, [](const Row& row) { return row.episode.key; }, &changedRoles);
    // What no role says (another copy of the file) changes too.
    rows_ = std::move(next);
    if (rows_.size() != before) {
        emit countChanged();
    }
    summarize();
    lookAtFiles(false);
}

void UpNextView::applyChanges() {
    change_timer_.stop();
    for (const auto& slug : std::exchange(changed_, {})) {
        auto episodes = library_.repository().upNext().episodesOf(slug);
        if (!episodes) {
            qWarning("playlist: %s", qPrintable(episodes.error().message));
            continue;
        }
        QList<int> own;
        for (int row = 0; row < rows_.size(); ++row) {
            if (rows_.at(row).episode.key.slug == slug) {
                own.append(row);
            }
        }
        const bool same = std::ranges::equal(
            own, *episodes, {}, [this](int row) { return rows_.at(row).episode.key; },
            &UpNextEpisode::key);
        if (!same) {
            reload(); // with whatever else changed
            return;
        }
        for (qsizetype i = 0; i < own.size(); ++i) {
            show(own.at(i), std::move((*episodes)[i]));
        }
    }
    summarize();
    lookAtFiles(false);
}

void UpNextView::taskChanged(qint64 id) {
    const auto task = downloads_.task(id);
    const int row = task ? find({.slug = task->slug, .number = task->number}) : -1;
    if (row >= 0) {
        show(row, rows_.at(row).episode);
        summarize();
    }
}

void UpNextView::summarize() {
    Summary now;
    qint64 left = 0;
    bool estimated = false;
    bool downloading = false;
    bool lost = !rows_.isEmpty();
    for (const auto& row : std::as_const(rows_)) {
        const auto& episode = row.episode;
        auto length = episode.durationMs;
        if (length <= 0) {
            estimated = true;
            length = episode.usualMs > 0 ? episode.usualMs : episode.film ? kFilmMs : kEpisodeMs;
        }
        left += episode.state == WatchState::Watched
                    ? length
                    : std::max<qint64>(0, length - episode.positionMs);
        if (now.poster.isEmpty() || (!now.playable && row.action == kPlay)) {
            now.poster = episode.posterUrl;
        }
        now.playable = now.playable || row.action == kPlay;
        now.missing += row.action == kDownload ? 1 : 0;
        downloading = downloading ||
                      (row.task && row.task->inQueue() && row.task->state != TaskState::Failed);
        lost = lost && row.action == kDownload && row.problem;
    }
    if (left > 0) {
        constexpr qint64 hour = 3'600'000;
        // An estimate of many hours has no minutes.
        if (estimated && left >= 10 * hour) {
            left = (left + hour / 2) / hour * hour;
        }
        now.total = display::remainingPhrase(left / 1000, true);
        if (estimated) {
            now.total.insert(now.total.indexOf(u' ') + 1, QStringLiteral("≈ "));
        }
    }
    if (!now.playable && !rows_.isEmpty()) {
        now.blocked = lost          ? QStringLiteral("Los archivos no están")
                      : downloading ? QStringLiteral("Aún se están descargando")
                                    : QStringLiteral("Ningún episodio está descargado");
    }
    if (now != summary_) {
        summary_ = now;
        emit summaryChanged();
    }
}

void UpNextView::lookAtFiles(bool all) {
    if (looking_) {
        look_again_ = true;
        return;
    }
    QStringList paths;
    for (const auto& row : std::as_const(rows_)) {
        for (const auto& path : row.episode.files) {
            if (all || !on_disk_.value(path, false)) {
                paths.append(path);
            }
        }
    }
    if (paths.isEmpty()) {
        return;
    }
    looking_ = true;
    // A disk that sleeps, or is not there, takes seconds to answer.
    util::inPool(
        this,
        [paths, stateOf = library_.asker()] {
            QHash<QString, bool> seen;
            for (const auto& path : paths) {
                seen.insert(path, library::isThere(stateOf(path)));
            }
            return seen;
        },
        [this](const QHash<QString, bool>& seen) {
            looking_ = false;
            on_disk_.insert(seen);
            for (int row = 0; row < rows_.size(); ++row) {
                show(row, rows_.at(row).episode);
            }
            summarize();
            if (std::exchange(look_again_, false)) {
                lookAtFiles(true);
            }
        });
}

int UpNextView::rowOf(const QString& slug, double number) const {
    return find({.slug = slug, .number = number});
}

bool UpNextView::report(const storage::Stored<void>& result) {
    if (!result) {
        qWarning("playlist: %s", qPrintable(result.error().message));
        emit message(QStringLiteral("No se pudo guardar la lista de reproducción"), true);
        reload(); // as it is
    }
    return result.has_value();
}

// What was done to `key`, said by its number, or alone for a film.
QString UpNextView::named(const EpisodeKey& key, const QString& alone, const QString& after) const {
    const int row = find(key);
    return row < 0 || rows_.at(row).episode.single ? alone : display::episode(key.number) + after;
}

void UpNextView::put(const QString& slug, const QList<double>& numbers, UpNext::Place place) {
    if (numbers.isEmpty()) {
        return;
    }
    auto& list = library_.repository().upNext();
    const auto backup = list.backUp(slug, numbers);
    if (!backup) {
        report(std::unexpected(backup.error()));
        return;
    }
    const auto added =
        library_.change(slug, [&] { return library_.addToPlaylist(slug, numbers, place); });
    if (!added) {
        report(std::unexpected(added.error()));
        return;
    }
    // The ones that were there move, and the rest of the list stays.
    int first_place = 0;
    for (const auto number : numbers) {
        if (const int from = find({.slug = slug, .number = number}); from >= 0) {
            moveRow(from, place == UpNext::Place::First ? first_place++ : rowCount() - 1);
        }
    }
    applyChanges();
    // A work that came into the library with them goes back to where it was.
    undo_ = [this, &list, slug, numbers, added = *added, backup = *backup] {
        bool any = false;
        for (const auto number : numbers) {
            const EpisodeKey key{.slug = slug, .number = number};
            if (backup.chosen.contains(key)) {
                continue;
            }
            const auto gone = list.remove(key);
            if (!report(gone.transform([](const auto&) {}))) {
                return;
            }
            any = any || !gone->empty();
        }
        const auto moved = moveBack(backup);
        if (!moved) {
            return;
        }
        const auto undone = library_.undo(added);
        if (!report(undone.transform([](bool) {}))) {
            return;
        }
        reload();
        if (!any && !*moved && !*undone) {
            emit undoDeclined();
        }
    };
    const bool first = place == UpNext::Place::First;
    if (numbers.size() > 1) {
        emit undoable(display::episodes(static_cast<int>(numbers.size())) +
                      (first ? QStringLiteral(" se reproducirán a continuación")
                             : QStringLiteral(" añadidos a la lista de reproducción")));
        return;
    }
    const EpisodeKey key{.slug = slug, .number = numbers.first()};
    emit undoable(first ? named(key, QStringLiteral("Se reproducirá a continuación"),
                                QStringLiteral(" se reproducirá a continuación"))
                        : named(key, QStringLiteral("Añadido a la lista de reproducción"),
                                QStringLiteral(" añadido a la lista de reproducción")));
}

void UpNextView::playNext(const QString& slug, const QList<double>& numbers) {
    put(slug, numbers, UpNext::Place::First);
}

void UpNextView::append(const QString& slug, const QList<double>& numbers) {
    put(slug, numbers, UpNext::Place::Last);
}

void UpNextView::moveRow(int from, int to) {
    if (from == to) {
        return;
    }
    beginMoveRows({}, from, from, {}, to > from ? to + 1 : to);
    rows_.move(from, to);
    endMoveRows();
}

void UpNextView::move(int from, int to) {
    if (from < 0 || from >= rows_.size() || to < 0 || to >= rows_.size() || from == to) {
        return;
    }
    auto& list = library_.repository().upNext();
    const auto key = rows_.at(from).episode.key;
    const auto backup = list.backUp(key.slug, {key.number});
    if (!backup) {
        report(std::unexpected(backup.error()));
        return;
    }
    // The one it goes before, once it has left its place.
    const int next = to > from ? to + 1 : to;
    if (report(list.move(key, next < rows_.size() ? std::optional(rows_.at(next).episode.key)
                                                  : std::nullopt))) {
        moveRow(from, to);
        summarize();
        undo_ = [this, backup = *backup] {
            const auto moved = moveBack(backup);
            if (!moved) {
                return;
            }
            reload();
            if (!*moved) {
                emit undoDeclined();
            }
        };
        emit quietlyUndoable(named(key, QStringLiteral("Movido en la lista de reproducción"),
                                   QStringLiteral(" movido en la lista de reproducción")));
    }
}

std::optional<bool> UpNextView::moveBack(library::UpNextBackup backup) {
    auto& list = library_.repository().upNext();
    for (const auto& key : QSet(backup.chosen)) {
        const auto there = list.backUp(key.slug, {key.number});
        if (!report(there.transform([](const auto&) {}))) {
            return std::nullopt;
        }
        if (there->empty()) {
            backup.chosen.remove(key);
        }
    }
    if (!report(list.restore(backup))) {
        return std::nullopt;
    }
    return !backup.empty();
}

void UpNextView::taken(const storage::Stored<library::UpNextBackup>& backup, const QString& text) {
    if (!backup) {
        report(std::unexpected(backup.error()));
        return;
    }
    reload();
    if (backup->empty()) {
        return;
    }
    undo_ = [this, backup = *backup] {
        if (report(library_.repository().upNext().restore(backup))) {
            reload();
        }
    };
    emit undoable(text);
}

void UpNextView::remove(int row) {
    if (row >= 0 && row < rows_.size()) {
        const auto key = rows_.at(row).episode.key;
        removeEpisode(key.slug, key.number);
    }
}

void UpNextView::removeEpisode(const QString& slug, double number) {
    const EpisodeKey key{.slug = slug, .number = number};
    const auto text = named(key, QStringLiteral("Quitado de la lista de reproducción"),
                            QStringLiteral(" quitado de la lista de reproducción"));
    taken(library_.repository().upNext().remove(key), text);
}

void UpNextView::clear() {
    taken(library_.repository().upNext().clear(), QStringLiteral("Lista de reproducción vaciada"));
}

void UpNextView::undo() {
    if (const auto undo = std::exchange(undo_, {})) {
        undo();
    }
}

void UpNextView::play() {
    playRows(0, true);
}

void UpNextView::playFrom(int row) {
    if (row >= 0 && row < rows_.size()) {
        playRows(row, false);
    }
}

// From `first`, or from the next one that can be played (`skipping`), with all that can after it.
void UpNextView::playRows(int first, bool skipping) {
    if (first >= rows_.size()) {
        return;
    }
    QStringList files;
    for (const auto& row : std::as_const(rows_)) {
        files += row.episode.files;
    }
    library_.ask({.who = &player_, // AnimeView::play
                  .what = QStringLiteral("play"),
                  .paths = {.files = files},
                  .stands = [self = QPointer(this)] { return !self.isNull(); },
                  .act =
                      [this, from = rows_.at(first).episode.key, skipping] {
                          // It may have been moved, or have left the list.
                          const auto row = skipping ? 0 : find(from);
                          if (row >= 0 && row < rows_.size()) {
                              playNow(row, skipping);
                          }
                      },
                  .asked = true});
}

void UpNextView::playNow(int first, bool skipping) {
    applyChanges(); // the minute each one was left at, as it is now
    std::optional<playback::PlayRequest> request;
    QList<playback::PlaylistItem> then;
    QSet<QString> playing;                  // files
    std::optional<library::FileState> gone; // the first one that is not there
    for (auto row = first; row < rows_.size(); ++row) {
        const auto& episode = rows_.at(row).episode;
        // The disk says it, not what was seen of it.
        const auto file = std::ranges::find_if(episode.files, [&](const QString& path) {
            const auto state = library_.stateOf(path);
            if (!gone && !library::isThere(state)) {
                gone = state;
            }
            return library::isThere(state);
        });
        if (file == episode.files.end()) {
            if (!request && !skipping) {
                break;
            }
            continue;
        }
        playing.insert(playback::fileKey(*file));
        const auto start = episode.state == WatchState::Watched ? 0 : episode.positionMs;
        if (request) {
            then.append({.slug = episode.key.slug,
                         .number = episode.key.number,
                         .filePath = *file,
                         .title = playerTitle(episode),
                         .startMs = start,
                         .notice = noticeTitle(episode)});
        } else {
            request = {.slug = episode.key.slug,
                       .number = episode.key.number,
                       .filePath = *file,
                       .title = playerTitle(episode),
                       .startMs = start};
        }
    }
    // One before it in a file that plays is watched with it.
    for (auto row = 0; row < first; ++row) {
        const auto& episode = rows_.at(row).episode;
        if (const auto file = std::ranges::find_if(
                episode.files,
                [&](const QString& path) { return playing.contains(playback::fileKey(path)); });
            file != episode.files.end()) {
            then.append(
                {.slug = episode.key.slug, .number = episode.key.number, .filePath = *file});
        }
    }
    lookAtFiles(true);
    if (!request) {
        emit message(display::absence(gone.value_or(library::FileState::Deleted)), true);
        return;
    }
    request->then = std::move(then);
    if (const auto started = player_.play(*request); !started) {
        emit message(display::storageError(started.error()), true);
        return;
    }
    // One saved for later starts here.
    if (const auto followed = library_.follow(request->slug); !followed) {
        qWarning("playlist: %s", qPrintable(followed.error().message));
    }
}

void UpNextView::act(int row) {
    if (row < 0 || row >= rows_.size()) {
        return;
    }
    const auto [episode, task, action] =
        std::tuple(rows_.at(row).episode, rows_.at(row).task, rows_.at(row).action);
    if (action == kPlay) {
        playFrom(row);
    } else if (action == kDownload || action == u"start") {
        requests_.ask({askedOf(episode, {episode.key.number})});
    } else if (!task) {
        return;
    } else if (action == u"retry") {
        downloads_.retry(task->id);
    } else if (action == u"resume") {
        downloads_.resume(task->id);
    } else if (action == u"pause") {
        downloads_.pause(task->id);
    }
}

DownloadRequests::Work UpNextView::askedOf(const UpNextEpisode& episode,
                                           const QList<double>& numbers) {
    const auto slug = episode.key.slug;
    return {.slug = slug,
            .title = episode.title,
            .numbers = numbers,
            .single = episode.single,
            .join = [this, slug, numbers]() -> storage::Stored<void> {
                // A file that is not there any more is not the episode's: the new one will be.
                for (const auto number : numbers) {
                    const int row = find({.slug = slug, .number = number});
                    if (row < 0 || rows_.at(row).episode.files.isEmpty()) {
                        continue;
                    }
                    bool gone = true;
                    for (const auto& path : rows_.at(row).episode.files) {
                        on_disk_.remove(path);
                        // Any other may be back, with its disk.
                        gone = gone && library_.stateOf(path) == library::FileState::Deleted;
                    }
                    if (!gone) {
                        continue;
                    }
                    if (auto cleared = library_.repository().clearEpisodeFile(slug, number);
                        !cleared) {
                        return cleared;
                    }
                    library_.announce(slug);
                }
                return library_.follow(slug);
            }};
}

void UpNextView::downloadMissing() {
    QList<DownloadRequests::Work> works;
    for (const auto& row : std::as_const(rows_)) {
        if (row.action != kDownload) {
            continue;
        }
        const auto work =
            std::ranges::find(works, row.episode.key.slug, &DownloadRequests::Work::slug);
        if (work == works.end()) {
            works.append(askedOf(row.episode, {row.episode.key.number}));
        } else {
            *work = askedOf(row.episode, work->numbers + QList{row.episode.key.number});
        }
    }
    requests_.ask(works);
}

int UpNextView::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant UpNextView::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rows_.size()) {
        return {};
    }
    const auto& row = rows_.at(index.row());
    switch (role) {
    case SlugRole:
        return row.episode.key.slug;
    case NumberRole:
        return row.episode.key.number;
    case TitleRole:
    case Qt::DisplayRole:
        return row.episode.title;
    case LabelRole:
        return row.label;
    case DetailRole:
        return row.detail;
    case CaptionRole:
        return row.caption;
    case StillRole:
        return row.episode.imageUrl.isEmpty() ? row.episode.posterUrl : row.episode.imageUrl;
    case ProgressRole:
        return row.progress;
    case ProblemRole:
        return row.problem;
    case ActionRole:
        return row.action;
    case ActionTextRole:
        return row.actionText;
    default:
        return {};
    }
}

QHash<int, QByteArray> UpNextView::roleNames() const {
    static const QHash<int, QByteArray> kRoles{
        {SlugRole, "slug"},      {NumberRole, "number"},         {TitleRole, "title"},
        {LabelRole, "label"},    {DetailRole, "detail"},         {CaptionRole, "caption"},
        {StillRole, "stillUrl"}, {ProgressRole, "progress"},     {ProblemRole, "problem"},
        {ActionRole, "action"},  {ActionTextRole, "actionText"},
    };
    return kRoles;
}

} // namespace animehub::app
