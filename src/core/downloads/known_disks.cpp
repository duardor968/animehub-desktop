#include "known_disks.h"

#include "leftovers.h"
#include "util/file_names.h"
#include "util/in_pool.h"

#include <QDir>
#include <QFileInfo>
#include <QSqlQuery>
#include <QUrl>

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <utility>

namespace animehub::downloads {
using namespace Qt::StringLiterals;

namespace {

const auto kPlace = u"volume/"_s;
const auto kVideo = u"video/"_s;
const auto kNowhere = u"?"_s; // where a file nobody has seen is

enum class Presence {
    There,
    Missing,
    Unreadable, // there may be something, and nobody lets AnimeHub see it
};

// Of what a path leads to: Qt says a junction is there though its disk is not.
Presence presenceOf(const QString& path) {
    std::error_code error;
    const auto status = std::filesystem::status(QFileInfo(path).filesystemFilePath(), error);
    if (std::filesystem::exists(status)) {
        return Presence::There;
    }
    return error == std::errc::permission_denied || error == std::errc::operation_not_permitted
               ? Presence::Unreadable
               : Presence::Missing;
}

QString clean(const QString& folder) {
    return QDir::cleanPath(QDir::fromNativeSeparators(folder));
}

QString keyOf(const QString& folder) {
    return util::kPathCase == Qt::CaseInsensitive ? clean(folder).toLower() : clean(folder);
}

QString folderOf(const QString& path) {
    return clean(QFileInfo(path).absolutePath());
}

} // namespace

const KnownDisks::Place* KnownDisks::Known::of(const QString& folder) const {
    const auto place = memory.places.constFind(keyOf(folder));
    return place == memory.places.cend() ? nullptr : &*place;
}

QString KnownDisks::Known::placeOf(const QString& folder) const {
    return !directory.isEmpty() && util::isInside(folder, directory) ? clean(directory)
                                                                     : folderOf(folder);
}

KnownDisks::Found KnownDisks::Known::place(const QString& folder) const {
    auto at = clean(folder);
    while (true) {
        const auto presence = presenceOf(at);
        if (presence == Presence::There) {
            break;
        }
        if (presence == Presence::Unreadable) {
            return {};
        }
        const auto around = folderOf(at);
        if (isLink(at) || around == at) {
            return {.state = FileState::Away}; // what the link leads to, or the disk itself
        }
        at = around;
    }
    const auto* place = of(folder);
    const auto volume = volumeId(at);
    if (volume.isEmpty()) {
        return {}; // it does not say which one it is
    }
    if (!place) {
        // Nothing was ever seen there.
        return {.state = ready ? FileState::Here : FileState::Unknown, .volume = volume};
    }
    if (place->volumes.contains(volume)) {
        // Renamed or deleted with all it had: nobody can tell.
        return {.state = at == clean(folder) ? FileState::Here : FileState::Unknown,
                .volume = volume};
    }
    return {.state = FileState::Away, .volume = volume};
}

KnownDisks::Found KnownDisks::Known::folder(const QString& folder, Seen& seen) const {
    const auto around = placeOf(folder);
    auto place = seen.constFind(keyOf(around));
    if (place == seen.cend()) {
        place = seen.insert(keyOf(around), this->place(around));
    }
    if (keyOf(folder) == keyOf(around)) {
        return *place;
    }
    const auto presence = presenceOf(folder);
    if (presence == Presence::Unreadable) {
        return {};
    }
    const bool there = presence == Presence::There;
    if (!there && isLink(folder)) {
        return {.state = FileState::Away};
    }
    if (const auto* own = of(folder)) {
        if (!there) {
            return place->state == FileState::Away ? *place : Found{};
        }
        const auto volume = volumeId(folder);
        return {.state = own->volumes.contains(volume) ? FileState::Here
                         : volume.isEmpty()            ? FileState::Unknown
                                                       : FileState::Away,
                .volume = volume};
    }
    if (place->state != FileState::Here || there) {
        return *place;
    }
    return {.state = FileState::Deleted, .volume = place->volume};
}

FileState KnownDisks::Known::file(const QString& path, Seen& seen) const {
    const auto presence = presenceOf(path);
    if (presence == Presence::Unreadable) {
        return FileState::Unknown;
    }
    if (presence == Presence::Missing && isLink(path)) {
        return FileState::Away;
    }
    const auto at = folderOf(path);
    const auto state = folder(at, seen).state;
    if (presence == Presence::There) {
        // The same name on another disk is another file, until the rest of them say otherwise.
        return state == FileState::Away ? state : FileState::Here;
    }
    if (state != FileState::Here && state != FileState::Deleted) {
        return state;
    }
    const auto* place = disksOf(at);
    if (neverSaw(path)) {
        return ready ? FileState::Lost : FileState::Unknown;
    }
    const auto video = memory.videos.constFind(keyOf(path));
    if (!place || (video == memory.videos.cend() && place->volumes.size() != 1)) {
        return FileState::Unknown; // the library has it since a moment ago
    }
    const auto disk = video == memory.videos.cend() ? *place->volumes.cbegin() : video->volume;
    // Its disk may have gone since it was looked at, and taken the file with it, or come back.
    Seen now;
    const auto again = folder(at, now);
    if (again.state != FileState::Here && again.state != FileState::Deleted) {
        return again.state;
    }
    const auto volume = again.state == FileState::Here ? volumeId(at) : again.volume;
    if (volume != disk) {
        return place->volumes.contains(volume) ? FileState::Lost : FileState::Unknown;
    }
    return presenceOf(path) == Presence::There ? FileState::Here : FileState::Deleted;
}

bool KnownDisks::Known::neverSaw(const QString& path) const {
    const auto video = memory.videos.constFind(keyOf(path));
    return video != memory.videos.cend() && video->volume.isEmpty();
}

const KnownDisks::Place* KnownDisks::Known::disksOf(const QString& folder) const {
    const auto* own = of(folder);
    return own ? own : of(placeOf(folder));
}

QSet<QString> KnownDisks::Memory::rows() const {
    const auto row = [](const QString& kind, const QString& volume, const QString& path) {
        return kind + QString::fromLatin1(QUrl::toPercentEncoding(volume)) + u'/' + path;
    };
    QSet<QString> names;
    for (const auto& place : places) {
        for (const auto& volume : place.volumes) {
            names.insert(row(kPlace, volume, place.folder));
        }
    }
    for (const auto& video : videos) {
        names.insert(row(kVideo, video.volume.isEmpty() ? kNowhere : video.volume, video.path));
    }
    return names;
}

KnownDisks::Memory KnownDisks::Known::learnt(const QStringList& files) const {
    struct Folder {
        QString path;
        QStringList here;
        QStringList missing;
    };
    QHash<QString, Folder> folders;
    for (const auto& path : files) {
        const auto at = folderOf(path);
        auto& folder = folders[keyOf(at)];
        folder.path = at;
        (presenceOf(path) == Presence::There ? folder.here : folder.missing).append(path);
    }

    struct Group {
        QString folder;
        QString volume;   // of those that are here
        QStringList here; // where a disk says which one it is
        QStringList missing;
        bool unsure = false;
    };
    QHash<QString, Group> groups;
    QHash<QString, QString> volumes; // of the places
    Memory result{.places = memory.places, .videos = {}};
    for (const auto& folder : std::as_const(folders)) {
        const auto around = placeOf(folder.path);
        auto at = around;
        const auto volume = folder.here.isEmpty() ? QString() : volumeId(folder.path);
        if (!volume.isEmpty()) {
            const auto known = volumes.constFind(around);
            const auto& beside =
                known != volumes.cend() ? *known : *volumes.insert(around, volumeId(around));
            if (beside != volume) {
                at = folder.path;
            } else if (folder.missing.isEmpty() && keyOf(around) != keyOf(folder.path)) {
                result.places.remove(keyOf(folder.path)); // no longer a disk of its own
            }
        } else if (folder.here.isEmpty() && (isLink(folder.path) || of(folder.path))) {
            at = folder.path;
        }
        auto& group = groups[keyOf(at)];
        group.folder = at;
        group.missing.append(folder.missing);
        if (!volume.isEmpty()) {
            group.volume = volume;
            group.here.append(folder.here);
        } else if (!folder.here.isEmpty()) {
            group.unsure = true;
        }
    }

    for (const auto& group : std::as_const(groups)) {
        const auto never = [this](const QString& path) { return neverSaw(path); };
        const auto before = result.places.value(keyOf(group.folder)).volumes;
        auto now = before;
        if (!group.volume.isEmpty()) {
            if (group.missing.isEmpty() && !group.unsure) {
                now = {group.volume};      // every file is there, whatever disk that is
            } else if (before.isEmpty() || // else it may only have a copy of some of them
                       (std::ranges::any_of(group.here, never) &&
                        std::ranges::none_of(group.missing, never))) {
                now.insert(group.volume); // the disk that was not there the first time
            }
        }
        if (!now.isEmpty()) {
            result.places.insert(keyOf(group.folder), {.folder = group.folder, .volumes = now});
        }
        const bool own = now.contains(group.volume);
        for (const auto& path : own&& now.size() > 1 ? group.here : QStringList()) {
            result.videos.insert(keyOf(path), {.path = path, .volume = group.volume});
        }
        for (const auto& path : own ? group.missing : group.missing + group.here) {
            if (const auto video = memory.videos.constFind(keyOf(path));
                video != memory.videos.cend()) {
                result.videos.insert(keyOf(path), *video);
            } else if (before.size() != 1) {
                // Deleted before AnimeHub looked, or on a disk that was not there: nobody can tell.
                result.videos.insert(keyOf(path), {.path = path, .volume = {}});
            } else if (now.size() > 1) {
                result.videos.insert(keyOf(path), {.path = path, .volume = *before.cbegin()});
            }
        }
    }
    return result;
}

KnownDisks::KnownDisks(storage::Database& database, VolumeId volume_id,
                       std::chrono::milliseconds interval, QObject* parent)
    : QObject(parent), database_(database) {
    known_.volumeId = std::move(volume_id);
    timer_.setInterval(interval);
    connect(&timer_, &QTimer::timeout, this, &KnownDisks::lookForAway);
}

void KnownDisks::start(const QString& directory) {
    if (started_ && known_.directory == directory) {
        return;
    }
    load();
    if (started_) {
        // What is inside the new one is on its disk, but for what is on one of its own.
        auto memory = known_.memory;
        const auto volume = known_.volumeId(directory);
        memory.places.removeIf([&](const QHash<QString, Place>::iterator& place) {
            return place->volumes.contains(volume) && util::isInside(place->folder, directory) &&
                   keyOf(place->folder) != keyOf(directory);
        });
        put(memory);
    }
    known_.directory = directory;
    if (std::exchange(started_, true)) {
        accept(directory);
    }
    known_.ready = false;
    lookAgain();
    survey();
}

void KnownDisks::forgetAll() {
    loaded_ = true;
    known_.memory = {};
    known_.ready = false;
    lookAgain();
    if (const auto gone =
            database_.run(QStringLiteral("DELETE FROM maintenance WHERE name LIKE 'volume/%' OR "
                                         "name LIKE 'video/%'"));
        !gone) {
        qWarning("known disks: %s", qPrintable(gone.error().message));
        unsaved_ = true;
    } else {
        saved_.clear();
        unsaved_ = false;
    }
    if (started_) {
        survey(); // what one that is running finds, it finds with what is forgotten now
    }
}

void KnownDisks::watch(const QString& folder, const Found& found, bool lost) {
    const auto* place = known_.disksOf(folder);
    const bool settled = !lost && (!place || place->volumes.size() == 1);
    if (!known_.ready ||
        (settled && found.state != FileState::Away && found.state != FileState::Unknown)) {
        return;
    }
    away_.insert(clean(folder), found);
    if (!timer_.isActive()) {
        timer_.start();
    }
}

void KnownDisks::ask(const QString& folder, const Found& found, bool lost) {
    const auto before = away_.size();
    watch(folder, found, lost);
    if (away_.size() == before || found.state == FileState::Here || std::exchange(telling_, true)) {
        return;
    }
    // Later: who asks is in the middle of something.
    QMetaObject::invokeMethod(
        this,
        [this] {
            telling_ = false;
            emit left();
        },
        Qt::QueuedConnection);
}

FileState KnownDisks::folder(const QString& folder) {
    load();
    const auto found = known_.folder(folder, seen_);
    ask(folder, found);
    return found.state;
}

bool KnownDisks::isOwn(const QString& folder) {
    load();
    const auto found = known_.folder(folder, seen_);
    ask(folder, found);
    return found.state == FileState::Here && known_.disksOf(folder);
}

bool KnownDisks::isApart(const QString& path) {
    load();
    return known_.memory.videos.contains(keyOf(path));
}

bool KnownDisks::isLost(const QString& path) {
    if (!isApart(path)) {
        return false;
    }
    const auto state = file(path);
    return state == FileState::Lost || (state == FileState::Away && known_.neverSaw(path));
}

FileState KnownDisks::file(const QString& path) {
    load();
    const auto state = known_.file(path, seen_);
    const auto at = folderOf(path);
    if (const auto* place = known_.disksOf(at);
        (state != FileState::Here && state != FileState::Deleted) ||
        (place && place->volumes.size() > 1)) {
        ask(at, known_.folder(at, seen_), state == FileState::Lost);
    }
    return state;
}

bool KnownDisks::find(const QStringList& paths,
                      std::function<void(const QHash<QString, FileState>&)> then) {
    if (!known_.ready) {
        return false;
    }
    struct Answer {
        QHash<QString, FileState> files;
        QHash<QString, Found> folders;
        QSet<QString> lost; // the folders of those that are
        QStringList seen;   // for the first time
    };
    util::inPool(
        this,
        [known = known_, paths] {
            Answer answer;
            Seen seen;
            for (const auto& path : paths) {
                if (presenceOf(path) == Presence::There) {
                    if (known.neverSaw(path)) {
                        answer.seen.append(path);
                    }
                    continue;
                }
                const auto state = known.file(path, seen);
                if (state != FileState::Here) {
                    answer.files.insert(path, state);
                    answer.folders.insert(folderOf(path), known.folder(folderOf(path), seen));
                    if (state == FileState::Lost) {
                        answer.lost.insert(folderOf(path));
                    }
                }
            }
            return answer;
        },
        [this, paths, then = std::move(then), memory = known_.memory,
         directory = known_.directory](const Answer& answer) {
            // By what is known now, which may be less.
            if (!known_.ready) {
                connect(
                    this, &KnownDisks::changed, this, [this, paths, then] { find(paths, then); },
                    Qt::SingleShotConnection);
                return;
            }
            if (known_.memory != memory || known_.directory != directory) {
                find(paths, then);
                return;
            }
            for (const auto& [folder, found] : answer.folders.asKeyValueRange()) {
                watch(folder, found, answer.lost.contains(folder));
            }
            learn(answer.seen);
            then(answer.files);
        });
    return true;
}

bool KnownDisks::isOnAnother(const QString& folder) {
    load();
    const auto found = known_.folder(folder, seen_);
    return found.state == FileState::Away && !found.volume.isEmpty() &&
           found.volume != known_.volumeId(QDir::rootPath()) &&
           found.volume != known_.volumeId(QDir::homePath());
}

bool KnownDisks::accept(const QString& folder) {
    load();
    lookAgain();
    const auto around = known_.placeOf(folder);
    const auto place = known_.place(around);
    // One of its own, when the disk of those around it is there.
    const bool own = place.state == FileState::Here && known_.of(folder);
    const auto at = own ? folder : around;
    const auto* known = known_.of(at);
    if (!known) {
        return presenceOf(at) == Presence::There; // of nobody's yet
    }
    const auto volume = own ? known_.volumeId(folder) : place.volume;
    if (volume.isEmpty()) {
        return false;
    }
    if (!known->volumes.contains(volume)) {
        auto memory = known_.memory;
        memory.places[keyOf(at)].volumes.insert(volume);
        put(memory);
        survey(); // which videos are on which
    }
    return true;
}

bool KnownDisks::make(const QString& folder) {
    load();
    const auto at = known_.placeOf(folder);
    if (known_.of(at) && known_.place(at).state == FileState::Unknown) {
        const auto files = this->files();
        if (!files) {
            return false;
        }
        const auto volume = known_.place(at).volume;
        auto memory = known_.memory;
        for (const auto& path : *files) {
            const auto video = memory.videos.constFind(keyOf(path));
            if (util::isInside(path, at) && presenceOf(path) == Presence::Missing &&
                (video == memory.videos.cend() || video->volume == volume)) {
                memory.videos.insert(keyOf(path), {.path = path, .volume = {}});
            }
        }
        if (!put(memory)) {
            return false; // the next start would take them for deleted
        }
    }
    lookAgain();
    return QDir().mkpath(folder);
}

void KnownDisks::learn(const QStringList& files) {
    if (!started_) {
        return;
    }
    if (!known_.ready) {
        unlearnt_.unite(QSet<QString>(files.cbegin(), files.cend()));
        return;
    }
    auto memory = known_.memory;
    QHash<QString, QString> volumes; // of their folders
    bool strange = false;
    for (const auto& path : files) {
        const auto folder = folderOf(path);
        const auto asked = volumes.constFind(folder);
        const auto volume =
            asked != volumes.cend() ? *asked : *volumes.insert(folder, known_.volumeId(folder));
        if (volume.isEmpty()) {
            continue;
        }
        const auto around = known_.placeOf(folder);
        auto place = memory.places.constFind(keyOf(folder));
        const bool own = place != memory.places.cend();
        if (!own) {
            place = memory.places.constFind(keyOf(around));
        }
        if (place == memory.places.cend() || !place->volumes.contains(volume)) {
            const bool apart = !own && known_.volumeId(around) != volume;
            if (place != memory.places.cend() && !apart) {
                strange = true; // only all the files can say
                continue;
            }
            const auto at = apart ? folder : around;
            place = memory.places.insert(keyOf(at), {.folder = at, .volumes = {volume}});
        }
        const bool several = place->volumes.size() > 1;
        if ((several || memory.videos.contains(keyOf(path))) &&
            presenceOf(path) == Presence::There) {
            if (several) {
                memory.videos.insert(keyOf(path), {.path = path, .volume = volume});
            } else {
                memory.videos.remove(keyOf(path));
            }
        }
    }
    put(memory);
    if (strange) {
        survey();
    }
}

void KnownDisks::load() {
    if (loaded_) {
        return;
    }
    auto rows =
        database_.run(QStringLiteral("SELECT name FROM maintenance WHERE name LIKE 'volume/%' OR "
                                     "name LIKE 'video/%'"));
    if (!rows) {
        qWarning("known disks: %s", qPrintable(rows.error().message));
        return; // nothing is known: nothing is done
    }
    loaded_ = true;
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        saved_.insert(name);
        const bool video = name.startsWith(kVideo);
        const auto start = (video ? kVideo : kPlace).size();
        const auto end = name.indexOf(u'/', start);
        if (end < 0) {
            continue;
        }
        const auto path = name.sliced(end + 1);
        const auto volume = QUrl::fromPercentEncoding(name.sliced(start, end - start).toLatin1());
        if (video) {
            known_.memory.videos.insert(
                keyOf(path), {.path = path, .volume = volume == kNowhere ? QString() : volume});
        } else {
            auto& place = known_.memory.places[keyOf(path)];
            place.folder = path;
            place.volumes.insert(volume);
        }
    }
}

bool KnownDisks::put(const Memory& memory) {
    lookAgain();
    if (memory != known_.memory) {
        known_.memory = memory;
        again_ = surveying_;
        unsaved_ = true;
    }
    if (!unsaved_) {
        return true;
    }
    const auto now = memory.rows();
    const auto saved = database_.transaction([&]() -> storage::Stored<void> {
        for (const auto& name : saved_ - now) {
            if (auto gone =
                    database_.run(QStringLiteral("DELETE FROM maintenance WHERE name = ?"), {name});
                !gone) {
                return std::unexpected(gone.error());
            }
        }
        for (const auto& name : now - saved_) {
            if (auto row = database_.run(
                    QStringLiteral("INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, "
                                   "?)"),
                    {name, storage::nowMs()});
                !row) {
                return std::unexpected(row.error());
            }
        }
        return {};
    });
    if (!saved) {
        // Known until AnimeHub closes; the next start learns it again.
        qWarning("known disks: %s", qPrintable(saved.error().message));
        return false;
    }
    saved_ = now;
    unsaved_ = false;
    return true;
}

std::optional<QStringList> KnownDisks::files() {
    auto rows = database_.run(QStringLiteral(
        "SELECT f.path, 0 FROM episode_file e JOIN media_file f ON f.id = e.file_id UNION ALL "
        "SELECT name, 1 FROM maintenance WHERE name LIKE 'keep\\_ahead.away/%' ESCAPE '\\'"));
    if (!rows) {
        qWarning("known disks: %s", qPrintable(rows.error().message));
        return std::nullopt;
    }
    QStringList files;
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        if (rows->value(1).toInt() == 0) {
            files.append(name);
        } else if (const auto path = name.section(u'/', 3); !path.isEmpty()) {
            files.append(path); // after the work and its episode
        }
    }
    return files;
}

void KnownDisks::survey() {
    if (surveying_) {
        again_ = true;
        return;
    }
    load();
    const auto files = loaded_ ? this->files() : std::nullopt;
    if (!files) {
        return; // nothing is known: nothing is done
    }
    if (files->isEmpty()) {
        // Nothing to look for. Said later: who learns a folder is in the middle of something.
        known_.ready = true;
        lookAgain();
        QMetaObject::invokeMethod(this, &KnownDisks::announce, Qt::QueuedConnection);
        return;
    }
    surveying_ = true;
    again_ = false;
    util::inPool(
        this, [known = known_, files = *files] { return known.learnt(files); },
        [this](const Memory& memory) {
            surveying_ = false;
            if (std::exchange(again_, false)) {
                survey();
                return;
            }
            put(memory);
            announce();
        });
}

void KnownDisks::announce() {
    known_.ready = true;
    lookAgain();
    learn(std::exchange(unlearnt_, {}).values());
    // Whoever still waits for a disk asks for it again.
    away_.clear();
    timer_.stop();
    emit changed();
}

void KnownDisks::lookForAway() {
    if (looking_ || surveying_) {
        return;
    }
    struct Look {
        bool changed = false;
        Volumes strangers;
    };
    looking_ = true;
    util::inPool(
        this,
        [known = known_, away = away_] {
            Look look;
            Seen seen;
            for (const auto& [folder, before] : away.asKeyValueRange()) {
                const auto now = known.folder(folder, seen);
                look.changed = look.changed || now != before;
                if (now.state != FileState::Here && presenceOf(folder) == Presence::There) {
                    look.strangers.insert(known.volumeId(folder));
                }
            }
            return look;
        },
        [this](const Look& look) {
            looking_ = false;
            const auto before = strangers_.size();
            strangers_.unite(look.strangers);
            if (strangers_.size() > before || look.changed) {
                survey(); // which of the library's files are there now
            }
        });
}

library::Whereabouts whereabouts(std::function<KnownDisks&()> disks) {
    const auto why = [](FileState state) {
        switch (state) {
        case FileState::Here:
        case FileState::BeingWritten:
            return library::Absence::None;
        case FileState::Deleted:
            return library::Absence::Deleted;
        case FileState::Away:
            return library::Absence::Away;
        case FileState::Unknown:
            break;
        }
        return library::Absence::Lost;
    };
    return {.of =
                [disks, why](const QString& path) {
                    disks().lookAgain();
                    return why(disks().file(path));
                },
            .missing =
                [disks, why](const QStringList& paths,
                             std::function<void(const library::Absences&)> then) {
                    return disks().find(paths, [why, then = std::move(then)](const auto& found) {
                        library::Absences absent;
                        for (const auto& [path, state] : found.asKeyValueRange()) {
                            absent.insert(path, why(state));
                        }
                        then(absent);
                    });
                }};
}

} // namespace animehub::downloads
