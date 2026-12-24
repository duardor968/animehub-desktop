#include "keep_ahead.h"

#include "leftovers.h"
#include "platform/file_use.h"
#include "util/file_names.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStorageInfo>

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <utility>

namespace animehub::downloads {
using namespace Qt::StringLiterals;

namespace {

using library::EpisodeRecord;
using library::Stored;
using library::WatchState;

constexpr auto kBin = "bin";
constexpr auto kSkip = "skip";
constexpr auto kKeep = "keep";
constexpr auto kAway = "away";
constexpr auto kBinned = "binned";
// What a transfer needs beside its bytes (DownloadManager keeps the same margin).
constexpr qint64 kSpaceMargin = 256LL * 1024 * 1024;

QString prefixOf(const char* kind) {
    return QStringLiteral("keep_ahead.%1/").arg(QLatin1StringView(kind));
}

QString nameOf(const char* kind, const QString& slug, double number) {
    return prefixOf(kind) + slug + u'/' + library::formatEpisodeNumber(number);
}

QString toJson(const BinnedEpisodes& binned) {
    QJsonArray files;
    for (const auto& file : binned.files) {
        files.append(QJsonObject{{u"number"_s, file.number},
                                 {u"path"_s, file.path},
                                 {u"trash"_s, file.trashPath},
                                 {u"size"_s, file.size}});
    }
    return QString::fromUtf8(QJsonDocument(QJsonObject{{u"slug"_s, binned.slug},
                                                       {u"title"_s, binned.title},
                                                       {u"count"_s, binned.count},
                                                       {u"bytes"_s, binned.bytes},
                                                       {u"files"_s, files}})
                                 .toJson(QJsonDocument::Compact));
}

std::optional<BinnedEpisodes> fromJson(const QString& json) {
    const auto object = QJsonDocument::fromJson(json.toUtf8()).object();
    BinnedEpisodes binned{.slug = object.value(u"slug").toString(),
                          .title = object.value(u"title").toString(),
                          .count = object.value(u"count").toInt(),
                          .bytes = object.value(u"bytes").toInteger()};
    for (const auto& value : object.value(u"files").toArray()) {
        const auto file = value.toObject();
        binned.files.append({.number = file.value(u"number").toDouble(),
                             .path = file.value(u"path").toString(),
                             .trashPath = file.value(u"trash").toString(),
                             .size = file.value(u"size").toInteger()});
    }
    return binned.slug.isEmpty() || binned.count <= 0 ? std::nullopt : std::optional(binned);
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

// Whether a folder can be reached. Qt says a junction is there though its disk is not.
bool isThere(const QString& folder) {
    std::error_code error;
    return std::filesystem::exists(QFileInfo(folder).filesystemFilePath(), error);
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
            if (const auto gone = look(slug)) {
                untold_.append(*gone); // kept until told, also by the next AnimeHub
                saveUntold();
                emit binned(*gone);
            }
        }
    });
}

void KeepAhead::start(bool acts, bool restored) {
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
        if (const auto told = prefixOf(kBinned); name.startsWith(told)) {
            if (const auto episodes = fromJson(name.sliced(told.size()))) {
                untold_.append(*episodes);
                if (const auto work = works_.find(episodes->slug); work != works_.end()) {
                    work->binned.append(episodes->files);
                }
            }
            continue;
        }
        if (const auto away = prefixOf(kAway); name.startsWith(away)) {
            const auto number = name.indexOf(u'/', away.size()) + 1;
            const auto path = name.indexOf(u'/', number) + 1;
            const auto work = number > 0 && path > 0
                                  ? works_.find(name.sliced(away.size(), number - 1 - away.size()))
                                  : works_.end();
            if (work != works_.end()) {
                work->away.insert(name.sliced(number, path - 1 - number).toDouble(),
                                  name.sliced(path));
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
        if (restored) {
            for (const auto& [number, path] : std::as_const(work->onDisk).asKeyValueRange()) {
                if (!QFileInfo::exists(path) && !isAway(path)) {
                    work->lost.insert(number);
                }
            }
        }
        // What was watched, or the room made, right before closing.
        work->wanted = work->lost.isEmpty();
        later(work.key());
    }
    connect(&services_.library, &library::LibraryService::animeChanged, this,
            [this](const QString& slug) {
                const auto work = works_.find(slug);
                if (work == works_.end()) {
                    return;
                }
                if (const auto episodes = services_.library.repository().episodes(slug)) {
                    missGone(slug, *work, *episodes);
                }
                later(slug);
            });
    connect(&services_.downloads, &DownloadManager::dismissed, this,
            [this](const QString& slug, const QList<double>& numbers) {
                const auto work = works_.find(slug);
                if (work == works_.end()) {
                    return;
                }
                for (const auto number : numbers) {
                    refuse(slug, *work, number);
                }
            });
    // Asked for again, by hand or undoing its removal.
    connect(&services_.downloads, &DownloadManager::taskAdded, this, [this](qint64 id) {
        const auto task = services_.downloads.task(id);
        const auto work = task ? works_.find(task->slug) : works_.end();
        if (work == works_.end()) {
            return;
        }
        if (work->skipped.remove(task->number)) {
            forget(kSkip, task->slug, task->number);
        }
        if (work->away.remove(task->number)) {
            forget(kAway, task->slug, task->number);
        }
    });
    connect(&services_.downloads, &DownloadManager::taskCompleted, this, [this](qint64 id) {
        const auto task = services_.downloads.task(id);
        const auto work = task ? works_.find(task->slug) : works_.end();
        if (work != works_.end() && task->origin == TaskOrigin::Automatic) {
            work->arrived.insert(task->number);
        }
    });
    for (const auto& gone : QList(untold_)) { // whoever listens may take them
        emit binned(gone);
    }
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

Stored<int> KeepAhead::bringBack(const BinnedEpisodes& binned, bool stay) {
    const auto work = works_.find(binned.slug);
    if (work != works_.end()) {
        for (const auto& file : binned.files) {
            if (stay) {
                work->kept.insert(file.number);
                remember(kKeep, binned.slug, file.number);
            }
            work->binned.removeIf([&file](const library::TrashedFile& known) {
                return known.trashPath == file.trashPath;
            });
        }
    }
    forgetUntold(binned.files);
    auto restored = services_.library.restore(binned.slug, binned.files);
    if (work != works_.end() && restored && !stay) {
        // As it was: nobody brought them back by hand.
        if (const auto episodes = services_.library.repository().episodes(binned.slug)) {
            for (const auto& file : binned.files) {
                if (const auto* episode = find(*episodes, file.number);
                    episode && !episode->filePath.isEmpty()) {
                    work->onDisk.insert(file.number, episode->filePath);
                }
            }
        }
    }
    return restored;
}

QList<BinnedEpisodes> KeepAhead::takeUntold() {
    auto told = std::exchange(untold_, {});
    if (!told.isEmpty()) {
        saveUntold();
    }
    return told;
}

std::optional<BinnedEpisodes> KeepAhead::lookNow(const QString& slug) {
    if (!acts_ || !works_.contains(slug)) {
        return std::nullopt;
    }
    due_.remove(slug);
    return look(slug);
}

KeepAhead::Memory KeepAhead::memory(const QString& slug) const {
    const auto work = works_.value(slug);
    return {.rule = work.rule, .skipped = work.skipped, .kept = work.kept, .away = work.away};
}

Stored<void> KeepAhead::restore(const QString& slug, const Memory& memory) {
    works_.remove(slug);
    if (auto set = setRule(slug, memory.rule); !set || memory.rule.episodes == 0) {
        return set;
    }
    auto& work = works_[slug];
    work.skipped = memory.skipped;
    work.kept = memory.kept;
    work.away = memory.away;
    for (const auto number : memory.skipped) {
        remember(kSkip, slug, number);
    }
    for (const auto number : memory.kept) {
        remember(kKeep, slug, number);
    }
    for (const auto& [number, path] : memory.away.asKeyValueRange()) {
        remember(kAway, slug, number, path);
    }
    return {};
}

void KeepAhead::forgetUntold(const QList<library::TrashedFile>& files) {
    bool changed = false;
    for (const auto& file : files) {
        for (auto& binned : untold_) {
            const auto gone = binned.files.removeIf([&file](const library::TrashedFile& known) {
                return known.trashPath == file.trashPath;
            });
            if (gone > 0) {
                --binned.count;
                binned.bytes -= file.size;
                changed = true;
            }
        }
    }
    if (changed) {
        untold_.removeIf([](const BinnedEpisodes& binned) { return binned.count <= 0; });
        saveUntold();
    }
}

void KeepAhead::saveUntold() {
    auto& database = services_.database;
    const auto prefix = prefixOf(kBinned);
    const auto saved = database.transaction([&]() -> Stored<void> {
        if (auto gone =
                database.run(QStringLiteral("DELETE FROM maintenance WHERE substr(name, 1, ?) = ?"),
                             {prefix.size(), prefix});
            !gone) {
            return std::unexpected(gone.error());
        }
        for (const auto& binned : std::as_const(untold_)) {
            if (auto kept = database.run(
                    QStringLiteral("INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, "
                                   "?)"),
                    {prefix + toJson(binned), storage::nowMs()});
                !kept) {
                return std::unexpected(kept.error());
            }
        }
        return {};
    });
    if (!saved) {
        qWarning("keep ahead: %s", qPrintable(saved.error().message));
    }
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
            work.onDisk.insert(episode.number, episode.filePath);
        }
        if (watched(episode)) {
            work.watched.insert(episode.number);
        }
    }
}

void KeepAhead::refuse(const QString& slug, Work& work, double number) {
    work.skipped.insert(number);
    remember(kSkip, slug, number);
}

bool KeepAhead::isAway(const QString& path) const {
    const auto folder = QFileInfo(path).absolutePath();
    if (isLink(folder) && !isThere(folder)) {
        return true; // a series that is on another disk
    }
    // An emptied folder is deleted; its disk goes with everything around it.
    const auto directory = services_.settings().directory;
    return !isThere(!directory.isEmpty() && util::isInside(path, directory)
                        ? directory
                        : QFileInfo(folder).absolutePath());
}

void KeepAhead::missGone(const QString& slug, Work& work, const Episodes& episodes) {
    work.onDisk.removeIf([&](const QHash<double, QString>::iterator& file) {
        const auto number = file.key();
        const auto* episode = find(episodes, number);
        if (episode && !episode->filePath.isEmpty()) {
            return false;
        }
        if (work.lost.contains(number)) {
            return true;
        }
        if (isAway(file.value())) {
            work.away.insert(number, file.value());
            remember(kAway, slug, number, file.value());
        } else if (!episode || !watched(*episode)) {
            // Deleting what is watched is tidying up; deleting the rest is not wanting it.
            refuse(slug, work, number);
        }
        return true;
    });
}

bool KeepAhead::reunite(const QString& slug, Work& work, const Episodes& episodes) {
    bool back = false;
    for (const auto& [number, path] : QHash(work.away).asKeyValueRange()) {
        if (isAway(path)) {
            continue;
        }
        const QFileInfo file(path);
        if (file.isFile()) {
            if (const auto stored =
                    services_.library.repository().setEpisodeFile(slug, number, path, file.size());
                !stored) {
                qWarning("keep ahead: %s", qPrintable(stored.error().message));
                continue;
            }
            back = true;
        } else if (const auto* episode = find(episodes, number); !episode || !watched(*episode)) {
            refuse(slug, work, number); // deleted while it was away
        }
        work.away.remove(number);
        forget(kAway, slug, number);
    }
    return back;
}

void KeepAhead::learn(const QString& slug, Work& work, const Episodes& episodes) {
    missGone(slug, work, episodes);
    for (const auto& episode : episodes) {
        const auto number = episode.number;
        if (!episode.filePath.isEmpty() && !work.onDisk.contains(number)) {
            if (work.away.remove(number)) {
                forget(kAway, slug, number); // its disk came back: nobody asked for it
                continue;
            }
            if (work.lost.remove(number)) {
                continue; // found again: as it was
            }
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

std::optional<BinnedEpisodes> KeepAhead::look(const QString& slug) {
    const auto found = works_.find(slug);
    if (found == works_.end()) {
        return std::nullopt;
    }
    auto& work = *found;
    auto row = services_.database.run(
        QStringLiteral("SELECT title, in_library, keep_ahead, watch_later FROM anime WHERE slug = "
                       "?"),
        {slug});
    if (!row) {
        qWarning("keep ahead: %s", qPrintable(row.error().message));
        return std::nullopt;
    }
    const bool known = row->next();
    const auto title = row->value(0).toString();
    const bool still_asked = known && row->value(1).toBool() && row->value(2).toInt() > 0;
    const bool for_later = row->value(3).toBool();
    row->finish();
    if (!still_asked) {
        // Out of the library, a work starts over.
        works_.erase(found);
        if (const auto forgotten = forgetWork(slug); !forgotten) {
            qWarning("keep ahead: %s", qPrintable(forgotten.error().message));
        }
        emit ruleChanged(slug);
        return std::nullopt;
    }
    auto episodes = services_.library.repository().episodes(slug);
    if (!episodes) {
        qWarning("keep ahead: %s", qPrintable(episodes.error().message));
        return std::nullopt;
    }
    learn(slug, work, *episodes);
    const bool reunited = reunite(slug, work, *episodes);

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
        forgetUntold(back);
    }
    if (!back.isEmpty() || reunited) {
        if (auto reread = services_.library.repository().episodes(slug)) {
            episodes = std::move(reread);
        }
    }

    const auto before = std::exchange(work.watched, {});
    const auto known_before = work.known;
    snapshot(work, *episodes);
    const bool finished = !(QSet<double>(work.watched) - before).isEmpty();
    work.wanted = work.wanted || work.watched != before || work.known > known_before;
    if (work.wanted && !for_later) { // saved for later, it waits until it is followed
        fill(slug, title, work, *episodes);
    }
    auto gone = finished && work.rule.binWatched ? bin(slug, title, *episodes) : std::nullopt;
    if (reunited) {
        services_.library.announce(slug);
    }
    return gone;
}

void KeepAhead::fill(const QString& slug, const QString& title, Work& work,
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
    const auto settings = services_.settings();
    if (!work.away.isEmpty() && !isThere(settings.directory)) {
        return; // once the disk is back
    }
    const auto tasks = downloads.tasks();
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
        if (!episode.filePath.isEmpty() || work.away.contains(episode.number) ||
            on_its_way(episode.number)) {
            ++held;
        } else if (!work.skipped.contains(episode.number)) {
            missing.append(episode.number);
        }
    }
    work.wanted = false;
    if (!missing.isEmpty()) {
        const auto free = services_.freeSpace(settings.directory);
        auto room = free - kSpaceMargin;
        for (const auto& task : tasks) {
            if (task.state == TaskState::Failed && task.issue == TaskIssue::NoSpace &&
                free < std::max(task.issueDetail.toLongLong(), 2 * task.bytesTotal)) {
                work.wanted = true; // it would only pile up failed downloads
                return;
            }
            if (task.state != TaskState::Failed && task.state != TaskState::Completed &&
                task.state != TaskState::Cancelled) {
                room -= std::max<qint64>(0, (task.bytesTotal > 0 ? task.bytesTotal : largest) -
                                                task.bytesDone);
            }
        }
        // A MEGA file takes twice its size until it is checked.
        while (!missing.isEmpty() && room < largest * (missing.size() + 1)) {
            missing.removeLast();
            work.wanted = true; // the rest, once there is room
        }
        if (missing.isEmpty()) {
            return;
        }
        if (const auto queued =
                downloads.enqueueMany(slug, missing, title, TaskOrigin::Automatic, {}, settings);
            !queued) {
            qWarning("keep ahead: %s", qPrintable(queued.error()));
            work.wanted = true;
        }
    }
}

std::optional<BinnedEpisodes> KeepAhead::bin(const QString& slug, const QString& title,
                                             const Episodes& episodes) {
    auto playlist =
        services_.database.run(QStringLiteral("SELECT number FROM up_next WHERE slug = ?"), {slug});
    if (!playlist) {
        qWarning("keep ahead: %s", qPrintable(playlist.error().message));
        return std::nullopt;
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
        return std::nullopt;
    }
    const auto trashed = services_.library.trashFiles(slug, going);
    if (!trashed) {
        qWarning("keep ahead: %s", qPrintable(trashed.error().message));
        return std::nullopt;
    }
    const auto work = works_.find(slug);
    if (work == works_.end() || trashed->count == 0) {
        return std::nullopt;
    }
    BinnedEpisodes binned{
        .slug = slug, .title = title, .count = trashed->count, .bytes = trashed->bytes};
    for (const auto& file : trashed->files) {
        if (!file.trashPath.isEmpty()) {
            binned.files.append(file);
        }
    }
    work->binned.append(binned.files);
    return binned;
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

void KeepAhead::remember(const char* kind, const QString& slug, double number,
                         const QString& path) {
    if (const auto saved = services_.database.run(
            QStringLiteral("INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, ?)"),
            {nameOf(kind, slug, number) + (path.isEmpty() ? QString() : u'/' + path),
             storage::nowMs()});
        !saved) {
        qWarning("keep ahead: %s", qPrintable(saved.error().message));
    }
}

void KeepAhead::forget(const char* kind, const QString& slug, double number) {
    const auto name = nameOf(kind, slug, number);
    if (const auto gone = services_.database.run(
            QStringLiteral("DELETE FROM maintenance WHERE name = ? OR substr(name, 1, ?) = ?"),
            {name, name.size() + 1, name + u'/'}); // with its path
        !gone) {
        qWarning("keep ahead: %s", qPrintable(gone.error().message));
    }
}

Stored<void> KeepAhead::forgetWork(const QString& slug) {
    for (const auto* kind : {kBin, kSkip, kKeep, kAway}) {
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
