#ifndef ANIMEHUB_CORE_PLAYBACK_PLAYBACK_SESSION_H
#define ANIMEHUB_CORE_PLAYBACK_PLAYBACK_SESSION_H

#include "library/library_repository.h"
#include "playlist.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QSet>

#include <memory>
#include <optional>

namespace animehub::playback {

// Whether a stop at `position` of `duration` counts as watched: the last 10 %, or the last two
// minutes of an episode longer than ten (ending and preview).
[[nodiscard]] bool countsAsWatched(qint64 position_ms, qint64 duration_ms);

// A player AnimeHub started, followed while it goes through its files: each library episode it
// plays keeps its position every few seconds and when it is left, and is marked watched once,
// when it reaches its end. Files outside the library are ignored, and so is a name that could be
// two episodes. What differs from one player to another, how it tells the file and the position
// and how it is closed, is in the subclasses.
class PlaybackSession : public QObject {
    Q_OBJECT

public:
    ~PlaybackSession() override;

    // Saves the episode on view one last time and stops following; the player stays open.
    void finish();
    // Saves it and asks the player to close, as its own close button does. One still starting
    // closes as soon as it answers. `gone` follows, unless the player asks something first.
    void close();
    // Its process, whose end counts too. One that cannot be watched is known by what it says.
    void watchProcess(qint64 pid);

signals:
    // The library state of this episode changed (progress, watched).
    void progressChanged(const QString& slug, double number);
    // What plays now, when it changes: the episode and whether it is paused. An empty slug when
    // it is none of the library's, stopped or no longer followed.
    void playbackChanged(const QString& slug, double number, bool paused);
    // The player closed.
    void gone();
    // The player started, and it cannot be followed.
    void unreachable();

protected:
    struct Episode {
        QString slug;
        double number = 0;
        friend bool operator==(const Episode&, const Episode&) = default;
    };

    // `items`: what the player was given, each episode of its own work. The first one opens at
    // request.startMs; the others at theirs, asked for with seek() if the player does not. One
    // gone back to goes on where it was left.
    PlaybackSession(library::LibraryRepository& library, const PlayRequest& request,
                    QList<PlaylistItem> items, QObject* parent);
    // For one that only tells names. `folders`: where the files the player got are.
    PlaybackSession(library::LibraryRepository& library, QStringList folders,
                    QList<PlaylistItem> items, QObject* parent);

    [[nodiscard]] bool following() const {
        return following_;
    }
    [[nodiscard]] const QList<PlaylistItem>& items() const {
        return items_;
    }

    // The player is on `file`, its path or its name: the episode it left is saved and what
    // follows is about this one. True when it is another episode.
    bool playing(const QString& file);
    void setDuration(qint64 ms);
    // Playing or paused there.
    void setPosition(qint64 ms);
    void setPaused(bool paused);
    // Nothing plays: at once when the player is `certain`; otherwise once it has said so for a
    // few seconds, as it also does between two files.
    void nothingPlaying(bool certain = false);
    // The player reached the end of the file.
    void reachedEnd();

    // The item `file` is, or -1.
    [[nodiscard]] qsizetype itemOf(const QString& file) const;
    // The library episode `file` is: one of the items, a library file by its path, or the only one
    // of that name among the items and in their folders, whether AnimeHub listed it or the player
    // added it.
    [[nodiscard]] virtual std::optional<Episode> episodeFor(const QString& file);
    [[nodiscard]] std::optional<Episode> episodeAt(const QString& path) const;
    [[nodiscard]] const QStringList& folders() const {
        return folders_;
    }

    // The player goes to that place of the file on view: asked for, up to a few times, while an
    // episode opens before the minute it was left at.
    virtual void seek(qint64 ms) {
        Q_UNUSED(ms);
    }
    virtual void stopFollowing() = 0;
    virtual void closePlayer() = 0;
    virtual void playerExited();
    [[nodiscard]] bool processAlive() const {
        return process_ != nullptr;
    }

private:
    [[nodiscard]] std::optional<Episode> episodeNamed(const QString& name) const;
    [[nodiscard]] PlaylistItem* itemOf(const Episode& episode); // or null
    void save(bool final_save);
    void watchSharing();
    void announce();

    library::LibraryRepository& library_;
    QList<PlaylistItem> items_;
    QStringList folders_;
    bool following_ = true;
    std::unique_ptr<QObject> process_;

    QString file_;
    std::optional<Episode> episode_;
    qint64 position_ms_ = -1;
    qint64 duration_ms_ = 0;
    bool reached_end_ = false;
    bool seen_ = false;    // at its end long enough to count as watched
    QElapsedTimer ending_; // since the first position in a row that counts as watched
    QDateTime saved_at_;
    // Where the file starts, until the player gets there: players that seek after opening report
    // the beginning first.
    qint64 start_ms_ = 0;
    QElapsedTimer starting_;
    QElapsedTimer asked_; // since the last seek()
    QHash<QString, Episode> known_;
    QSet<QString> watched_; // episodes already marked watched in this session

    bool playing_ = false;
    bool paused_ = false;
    QElapsedTimer silent_; // since the player first said that nothing plays
    std::optional<Episode> announced_;
    bool announced_paused_ = false;
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_PLAYBACK_SESSION_H
