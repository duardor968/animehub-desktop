#ifndef ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H
#define ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H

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
// one from then on when every file of the library is in it: the person copied them there.
class KnownDisks final : public QObject {
    Q_OBJECT

public:
    using VolumeId = std::function<QString(const QString& path)>;

    // `volume_id` is asked from any thread. What is Away or Unknown is looked for again every
    // `interval`.
    KnownDisks(storage::Database& database, VolumeId volume_id, std::chrono::milliseconds interval,
               QObject* parent = nullptr);

    // Learns from the library's files, off the interface's thread, with `directory` as the
    // download folder from now on. Another one than before is what the person says now: what was
    // known of it is forgotten, so the new disk of who replaced theirs is taken.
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

    // `folder` has, or is getting, a video of the library: its disk is the one.
    void learn(const QString& folder);

signals:
    // What was Away or Unknown may no longer be.
    void changed();

private:
    using Volumes = QSet<QString>;
    struct Place {
        QString folder;
        Volumes volumes;

        bool operator==(const Place&) const = default;
    };
    using Places = QHash<QString, Place>; // by the folder, as the system compares it
    // What is known, and how to ask for the rest: a copy of it goes to the pool.
    struct Known {
        VolumeId volumeId;
        QString directory;
        Places places;
        bool ready = false;

        [[nodiscard]] const Place* of(const QString& folder) const;
        // The folder whose disk is that of `folder`, unless it has a row of its own.
        [[nodiscard]] QString placeOf(const QString& folder) const;
        [[nodiscard]] FileState place(const QString& folder) const;
        // With what place() says of its place.
        [[nodiscard]] FileState folder(const QString& folder, FileState place) const;
        // With the library's `files`, those that left it when their disk did included.
        [[nodiscard]] Places learnt(const QStringList& files) const;
    };

    void load();
    void survey();
    void lookForAway();
    void put(const Places& places);
    void announce();

    storage::Database& database_;
    Known known_;
    QHash<QString, FileState> seen_; // places, since lookAgain()
    bool loaded_ = false;
    bool started_ = false;
    bool surveying_ = false;
    bool again_ = false;             // something changed while the survey ran
    QSet<QString> unlearnt_;         // folders that came before it was ready
    QHash<QString, FileState> away_; // folders found Away or Unknown: `timer_` looks for them
    Volumes strangers_;              // the disks found in their place, once surveyed
    bool looking_ = false;
    QTimer timer_;
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H
