#ifndef ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H
#define ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H

#include "library/disk_requests.h"
#include "library/whereabouts.h"
#include "platform/volume.h"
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

using library::FileState;

// Which disks the videos are on, by what identifies a disk (platform::Volume): a letter or a mount
// point may be another disk's tomorrow, or nobody's.
//
// A folder gets a disk by itself only once: the first one where a video of the library is seen in
// it. From then on, one more is a disk of that folder only when the person says so: accept(), or
// choose() for the download folder. The folder is the download folder for all it holds, or else
// the one a work's folder is in; and a work's folder itself when it is on another disk than those
// around it (a link, a junction, a disk mounted there). What a folder says holds for those inside
// it without a disk of their own.
//
// Each video has the last disk of its folder where it was seen: only on that one, not being there
// is having been deleted.
//
// A disk that does not say which one it is has none of that: nothing is learnt from it, and it
// never proves that something was deleted. The videos on it are the library's, unless the folder
// had one that does say it: it is then another disk, until the person says that the folder is also
// on one without a name (an empty string among its disks).
//
// Both are kept in `maintenance`, a row each with the disk percent-encoded:
// `volume/<disk>/<folder>`, or `mount/<disk>/<folder>` when it was mounted on that very folder, and
// `video/<disk>/<path>`.
class KnownDisks final : public QObject {
    Q_OBJECT

public:
    using VolumeOf = std::function<platform::Volume(const QString& path)>;

    // `volume_of` is asked from any thread. What is away, lost or unknown is looked for again
    // every `interval`.
    KnownDisks(storage::Database& database, VolumeOf volume_of, std::chrono::milliseconds interval,
               QObject* parent = nullptr, library::DiskRequests::Patience patience = {});

    // Looks for the library's videos, off the interface's thread, with `directory` as the download
    // folder from now on.
    void start(const QString& directory);
    // Whether the library's videos have been looked for.
    [[nodiscard]] bool ready() const {
        return known_.ready;
    }
    // Everything: a restored copy brings the disks of the computer it was made on.
    void forgetAll();

    // The state of a folder where downloads go: Deleted when only the folder is missing, and Lost
    // when it took with it videos that were on that disk. One where no video was ever seen is a
    // place to download to.
    [[nodiscard]] FileState folder(const QString& folder);
    // The state of a file, looked at now: never BeingWritten, which is for who is about to use it.
    [[nodiscard]] FileState file(const QString& path);
    // file() for a round of files on one other thread, by what is known now.
    [[nodiscard]] library::Whereabouts::Ask asker();
    // Whether a video that is not there is Lost, or was never seen on any disk, by what was found
    // the last time: it does not look at the file.
    [[nodiscard]] bool isLost(const QString& path);
    // The disk `folder` is on, made or still to be made. Empty when its own is not there, or nobody
    // can tell: there is no room on it to ask about.
    [[nodiscard]] QString diskOf(const QString& folder) const;
    // diskOf() for a round of folders on one other thread, by what is known now.
    [[nodiscard]] std::function<QString(const QString&)> diskAsker();
    // The folder that disks take turns at around `folder`, one for all that a disk has. Where none
    // was seen yet, the download folder for what is in it, and `folder` itself for the rest. It
    // does not look.
    [[nodiscard]] QString placeOf(const QString& folder) const;
    // Whether what is downloaded to these two folders takes the room of one disk, by what is known
    // of them: it does not look.
    [[nodiscard]] bool shareDisk(const QString& folder, const QString& other) const;
    // folder(), looked at now off the interface's thread: a disk may take its time to answer.
    void ask(const QString& folder, std::function<void(FileState)> then);
    // Forgets what the last answers found of the disks: the first of a round of questions. What
    // requests() found for whoever is asking now stays: it is of this moment.
    void lookAgain() {
        if (!found_) {
            seen_ = {};
        }
    }
    // The same for what is about to change a file: it asks its disk itself, at that moment.
    void lookNow() {
        seen_ = {};
        found_ = false;
    }
    // What needs the disks and does not make the window wait for them.
    [[nodiscard]] library::DiskRequests& requests() {
        return requests_;
    }
    // The state of those of `paths` that are not Here, for `then`, off the interface's thread.
    // False before it is ready(): nobody is told.
    bool find(const QStringList& paths, std::function<void(const library::FileStates&)> then);

    // The one that is where `folder` is Replaced is a disk of its own from now on, by the person's
    // word. False when it is not there, or is not one to download to.
    bool accept(const QString& folder);
    // The same for the folder the person has just chosen, whatever the disk it is on.
    bool choose(const QString& folder);
    // The folder whose disk is that of a file: a link's is that of the file it leads to.
    [[nodiscard]] static QString homeOf(const QString& file);
    // Makes `folder` for a download. What a missing download folder had may have been renamed with
    // it: from then on that is lost, not deleted.
    bool make(const QString& folder);

    // The library has these videos: those that are there are where they were seen.
    void learn(const QStringList& files);
    // The same for the folder a download is on its way to.
    void expect(const QString& folder);
    // Updates the active pool snapshot for `path` after AnimeHub moves it to or from the bin.
    void noteFile(const QString& path, FileState state);

signals:
    // What was away, lost or unknown may no longer be, or a folder has one more disk.
    void changed();
    // Somebody missed a folder nobody had missed since the last changed(): its disk may have gone
    // with more.
    void left();

private:
    struct Place {
        QString folder;
        QSet<QString> volumes;
        QSet<QString> mounted; // those of them that were mounted on it

        bool operator==(const Place&) const = default;
    };
    struct Video {
        QString path;
        QString volume; // where it was seen last

        bool operator==(const Video&) const = default;
    };
    struct Memory {
        QHash<QString, Place> places; // by the folder, as the system compares it
        QHash<QString, Video> videos; // by the path, the same way

        bool operator==(const Memory&) const = default;
        [[nodiscard]] QSet<QString> rows() const;
        // That of `folder`, or of the nearest one around it.
        [[nodiscard]] const Place* placeOf(const QString& folder) const;
        // Whether a video was seen in `folder`, on `volume` if it is given.
        [[nodiscard]] bool had(const QString& folder, const QString& volume = {}) const;
    };
    // What has the place of a folder now.
    struct Found {
        FileState state = FileState::Unknown;
        QString volume; // empty when there is none, or it does not say which one it is

        bool operator==(const Found&) const = default;
    };
    // One round of questions.
    struct Seen {
        struct File {
            FileState state = FileState::Unknown;
            QString home; // homeOf() of it
        };
        QHash<QString, Found> folders;
        QHash<QString, platform::Volume> volumes;
        QHash<QString, File> files; // only of requests()
    };
    // A folder with videos of the library in it now.
    struct Sight {
        QString folder;
        QString volume;
        QString top;          // the folder around it that gets the same disk
        QStringList paths;    // the videos
        QStringList mounts;   // which of `folder` and `top` it is mounted on
        QString around;       // the known place it is in, for one of another disk,
        QString aroundVolume; // and the disk there now
    };
    // What is known, and how to ask for the rest: a copy of it goes to the pool.
    struct Known {
        VolumeOf volumeOf;
        QString directory;
        Memory memory;
        bool ready = false;

        [[nodiscard]] Found look(const QString& folder, Seen& seen) const;
        // The state of what there is in `folder`.
        [[nodiscard]] FileState holding(const QString& folder, Seen& seen) const;
        // `home` is told homeOf() of it.
        [[nodiscard]] FileState file(const QString& path, Seen& seen,
                                     QString* home = nullptr) const;
        [[nodiscard]] QString diskOf(const QString& folder, Seen& seen) const;
        [[nodiscard]] QList<Sight> sightsOf(const QStringList& files) const;
        [[nodiscard]] std::optional<Sight> sightOf(const QString& folder,
                                                   Seen* seen = nullptr) const;
        // Whether `volume`, which is not a disk of `folder`, is one the person may have put there.
        // `at` is what exists of the folder.
        [[nodiscard]] bool isAnother(const platform::Volume& volume, const QString& folder,
                                     const QString& at, Seen& seen) const;
    };

    void load();
    // For requests().
    [[nodiscard]] library::DiskRequests::Look lookAt(const library::DiskRequests::Paths& paths);
    [[nodiscard]] bool hasFound(const library::DiskRequests::Paths& paths) const;
    // Runs `act` with what was found by what was `known`; false when something else is known by
    // now, without running `act`.
    bool with(const Seen& seen, const Known& known, const std::function<void()>& act);
    // The library's files, those that left it when their disk did included.
    [[nodiscard]] std::optional<QStringList> files();
    void survey();
    void lookForChanges();
    void note(const QList<Sight>& sights);
    bool take(const QString& folder);
    // What is known from now on. False when it could not be saved.
    bool put(const Memory& memory);
    // Looks for a change of `folder` from now on, as it was found.
    void watch(const QString& folder, const Found& found);
    // The same for one somebody has just asked for, who may be the first to miss it.
    void miss(const QString& folder);

    storage::Database& database_;
    Known known_;
    QSet<QString> saved_;  // the rows the database has
    bool unsaved_ = false; // there is more to write
    mutable Seen seen_;    // since lookAgain()
    bool found_ = false;   // by requests(), for what runs now
    bool loaded_ = false;
    bool started_ = false;
    bool surveying_ = false;
    bool again_ = false;            // asked for while it was doing it
    QHash<QString, Found> watched_; // the folders `timer_` looks at, as they were found
    bool looking_ = false;
    bool telling_ = false; // left() is on its way
    QTimer timer_;
    library::DiskRequests::Patience patience_;
    library::DiskRequests requests_;
};

// What the library asks of them; `disks` outlives it.
[[nodiscard]] library::Whereabouts whereabouts(std::function<KnownDisks&()> disks);

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_KNOWN_DISKS_H
