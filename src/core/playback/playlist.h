#ifndef ANIMEHUB_CORE_PLAYBACK_PLAYLIST_H
#define ANIMEHUB_CORE_PLAYBACK_PLAYLIST_H

#include "library/library_repository.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace animehub::playback {

// One file of a playlist handed to an external player.
struct PlaylistItem {
    QString slug;
    double number = 0;
    QString filePath; // absolute, native separators, as the player gets it
    QString title;    // "Show · Episodio 3"
    qint64 startMs = 0;
    // As mpv's notice names it after an episode of another work: "Show · Ep. 3".
    QString notice;
    // The others of the list that its file holds: watched with it.
    QList<library::EpisodeKey> sharing;
};

struct PlayRequest {
    QString slug;
    double number = 0;
    QString filePath;
    QString title; // shown in the player's window
    qint64 startMs = 0;
    // What goes after it, of any work (the person's playlist); unset, the next ones of its own.
    std::optional<QList<PlaylistItem>> then;
    // Whether a file is there to be played (PlayerSettings::isThere).
    std::function<bool(const QString& file)> isThere = {};
};

// "Episodio 12,5" for an episode number, as the app shows it; unset, a plain one.
using EpisodeLabel = std::function<QString(double number)>;
[[nodiscard]] QString labelOf(double number, const EpisodeLabel& label);

// What an external player plays for `request`, going on by itself: the episode and then, in order,
// those of `then` that are on disk (a file that holds two of them, once), or the next ones of its
// work on disk not watched yet.
[[nodiscard]] QList<PlaylistItem> playlistFor(library::LibraryRepository& library,
                                              const PlayRequest& request,
                                              const EpisodeLabel& label = {});

// Watched without a player that says how long, as the last of a playback.
[[nodiscard]] storage::Stored<void> markPlayed(library::LibraryRepository& library,
                                               const library::EpisodeKey& episode);

// The same for two ways of writing one path or one name.
[[nodiscard]] QString fileKey(const QString& file);

// The arguments a player is started with, up to what a command line takes (Windows, 32,767
// characters in all).
class CommandLine {
public:
    CommandLine(const QString& program, QStringList arguments);

    // Adds what one file needs. The first one always goes; false once one did not fit, and for
    // every one after it.
    bool addFile(const QStringList& arguments);
    [[nodiscard]] const QStringList& arguments() const {
        return arguments_;
    }
    [[nodiscard]] qsizetype files() const {
        return files_;
    }

private:
    QStringList arguments_;
    qsizetype length_ = 0;
    qsizetype files_ = 0;
    bool full_ = false;
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_PLAYLIST_H
