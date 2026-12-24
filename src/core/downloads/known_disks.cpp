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

const auto kRow = u"volume/"_s;
const auto kNowhere = u"?"_s; // where the files nobody has seen are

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
    const auto place = places.constFind(keyOf(folder));
    return place == places.cend() ? nullptr : &*place;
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
    if (!place) {
        // Nothing was ever there.
        return {.state = ready ? FileState::Here : FileState::Unknown};
    }
    const auto volume = volumeId(at);
    if (volume.isEmpty()) {
        return {};
    }
    if (place->volumes.contains(volume)) {
        // Renamed or deleted with all it had: nobody can tell.
        return {.state = at == clean(folder) ? FileState::Here : FileState::Unknown,
                .volume = volume};
    }
    return {.state = place->volumes.contains(kNowhere) ? FileState::Unknown : FileState::Away,
            .volume = volume};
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
        return {.state = own->volumes.contains(volume)                         ? FileState::Here
                         : volume.isEmpty() || own->volumes.contains(kNowhere) ? FileState::Unknown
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
    const auto* own = of(at);
    const auto* place = own ? own : of(placeOf(at));
    // Never seen, or not all of them: it may be on a disk that is not there.
    if (!place || place->volumes.size() != 1 || place->volumes.contains(kNowhere)) {
        return FileState::Unknown;
    }
    // Its disk may have gone since it was looked at, and taken the file with it, or come back.
    Seen now;
    const auto again = folder(at, now).state;
    if (again != FileState::Here && again != FileState::Deleted) {
        return again;
    }
    if (again == FileState::Here && !place->volumes.contains(volumeId(at))) {
        return FileState::Unknown;
    }
    return presenceOf(path) == Presence::There ? FileState::Here : FileState::Deleted;
}

bool KnownDisks::Known::takesTurns(const QString& folder) const {
    const auto* own = of(folder);
    const auto* place = own ? own : of(placeOf(folder));
    return place && place->volumes.size() > 1 && !place->volumes.contains(kNowhere);
}

KnownDisks::Places KnownDisks::Known::learnt(const QStringList& files) const {
    struct Seen {
        QString folder;
        bool here = false;
        bool missing = false;
    };
    QHash<QString, Seen> folders;
    for (const auto& path : files) {
        const auto folder = folderOf(path);
        auto& seen = folders[keyOf(folder)];
        seen.folder = folder;
        (presenceOf(path) == Presence::There ? seen.here : seen.missing) = true;
    }

    struct Group {
        QString folder;
        Volumes here;
        bool missing = false;
    };
    QHash<QString, Group> groups;
    QHash<QString, QString> volumes; // of the places
    auto result = places;
    for (const auto& seen : std::as_const(folders)) {
        const auto around = placeOf(seen.folder);
        auto folder = around;
        const auto volume = seen.here ? volumeId(seen.folder) : QString();
        if (!volume.isEmpty()) {
            const auto known = volumes.constFind(around);
            const auto& beside =
                known != volumes.cend() ? *known : *volumes.insert(around, volumeId(around));
            if (beside != volume) {
                folder = seen.folder;
            } else if (!seen.missing && keyOf(around) != keyOf(seen.folder)) {
                result.remove(keyOf(seen.folder)); // no longer a disk of its own
            }
        } else if (!seen.here && (isLink(seen.folder) || of(seen.folder))) {
            folder = seen.folder;
        }
        auto& group = groups[keyOf(folder)];
        group.folder = folder;
        // On a disk that does not say which one it is, they might as well not be there.
        group.missing = group.missing || seen.missing || volume.isEmpty();
        if (!volume.isEmpty()) {
            group.here.insert(volume);
        }
    }
    for (auto group = groups.cbegin(); group != groups.cend(); ++group) {
        auto& place = result[group.key()];
        place.folder = group->folder;
        if (!group->missing) {
            place.volumes = group->here; // every file is there, whatever disk that is
        } else if (place.volumes.isEmpty() || place.volumes == Volumes{kNowhere}) {
            // Deleted before AnimeHub looked, or on a disk that is not there: nobody can tell.
            place.volumes = group->here + Volumes{kNowhere};
        }
        // Else another disk may only have a copy of some of them.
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
        auto places = known_.places;
        places.removeIf([&directory](const Places::iterator& place) {
            return util::isInside(place->folder, directory) &&
                   keyOf(place->folder) != keyOf(directory);
        });
        put(places);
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
    known_.places.clear();
    known_.ready = false;
    lookAgain();
    if (const auto gone =
            database_.run(QStringLiteral("DELETE FROM maintenance WHERE name LIKE 'volume/%'"));
        !gone) {
        qWarning("known disks: %s", qPrintable(gone.error().message));
    }
    if (started_) {
        survey(); // what one that is running finds, it finds with what is forgotten now
    }
}

void KnownDisks::watch(const QString& folder, const Found& found) {
    if (!known_.ready || (found.state != FileState::Away && found.state != FileState::Unknown &&
                          !known_.takesTurns(folder))) {
        return;
    }
    away_.insert(clean(folder), found);
    if (!timer_.isActive()) {
        timer_.start();
    }
}

void KnownDisks::ask(const QString& folder, const Found& found) {
    const auto before = away_.size();
    watch(folder, found);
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

FileState KnownDisks::file(const QString& path) {
    load();
    const auto state = known_.file(path, seen_);
    const auto at = folderOf(path);
    if ((state != FileState::Here && state != FileState::Deleted) || known_.takesTurns(at)) {
        ask(at, known_.folder(at, seen_));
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
    };
    util::inPool(
        this,
        [known = known_, paths] {
            Answer answer;
            Seen seen;
            for (const auto& path : paths) {
                if (presenceOf(path) == Presence::There) {
                    continue;
                }
                const auto state = known.file(path, seen);
                if (state != FileState::Here) {
                    answer.files.insert(path, state);
                    answer.folders.insert(folderOf(path), known.folder(folderOf(path), seen));
                }
            }
            return answer;
        },
        [this, paths, then = std::move(then), places = known_.places,
         directory = known_.directory](const Answer& answer) {
            // By what is known now, which may be less.
            if (!known_.ready) {
                connect(
                    this, &KnownDisks::changed, this, [this, paths, then] { find(paths, then); },
                    Qt::SingleShotConnection);
                return;
            }
            if (known_.places != places || known_.directory != directory) {
                find(paths, then);
                return;
            }
            for (const auto& [folder, found] : answer.folders.asKeyValueRange()) {
                watch(folder, found);
            }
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
        auto places = known_.places;
        places[keyOf(at)].volumes.insert(volume);
        put(places);
        survey();
    }
    return true;
}

void KnownDisks::learn(const QString& folder) {
    if (!started_) {
        return;
    }
    if (!known_.ready) {
        unlearnt_.insert(folder);
        return;
    }
    const auto volume = known_.volumeId(folder);
    if (volume.isEmpty()) {
        return;
    }
    const auto around = known_.placeOf(folder);
    const auto* own = known_.of(folder);
    const auto* place = own ? own : known_.of(around);
    if (place && place->volumes.contains(volume) && !place->volumes.contains(kNowhere)) {
        return;
    }
    const bool apart = !own && known_.volumeId(around) != volume;
    if (place && !apart) {
        survey(); // only all the files can say
        return;
    }
    const auto at = apart ? clean(folder) : around;
    auto places = known_.places;
    places.insert(keyOf(at), {.folder = at, .volumes = {volume}});
    put(places);
}

void KnownDisks::load() {
    if (std::exchange(loaded_, true)) {
        return;
    }
    auto rows =
        database_.run(QStringLiteral("SELECT name FROM maintenance WHERE name LIKE 'volume/%'"));
    if (!rows) {
        qWarning("known disks: %s", qPrintable(rows.error().message));
        return;
    }
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        const auto end = name.indexOf(u'/', kRow.size());
        if (end < 0) {
            continue;
        }
        const auto folder = name.sliced(end + 1);
        auto& place = known_.places[keyOf(folder)];
        place.folder = folder;
        place.volumes.insert(
            QUrl::fromPercentEncoding(name.sliced(kRow.size(), end - kRow.size()).toLatin1()));
    }
}

void KnownDisks::put(const Places& places) {
    lookAgain();
    if (places == known_.places) {
        return;
    }
    known_.places = places;
    again_ = surveying_;
    const auto saved = database_.transaction([&]() -> storage::Stored<void> {
        if (auto gone =
                database_.run(QStringLiteral("DELETE FROM maintenance WHERE name LIKE 'volume/%'"));
            !gone) {
            return std::unexpected(gone.error());
        }
        for (const auto& place : places) {
            for (const auto& volume : place.volumes) {
                if (auto row = database_.run(
                        QStringLiteral(
                            "INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, ?)"),
                        {kRow + QString::fromLatin1(QUrl::toPercentEncoding(volume)) + u'/' +
                             place.folder,
                         storage::nowMs()});
                    !row) {
                    return std::unexpected(row.error());
                }
            }
        }
        return {};
    });
    if (!saved) {
        // Known until AnimeHub closes; the next start learns it again.
        qWarning("known disks: %s", qPrintable(saved.error().message));
    }
}

void KnownDisks::survey() {
    if (surveying_) {
        again_ = true;
        return;
    }
    QStringList files;
    auto rows = database_.run(QStringLiteral(
        "SELECT f.path, 0 FROM episode_file e JOIN media_file f ON f.id = e.file_id UNION ALL "
        "SELECT name, 1 FROM maintenance WHERE name LIKE 'keep\\_ahead.away/%' ESCAPE '\\'"));
    if (!rows) {
        qWarning("known disks: %s", qPrintable(rows.error().message));
        return; // nothing is known: nothing is done
    }
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        if (rows->value(1).toInt() == 0) {
            files.append(name);
        } else if (const auto path = name.section(u'/', 3); !path.isEmpty()) {
            files.append(path); // after the work and its episode
        }
    }
    rows->finish();
    if (files.isEmpty()) {
        // Nothing to look for. Said later: who learns a folder is in the middle of something.
        known_.ready = true;
        lookAgain();
        QMetaObject::invokeMethod(this, &KnownDisks::announce, Qt::QueuedConnection);
        return;
    }
    surveying_ = true;
    again_ = false;
    util::inPool(
        this, [known = known_, files] { return known.learnt(files); },
        [this](const Places& places) {
            surveying_ = false;
            if (std::exchange(again_, false)) {
                survey();
                return;
            }
            put(places);
            announce();
        });
}

void KnownDisks::announce() {
    known_.ready = true;
    lookAgain();
    for (const auto& folder : std::exchange(unlearnt_, {})) {
        learn(folder);
    }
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
            if (strangers_.size() > before) {
                survey(); // the library's files may be in the disk that took its place
            } else if (look.changed) {
                announce();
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
