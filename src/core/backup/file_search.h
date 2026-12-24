#ifndef ANIMEHUB_CORE_BACKUP_FILE_SEARCH_H
#define ANIMEHUB_CORE_BACKUP_FILE_SEARCH_H

#include "backup_archive.h"

#include <QList>

// Finding again the episodes whose files are somewhere else: after restoring on another PC, or
// when their folder moved. Files are only read, never moved, renamed nor deleted.
namespace animehub::backup {

// A file the library has, or had, for an episode.
struct KnownFile {
    QString slug;
    double number = 0;
    QString path;
    qint64 size = 0; // 0 when it was not known
};

// The files the library links to now.
[[nodiscard]] Backed<QList<KnownFile>> linkedFiles(const QString& data);

// At every start the library forgets the files it no longer finds, and with them the names and
// sizes that tell them somewhere else. This keeps those in `<data>/missing-files.json`: `linked`
// is what the library had before forgetting. Files the person deletes from AnimeHub never get
// here. Returns how many episodes miss their file.
Backed<int> rememberMissing(const QString& data, const QList<KnownFile>& linked,
                            std::stop_token stop = {});

struct FoundEpisode {
    QString slug;
    QString title;
    double number = 0;
    QString path;
    qint64 size = 0;
};

enum class NotRecognised {
    UnknownName,  // not one of the library's names
    OtherSize,    // the name is known but not its size: cut short, or another version
    SeveralWorks, // more than one work gives its files this name
};

struct UnknownVideo {
    QString path;
    qint64 size = 0;
    NotRecognised reason = NotRecognised::UnknownName;
};

struct SearchResult {
    QString folder;
    QList<FoundEpisode> found;   // one per file and episode it holds
    QList<FoundEpisode> missing; // `path` and `size`, as the library had them
    QList<UnknownVideo> unknown;
    int alreadyLinked = 0; // videos whose episodes already have their file

    [[nodiscard]] int foundEpisodes() const;
};

// Looks through `folder` and the ones inside it. A video is an episode's when it has the name and
// size of the file the library had for it, or the name AnimeHub gives that episode and a size that
// does not contradict the known one. `looked` gets how many videos it has seen so far.
Backed<SearchResult> searchFolder(const QString& data, const QString& folder,
                                  std::stop_token stop = {},
                                  const std::function<void(int)>& looked = {});

// Links the episodes found to their files, one by one while the library is in use, leaving out
// files that changed since. Returns the works it touched; `done` gets how many it has gone through.
Backed<QStringList> linkFound(const QString& data, const QList<FoundEpisode>& found,
                              std::stop_token stop = {}, const std::function<void(int)>& done = {});

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_FILE_SEARCH_H
