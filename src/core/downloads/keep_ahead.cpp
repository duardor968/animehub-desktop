#include "keep_ahead.h"

#include "leftovers.h"
#include "platform/file_use.h"
#include "util/file_names.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlQuery>
#include <QStorageInfo>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

namespace animehub::downloads {
using namespace Qt::StringLiterals;

namespace {

using library::EpisodeState;
using library::Stored;
using library::WatchState;

constexpr auto kBin = "bin";
constexpr auto kSkip = "skip";
constexpr auto kKeep = "keep";
constexpr auto kAway = "away";
constexpr auto kBinned = "binned";
// What lookNow() waits for its disks as, with the slug after it.
const auto kMark = u"mark "_s;
// What a transfer needs beside its bytes (DownloadManager keeps the same margin).
constexpr qint64 kSpaceMargin = 256LL * 1024 * 1024;

QString prefixOf(const char* kind) {
    return QStringLiteral("keep_ahead.%1/").arg(QLatin1StringView(kind));
}

QString nameOf(const char* kind, const QString& slug, double number) {
    return prefixOf(kind) + slug + u'/' + library::formatEpisodeNumber(number);
}

// The note `name` and those under it.
Stored<void> deleteNotes(storage::Database& database, const QString& name) {
    return database
        .run(QStringLiteral("DELETE FROM maintenance WHERE name = ? OR substr(name, 1, ?) = ?"),
             {name, name.size() + 1, name + u'/'})
        .transform([](const QSqlQuery&) {});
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

QString folderOf(const QString& path) {
    return QFileInfo(path).absolutePath();
}

bool isHere(FileState state) {
    return state == FileState::Here || state == FileState::BeingWritten;
}

bool watched(const EpisodeState& episode) {
    return episode.state == WatchState::Watched;
}

const EpisodeState* find(const QList<EpisodeState>& episodes, double number) {
    const auto it = std::ranges::find(episodes, number, &EpisodeState::number);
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
    if (!services_.now) {
        services_.now = [] { return QDateTime::currentDateTime(); };
    }
    // Every change of an event together, and never from inside the call that made it.
    timer_.setSingleShot(true);
    timer_.setInterval(0);
    connect(&timer_, &QTimer::timeout, this, &KeepAhead::lookAtDue);
    save_retry_timer_.setSingleShot(true);
    save_retry_timer_.setInterval(services_.saveRetryInterval);
    connect(&save_retry_timer_, &QTimer::timeout, this, &KeepAhead::save);
    look_again_timer_.setSingleShot(true);
    look_again_timer_.setInterval(services_.lookAgainInterval);
    connect(&look_again_timer_, &QTimer::timeout, this, [this] {
        for (const auto& slug : std::exchange(written_, {})) {
            later(slug);
        }
    });
}

KeepAhead::~KeepAhead() {
    if (const auto saved = writeNotes(); !saved) {
        qWarning("keep ahead: %s", qPrintable(saved.error().message));
    }
}

void KeepAhead::start(bool acts, bool restored) {
    acts_ = acts;
    auto& disks = services_.downloads.disks();
    if (acts && restored) {
        disks.forgetAll();
    }
    auto& database = services_.database;
    auto rules = database.run(
        QStringLiteral("SELECT slug, keep_ahead, title, start_year FROM anime WHERE in_library = 1 "
                       "AND keep_ahead > 0"));
    if (!rules) {
        qWarning("keep ahead: %s", qPrintable(rules.error().message));
        return;
    }
    while (rules->next()) {
        auto& work = works_[rules->value(0).toString()];
        work.rule.episodes = std::min(rules->value(1).toInt(), kMostEpisodes);
        work.title = rules->value(2).toString();
        work.year =
            rules->value(3).isNull() ? std::nullopt : std::optional(rules->value(3).toInt());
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
    if (const auto read = readEpisodes(works_.keys()); !read) {
        qWarning("keep ahead: %s", qPrintable(read.error().message));
        acts_ = false;
        return;
    }
    for (auto work = works_.begin(); work != works_.end(); ++work) {
        snapshot(*work, read_.value(work.key()).episodes);
        // Which of them are there, disksChanged() says once they have been looked for.
        work->unseen = restored && !work->onDisk.isEmpty();
        // What was watched, or the room made, right before closing.
        work->wanted = !work->unseen;
        due_.insert(work.key());
        timer_.start();
    }
    connect(&disks, &KnownDisks::changed, this, &KeepAhead::disksChanged);
    connect(&services_.library, &library::LibraryService::absencesChanged, this,
            [this] { read_.clear(); });
    connect(&services_.library, &library::LibraryService::animeChanged, this,
            [this](const QString& slug) {
                const auto work = works_.find(slug);
                if (work == works_.end()) {
                    return;
                }
                bool lost_any = false;
                const auto episodes = episodesOf(slug);
                if (episodes) {
                    work->files.clear();
                    for (const auto& episode : *episodes) {
                        for (const auto& path : episode.filePaths) {
                            work->files.insert(path);
                        }
                    }
                    for (auto it = work->onDisk.begin(); it != work->onDisk.end(); ++it) {
                        const auto* episode = find(*episodes, it.key());
                        if (!episode || episode->filePath.isEmpty()) {
                            lost_any = true;
                        } else {
                            it.value() = episode->filePath;
                        }
                    }
                }
                const auto gone_name = QStringLiteral("gone ") + slug;
                if (lost_any) {
                    services_.downloads.disks().requests().ask(
                        {.who = this,
                         .what = gone_name,
                         .paths = pathsOf(slug),
                         .stands = [this, slug] { return works_.contains(slug); },
                         .act =
                             [this, slug] {
                                 const auto work = works_.find(slug);
                                 if (work == works_.end()) {
                                     return;
                                 }
                                 if (const auto episodes = episodesOf(slug)) {
                                     missGone(slug, *work, *episodes);
                                 }
                             }});
                } else if (episodes) {
                    services_.downloads.disks().requests().cancel(this, gone_name);
                }
                later(slug);
            });
    connect(&services_.downloads, &DownloadManager::dismissed, this,
            [this](const QString& slug, const QList<double>& numbers) {
                const auto work = works_.find(slug);
                if (work == works_.end() || taking_back_) {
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
        if (const auto away = work->away.constFind(task->number); away != work->away.cend()) {
            const auto slug = task->slug;
            const auto number = task->number;
            const auto path = *away;
            services_.downloads.disks().requests().ask(
                {.who = this,
                 .what = QStringLiteral("added %1 %2").arg(slug).arg(number),
                 .paths = {.files = {path}},
                 .stands =
                     [this, slug, number, path] {
                         const auto current = works_.constFind(slug);
                         return current != works_.cend() && current->away.value(number) == path;
                     },
                 .act =
                     [this, slug, number, path] {
                         const auto current = works_.find(slug);
                         if (current == works_.end()) {
                             return;
                         }
                         if (const auto it = current->away.constFind(number);
                             it != current->away.cend() && *it == path &&
                             !services_.downloads.disks().isLost(path)) {
                             current->away.erase(it);
                             forget(kAway, slug, number);
                         }
                     }});
        }
    });
    connect(&services_.downloads, &DownloadManager::askedFor, this, [this](qint64 id) {
        const auto task = services_.downloads.task(id);
        if (const auto work = task ? works_.find(task->slug) : works_.end(); work != works_.end()) {
            work->queued.remove(id);
            work->again.remove(id);
            work->replaced.remove(id);
        }
    });
    connect(&services_.downloads, &DownloadManager::taskCompleted, this, [this](qint64 id) {
        const auto task = services_.downloads.task(id);
        const auto work = task ? works_.find(task->slug) : works_.end();
        if (work == works_.end()) {
            return;
        }
        read_.remove(task->slug);
        if (task->origin == TaskOrigin::Automatic) {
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
    if (before.episodes == 0 || rule.episodes == 0) {
        dropNotes(slug);
    }
    if (rule.episodes == 0) {
        works_.remove(slug);
    } else {
        if (before.episodes == 0) {
            Work work;
            if (const auto anime = services_.library.repository().anime(slug); anime && *anime) {
                work.title = (*anime)->title;
                work.year = (*anime)->startYear;
            }
            if (const auto episodes = episodesOf(slug)) {
                snapshot(work, *episodes);
            }
            if (acts_) {
                services_.downloads.disks().learn(work.files.values());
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

Stored<int> KeepAhead::bringBack(const BinnedEpisodes& binned, bool stay, int* already) {
    auto& disks = services_.downloads.disks();
    disks.lookAgain();
    if (std::ranges::any_of(binned.files, [&disks](const library::TrashedFile& file) {
            return isAway(disks.folder(folderOf(file.path)));
        })) {
        // They would come back to whatever has the place of their disk.
        return std::unexpected(
            storage::StorageError{QStringLiteral("the disk of the files is not there")});
    }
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
    auto restored = services_.library.restore(binned.slug, binned.files, already);
    if (work != works_.end() && restored && !stay) {
        // As it was: nobody brought them back by hand.
        if (const auto episodes = episodesOf(binned.slug)) {
            for (const auto& file : binned.files) {
                if (const auto* episode = find(*episodes, file.number);
                    episode && !episode->filePath.isEmpty()) {
                    work->onDisk.insert(file.number, episode->filePath);
                    for (const auto& path : episode->filePaths) {
                        work->files.insert(path);
                    }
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

void KeepAhead::lookNow(const QString& slug, Told then) {
    if (!acts_ || !works_.contains(slug)) {
        then(std::nullopt);
        return;
    }
    works_[slug].queued.clear();
    services_.downloads.disks().requests().ask(
        {.who = this,
         .what = kMark + slug,
         .paths = pathsOf(slug),
         .stands = [this, slug] { return works_.contains(slug); },
         .act =
             [this, slug, then = std::move(then)] {
                 due_.remove(slug);
                 read_.remove(slug);
                 services_.downloads.disks().lookAgain();
                 const auto known = readNow(slug);
                 if (!known) {
                     qWarning("keep ahead: %s", qPrintable(known.error().message));
                     then(std::nullopt);
                     return;
                 }
                 read_.insert(slug, *known);
                 std::optional<BinnedEpisodes> gone;
                 together([&] {
                     catchUp({slug});
                     gone = look(slug);
                 });
                 then(gone);
             }});
}

void KeepAhead::leaveUntold(const BinnedEpisodes& episodes) {
    untold_.append(episodes); // kept until told, also by the next AnimeHub
    saveUntold();
    emit binned(episodes);
}

void KeepAhead::takeBack(const QString& slug) {
    const auto work = works_.find(slug);
    if (work == works_.end() || work->queued.isEmpty()) {
        return;
    }
    const auto queued = std::exchange(work->queued, {});
    services_.downloads.disks().requests().ask(
        {.who = this,
         .paths = pathsOf(slug),
         .stands = [this, slug] { return works_.contains(slug); },
         .act =
             [this, slug, queued] {
                 const auto work = works_.find(slug);
                 if (work == works_.end()) {
                     return;
                 }
                 const auto reading = readNow(slug);
                 if (!reading) {
                     qWarning("keep ahead: %s", qPrintable(reading.error().message));
                     return;
                 }
                 const auto wanted = wantedOf(slug, *work, *reading);
                 QList<qint64> gone;
                 for (const auto id : queued) {
                     const auto task = services_.downloads.task(id);
                     // One left for later since is the person's.
                     if (task && task->inQueue() && !wanted.contains(task->number)) {
                         gone.append(id);
                     }
                 }
                 withdraw(*work, gone);
             }});
}

void KeepAhead::withdraw(Work& work, const QList<qint64>& ids) {
    QList<Task> replaced;
    for (const auto id : ids) {
        if (const auto row = work.replaced.constFind(id); row != work.replaced.cend()) {
            replaced.append(*row);
        }
    }
    // Nobody refused them.
    taking_back_ = true;
    services_.downloads.withdraw(ids, replaced);
    taking_back_ = false;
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
    untold_unsaved_ = true;
    save();
}

// What `turn` has to say of its works is written at once, and not a row at a time.
void KeepAhead::together(const std::function<void()>& turn) {
    const bool outer = std::exchange(holding_, true);
    turn();
    holding_ = outer;
    if (!holding_ && !unsaved_.isEmpty()) {
        save();
    }
}

void KeepAhead::note(const QString& name, bool said) {
    unsaved_.removeIf([&name](const Note& earlier) {
        return earlier.name == name || earlier.name.startsWith(name + u'/');
    });
    unsaved_.append({.name = name, .said = said});
    if (!holding_) {
        save();
    }
}

void KeepAhead::save() {
    // While something is still to be written, the database is known to refuse writes.
    const bool again = save_failed_;
    const auto saved = [&] {
        std::optional<DownloadRepository::WithoutWaiting> quick;
        if (again) {
            quick.emplace(services_.database);
        }
        return writeNotes();
    }();
    save_failed_ = !saved;
    if (saved) {
        save_retry_timer_.stop();
        return;
    }
    if (!again) {
        qWarning("keep ahead: %s", qPrintable(saved.error().message));
    }
    save_retry_timer_.start();
}

Stored<void> KeepAhead::writeNotes() {
    if (unsaved_.isEmpty() && !untold_unsaved_) {
        return {};
    }
    auto& database = services_.database;
    const auto say = [&database](const QString& name) -> Stored<void> {
        return database
            .run(QStringLiteral("INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, ?)"),
                 {name, storage::nowMs()})
            .transform([](const QSqlQuery&) {});
    };
    auto written = database.transaction([&]() -> Stored<void> {
        for (const auto& note : std::as_const(unsaved_)) {
            if (auto done = note.said ? say(note.name) : deleteNotes(database, note.name); !done) {
                return done;
            }
        }
        if (!untold_unsaved_) {
            return {};
        }
        if (auto gone = deleteNotes(database, QStringLiteral("keep_ahead.binned")); !gone) {
            return gone;
        }
        for (const auto& binned : std::as_const(untold_)) {
            if (auto kept = say(prefixOf(kBinned) + toJson(binned)); !kept) {
                return kept;
            }
        }
        return {};
    });
    if (written) {
        unsaved_.clear();
        untold_unsaved_ = false;
    }
    return written;
}

void KeepAhead::later(const QString& slug) {
    read_.remove(slug);
    if (acts_ && works_.contains(slug)) {
        due_.insert(slug);
        timer_.start();
    }
}

library::DiskRequests::Paths KeepAhead::pathsOf(const QString& slug) const {
    library::DiskRequests::Paths paths;
    const auto directory = services_.settings().directory;
    if (!directory.isEmpty()) {
        paths.folders.append(directory);
    }
    const auto work = works_.value(slug);
    bool in_directory = false;
    const auto add = [&](const QString& file) {
        paths.files.append(file);
        paths.folders.append(folderOf(file));
        in_directory = in_directory || (!directory.isEmpty() && util::isInside(file, directory));
    };
    for (const auto& files : {work.onDisk, work.away}) {
        for (const auto& file : files) {
            add(file);
        }
    }
    for (const auto& file : work.files) {
        add(file);
    }
    for (const auto& file : work.binned) {
        paths.files.append(file.path);
        paths.folders.append(folderOf(file.path));
    }
    if (!in_directory && !directory.isEmpty() && !work.title.isEmpty()) {
        paths.folders.append(util::withSlash(directory) +
                             util::workFolderName(work.title, work.year, slug, 0));
    }
    paths.files.removeDuplicates();
    paths.folders.removeDuplicates();
    return paths;
}

QString KeepAhead::disksOf(const QString& slug) const {
    QStringList places;
    const auto paths = pathsOf(slug);
    for (const auto& folder : paths.folders) {
        places.append(services_.downloads.disks().placeOf(folder));
    }
    places.sort();
    places.removeDuplicates();
    return places.join(u'|');
}

void KeepAhead::onceTheirDisksAnswer(const QString& what, const QStringList& slugs,
                                     const std::function<void(const QStringList&)>& act,
                                     const std::function<void()>& retry) {
    auto& requests = services_.downloads.disks().requests();
    struct Group {
        QStringList slugs;
        library::DiskRequests::Paths paths;
    };
    QHash<QString, Group> groups;
    for (const auto& slug : slugs) {
        auto& group = groups[disksOf(slug)];
        group.slugs.append(slug);
        const auto own = pathsOf(slug);
        group.paths.files += own.files;
        group.paths.folders += own.folders;
    }
    for (auto [disks, group] : groups.asKeyValueRange()) {
        const auto name = what + disks;
        if (requests.waits(this, name)) {
            continue; // what arrived meanwhile goes on the next turn once this one answers
        }
        group.paths.files.removeDuplicates();
        group.paths.folders.removeDuplicates();
        const auto queried = group.paths;
        requests.ask({.who = this,
                      .what = name,
                      .paths = std::move(group.paths),
                      .act = [this, disks, slugs = std::move(group.slugs), queried, act, retry] {
                          QStringList ready;
                          bool drifted = false;
                          for (const auto& slug : slugs) {
                              if (!works_.contains(slug)) {
                                  continue;
                              }
                              const auto now = pathsOf(slug);
                              const bool covered =
                                  disksOf(slug) == disks &&
                                  std::ranges::all_of(now.files,
                                                      [&](const QString& file) {
                                                          return queried.files.contains(file);
                                                      }) &&
                                  std::ranges::all_of(now.folders, [&](const QString& folder) {
                                      return queried.folders.contains(folder);
                                  });
                              if (covered) {
                                  ready.append(slug);
                              } else {
                                  drifted = true;
                              }
                          }
                          if (!ready.isEmpty()) {
                              act(ready);
                          }
                          if (ready.isEmpty() || drifted) {
                              retry();
                          }
                      }});
    }
}

void KeepAhead::lookAtDue() {
    due_.removeIf([this](const QString& slug) { return !works_.contains(slug); });
    auto slugs = due_.values();
    slugs.removeIf([this](const QString& slug) { // that one looks, and says what it did
        return services_.downloads.disks().requests().waits(this, kMark + slug);
    });
    onceTheirDisksAnswer(
        QStringLiteral("look at "), slugs,
        [this](const QStringList& ready) {
            auto still = ready;
            still.removeIf([this](const QString& slug) {
                return !due_.contains(slug) ||
                       services_.downloads.disks().requests().waits(this, kMark + slug);
            });
            lookAtThese(still);
        },
        [this] {
            if (!due_.isEmpty()) {
                timer_.start();
            }
        });
}

void KeepAhead::lookAtThese(const QStringList& slugs) {
    QElapsedTimer turn;
    turn.start();
    services_.downloads.disks().lookAgain();
    QStringList unread;
    for (const auto& slug : slugs) {
        if (!read_.contains(slug)) {
            unread.append(slug);
        }
    }
    auto read = unread.isEmpty() ? Stored<void>() : readEpisodes(unread);
    if (read && !unread.isEmpty() && turn.durationElapsed() > services_.turn) {
        timer_.start();
        return;
    }
    if (read) {
        QStringList half;
        for (const auto& slug : slugs) {
            if (!read_.value(slug).complete) {
                half.append(slug);
            }
        }
        if (!half.isEmpty()) {
            read = readEntries(half);
        }
    }
    if (!read) {
        qWarning("keep ahead: %s", qPrintable(read.error().message));
        due_.clear();
        read_.clear();
        return;
    }
    together([&] {
        QStringList now;
        for (const auto& slug : slugs) {
            if (read_.value(slug).complete) { // else it changed right now
                now.append(slug);
            }
        }
        for (const auto& slug : catchUp(now, &turn)) {
            if (!read_.contains(slug)) {
                continue; // it changed as another one was looked at: in the next turn
            }
            due_.remove(slug);
            if (const auto gone = look(slug)) {
                leaveUntold(*gone);
            }
            if (turn.durationElapsed() > services_.turn) {
                break;
            }
        }
    });
    if (!due_.isEmpty()) {
        timer_.start();
    }
}

Stored<KeepAhead::Episodes> KeepAhead::episodesOf(const QString& slug) const {
    return services_.library.repository().episodeStates({slug}).transform(
        [&slug](auto works) { return works.take(slug); });
}

Stored<void> KeepAhead::readEpisodes(const QStringList& slugs) {
    auto episodes = services_.library.repository().episodeStates(slugs);
    if (!episodes) {
        return std::unexpected(episodes.error());
    }
    for (const auto& slug : slugs) {
        read_.insert(slug, {.episodes = episodes->take(slug)});
    }
    return {};
}

Stored<void> KeepAhead::readEntries(const QStringList& slugs) {
    const auto& repository = services_.library.repository();
    auto rules = services_.database.run(
        QStringLiteral("SELECT slug FROM anime WHERE in_library = 1 AND keep_ahead > 0"));
    if (!rules) {
        return std::unexpected(rules.error());
    }
    QSet<QString> asked;
    while (rules->next()) {
        asked.insert(rules->value(0).toString());
    }
    rules->finish();
    QHash<QString, library::LibraryEntry> entries;
    if (slugs.size() == 1) {
        auto entry = repository.entry(slugs.first());
        if (!entry) {
            return std::unexpected(entry.error());
        }
        if (*entry) {
            entries.insert(slugs.first(), std::move(**entry));
        }
    } else {
        auto all = repository.entries(true);
        if (!all) {
            return std::unexpected(all.error());
        }
        for (auto& entry : *all) {
            const auto slug = entry.slug;
            entries.insert(slug, std::move(entry));
        }
    }
    for (const auto& slug : slugs) {
        auto& reading = read_[slug];
        const auto entry = entries.constFind(slug);
        reading.complete = true;
        reading.asked = asked.contains(slug) && entry != entries.cend();
        if (reading.asked) {
            reading.title = entry->title;
            reading.forLater = entry->watchLater;
            reading.resume = entry->resumeNumber;
        }
    }
    return {};
}

Stored<KeepAhead::Reading> KeepAhead::readNow(const QString& slug) {
    auto read = readEpisodes({slug});
    if (read) {
        read = readEntries({slug});
    }
    if (!read) {
        read_.remove(slug);
        return std::unexpected(read.error());
    }
    return read_.take(slug);
}

void KeepAhead::snapshot(Work& work, const Episodes& episodes) const {
    work.onDisk.clear();
    work.files.clear();
    work.watched.clear();
    work.known = static_cast<int>(episodes.size());
    for (const auto& episode : episodes) {
        if (!episode.filePath.isEmpty()) {
            work.onDisk.insert(episode.number, episode.filePath);
        }
        for (const auto& path : episode.filePaths) {
            work.files.insert(path);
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

FileState KeepAhead::stateOf(const QString& path, bool found) {
    const auto state = services_.downloads.disks().file(path);
    if (state != FileState::Here) {
        return state;
    }
    if (services_.inUse(path)) {
        return FileState::BeingWritten;
    }
    if (!found) {
        return state;
    }
    // Who copies it may have stopped and let it go: whole is what has not changed for a while.
    const QFileInfo file(path);
    const auto modified = file.lastModified();
    const auto now = services_.now();
    if (modified.msecsTo(now) >= services_.lookAgainInterval.count()) {
        growing_.remove(path);
        return state;
    }
    const auto known = growing_.constFind(path);
    if (known == growing_.cend() || known->size != file.size() || known->modified != modified) {
        growing_.insert(path, {.size = file.size(), .modified = modified, .since = now});
        return FileState::BeingWritten;
    }
    // Either way: the clock may have been set back.
    if (std::abs(known->since.msecsTo(now)) < services_.lookAgainInterval.count()) {
        return FileState::BeingWritten;
    }
    growing_.remove(path);
    return state;
}

bool KeepAhead::isUsable(const QString& folder) {
    const auto state = services_.downloads.disks().folder(folder);
    return state == FileState::Here || state == FileState::Deleted;
}

void KeepAhead::disksChanged() {
    if (!std::exchange(took_up_, true)) {
        // The queue as it was left.
        for (const auto& task : services_.downloads.tasks()) {
            const auto work = works_.find(task.slug);
            if (work != works_.end() && task.active() && task.origin == TaskOrigin::Automatic &&
                (work->onDisk.contains(task.number) || work->away.contains(task.number))) {
                work->again.insert(task.id);
            }
        }
    }
    for (auto it = works_.cbegin(); it != works_.cend(); ++it) {
        disks_changed_.insert(it.key());
    }
    lookAtDisksChanged();
}

void KeepAhead::lookAtDisksChanged() {
    disks_changed_.removeIf([this](const QString& slug) { return !works_.contains(slug); });
    if (disks_changed_.isEmpty()) {
        return;
    }
    const auto again = [this] {
        if (!disks_changed_.isEmpty()) {
            QMetaObject::invokeMethod(this, &KeepAhead::lookAtDisksChanged, Qt::QueuedConnection);
        }
    };
    onceTheirDisksAnswer(
        QStringLiteral("changed "), disks_changed_.values(),
        [this, again](const QStringList& slugs) {
            services_.downloads.disks().lookAgain();
            for (const auto& slug : slugs) {
                if (disks_changed_.remove(slug)) {
                    disksOfChanged(slug);
                }
            }
            again();
        },
        again);
}

void KeepAhead::disksOfChanged(const QString& slug) {
    const auto work = works_.find(slug);
    const auto lost = [this](const QString& path) {
        return services_.downloads.disks().isLost(path);
    };
    if (std::exchange(work->unseen, false)) {
        const auto files = work->onDisk;
        for (const auto& [number, path] : files.asKeyValueRange()) {
            if (lost(path)) {
                work->lost.insert(number);
            }
        }
        work->wanted = work->wanted || work->lost.isEmpty();
    }
    // What is lost from now on no longer counts as downloaded.
    work->wanted =
        work->wanted || (work->lost.isEmpty() && (std::ranges::any_of(work->onDisk, lost) ||
                                                  std::ranges::any_of(work->away, lost)));
    if ((work->wanted || !work->finished.isEmpty() || !work->away.isEmpty() ||
         !work->again.isEmpty() || !work->binned.isEmpty()) &&
        !due_.contains(slug)) {
        later(slug);
    }
}

void KeepAhead::lookAgain(const QString& slug) {
    written_.insert(slug);
    if (!look_again_timer_.isActive()) {
        look_again_timer_.start();
    }
}

void KeepAhead::missGone(const QString& slug, Work& work, const Episodes& episodes) {
    bool asked = false;
    work.onDisk.removeIf([&](const QHash<double, QString>::iterator& file) {
        const auto number = file.key();
        const auto* episode = find(episodes, number);
        if (episode && !episode->filePath.isEmpty()) {
            return false;
        }
        if (work.lost.contains(number)) {
            return true;
        }
        if (!std::exchange(asked, true)) {
            services_.downloads.disks().lookAgain();
        }
        const auto state = stateOf(file.value(), false);
        // There, though the library let it go: its disk came back meanwhile, unless the person
        // gave the video to another episode.
        const auto holds = isHere(state)
                               ? services_.library.repository().episodeFileMappings(file.value())
                               : Stored<QList<std::tuple<QString, double>>>();
        if (state == FileState::Deleted || (holds && !holds->isEmpty())) {
            // Deleting what is watched is tidying up; deleting the rest is not wanting it.
            if (!episode || !watched(*episode)) {
                refuse(slug, work, number);
            }
        } else {
            work.away.insert(number, file.value());
            remember(kAway, slug, number, file.value());
        }
        return true;
    });
}

bool KeepAhead::wouldHide(const QString& directory, const Work& work) {
    QSet<QString> folders{directory};
    const auto add = [&](const QString& path) {
        if (util::isInside(path, directory)) {
            folders.insert(folderOf(path));
        }
    };
    for (const auto& files : {work.onDisk, work.away}) {
        for (const auto& path : files) {
            add(path);
        }
    }
    for (const auto& path : work.files) {
        add(path);
    }
    return !std::ranges::all_of(folders,
                                [this](const QString& folder) { return isUsable(folder); });
}

QList<library::EpisodeVideo> KeepAhead::backWithTheirDisk(const QString& slug, Work& work,
                                                          const Episodes& episodes) {
    QList<library::EpisodeVideo> back;
    work.away.removeIf([&](const QHash<double, QString>::iterator& away) {
        const auto number = away.key();
        const auto& path = away.value();
        const auto state = stateOf(path, true);
        if (state == FileState::BeingWritten) {
            lookAgain(slug);
        } else if (const QFileInfo file(path); state == FileState::Here && file.isFile()) {
            back.append({.slug = slug, .number = number, .path = path, .size = file.size()});
        }
        if (state != FileState::Deleted) {
            return false;
        }
        if (const auto* episode = find(episodes, number); !episode || !watched(*episode)) {
            refuse(slug, work, number); // deleted while it was away
        }
        forget(kAway, slug, number);
        return true;
    });
    return back;
}

QStringList KeepAhead::catchUp(const QStringList& slugs, const QElapsedTimer* turn) {
    QStringList done;
    QList<library::EpisodeVideo> back;
    for (const auto& slug : slugs) {
        if (turn && !done.isEmpty() && turn->durationElapsed() > services_.turn / 2) {
            break; // the rest of the turn is to do something with these
        }
        const auto work = works_.find(slug);
        const auto reading = read_.find(slug);
        if (work == works_.end() || reading == read_.end()) {
            continue;
        }
        done.append(slug);
        if (reading->asked && !std::exchange(reading->learnt, true)) {
            learn(slug, *work, reading->episodes);
            back += backWithTheirDisk(slug, *work, reading->episodes);
        }
    }
    if (back.isEmpty()) {
        return done;
    }
    if (const auto stored = services_.library.repository().setEpisodeFiles(back); !stored) {
        qWarning("keep ahead: %s", qPrintable(stored.error().message));
        return done; // away still, for the next time
    }
    for (const auto& file : std::as_const(back)) {
        auto& work = works_[file.slug];
        work.away.remove(file.number);
        work.onDisk.insert(file.number, file.path); // nobody brought it, should it be read again
        work.files.insert(file.path);
        work.reunited = true;
        forget(kAway, file.slug, file.number);
        for (auto& episode : read_[file.slug].episodes) {
            if (episode.number == file.number) {
                episode.filePath = file.path;
                episode.fileSize = file.size;
                if (!episode.filePaths.contains(file.path)) {
                    episode.filePaths.append(file.path);
                }
            }
        }
    }
    return done;
}

void KeepAhead::learn(const QString& slug, Work& work, const Episodes& episodes) {
    missGone(slug, work, episodes);
    work.files.clear();
    QStringList files;
    for (const auto& episode : episodes) {
        const auto number = episode.number;
        for (const auto& path : episode.filePaths) {
            work.files.insert(path);
        }
        if (!episode.filePath.isEmpty() && !work.onDisk.contains(number)) {
            files.append(episode.filePath);
            work.onDisk.insert(number, episode.filePath);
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
    services_.downloads.disks().learn(files);
}

std::optional<BinnedEpisodes> KeepAhead::look(const QString& slug) {
    const auto found = works_.find(slug);
    if (found == works_.end()) {
        return std::nullopt;
    }
    auto& work = *found;
    auto reading = read_.take(slug);
    if (!reading.asked) {
        // Out of the library, a work starts over.
        works_.erase(found);
        dropNotes(slug);
        if (const auto forgotten = forgetWork(slug); !forgotten) {
            qWarning("keep ahead: %s", qPrintable(forgotten.error().message));
        }
        emit ruleChanged(slug);
        return std::nullopt;
    }

    // No longer watched, what went to the bin comes back from it: a mark undone, or the work
    // started over.
    QList<library::TrashedFile> back;
    work.binned.removeIf([&](const library::TrashedFile& file) {
        const auto* episode = find(reading.episodes, file.number);
        if (episode && watched(*episode)) {
            return false;
        }
        if (isAway(services_.downloads.disks().folder(folderOf(file.path)))) {
            return false; // once its disk is back
        }
        back.append(file);
        return true;
    });
    if (!back.isEmpty()) {
        if (const auto restored = services_.library.restore(slug, back); !restored) {
            qWarning("keep ahead: %s", qPrintable(restored.error().message));
        }
        forgetUntold(back);
        if (auto again = readNow(slug)) {
            reading = std::move(*again);
        }
    }

    const auto before = std::exchange(work.watched, {});
    const auto known_before = work.known;
    snapshot(work, reading.episodes);
    work.finished.unite(QSet<double>(work.watched) - before);
    work.finished.intersect(work.watched); // not one whose mark was undone
    work.wanted = work.wanted || work.watched != before || work.known > known_before;
    QList<qint64> returned;
    work.again.removeIf([&](qint64 id) {
        const auto task = services_.downloads.task(id);
        if (!task || task->state == TaskState::Completed || task->state == TaskState::Cancelled) {
            return true;
        }
        const auto path = work.onDisk.constFind(task->number);
        if (path == work.onDisk.cend() || stateOf(*path, false) != FileState::Here ||
            QFileInfo(*path).lastModified() >= task->createdAt) {
            return false; // it may be the one it is downloading
        }
        returned.append(id); // with its disk
        return true;
    });
    if (!returned.isEmpty()) {
        withdraw(work, returned);
    }
    work.replaced.removeIf([this](const QHash<qint64, Task>::iterator& row) {
        const auto task = services_.downloads.task(row.key());
        return !task || task->state == TaskState::Completed;
    });
    // Saved for later, it waits until it is followed.
    const bool linked = work.wanted && !reading.forLater && fill(slug, work, reading);
    std::optional<BinnedEpisodes> gone;
    if (!work.finished.isEmpty() && services_.downloads.disks().ready()) {
        bool waits = false;
        if (work.rule.binWatched) {
            gone = bin(slug, reading.title, reading.episodes, waits);
        }
        if (!waits) {
            work.finished.clear();
        }
    }
    if (std::exchange(work.reunited, false) || linked) {
        services_.library.announce(slug);
    }
    return gone;
}

bool KeepAhead::isHeld(const QString& slug, const Work& work,
                       const library::EpisodeState& episode) const {
    auto& downloads = services_.downloads;
    const auto away = work.away.value(episode.number);
    const auto task = downloads.activeTaskFor(slug, episode.number);
    return (!episode.filePath.isEmpty() && !downloads.disks().isLost(episode.filePath)) ||
           (!away.isEmpty() && !downloads.disks().isLost(away)) || (task && task->inQueue()) ||
           downloads.recordPending(slug, episode.number);
}

QList<double> KeepAhead::wantedOf(const QString& slug, const Work& work,
                                  const Reading& reading) const {
    // The person starts it, when it is time.
    const auto left_for_later = [&](double number) {
        return services_.downloads.activeTaskFor(slug, number).value_or(Task{}).held;
    };
    QList<double> wanted;
    for (const auto& episode : reading.episodes) {
        // From the episode "Continuar" plays.
        if (reading.resume && episode.number >= *reading.resume && !watched(episode) &&
            wanted.size() < work.rule.episodes &&
            (isHeld(slug, work, episode) ||
             (!work.skipped.contains(episode.number) && !left_for_later(episode.number)))) {
            wanted.append(episode.number);
        }
    }
    return wanted;
}

bool KeepAhead::fill(const QString& slug, Work& work, const Reading& reading) {
    auto& downloads = services_.downloads;
    const auto settings = services_.settings();
    const auto wanted = wantedOf(slug, work, reading);
    qint64 largest = 0;
    QList<double> missing;
    // Looked at again once the disks say which ones are lost, or the library lets go of one that
    // was deleted: another takes its place.
    bool unsettled = !downloads.disks().ready();
    for (const auto& episode : reading.episodes) {
        largest = std::max(largest, episode.fileSize);
        if (!wanted.contains(episode.number)) {
            continue;
        }
        if (!isHeld(slug, work, episode)) {
            missing.append(episode.number);
        } else if (!episode.filePath.isEmpty()) {
            unsettled = unsettled || downloads.disks().file(episode.filePath) == FileState::Deleted;
        }
    }
    work.wanted = unsettled;
    if (missing.isEmpty()) {
        return false;
    }
    if (settings.directory.isEmpty() || wouldHide(settings.directory, work)) {
        work.wanted = true; // once the folder, or its disk, is back
        return false;
    }
    // Put back since the disks were looked at.
    missing.removeIf([&](double number) {
        const auto* episode = find(reading.episodes, number);
        const auto path =
            episode && !episode->filePath.isEmpty() ? episode->filePath : work.away.value(number);
        if (path.isEmpty() || !isHere(stateOf(path, false))) {
            return false;
        }
        downloads.disks().learn({path});
        return true;
    });
    const auto folder =
        services_.library.repository().workFolder(settings.directory, slug, reading.title);
    if (!folder) {
        qWarning("keep ahead: %s", qPrintable(folder.error().message));
        work.wanted = true;
        return false;
    }
    if (!isUsable(*folder) || (QFileInfo::exists(*folder) && !QFileInfo(*folder).isReadable())) {
        work.wanted = true; // what it has cannot be told
        return false;
    }
    const auto linked = linkPresent(slug, reading.title, *folder, missing, work);
    if (!linked) {
        qWarning("keep ahead: %s", qPrintable(linked.error().message));
        work.wanted = true;
        return false;
    }
    if (missing.isEmpty()) {
        return *linked;
    }
    const auto free = services_.freeSpace(*folder);
    auto room = free - kSpaceMargin;
    for (const auto& task : downloads.tasks()) {
        if (!downloads.disks().shareDisk(*folder, folderOf(task.targetPath))) {
            continue;
        }
        if (task.state == TaskState::Failed && task.issue == TaskIssue::NoSpace &&
            free < std::max(task.issueDetail.toLongLong(), 2 * task.bytesTotal)) {
            work.wanted = true; // it would only pile up failed downloads
            return *linked;
        }
        if (task.inQueue() && task.state != TaskState::Failed) {
            // A half with holes in it has yet to take what it says it has.
            const auto done =
                task.bytesDone > 0 && !task.handedOver()
                    ? std::min(task.bytesDone, DownloadManager::heldBy(task.targetPath))
                    : task.bytesDone;
            room -= std::max<qint64>(0, (task.bytesTotal > 0 ? task.bytesTotal : largest) - done);
        }
    }
    // A MEGA file takes twice its size until it is checked.
    while (!missing.isEmpty() && room < largest * (missing.size() + 1)) {
        missing.removeLast();
        work.wanted = true; // the rest, once there is room
    }
    if (missing.isEmpty()) {
        return *linked;
    }
    QHash<double, Task> finished;
    for (const auto& task : downloads.tasks()) {
        if (task.slug == slug && task.state == TaskState::Completed) {
            finished.insert(task.number, task);
        }
    }
    const auto queued =
        downloads.enqueueMany(slug, missing, reading.title, TaskOrigin::Automatic, {}, settings);
    if (!queued) {
        qWarning("keep ahead: %s", qPrintable(queued.error()));
        work.wanted = true;
        return *linked;
    }
    for (const auto id : queued->taskIds) {
        const auto number = downloads.task(id)->number;
        work.queued.insert(id);
        if (const auto* episode = find(reading.episodes, number);
            (episode && !episode->filePath.isEmpty()) || work.away.contains(number)) {
            work.again.insert(id);
        }
        if (const auto row = finished.constFind(number); row != finished.cend()) {
            work.replaced.insert(id, *row);
        }
    }
    return *linked;
}

Stored<bool> KeepAhead::linkPresent(const QString& slug, const QString& title,
                                    const QString& folder, QList<double>& missing, Work& work) {
    auto& repository = services_.library.repository();
    const auto files = QDir(folder).entryInfoList(QDir::Files | QDir::NoSymLinks, QDir::Name);
    const auto is_of = [&](const QFileInfo& file, double number) {
        const auto name = QFileInfo(util::downloadBasePath(folder, title, number)).fileName();
        const auto episode = QFileInfo(episodeOf(file.filePath())).fileName();
        return episode != file.fileName() && episode.compare(name, util::kPathCase) == 0;
    };
    if (std::ranges::none_of(files, [&](const QFileInfo& file) {
            return std::ranges::any_of(missing, [&](double number) { return is_of(file, number); });
        })) {
        return false;
    }
    // Two works of the same title in one folder: nobody can tell whose a new video is.
    const auto shared = repository.holdsOthers(folder, slug);
    if (!shared) {
        return std::unexpected(shared.error());
    }
    const auto keeps_away = [&](const Work& other) {
        return &other != &work && std::ranges::any_of(other.away, [&](const QString& path) {
            return util::isInside(path, folder);
        });
    };
    if (*shared || std::ranges::any_of(std::as_const(works_), keeps_away)) {
        return false;
    }
    bool linked = false;
    for (const auto number : QList(missing)) {
        bool written = false;
        const auto video = std::ranges::find_if(files, [&](const QFileInfo& file) {
            if (!is_of(file, number)) {
                return false;
            }
            const auto state = stateOf(file.absoluteFilePath(), true);
            written = written || state != FileState::Here;
            return state == FileState::Here && QFileInfo(file.absoluteFilePath()).size() > 0;
        });
        if (video == files.end()) {
            if (written) {
                missing.removeOne(number);
                work.wanted = true;
                lookAgain(slug);
            }
            continue;
        }
        const auto path = video->absoluteFilePath();
        const auto holds = repository.episodeFileMappings(path);
        if (!holds) {
            return std::unexpected(holds.error());
        }
        if (!holds->isEmpty()) {
            continue; // another episode's, as the person said
        }
        if (auto stored = repository.setEpisodeFile(slug, number, path, QFileInfo(path).size());
            !stored) {
            return std::unexpected(stored.error());
        }
        work.onDisk.insert(number, path);
        work.files.insert(path);
        missing.removeOne(number);
        linked = true;
    }
    return linked;
}

std::optional<BinnedEpisodes> KeepAhead::bin(const QString& slug, const QString& title,
                                             const Episodes& episodes, bool& waits) {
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
    const EpisodeState* latest = nullptr;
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
    auto& disks = services_.downloads.disks();
    disks.lookAgain(); // what goes to the bin is on its own disk as it just answered
    QList<double> going;
    for (const auto& episode : episodes) {
        if (!watched(episode) || episode.filePath.isEmpty() || staying.contains(episode.number)) {
            continue;
        }
        const auto state = disks.file(episode.filePath);
        // Nor before it is seen on the disk there is, which one just taken may be.
        const bool seen = state != FileState::Here || !disks.isLost(episode.filePath);
        if (util::isInside(episode.filePath, directory) &&
            (isAway(state) || state == FileState::Unknown || !seen)) {
            waits = true;
        } else if (mayGo(slug, episode, directory)) {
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

bool KeepAhead::mayGo(const QString& slug, const EpisodeState& episode, const QString& directory) {
    const auto task = services_.downloads.activeTaskFor(slug, episode.number);
    if (directory.isEmpty() || (task && task->inQueue())) {
        return false;
    }
    const auto& repository = services_.library.repository();
    const auto files = repository.episodeLocations(slug, episode.number);
    return files && !files->isEmpty() &&
           std::ranges::all_of(*files, [&](const library::EpisodeLocation& file) {
               const auto holds = repository.episodeFileMappings(file.path);
               const QFileInfo video(file.path);
               return util::isInside(file.path, directory) && video.isFile() &&
                      // The one the library has, not another of the same name.
                      video.size() == file.size && holds && holds->size() == 1 &&
                      stateOf(file.path, false) == FileState::Here;
           });
}

void KeepAhead::remember(const char* kind, const QString& slug, double number,
                         const QString& path) {
    note(nameOf(kind, slug, number) + (path.isEmpty() ? QString() : u'/' + path), true);
}

void KeepAhead::forget(const char* kind, const QString& slug, double number) {
    note(nameOf(kind, slug, number), false); // with its path
}

Stored<void> KeepAhead::forgetWork(const QString& slug) {
    for (const auto* kind : {kBin, kSkip, kKeep, kAway}) {
        if (auto gone = deleteNotes(services_.database, prefixOf(kind) + slug); !gone) {
            return gone;
        }
    }
    return {};
}

void KeepAhead::dropNotes(const QString& slug) {
    unsaved_.removeIf([&slug](const Note& note) {
        return std::ranges::any_of(std::array{kSkip, kKeep, kAway}, [&](const char* kind) {
            return note.name.startsWith(prefixOf(kind) + slug + u'/');
        });
    });
}

} // namespace animehub::downloads
