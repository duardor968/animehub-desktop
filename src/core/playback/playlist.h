#ifndef ANIMEHUB_CORE_PLAYBACK_PLAYLIST_H
#define ANIMEHUB_CORE_PLAYBACK_PLAYLIST_H

#include "library/library_repository.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace animehub::playback {

struct PlayRequest {
    QString slug;
    double number = 0;
    QString filePath;
    QString title; // shown in the player's window
    qint64 startMs = 0;
};

// One file of a playlist handed to an external player.
struct PlaylistItem {
    double number = 0;
    QString filePath; // absolute, native separators, as the player gets it
    QString title;    // "Show · Episodio 3"
};

// "Episodio 12,5" for an episode number, as the app shows it; unset, a plain one.
using EpisodeLabel = std::function<QString(double number)>;
[[nodiscard]] QString labelOf(double number, const EpisodeLabel& label);

// What an external player plays for `request`: the episode and then the next ones on disk not
// watched yet, in order, which it goes on to by itself.
[[nodiscard]] QList<PlaylistItem> playlistFor(library::LibraryRepository& library,
                                              const PlayRequest& request,
                                              const EpisodeLabel& label = {});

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
