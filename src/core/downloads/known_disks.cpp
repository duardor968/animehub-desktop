#include "known_disks.h"

#include "leftovers.h"
#include "util/file_names.h"
#include "util/in_pool.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlQuery>
#include <QStorageInfo>
#include <QUrl>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <system_error>
#include <utility>

namespace animehub::downloads {
using namespace Qt::StringLiterals;

namespace {

const auto kPlace = u"volume/"_s;
const auto kMount = u"mount/"_s;
const auto kVideo = u"video/"_s;

enum class Presence {
    There,
    Missing,
    Unreadable, // there may be something: any answer but that there is no such file or folder
};

Presence presenceOf(const std::filesystem::file_status& status) {
    return std::filesystem::exists(status)                          ? Presence::There
           : status.type() == std::filesystem::file_type::not_found ? Presence::Missing
                                                                    : Presence::Unreadable;
}

// Of what a path leads to: Qt says a junction is there though its disk is not.
Presence presenceOf(const QString& path) {
    std::error_code error;
    return presenceOf(std::filesystem::status(QFileInfo(path).filesystemFilePath(), error));
}

QString clean(const QString& path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

struct FileThere {
    Presence presence = Presence::Missing;
    bool link = false; // to a file that may be on another disk
};

FileThere fileAt(const QString& path) {
    std::error_code error;
    const auto status =
        std::filesystem::symlink_status(QFileInfo(path).filesystemFilePath(), error);
    const bool link = std::filesystem::is_symlink(status);
    return {.presence = link ? presenceOf(path) : presenceOf(status), .link = link};
}

QString keyOf(const QString& path) {
    return util::kPathCase == Qt::CaseInsensitive ? clean(path).toLower() : clean(path);
}

QString folderOf(const QString& path) {
    return clean(QFileInfo(path).absolutePath());
}

bool isMountedOn(const platform::Volume& volume, const QString& folder) {
    return !volume.root.isEmpty() && (keyOf(volume.root) == keyOf(folder) ||
                                      keyOf(volume.root) == keyOf(util::realPath(folder)));
}

} // namespace

const KnownDisks::Place* KnownDisks::Memory::placeOf(const QString& folder) const {
    for (auto at = keyOf(folder);;) {
        if (const auto place = places.constFind(at); place != places.cend()) {
            return &*place;
        }
        const auto around = keyOf(folderOf(at));
        if (around == at) {
            return nullptr;
        }
        at = around;
    }
}

bool KnownDisks::Memory::had(const QString& folder, const QString& volume) const {
    const auto inside = util::withSlash(keyOf(folder));
    return std::ranges::any_of(videos.asKeyValueRange(), [&](const auto& video) {
        return video.first.startsWith(inside) &&
               (volume.isEmpty() || video.second.volume == volume);
    });
}

KnownDisks::Found KnownDisks::Known::look(const QString& folder, Seen& seen) const {
    const auto key = keyOf(folder);
    if (const auto found = seen.folders.constFind(key); found != seen.folders.cend()) {
        return *found;
    }
    const auto found = [&]() -> Found {
        auto at = clean(folder);
        bool unreadable = false;
        for (auto presence = presenceOf(at); presence != Presence::There;
             presence = presenceOf(at)) {
            unreadable = unreadable || presence == Presence::Unreadable;
            const auto around = folderOf(at);
            if (around == at || (presence == Presence::Missing && isLink(at))) {
                return {.state = FileState::Away}; // the disk itself, or what the link leads to
            }
            at = around;
        }
        if (!seen.volumes.contains(at)) {
            seen.volumes.insert(at, volumeOf(at));
        }
        const auto volume = seen.volumes.value(at);
        if (unreadable || volume.id.isEmpty()) {
            return {};
        }
        const bool there = keyOf(at) == key;
        const Found own{.state = there ? FileState::Here : FileState::Deleted, .volume = volume.id};
        const auto* place = memory.placeOf(folder);
        if (!place) {
            return there || ready ? own : Found{.volume = volume.id};
        }
        const bool alone = keyOf(place->folder) == key;
        if (place->volumes.contains(volume.id)) {
            // Its own, unless it is there because it has the place of the disk around it, whose
            // folder is in it.
            if (const auto* outer = alone ? memory.placeOf(folderOf(place->folder)) : nullptr;
                outer && outer != place) {
                if (const auto around = look(outer->folder, seen);
                    isAway(around.state) && around.volume == volume.id) {
                    return around;
                }
            }
            // Renamed, or deleted with all it had: nobody can tell.
            const bool took =
                !there && (alone ? memory.had(folder, volume.id)
                                 : look(place->folder, seen).state == FileState::Lost);
            return took ? Found{.state = FileState::Lost, .volume = volume.id} : own;
        }
        if (!alone) {
            if (const auto around = look(place->folder, seen); isAway(around.state)) {
                return {.state = around.state, .volume = volume.id};
            }
            if (!memory.had(folder)) {
                return own; // a link, or a disk mounted there, where no video was ever seen
            }
        }
        return {.state =
                    isAnother(volume, folder, at, seen) ? FileState::Replaced : FileState::Away,
                .volume = volume.id};
    }();
    seen.folders.insert(key, found);
    return found;
}

bool KnownDisks::Known::isAnother(const platform::Volume& volume, const QString& folder,
                                  const QString& at, Seen& seen) const {
    if (volume.temporary) {
        return false;
    }
    const bool there = keyOf(at) == keyOf(folder);
    if (there &&
        !QDir(at).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        return true;
    }
    // With nothing in it, it may be the mount point a disk left, which shows the one around it.
    if (const auto place = memory.places.constFind(keyOf(folder));
        there && place != memory.places.cend() && !place->mounted.isEmpty() &&
        !isMountedOn(volume, at)) {
        return false;
    }
    const auto volume_at = [&](const QString& path) {
        const auto cleaned = clean(path);
        if (const auto cached = seen.volumes.constFind(cleaned); cached != seen.volumes.cend()) {
            return *cached;
        }
        return *seen.volumes.insert(cleaned, volumeOf(cleaned));
    };
    return volume.id != volume_at(QDir::rootPath()).id &&
           volume.id != volume_at(QDir::homePath()).id &&
           (there || keyOf(volume.root) == keyOf(at)); // made there, or a disk still without it
}

FileState KnownDisks::Known::holding(const QString& folder, Seen& seen) const {
    const auto found = look(folder, seen);
    if (found != Found{}) {
        return found.state;
    }
    const auto* place = memory.placeOf(folder);
    return !place || place->volumes.contains(QString()) ? FileState::Here : FileState::Replaced;
}

FileState KnownDisks::Known::file(const QString& path, Seen& seen, QString* home) const {
    const auto [presence, link] = fileAt(path);
    const auto on = link ? homeOf(path) : folderOf(path);
    if (home) {
        *home = on;
    }
    if (presence == Presence::Unreadable) {
        return FileState::Unknown;
    }
    if (link) {
        if (const auto target = holding(on, seen); isAway(target)) {
            return target;
        }
    }
    const auto at = folderOf(path);
    const auto found = look(at, seen);
    if (presence == Presence::There) {
        if (found.state == FileState::Deleted || found.state == FileState::Lost) {
            seen = {}; // the folder was made since it was looked at
        }
        return holding(at, seen);
    }
    if (isAway(found.state)) {
        return found.state;
    }
    if (link) {
        // It leads to nothing on a disk that is there. One that was never seen may be another one.
        return memory.placeOf(on) || look(on, seen) == Found{} ? FileState::Lost : FileState::Away;
    }
    const auto video = memory.videos.constFind(keyOf(path));
    if (video == memory.videos.cend()) {
        return FileState::Lost;
    }
    // Its disk may have gone since it was looked at, and taken the file with it, or come back.
    Seen now;
    const auto again = look(at, now);
    if (isAway(again.state)) {
        return again.state;
    }
    if (again.volume != video->volume || again.state == FileState::Lost) {
        return FileState::Lost;
    }
    if (presenceOf(path) != Presence::Missing) {
        return file(path, now); // it has just come back
    }
    return FileState::Deleted;
}

std::optional<KnownDisks::Sight> KnownDisks::Known::sightOf(const QString& folder,
                                                            Seen* seen) const {
    const auto volume_at = [&](const QString& path) {
        if (seen) {
            if (const auto cached = seen->volumes.constFind(path); cached != seen->volumes.cend()) {
                return *cached;
            }
        }
        const auto vol = volumeOf(path);
        if (seen) {
            seen->volumes.insert(path, vol);
        }
        return vol;
    };
    const auto disk = volume_at(folder);
    const auto& volume = disk.id;
    if (volume.isEmpty()) {
        return std::nullopt; // it is not there, or does not say which one it is
    }
    Sight sight{.folder = folder, .volume = volume, .top = folder};
    if (const auto* place = memory.placeOf(folder)) {
        if (place->volumes.contains(volume)) {
            return sight; // nothing to learn of the folder
        }
        sight.around = place->folder;
        sight.aroundVolume = volume_at(place->folder).id;
    }
    for (const auto& around :
         {util::isInside(folder, directory) ? clean(directory) : QString(), folderOf(folder)}) {
        if (!around.isEmpty() && volume_at(around).id == volume) {
            sight.top = around;
            break;
        }
    }
    for (const auto& each : {folder, sight.top}) {
        if (isMountedOn(disk, each)) {
            sight.mounts.append(each);
        }
    }
    return sight;
}

QList<KnownDisks::Sight> KnownDisks::Known::sightsOf(const QStringList& files) const {
    QHash<QString, QStringList> folders;
    for (const auto& path : files) {
        if (const auto [presence, link] = fileAt(path); presence == Presence::There) {
            folders[folderOf(path)].append(path);
            if (link) {
                folders[homeOf(path)]; // its disk is another's, maybe
            }
        }
    }
    QList<Sight> sights;
    for (const auto& [folder, paths] : std::as_const(folders).asKeyValueRange()) {
        if (auto sight = sightOf(folder)) {
            sight->paths = paths;
            sights.append(*std::move(sight));
        }
    }
    return sights;
}

QSet<QString> KnownDisks::Memory::rows() const {
    QHash<QString, QString> encoded;
    const auto name = [&encoded](const QString& kind, const QString& volume, const QString& path) {
        auto& disk = encoded[volume];
        if (disk.isEmpty()) {
            disk = QString::fromLatin1(QUrl::toPercentEncoding(volume));
        }
        return kind + disk + u'/' + path;
    };
    QSet<QString> names;
    for (const auto& place : places) {
        for (const auto& volume : place.volumes) {
            names.insert(
                name(place.mounted.contains(volume) ? kMount : kPlace, volume, place.folder));
        }
    }
    for (const auto& video : videos) {
        names.insert(name(kVideo, video.volume, video.path));
    }
    return names;
}

KnownDisks::KnownDisks(storage::Database& database, VolumeOf volume_of,
                       std::chrono::milliseconds interval, QObject* parent,
                       library::DiskRequests::Patience patience)
    : QObject(parent), database_(database),
      patience_(patience
                    ? std::move(patience)
                    : [](QSemaphore& answered,
                         auto at_most) { return answered.tryAcquire(1, QDeadlineTimer(at_most)); }),
      requests_([this](const auto& paths) { return lookAt(paths); },
                [this](const auto& paths) { return hasFound(paths); }, patience_) {
    known_.volumeOf = std::move(volume_of);
    timer_.setInterval(interval);
    connect(&timer_, &QTimer::timeout, this, &KnownDisks::lookForChanges);
}

void KnownDisks::start(const QString& directory) {
    if (started_ && known_.directory == directory) {
        return;
    }
    load();
    known_.directory = directory;
    known_.ready = false;
    started_ = true;
    lookNow();
    survey();
}

void KnownDisks::forgetAll() {
    load();
    known_.ready = false;
    put({});
    if (started_) {
        survey();
    }
}

FileState KnownDisks::folder(const QString& folder) {
    load();
    const auto state = known_.look(folder, seen_).state;
    if (state != FileState::Here && state != FileState::Deleted) {
        miss(folder);
    }
    return state;
}

void KnownDisks::ask(const QString& folder, std::function<void(FileState)> then) {
    load();
    util::inPool(
        this,
        [known = known_, folder] {
            Seen seen;
            return known.look(folder, seen);
        },
        [this, folder, then = std::move(then)](const Found& found) {
            if (found.state != FileState::Here && found.state != FileState::Deleted) {
                watch(folder, found);
            }
            then(found.state);
        });
}

FileState KnownDisks::file(const QString& path) {
    load();
    auto file = seen_.files.value(keyOf(path));
    if (file.home.isEmpty()) {
        file.state = known_.file(path, seen_, &file.home);
    }
    if (file.state != FileState::Here && file.state != FileState::Deleted) {
        miss(file.home);
    }
    return file.state;
}

library::DiskRequests::Look KnownDisks::lookAt(const library::DiskRequests::Paths& paths) {
    load();
    return [this, known = known_, paths] {
        Seen seen;
        const auto look_place = [&known, &seen](const QString& folder, bool away) {
            if (const auto* place = known.memory.placeOf(folder)) {
                static_cast<void>(known.look(place->folder, seen)); // for isLost() / take()
                if (away) {
                    for (const auto& each : known.memory.places) {
                        if (util::isInside(each.folder, place->folder)) {
                            static_cast<void>(known.look(each.folder, seen));
                        }
                    }
                }
            }
        };
        QHash<QString, Seen::File> files;
        for (const auto& path : paths.files) {
            auto& file = files[keyOf(path)];
            file.state = known.file(path, seen, &file.home);
            const bool away = isAway(file.state);
            look_place(folderOf(path), away);
            if (!file.home.isEmpty()) {
                look_place(file.home, away);
            }
        }
        for (const auto& folder : paths.folders) {
            const auto found = known.look(folder, seen);
            if (known.memory.placeOf(folder)) {
                look_place(folder, isAway(found.state));
            } else if (!known.directory.isEmpty() && util::isInside(folder, known.directory)) {
                static_cast<void>(known.look(known.directory, seen)); // for expect()
            }
            if (const auto around = folderOf(folder);
                !around.isEmpty() && around != clean(folder) && !seen.volumes.contains(around) &&
                presenceOf(around) == Presence::There) {
                seen.volumes.insert(around, known.volumeOf(around)); // for sightOf() / expect()
            }
        }
        seen.files = std::move(files);
        // Run by requests(), and so on this thread and while this is there.
        return [this, known, seen = std::move(seen)](const std::function<void()>& act) {
            return with(seen, known, act);
        };
    };
}

bool KnownDisks::hasFound(const library::DiskRequests::Paths& paths) const {
    return found_ &&
           std::ranges::all_of(
               paths.files,
               [this](const QString& path) { return seen_.files.contains(keyOf(path)); }) &&
           std::ranges::all_of(paths.folders, [this](const QString& folder) {
               return seen_.folders.contains(keyOf(folder));
           });
}

bool KnownDisks::with(const Seen& seen, const Known& known, const std::function<void()>& act) {
    if (known.memory != known_.memory || known.ready != known_.ready ||
        known.directory != known_.directory) {
        return false;
    }
    if (!act) {
        return true;
    }
    const auto before = std::exchange(seen_, seen);
    const bool found = std::exchange(found_, true);
    act();
    found_ = found && found_; // or `act` changed something
    seen_ = found_ ? before : Seen{};
    return true;
}

library::Whereabouts::Ask KnownDisks::asker() {
    load();
    return [known = known_,
            seen = std::make_shared<Seen>(found_ ? seen_ : Seen{})](const QString& path) {
        if (const auto file = seen->files.constFind(keyOf(path)); file != seen->files.cend()) {
            return file->state;
        }
        return known.file(path, *seen);
    };
}

bool KnownDisks::isLost(const QString& path) {
    load();
    if (!known_.ready) {
        return false;
    }
    const auto video = known_.memory.videos.constFind(keyOf(path));
    const auto* place = known_.memory.placeOf(folderOf(path));
    if (video == known_.memory.videos.cend() || !place) {
        return true;
    }
    const auto found = known_.look(place->folder, seen_);
    return place->volumes.contains(found.volume) && found.volume != video->volume;
}

QString KnownDisks::homeOf(const QString& file) {
    if (!isLink(file)) {
        return folderOf(file);
    }
    if (const auto real = util::realPath(file); !real.isEmpty()) {
        return folderOf(real);
    }
    auto at = file;
    for (int links = 0; links < 40 && isLink(at); ++links) { // as many as Linux follows
        at = QFileInfo(at).symLinkTarget();
    }
    return folderOf(at);
}

QString KnownDisks::Known::diskOf(const QString& folder, Seen& seen) const {
    const auto found = look(folder, seen);
    if (isAway(found.state) || !found.volume.isEmpty()) {
        return isAway(found.state) ? QString() : found.volume;
    }
    // One that does not say which one it is: the system's name for it tells it from the others.
    auto at = clean(folder);
    while (presenceOf(at) != Presence::There && folderOf(at) != at) {
        at = folderOf(at);
    }
    const auto real = util::realPath(at);
    return real.isEmpty() ? QString() : QString::fromLocal8Bit(QStorageInfo(real).device());
}

QString KnownDisks::diskOf(const QString& folder) const {
    if (found_) {
        return known_.diskOf(folder, seen_);
    }
    Seen seen;
    return known_.diskOf(folder, seen);
}

std::function<QString(const QString&)> KnownDisks::diskAsker() {
    load();
    return [known = known_, seen = std::make_shared<Seen>()](const QString& folder) {
        return known.diskOf(folder, *seen);
    };
}

QString KnownDisks::placeOf(const QString& folder) const {
    const auto* place = known_.memory.placeOf(folder);
    return place                                      ? place->folder
           : util::isInside(folder, known_.directory) ? clean(known_.directory)
                                                      : folder;
}

bool KnownDisks::shareDisk(const QString& folder, const QString& other) const {
    const auto* place = known_.memory.placeOf(folder);
    const auto* around = known_.memory.placeOf(other);
    return !place || !around || place == around || place->volumes.intersects(around->volumes);
}

bool KnownDisks::find(const QStringList& paths,
                      std::function<void(const library::FileStates&)> then) {
    if (!known_.ready) {
        return false;
    }
    struct Answer {
        library::FileStates files;
        QHash<QString, Found> folders; // of those a change matters to
        QList<Sight> seen;             // where they were not the last time
    };
    util::inPool(
        this,
        [known = known_, paths] {
            Answer answer;
            Seen seen;
            QStringList moved;
            for (const auto& path : paths) {
                QString home;
                const auto state = known.file(path, seen, &home);
                if (state == FileState::Here) {
                    const auto video = known.memory.videos.constFind(keyOf(path));
                    if (video == known.memory.videos.cend() ||
                        video->volume != known.look(folderOf(path), seen).volume) {
                        moved.append(path);
                    }
                    continue;
                }
                answer.files.insert(path, state);
                if (state != FileState::Deleted) {
                    answer.folders.insert(home, known.look(home, seen));
                }
            }
            answer.seen = known.sightsOf(moved);
            return answer;
        },
        [this, paths, then = std::move(then), memory = known_.memory](const Answer& answer) {
            if (known_.memory != memory) { // by what is known now, or will be
                if (!find(paths, then)) {
                    connect(
                        this, &KnownDisks::changed, this,
                        [this, paths, then] { find(paths, then); }, Qt::SingleShotConnection);
                }
                return;
            }
            for (const auto& [folder, found] : answer.folders.asKeyValueRange()) {
                watch(folder, found);
            }
            if (!answer.seen.isEmpty()) {
                note(answer.seen);
            }
            then(answer.files);
        });
    return true;
}

bool KnownDisks::accept(const QString& folder) {
    lookAgain();
    const auto state = this->folder(folder);
    // Unknown and there: one that does not say which one it is.
    const bool another = state == FileState::Replaced ||
                         (state == FileState::Unknown && presenceOf(folder) == Presence::There);
    return another ? take(folder) : !isAway(state);
}

bool KnownDisks::choose(const QString& folder) {
    return presenceOf(folder) == Presence::There ? take(folder) : accept(folder);
}

// The disk that has the place of `folder` now is one of its own from now on.
bool KnownDisks::take(const QString& folder) {
    load();
    lookAgain();
    const auto found = known_.look(folder, seen_);
    if (found == Found{.state = FileState::Away}) {
        return false;
    }
    const auto& volume = found.volume; // empty when it does not say which one it is
    const auto is_on_it = [&](const QString& other) {
        const auto there = known_.look(other, seen_);
        return there.volume == volume && (!volume.isEmpty() || there == Found{});
    };
    const auto* place = known_.memory.placeOf(folder);
    if (place && place->volumes.contains(volume) && isAway(found.state)) {
        place =
            known_.memory.placeOf(folderOf(place->folder)); // it has the place of the one around
    }
    if (!place || place->volumes.contains(volume)) {
        return true; // nobody's yet, or its own
    }
    const bool around = is_on_it(place->folder);
    const auto top = around ? place->folder : clean(folder);
    auto memory = known_.memory;
    memory.places.insert(keyOf(top), {.folder = top,
                                      .volumes = place->volumes,
                                      .mounted = around ? place->mounted : QSet<QString>()});
    for (auto& each : memory.places) {
        if (util::isInside(each.folder, top) && is_on_it(each.folder)) {
            each.volumes.insert(volume);
            const auto cached = seen_.volumes.constFind(each.folder);
            const auto vol =
                cached != seen_.volumes.cend() ? *cached : known_.volumeOf(each.folder);
            if (isMountedOn(vol, each.folder)) {
                each.mounted.insert(volume);
            }
        }
    }
    put(memory);
    survey(); // which videos are on it
    return true;
}

bool KnownDisks::make(const QString& folder) {
    load();
    lookAgain();
    if (const auto* place = known_.memory.placeOf(folder);
        place && known_.look(place->folder, seen_).state == FileState::Lost) {
        auto memory = known_.memory;
        memory.videos.removeIf([&](const QHash<QString, Video>::iterator& video) {
            return util::isInside(video->path, place->folder);
        });
        if (!put(memory)) {
            return false; // the next start would take them for deleted
        }
    }
    if (QDir(folder).exists()) {
        return true;
    }
    const bool made = QDir().mkpath(folder);
    if (made && found_) {
        const auto cleaned = clean(folder);
        auto at = folderOf(cleaned);
        while (!at.isEmpty() && !seen_.volumes.contains(at) && folderOf(at) != at) {
            at = folderOf(at);
        }
        if (const auto vol = seen_.volumes.constFind(at); vol != seen_.volumes.cend()) {
            seen_.volumes.insert(cleaned, *vol);
            seen_.folders.remove(keyOf(cleaned));
        } else {
            lookNow();
        }
    } else if (made) {
        lookNow();
    }
    return made;
}

void KnownDisks::learn(const QStringList& files) {
    if (!started_ || files.isEmpty()) {
        return;
    }
    load();
    struct Result {
        QSemaphore answered;
        QList<Sight> sights;
    };
    auto result = std::make_shared<Result>();
    const auto apply = [this, result] {
        if (!result->sights.isEmpty()) {
            note(std::exchange(result->sights, {}));
        }
    };
    util::inPool(
        this,
        [known = known_, files, result] {
            result->sights = known.sightsOf(files);
            result->answered.release();
            return result;
        },
        [apply](const std::shared_ptr<Result>&) { apply(); });
    if (requests_.patient({.files = files}) &&
        patience_(result->answered, library::DiskRequests::kPatience)) {
        apply();
    }
}

void KnownDisks::expect(const QString& folder) {
    if (!started_) {
        return;
    }
    load();
    const auto cleaned = clean(folder);
    if (found_) {
        if (const auto sight = known_.sightOf(cleaned, &seen_)) {
            note({*sight});
        }
        return;
    }
    if (const auto sight = known_.sightOf(cleaned)) {
        note({*sight});
    }
}

void KnownDisks::noteFile(const QString& path, FileState state) {
    if (!found_) {
        return;
    }
    if (const auto it = seen_.files.find(keyOf(path)); it != seen_.files.end()) {
        it->state = state;
    }
    if (state == FileState::Here) {
        for (auto at = folderOf(path);;) {
            if (const auto folder = seen_.folders.find(keyOf(at));
                folder != seen_.folders.end() &&
                (folder->state == FileState::Deleted || folder->state == FileState::Lost)) {
                folder->state = FileState::Here;
            }
            const auto around = folderOf(at);
            if (around == at) {
                break;
            }
            at = around;
        }
    }
}

void KnownDisks::note(const QList<Sight>& sights) {
    load();
    auto memory = known_.memory;
    QHash<QString, QString> made; // the folders that get theirs now
    for (const auto& sight : sights) {
        const auto* place = memory.placeOf(sight.folder);
        if (!place || !place->volumes.contains(sight.volume)) {
            // On another disk than the folder around it, its own is the first one where it had a
            // video. One more is for the person to say.
            if (place) {
                const auto now = made.constFind(place->folder);
                if (now == made.cend() && place->folder != sight.around) {
                    continue; // it changed while they were looked for: the next time
                }
                if ((now == made.cend() ? sight.aroundVolume : *now) == sight.volume ||
                    memory.had(sight.folder)) {
                    continue;
                }
            }
            const auto top =
                place && util::isInside(place->folder, sight.top) ? sight.folder : sight.top;
            memory.places.insert(keyOf(top), {.folder = top,
                                              .volumes = {sight.volume},
                                              .mounted = sight.mounts.contains(top)
                                                             ? QSet<QString>{sight.volume}
                                                             : QSet<QString>()});
            made.insert(top, sight.volume);
        }
        for (const auto& path : sight.paths) {
            memory.videos.insert(keyOf(path), {.path = path, .volume = sight.volume});
        }
    }
    put(memory);
}

void KnownDisks::load() {
    if (loaded_) {
        return;
    }
    auto rows =
        database_.run(QStringLiteral("SELECT name FROM maintenance WHERE name LIKE 'volume/%' OR "
                                     "name LIKE 'mount/%' OR name LIKE 'video/%'"));
    if (!rows) {
        qWarning("known disks: %s", qPrintable(rows.error().message));
        return; // nothing is known: nothing is done
    }
    loaded_ = true;
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        saved_.insert(name);
        const bool video = name.startsWith(kVideo);
        const bool mounted = name.startsWith(kMount);
        const auto start = (video ? kVideo : mounted ? kMount : kPlace).size();
        const auto end = name.indexOf(u'/', start);
        if (end < 0) {
            continue;
        }
        const auto path = name.sliced(end + 1);
        const auto volume = QUrl::fromPercentEncoding(name.sliced(start, end - start).toLatin1());
        if (video) {
            known_.memory.videos.insert(keyOf(path), {.path = path, .volume = volume});
        } else {
            auto& place = known_.memory.places[keyOf(path)];
            place.folder = path;
            place.volumes.insert(volume);
            if (mounted) {
                place.mounted.insert(volume);
            }
        }
    }
}

bool KnownDisks::put(const Memory& memory) {
    if (memory != known_.memory) {
        const bool places_changed = memory.places != known_.memory.places;
        const auto old_videos = std::move(known_.memory.videos);
        known_.memory = memory;
        unsaved_ = true;
        if (!found_) {
            lookNow();
        } else if (places_changed) {
            seen_.folders.clear();
            seen_.files.clear();
        } else {
            seen_.files.removeIf([&](const QHash<QString, Seen::File>::iterator& entry) {
                return old_videos.value(entry.key()) != known_.memory.videos.value(entry.key());
            });
        }
    }
    if (!unsaved_ || !loaded_) {
        return loaded_;
    }
    const auto now = memory.rows();
    const auto listed = [](const QSet<QString>& names) {
        return QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(names.values()))
                                     .toJson(QJsonDocument::Compact));
    };
    // In one statement each: the first time there is one for every video of the library.
    const auto saved = database_.transaction([&]() -> storage::Stored<void> {
        if (auto gone = database_.run(QStringLiteral("DELETE FROM maintenance WHERE name IN "
                                                     "(SELECT value FROM json_each(?))"),
                                      {listed(saved_ - now)});
            !gone) {
            return std::unexpected(gone.error());
        }
        return database_
            .run(QStringLiteral("INSERT OR REPLACE INTO maintenance(name, done_at) SELECT value, ? "
                                "FROM json_each(?)"),
                 {storage::nowMs(), listed(now - saved_)})
            .transform([](const QSqlQuery&) {});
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
    // What left the library, or was downloaded and never got to it, is nothing to it.
    QSet<QString> names;
    for (const auto& path : *files) {
        names.insert(keyOf(path));
    }
    auto memory = known_.memory;
    memory.videos.removeIf([&names](const QHash<QString, Video>::iterator& video) {
        return !names.contains(video.key());
    });
    put(memory);
    surveying_ = true;
    util::inPool(
        this, [known = known_, files = *files] { return known.sightsOf(files); },
        [this](const QList<Sight>& sights) {
            surveying_ = false;
            if (std::exchange(again_, false)) {
                survey();
                return;
            }
            note(sights);
            known_.ready = true;
            // Whoever still waits for a disk asks for it again.
            watched_.clear();
            timer_.stop();
            emit changed();
        });
}

void KnownDisks::watch(const QString& folder, const Found& found) {
    if (!known_.ready || watched_.contains(folder)) {
        return; // as it was missed first, whoever has looked at it since
    }
    watched_.insert(folder, found);
    if (!timer_.isActive()) {
        timer_.start();
    }
}

void KnownDisks::miss(const QString& folder) {
    if (!known_.ready || watched_.contains(folder)) {
        return;
    }
    watch(folder, known_.look(folder, seen_));
    if (!std::exchange(telling_, true)) {
        // Later: who asks is in the middle of something.
        QMetaObject::invokeMethod(
            this,
            [this] {
                telling_ = false;
                emit left();
            },
            Qt::QueuedConnection);
    }
}

void KnownDisks::lookForChanges() {
    if (looking_ || surveying_) {
        return;
    }
    looking_ = true;
    util::inPool(
        this,
        [known = known_, watched = watched_] {
            Seen seen;
            return std::ranges::any_of(watched.asKeyValueRange(), [&](const auto& each) {
                return known.look(each.first, seen) != each.second;
            });
        },
        [this](bool changes) {
            looking_ = false;
            if (changes) {
                survey(); // which of the library's videos are there now
            }
        });
}

library::Whereabouts whereabouts(std::function<KnownDisks&()> disks) {
    return {.of =
                [disks](const QString& path) {
                    disks().lookAgain();
                    return disks().file(path);
                },
            .asker = [disks] { return disks().asker(); },
            .find =
                [disks](const QStringList& paths,
                        std::function<void(const library::FileStates&)> then) {
                    return disks().find(paths, std::move(then));
                },
            .ask =
                [disks](library::DiskRequests::Request request) {
                    return disks().requests().ask(std::move(request));
                },
            .cancel = [disks](const QObject* who,
                              const QString& what) { disks().requests().cancel(who, what); },
            .noteFile = [disks](const QString& path,
                                library::FileState state) { disks().noteFile(path, state); }};
}

} // namespace animehub::downloads
