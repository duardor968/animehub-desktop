#ifndef ANIMEHUB_CORE_DOWNLOADS_LEFTOVERS_H
#define ANIMEHUB_CORE_DOWNLOADS_LEFTOVERS_H

#include <QList>
#include <QString>

#include <optional>

// What a transfer or a decryption cut half-way leaves beside the episodes: the bytes of a server
// (`.part`, `.mega`), aria2's control file (`.aria2`, or `.aria2__temp` when aria2 ended while
// writing it) and the temporary copy a MEGA file is decrypted into (`<video>.XXXXXX`).
namespace animehub::downloads {

// A work AnimeHub knows: what its folder and its files are named by.
struct KnownWork {
    QString slug;
    QString title;
    std::optional<int> year;
};

// A download the queue knows, finished or not.
struct KnownDownload {
    QString title;
    QString path; // its target, with or without extension
};

struct Leftover {
    QString path;
    QString episode;         // the episode's file without extension: whose it is
    bool decryption = false; // a decrypted copy: never resumed
};

// The leftovers in the folders AnimeHub makes under `directory`, by the names of `works` and by
// `downloads`; not in the folders inside them (JDownloader's), nor behind a link, which the person
// made. Only files with the exact name AnimeHub gives an episode of that folder's work count, and
// only with a trace of being its own: the bytes of a server, when `downloads` has the episode or
// aria2's control file is beside them; a temporary copy, when nothing but the decryption could
// have named or written it. Whether an episode is still in the queue is for the caller.
// Reads the disk: call it off the interface's thread.
[[nodiscard]] QList<Leftover> findLeftovers(const QString& directory, const QList<KnownWork>& works,
                                            const QList<KnownDownload>& downloads);

// The file an episode's leftovers are named after: `path` without its video extension.
[[nodiscard]] QString episodeOf(const QString& path);

// A symbolic link or a junction: what is behind it, and the link itself, are the person's.
[[nodiscard]] bool isLink(const QString& folder);

// Removes `folder` if it is a plain folder with nothing in it, hidden files included.
void removeEmptyFolder(const QString& folder);

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_LEFTOVERS_H
