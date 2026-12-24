#ifndef ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H
#define ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H

#include "library/whereabouts.h"
#include "storage/database.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <chrono>
#include <functional>
#include <optional>

namespace animehub::downloads {

// What there is to know of a video AnimeHub has, had or finds, or of the folder of a work. Only
// `Here` and `Deleted` are facts to act on: a disk that is not the one it was, or something that
// cannot be told, changes nothing.
enum class FileState {
    Here,
    BeingWritten, // there, and somebody is still writing it
    Deleted,      // not there, on the disk it was
    Away,         // the disk where it was is not there; another one, or none, has its place
    Unknown,
};

// Which disk each folder with videos was on, by what identifies a disk (platform::volumeId): a
// letter or a mount point may be another disk's tomorrow, or nobody's.
//
// It is learnt where the library's files are seen, and kept in `maintenance`, a row each:
// `volume/<the disk, percent-encoded>/<folder>`. The folder is the download folder for all it
// holds, or else the one a work's folder is in; and a work's folder itself when it is on another
// disk than those around it (a link, a junction, a disk mounted there). One with the disk "?" as
// well has files that were nowhere to be seen the first time AnimeHub looked. Another disk is the
// one from then on when every file of the library is in it: the person copied them there. Or when
// the person says so (accept()): the folder is then on either, and what is on neither may be on
// the one that is not there.
class KnownDisks final : public QObject {
    Q_OBJECT

public:
    using VolumeId = std::function<QString(const QString& path)>;

    // `volume_id` is asked from any thread. What is Away or Unknown is looked for again every
    // `interval`.
    KnownDisks(storage::Database& database, VolumeId volume_id, std::chrono::milliseconds interval,
               QObject* parent = nullptr);

    // Learns from the library's files, off the interface's thread, with `directory` as the
    // download folder from now on. Another one than before is what the person says now: the disk
    // that has it is accepted.
    void start(const QString& directory);
    // Whether the library's files have been looked at. Until then a folder without rows is Unknown.
    [[nodiscard]] bool ready() const {
        return known_.ready;
    }
    // Everything: a restored copy brings the disks of the computer it was made on.
    void forgetAll();

    // The state of a folder where downloads go: Here also when no video was ever there, and
    // Deleted when only the folder itself is missing.
    [[nodiscard]] FileState folder(const QString& folder);
    // The state of a file: never BeingWritten, which is for who is about to use it.
    [[nodiscard]] FileState file(const QString& path);
    // Forgets what the last answers found of the disks: the first of a round of questions.
    void lookAgain() {
        seen_.clear();
    }
    // The state of those of `paths` that are not there, for `then`, off the interface's thread.
    // False before it is ready(): nobody is told.
    bool find(const QStringList& paths, std::function<void(const QHash<QString, FileState>&)> then);

    // Whether another disk has the place of the one `folder` was on: not the system's own, which
    // is what an empty mount point shows.
    [[nodiscard]] bool isOnAnother(const QString& folder);
    // The disk that has the place of `folder` now is one of its own from now on, by the person's
    // word. False when none has it.
    bool accept(const QString& folder);

    // `folder` has, or is getting, a video of the library: its disk is the one.
    void learn(const QString& folder);

signals:
    // What was Away or Unknown may no longer be, or another disk has the place.
    void changed();
    // Somebody asked for a folder and its disk is not there, or nobody can tell: it may have gone
    // with more. Not twice for the same one between two changed().
    void left();

private:
    using Volumes = QSet<QString>;
    struct Place {
        QString folder;
        Volumes volumes;

        bool operator==(const Place&) const = default;
    };
    using Places = QHash<QString, Place>; // by the folder, as the system compares it
    struct Found {
        FileState state = FileState::Unknown;
        QString volume; // the disk that has the place, when it was asked for

        bool operator==(const Found&) const = default;
    };
    using Seen = QHash<QString, Found>; // the places looked at in a round of questions
    // What is known, and how to ask for the rest: a copy of it goes to the pool.
    struct Known {
        VolumeId volumeId;
        QString directory;
        Places places;
        bool ready = false;

        [[nodiscard]] const Place* of(const QString& folder) const;
        // The folder whose disk is that of `folder`, unless it has a row of its own.
        [[nodiscard]] QString placeOf(const QString& folder) const;
        [[nodiscard]] Found place(const QString& folder) const;
        [[nodiscard]] Found folder(const QString& folder, Seen& seen) const;
        [[nodiscard]] FileState file(const QString& path, Seen& seen) const;
        // Whether another of its disks may take the place of the one that is there.
        [[nodiscard]] bool takesTurns(const QString& folder) const;
        // With the library's `files`, those that left it when their disk did included.
        [[nodiscard]] Places learnt(const QStringList& files) const;
    };

    void load();
    void survey();
    void lookForAway();
    void put(const Places& places);
    void announce();
    // Looks for a change of `folder`, unless it is where it always is.
    void watch(const QString& folder, const Found& found);
    // The same for a folder somebody asks for, who may be the first to miss it.
    void ask(const QString& folder, const Found& found);

    storage::Database& database_;
    Known known_;
    Seen seen_; // since lookAgain()
    bool loaded_ = false;
    bool started_ = false;
    bool surveying_ = false;
    bool again_ = false;         // something changed while the survey ran
    QSet<QString> unlearnt_;     // folders that came before it was ready
    QHash<QString, Found> away_; // the folders `timer_` looks at: see watch()
    Volumes strangers_;          // the disks found in their place, once surveyed
    bool looking_ = false;
    bool telling_ = false; // left() is on its way
    QTimer timer_;
};

// What the library asks of them; `disks` outlives it.
[[nodiscard]] library::Whereabouts whereabouts(std::function<KnownDisks&()> disks);

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H
