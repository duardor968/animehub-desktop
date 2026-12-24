#include "keep_ahead.h"

#include "platform/file_use.h"
#include "util/file_names.h"

#include <QFileInfo>
#include <QStorageInfo>

#include <algorithm>
#include <utility>

namespace animehub::downloads {
namespace {

using library::EpisodeRecord;
using library::Stored;
using library::WatchState;

constexpr auto kBin = "bin";
constexpr auto kSkip = "skip";
constexpr auto kKeep = "keep";
// What a transfer needs beside its bytes (DownloadManager keeps the same margin).
constexpr qint64 kSpaceMargin = 256LL * 1024 * 1024;

QString prefixOf(const char* kind) {
    return QStringLiteral("keep_ahead.%1/").arg(QLatin1StringView(kind));
}

QString nameOf(const char* kind, const QString& slug, double number) {
    return prefixOf(kind) + slug + u'/' + library::formatEpisodeNumber(number);
}

// The room left where `directory` is or will be; none when nobody can say.
qint64 roomAt(const QString& directory) {
    QFileInfo place(directory);
    while (!place.exists() && place.absolutePath() != place.absoluteFilePath()) {
        place.setFile(place.absolutePath());
    }
    const QStorageInfo storage(place.absoluteFilePath());
    return storage.isValid() ? storage.bytesAvailable() : 0;
}

bool watched(const EpisodeRecord& episode) {
    return episode.state == WatchState::Watched;
}

const EpisodeRecord* find(const QList<EpisodeRecord>& episodes, double number) {
    const auto it = std::ranges::find(episodes, number, &EpisodeRecord::number);
    return it == episodes.end() ? nullptr : &*it;
}

} // namespace

KeepAhead::KeepAhead(Services services, QObject* parent)
    : QObject(parent), services_(std::move(services)) {
    if (!services_.inUse) {
        services_.inUse = platform::isFileInUse;
    }
    if (!services_.freeSpace) {
        services_.freeSpace = roomAt;
    }
    // Every change of an event together, and never from inside the call that made it.
    timer_.setSingleShot(true);
    timer_.setInterval(0);
    connect(&timer_, &QTimer::timeout, this, [this] {
        for (const auto& slug : std::exchange(due_, {})) {
            look(slug);
        }
    });
}

void KeepAhead::start(bool acts) {
    acts_ = acts;
    auto& database = services_.database;
    auto rules = database.run(
        QStringLiteral("SELECT slug, keep_ahead FROM anime WHERE in_library = 1 AND keep_ahead > "
                       "0"));
    if (!rules) {
        qWarning("keep ahead: %s", qPrintable(rules.error().message));
        return;
    }
    while (rules->next()) {
        works_[rules->value(0).toString()].rule.episodes =
            std::min(rules->value(1).toInt(), kMostEpisodes);
    }
    rules->finish();
    auto said = database.run(
        QStringLiteral("SELECT name FROM maintenance WHERE name LIKE 'keep\\_ahead.%' ESCAPE "
                       "'\\'"));
    if (!said) {
        // What the person refused cannot be told from the rest: nothing is done on its own.
        qWarning("keep ahead: %s", qPrintable(said.error().message));
        acts_ = false;
        return;
    }
    while (said->next()) {
        const auto name = said->value(0).toString();
        if (const auto bin = prefixOf(kBin); name.startsWith(bin)) {
            if (const auto work = works_.find(name.sliced(bin.size())); work != works_.end()) {
                work->rule.binWatched = true;
            }
            continue;
        }
        for (const auto* kind : {kSkip, kKeep}) {
            const auto prefix = prefixOf(kind);
            const auto number = name.lastIndexOf(u'/') + 1;
            if (!name.startsWith(prefix) || number <= prefix.size()) {
                continue;
            }
            const auto work = works_.find(name.sliced(prefix.size(), number - 1 - prefix.size()));
            if (work != works_.end()) {
                (kind == kSkip ? work->skipped : work->kept).insert(name.sliced(number).toDouble());
            }
        }
    }
    said->finish();
    if (!acts_) {
        return;
    }
    for (auto work = works_.begin(); work != works_.end(); ++work) {
        if (const auto episodes = services_.library.repository().episodes(work.key())) {
            snapshot(*work, *episodes);
        }
    }
    connect(&services_.library, &library::LibraryService::animeChanged, this, &KeepAhead::later);
    connect(&services_.downloads, &DownloadManager::dismissed, this,
            [this](const QString& slug, const QList<double>& numbers) {
                const auto work = works_.find(slug);
                if (work == works_.end()) {
                    return;
                }
                for (const auto number : numbers) {
                    work->skipped.insert(number);
                    remember(kSkip, slug, number);
                }
            });
    // Asked for again, by hand or undoing its removal.
    connect(&services_.downloads, &DownloadManager::taskAdded, this, [this](qint64 id) {
        const auto task = services_.downloads.task(id);
        const auto work = task ? works_.find(task->slug) : works_.end();
        if (work != works_.end() && work->skipped.remove(task->number)) {
            forget(kSkip, task->slug, task->number);
        }
    });
    connect(&services_.downloads, &DownloadManager::taskCompleted, this, [this](qint64 id) {
        const auto task = services_.downloads.task(id);
        const auto work = task ? works_.find(task->slug) : works_.end();
        if (work != works_.end() && task->origin == TaskOrigin::Automatic) {
            work->arrived.insert(task->number);
        }
    });
}

KeepAheadRule KeepAhead::rule(const QString& slug) const {
    return works_.value(slug).rule;
}

Stored<void> KeepAhead::setRule(const QString& slug, KeepAheadRule rule) {
    rule.episodes = std::clamp(rule.episodes, 0, kMostEpisodes);
    rule.binWatched = rule.binWatched && rule.episodes > 0;
    const auto before = this->rule(slug);
    if (rule == before) {
        return {};
    }
    auto& database = services_.database;
    auto saved = database.transaction([&]() -> Stored<void> {
        auto updated = database.run(
            QStringLiteral("UPDATE anime SET keep_ahead = ? WHERE slug = ? AND in_library = 1"),
            {rule.episodes, slug});
        if (!updated) {
            return std::unexpected(updated.error());
        }
        if (updated->numRowsAffected() == 0) {
            return std::unexpected(
                storage::StorageError{QStringLiteral("unknown personal anime %1").arg(slug)});
        }
        if (before.episodes == 0 || rule.episodes == 0) {
            if (auto forgotten = forgetWork(slug); !forgotten) {
                return forgotten;
            }
        }
        auto bin = rule.binWatched
                       ? database.run(QStringLiteral("INSERT OR REPLACE INTO maintenance(name, "
                                                     "done_at) VALUES (?, ?)"),
                                      {prefixOf(kBin) + slug, storage::nowMs()})
                       : database.run(QStringLiteral("DELETE FROM maintenance WHERE name = ?"),
                                      {prefixOf(kBin) + slug});
        if (!bin) {
            return std::unexpected(bin.error());
        }
        return {};
    });
    if (!saved) {
        return saved;
    }
    if (rule.episodes == 0) {
        works_.remove(slug);
    } else {
        if (before.episodes == 0) {
            Work work;
            if (const auto episodes = services_.library.repository().episodes(slug)) {
                snapshot(work, *episodes);
            }
            works_.insert(slug, work);
        }
        auto& work = works_[slug];
        work.rule = rule;
        work.wanted = work.wanted || rule.episodes > before.episodes;
        later(slug);
    }
    emit ruleChanged(slug);
    return {};
}

Stored<int> KeepAhead::bringBack(const BinnedEpisodes& binned) {
    if (const auto work = works_.find(binned.slug); work != works_.end()) {
        for (const auto& file : binned.files) {
            work->kept.insert(file.number);
            remember(kKeep, binned.slug, file.number);
            work->binned.removeIf([&file](const library::TrashedFile& known) {
                return known.trashPath == file.trashPath;
            });
        }
    }
    return services_.library.restore(binned.slug, binned.files);
}

void KeepAhead::later(const QString& slug) {
    if (acts_ && works_.contains(slug)) {
        due_.insert(slug);
        timer_.start();
    }
}

void KeepAhead::snapshot(Work& work, const Episodes& episodes) const {
    work.onDisk.clear();
    work.watched.clear();
    work.known = static_cast<int>(episodes.size());
    for (const auto& episode : episodes) {
        if (!episode.filePath.isEmpty()) {
            work.onDisk.insert(episode.number);
        }
        if (watched(episode)) {
            work.watched.insert(episode.number);
        }
    }
}

void KeepAhead::learn(const QString& slug, Work& work, const Episodes& episodes) {
    for (const auto number : std::as_const(work.onDisk)) {
        const auto* episode = find(episodes, number);
        const bool gone = !episode || episode->filePath.isEmpty();
        // Deleting what is watched is tidying up; deleting the rest is not wanting it.
        if (gone && !(episode && watched(*episode))) {
            work.skipped.insert(number);
            remember(kSkip, slug, number);
        }
    }
    for (const auto& episode : episodes) {
        const auto number = episode.number;
        if (!episode.filePath.isEmpty() && !work.onDisk.contains(number)) {
            if (work.skipped.remove(number)) {
                forget(kSkip, slug, number);
            }
            // The person brought it back, or downloaded it again, having watched it already.
            if (watched(episode) && !work.arrived.contains(number)) {
                work.kept.insert(number);
                remember(kKeep, slug, number);
            }
        }
        if (!watched(episode) && work.kept.remove(number)) {
            forget(kKeep, slug, number);
        }
    }
    work.arrived.clear();
}

void KeepAhead::look(const QString& slug) {
    const auto found = works_.find(slug);
    if (found == works_.end()) {
        return;
    }
    auto& work = *found;
    auto row = services_.database.run(
        QStringLiteral("SELECT title, in_library, keep_ahead, audio, watch_later FROM anime WHERE "
                       "slug = ?"),
        {slug});
    if (!row) {
        qWarning("keep ahead: %s", qPrintable(row.error().message));
        return;
    }
    const bool known = row->next();
    const auto title = row->value(0).toString();
    const bool still_asked = known && row->value(1).toBool() && row->value(2).toInt() > 0;
    const auto audio = row->value(3).isNull()               ? services_.settings().audio
                       : row->value(3).toString() == u"DUB" ? api::Audio::Dub
                                                            : api::Audio::Sub;
    const bool for_later = row->value(4).toBool();
    row->finish();
    if (!still_asked) {
        // Out of the library, a work starts over.
        works_.erase(found);
        if (const auto forgotten = forgetWork(slug); !forgotten) {
            qWarning("keep ahead: %s", qPrintable(forgotten.error().message));
        }
        emit ruleChanged(slug);
        return;
    }
    auto episodes = services_.library.repository().episodes(slug);
    if (!episodes) {
        qWarning("keep ahead: %s", qPrintable(episodes.error().message));
        return;
    }
    learn(slug, work, *episodes);

    // No longer watched, what went to the bin comes back from it: a mark undone, or the work
    // started over.
    QList<library::TrashedFile> back;
    work.binned.removeIf([&](const library::TrashedFile& file) {
        const auto* episode = find(*episodes, file.number);
        if (episode && watched(*episode)) {
            return false;
        }
        back.append(file);
        return true;
    });
    if (!back.isEmpty()) {
        if (const auto restored = services_.library.restore(slug, back); !restored) {
            qWarning("keep ahead: %s", qPrintable(restored.error().message));
        }
        if (auto reread = services_.library.repository().episodes(slug)) {
            episodes = std::move(reread);
        }
    }

    const auto before = std::exchange(work.watched, {});
    const auto known_before = work.known;
    snapshot(work, *episodes);
    const bool moved = work.watched != before || work.known > known_before;
    const bool finished = !(QSet<double>(work.watched) - before).isEmpty();
    if (!for_later && (moved || work.wanted)) {
        fill(slug, title, audio, work, *episodes);
    }
    if (finished && work.rule.binWatched) {
        bin(slug, title, *episodes);
    }
}

void KeepAhead::fill(const QString& slug, const QString& title, api::Audio audio, Work& work,
                     const Episodes& episodes) {
    auto& downloads = services_.downloads;
    // From the episode "Continuar" plays.
    const auto entry = services_.library.repository().entry(slug);
    if (!entry) {
        qWarning("keep ahead: %s", qPrintable(entry.error().message));
        work.wanted = true;
        return;
    }
    const auto from = *entry ? (*entry)->resumeNumber : std::nullopt;
    const auto tasks = downloads.tasks();
    // Another try once there is room: it would only pile up failed downloads.
    const bool full = std::ranges::any_of(tasks, [](const Task& task) {
        return task.state == TaskState::Failed && task.issue == TaskIssue::NoSpace;
    });
    const auto on_its_way = [&](double number) {
        return downloads.activeTaskFor(slug, number) ||
               std::ranges::any_of(tasks, [&](const Task& task) {
                   return task.slug == slug && task.number == number &&
                          downloads.recordPending(task.id);
               });
    };
    int held = 0;
    qint64 largest = 0;
    QList<double> missing;
    for (const auto& episode : episodes) {
        largest = std::max(largest, episode.fileSize);
        if (watched(episode) || !from || episode.number < *from ||
            held + missing.size() >= work.rule.episodes) {
            continue;
        }
        if (!episode.filePath.isEmpty() || on_its_way(episode.number)) {
            ++held;
        } else if (!work.skipped.contains(episode.number)) {
            missing.append(episode.number);
        }
    }
    auto settings = services_.settings();
    settings.audio = audio;
    if (!missing.isEmpty()) {
        // A MEGA file takes twice its size until it is checked.
        const auto room = full ? 0 : services_.freeSpace(settings.directory) - kSpaceMargin;
        while (!missing.isEmpty() && room < largest * (missing.size() + 1)) {
            missing.removeLast();
        }
        if (missing.isEmpty() || full) {
            work.wanted = true; // at the next look
            return;
        }
        if (const auto queued =
                downloads.enqueueMany(slug, missing, title, TaskOrigin::Automatic, {}, settings);
            !queued) {
            qWarning("keep ahead: %s", qPrintable(queued.error()));
            work.wanted = true;
            return;
        }
    }
    work.wanted = false;
}

void KeepAhead::bin(const QString& slug, const QString& title, const Episodes& episodes) {
    auto playlist =
        services_.database.run(QStringLiteral("SELECT number FROM up_next WHERE slug = ?"), {slug});
    if (!playlist) {
        qWarning("keep ahead: %s", qPrintable(playlist.error().message));
        return;
    }
    QSet<double> staying = works_.value(slug).kept;
    while (playlist->next()) {
        staying.insert(playlist->value(0).toDouble());
    }
    playlist->finish();
    // The last one watched, by when and by number: it may be opened again.
    const EpisodeRecord* latest = nullptr;
    for (const auto& episode : episodes) {
        if (!watched(episode)) {
            continue;
        }
        if (!latest || episode.stateAt >= latest->stateAt) {
            latest = &episode;
        }
    }
    for (const auto& episode : episodes) {
        if (watched(episode) && latest && episode.number > latest->number) {
            staying.insert(episode.number);
        }
    }
    if (latest) {
        staying.insert(latest->number);
    }
    const auto directory = services_.settings().directory;
    QList<double> going;
    for (const auto& episode : episodes) {
        if (watched(episode) && !episode.filePath.isEmpty() && !staying.contains(episode.number) &&
            mayGo(slug, episode, directory)) {
            going.append(episode.number);
        }
    }
    if (going.isEmpty()) {
        return;
    }
    const auto trashed = services_.library.trashFiles(slug, going);
    if (!trashed) {
        qWarning("keep ahead: %s", qPrintable(trashed.error().message));
        return;
    }
    const auto work = works_.find(slug);
    if (work == works_.end() || trashed->count == 0) {
        return;
    }
    BinnedEpisodes binned{
        .slug = slug, .title = title, .count = trashed->count, .bytes = trashed->bytes};
    for (const auto& file : trashed->files) {
        if (!file.trashPath.isEmpty()) {
            binned.files.append(file);
        }
    }
    work->binned.append(binned.files);
    emit this->binned(binned);
}

bool KeepAhead::mayGo(const QString& slug, const EpisodeRecord& episode,
                      const QString& directory) const {
    if (directory.isEmpty() || services_.downloads.activeTaskFor(slug, episode.number)) {
        return false;
    }
    const auto& repository = services_.library.repository();
    const auto files = repository.episodeLocations(slug, episode.number);
    return files && !files->isEmpty() &&
           std::ranges::all_of(*files, [&](const library::EpisodeLocation& file) {
               const auto holds = repository.episodeFileMappings(file.path);
               return util::isInside(file.path, directory) && QFileInfo(file.path).isFile() &&
                      holds && holds->size() == 1 && !services_.inUse(file.path);
           });
}

void KeepAhead::remember(const char* kind, const QString& slug, double number) {
    if (const auto saved = services_.database.run(
            QStringLiteral("INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, ?)"),
            {nameOf(kind, slug, number), storage::nowMs()});
        !saved) {
        qWarning("keep ahead: %s", qPrintable(saved.error().message));
    }
}

void KeepAhead::forget(const char* kind, const QString& slug, double number) {
    if (const auto gone = services_.database.run(
            QStringLiteral("DELETE FROM maintenance WHERE name = ?"), {nameOf(kind, slug, number)});
        !gone) {
        qWarning("keep ahead: %s", qPrintable(gone.error().message));
    }
}

Stored<void> KeepAhead::forgetWork(const QString& slug) {
    for (const auto* kind : {kBin, kSkip, kKeep}) {
        const auto name = prefixOf(kind) + slug;
        const auto gone = services_.database.run(
            QStringLiteral("DELETE FROM maintenance WHERE name = ? OR substr(name, 1, ?) = ?"),
            {name, name.size() + 1, name + u'/'});
        if (!gone) {
            return std::unexpected(gone.error());
        }
    }
    return {};
}

} // namespace animehub::downloads
