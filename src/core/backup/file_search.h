#ifndef ANIMEHUB_CORE_BACKUP_FILE_SEARCH_H
#define ANIMEHUB_CORE_BACKUP_FILE_SEARCH_H

#include "backup_archive.h"
#include "library/library_repository.h"

#include <QList>

// Finding again the episodes whose files are somewhere else: after restoring on another PC, or
// when their folder moved. Files are only read, never moved, renamed nor deleted.
namespace animehub::backup {

// A file the library has, or had, for an episode.
struct KnownFile {
    QString slug;
    double number = 0;
    QString path;
    qint64 size = 0;        // 0 when it was not known
    bool dismissed = false; // missing, and the person does not want to be told
};

// The files the library links to now.
[[nodiscard]] Backed<QList<KnownFile>> linkedFiles(const QString& data);

// At every start the library forgets the files it no longer finds, and with them the names and
// sizes that tell them somewhere else. This keeps those in `<data>/missing-files.json`: `linked`
// is what the library had before forgetting. Files the person deletes from AnimeHub never get
// here. Returns how many episodes miss their file, those the person dismissed apart, and those
// whose disk is not there, as `ask` tells.
Backed<int> rememberMissing(const QString& data, const QList<KnownFile>& linked,
                            std::stop_token stop = {}, const library::Whereabouts::Ask& ask = {});
// Links again the ones that are back where they were, as when their disk was not connected.
// Returns the works it touched.
Backed<QStringList> relinkReturned(const QString& data, std::stop_token stop = {});
// The ones missing now are not counted any more; they can still be found.
Backed<void> dismissMissing(const QString& data);

// Portable mode: `from` is now at `to`, also for what this file keeps about videos.
Backed<void> relocateRecords(const QString& data, const QString& from, const QString& to);

struct FoundEpisode {
    QString slug;
    QString title;
    double number = 0;
    QString path;
    qint64 size = 0;
    QString posterUrl; // of the work
};

enum class NotRecognised {
    UnknownName,  // not one of the library's names, nor of the catalog's when it is asked
    NoEpisode,    // the catalog has the anime, not that episode
    Unanswered,   // the catalog was to say of which anime it is, and did not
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
    // Folders inside it that could not be looked into: of what they hold, nothing is said above.
    QStringList unreadable;

    [[nodiscard]] int foundEpisodes() const;
};

// Looks through `folder` and the ones inside it. A video is an episode's when it has the name and
// size of the file the library had for it, or the name AnimeHub gives that episode and a size that
// does not contradict the known one. `looked` gets how many videos it has seen so far. A `folder`
// that cannot be read is an error, FolderUnreadable.
Backed<SearchResult> searchFolder(const QString& data, const QString& folder,
                                  std::stop_token stop = {},
                                  const std::function<void(int)>& looked = {});

// The library, and the files it links to.
struct LibraryBefore {
    library::LibraryImage library;
    QList<KnownFile> files;
};
[[nodiscard]] Backed<LibraryBefore> libraryNow(const QString& data);

// Where a set of links comes from, to undo it later.
struct LinkOrigin {
    QString folder;
    QString downloads; // the download folder there was, when linking also changes it
    QStringList added; // the works found that were not in the library, which join it for them
    // The library until these joined. Without any, it is the one there is as the linking starts.
    std::optional<LibraryBefore> before;
};

// Links the episodes found to their files, one by one while the library is in use, leaving out
// files that changed since. Returns the works it touched; `done` gets how many it has gone through.
// Stopped or failing half way it leaves the library as it was. What it did is written in
// `<data>/last-link.json`, for undoLink().
Backed<QStringList> linkFound(const QString& data, const QList<FoundEpisode>& found,
                              std::stop_token stop = {}, const std::function<void(int)>& done = {},
                              const LinkOrigin& origin = {});

struct LastLink {
    QString folder;
    int episodes = 0;
    int added = 0; // the works that joined for them

    bool operator==(const LastLink&) const = default;
};
// Nothing in it when it cannot be undone. Undoing leaves the library as it was before linking, so
// it is offered only while nothing in it is different but what linking did: the first time that it
// is, whoever did it, there is nothing to undo any more.
[[nodiscard]] Backed<LastLink> lastLink(const QString& data);

struct UndoneLink {
    QStringList works; // those whose episodes it changed
    QStringList out;   // and those that went out of the library
    LinkOrigin origin;
};
// Leaves the library as it was before the last linkFound(), whole or not at all; nothing in the
// answer when it cannot be undone, as lastLink().
Backed<UndoneLink> undoLink(const QString& data);
// There is nothing to undo any more.
void forgetLastLink(const QString& data);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_FILE_SEARCH_H
