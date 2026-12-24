#include "file_search.h"

#include "library/library_repository.h"
#include "restore.h"
#include "util/file_names.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>

namespace animehub::backup {
namespace {

using storage::Database;

using Episode = std::pair<QString, double>; // slug, number

QString missingPath(const QString& data) {
    return QDir(data).filePath(QStringLiteral("missing-files.json"));
}

QString cleaned(const QString& path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

// Names compare as people read them: some systems store "é" as two characters.
QString nameKey(const QString& name) {
    return name.normalized(QString::NormalizationForm_C).toCaseFolded();
}

Backed<QList<KnownFile>> readMissing(const QString& data) {
    QFile file(missingPath(data));
    if (!file.exists())
        return QList<KnownFile>{};
    if (!file.open(QIODevice::ReadOnly))
        return failed(BackupIssue::CannotRead, file.errorString());
    QList<KnownFile> missing;
    const auto entries = QJsonDocument::fromJson(file.readAll()).array();
    for (const auto& value : entries) {
        const auto entry = value.toObject();
        missing.append({entry.value(QStringLiteral("slug")).toString(),
                        entry.value(QStringLiteral("number")).toDouble(),
                        entry.value(QStringLiteral("path")).toString(),
                        entry.value(QStringLiteral("size")).toInteger()});
    }
    return missing;
}

Backed<void> writeMissing(const QString& data, const QList<KnownFile>& missing) {
    if (missing.isEmpty()) {
        QFile old(missingPath(data));
        if (old.exists() && !old.remove())
            return failed(BackupIssue::CannotWrite, old.errorString());
        return {};
    }
    QJsonArray entries;
    for (const auto& file : missing)
        entries.append(QJsonObject{{QStringLiteral("slug"), file.slug},
                                   {QStringLiteral("number"), file.number},
                                   {QStringLiteral("path"), file.path},
                                   {QStringLiteral("size"), file.size}});
    QSaveFile out(missingPath(data));
    if (!out.open(QIODevice::WriteOnly) ||
        out.write(QJsonDocument(entries).toJson(QJsonDocument::Compact)) < 0 || !out.commit())
        return failed(BackupIssue::CannotWrite, out.errorString());
    return {};
}

int episodesIn(const QList<KnownFile>& files) {
    QSet<Episode> episodes;
    for (const auto& file : files)
        episodes.insert({file.slug, file.number});
    return static_cast<int>(episodes.size());
}

Backed<QList<KnownFile>> readLinks(const Database& library) {
    auto rows = library.run(QStringLiteral("SELECT e.slug, e.number, f.path, f.size FROM "
                                           "episode_file e JOIN media_file f ON f.id = e.file_id"));
    if (!rows)
        return failed(BackupIssue::LibraryDamaged, rows.error().message);
    QList<KnownFile> links;
    while (rows->next())
        links.append({rows->value(0).toString(), rows->value(1).toDouble(),
                      cleaned(rows->value(2).toString()), rows->value(3).toLongLong()});
    return links;
}

struct Work {
    QString title;
    QSet<QString> folders; // the names its folder can have
};

// The works in the library, not every anime it remembers.
struct Library {
    QHash<QString, Work> works;
    // The name AnimeHub gives each episode's file, without its extension.
    QHash<QString, QList<Episode>> names;
    QSet<Episode> episodes;
};

Backed<Library> readLibrary(const Database& database) {
    Library library;
    auto anime = database.run(QStringLiteral("SELECT slug, title, start_year FROM anime WHERE "
                                             "in_library = 1"));
    if (!anime)
        return failed(BackupIssue::LibraryDamaged, anime.error().message);
    while (anime->next()) {
        const auto slug = anime->value(0).toString();
        Work work{anime->value(1).toString(), {nameKey(util::legacyWorkFolderName(slug))}};
        const auto year =
            anime->value(2).isNull() ? std::nullopt : std::optional(anime->value(2).toInt());
        for (int attempt = 0; attempt < 3; ++attempt)
            work.folders.insert(nameKey(util::workFolderName(work.title, year, slug, attempt)));
        library.works.insert(slug, work);
    }
    auto episodes = database.run(QStringLiteral("SELECT slug, number FROM episode JOIN anime "
                                                "USING (slug) WHERE in_library = 1"));
    if (!episodes)
        return failed(BackupIssue::LibraryDamaged, episodes.error().message);
    while (episodes->next()) {
        const Episode episode{episodes->value(0).toString(), episodes->value(1).toDouble()};
        library.episodes.insert(episode);
        const auto file = util::downloadBasePath(
            QStringLiteral("."), library.works.value(episode.first).title, episode.second);
        library.names[nameKey(QFileInfo(file).fileName())].append(episode);
    }
    return library;
}

bool isVideo(const QString& path) {
    static const QSet<QString> kExtensions{
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("webm"),
        QStringLiteral("mov"), QStringLiteral("m4v"), QStringLiteral("ts"),  QStringLiteral("m2ts"),
        QStringLiteral("wmv"), QStringLiteral("flv"), QStringLiteral("mpg"), QStringLiteral("mpeg"),
        QStringLiteral("ogm")};
    return kExtensions.contains(QFileInfo(path).suffix().toLower());
}

// The episodes AnimeHub would give this file's name to, by its folder when works share a title.
QList<Episode> episodesNamed(const Library& library, const QFileInfo& file) {
    // As a name is written today: earlier versions left other gaps in them.
    auto name = nameKey(util::safeFileName(file.completeBaseName()));
    if (!library.names.contains(name)) {
        // A second file of the same episode: "Title - 05 (2)".
        static const QRegularExpression kSecond(QStringLiteral(" \\([0-9]{1,3}\\)$"));
        name.remove(kSecond);
    }
    auto episodes = library.names.value(name);
    if (episodes.size() > 1) {
        const auto folder = nameKey(file.dir().dirName());
        QList<Episode> here;
        std::ranges::copy_if(episodes, std::back_inserter(here), [&](const Episode& episode) {
            return library.works.value(episode.first).folders.contains(folder);
        });
        if (!here.isEmpty())
            episodes = here;
    }
    return episodes;
}

} // namespace

int SearchResult::foundEpisodes() const {
    QSet<Episode> episodes;
    for (const auto& episode : found)
        episodes.insert({episode.slug, episode.number});
    return static_cast<int>(episodes.size());
}

Backed<QList<KnownFile>> linkedFiles(const QString& data) {
    const auto library = Database::open(libraryPath(data));
    if (!library)
        return failed(BackupIssue::LibraryDamaged, library.error().message);
    return readLinks(**library);
}

Backed<int> rememberMissing(const QString& data, const QList<KnownFile>& linked,
                            std::stop_token stop) {
    const auto before = readMissing(data);
    if (!before)
        return std::unexpected(before.error());
    const auto database = Database::open(libraryPath(data));
    if (!database)
        return failed(BackupIssue::LibraryDamaged, database.error().message);
    QSet<QString> works;
    auto slugs = (*database)->run(QStringLiteral("SELECT slug FROM anime WHERE in_library = 1"));
    if (!slugs)
        return failed(BackupIssue::LibraryDamaged, slugs.error().message);
    while (slugs->next())
        works.insert(slugs->value(0).toString());
    QList<KnownFile> missing;
    QSet<Episode> present;
    QSet<std::pair<Episode, QString>> listed;
    for (const auto& file : linked) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        const Episode episode{file.slug, file.number};
        if (QFileInfo::exists(file.path)) {
            present.insert(episode);
        } else {
            missing.append(file);
            listed.insert({episode, nameKey(file.path)});
        }
    }
    for (const auto& file : *before) {
        if (!listed.contains({{file.slug, file.number}, nameKey(file.path)}))
            missing.append(file);
    }
    // Found or downloaded again since, or of a work no longer in the library.
    missing.removeIf([&](const KnownFile& file) {
        return present.contains({file.slug, file.number}) || !works.contains(file.slug);
    });
    if (auto written = writeMissing(data, missing); !written)
        return std::unexpected(written.error());
    return episodesIn(missing);
}

Backed<SearchResult> searchFolder(const QString& data, const QString& folder, std::stop_token stop,
                                  const std::function<void(int)>& looked) {
    const auto root = cleaned(folder);
    if (!QFileInfo(root).isDir())
        return failed(BackupIssue::FolderMissing, folder);
    const auto database = Database::open(libraryPath(data));
    if (!database)
        return failed(BackupIssue::LibraryDamaged, database.error().message);
    const auto library = readLibrary(**database);
    const auto links = readLinks(**database);
    const auto forgotten = readMissing(data);
    if (!library)
        return std::unexpected(library.error());
    if (!links)
        return std::unexpected(links.error());
    if (!forgotten)
        return std::unexpected(forgotten.error());

    QSet<Episode> present;
    QSet<QString> present_paths;
    QSet<std::pair<QString, qint64>> present_files;
    QList<KnownFile> lost;
    for (const auto& file : *links) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        if (QFileInfo::exists(file.path)) {
            present.insert({file.slug, file.number});
            present_paths.insert(nameKey(file.path));
            present_files.insert({nameKey(QFileInfo(file.path).fileName()), file.size});
        } else {
            lost.append(file);
        }
    }
    lost.append(*forgotten);
    // By name and size: a file can hold several episodes, and works taken out are forgotten.
    QHash<std::pair<QString, qint64>, QList<KnownFile>> lost_by_file;
    QHash<Episode, QList<KnownFile>> lost_by_episode;
    for (const auto& file : std::as_const(lost)) {
        const Episode episode{file.slug, file.number};
        if (!library->episodes.contains(episode) || present.contains(episode))
            continue;
        auto& same = lost_by_episode[episode];
        if (std::ranges::any_of(
                same, [&file](const KnownFile& other) { return other.path == file.path; }))
            continue;
        same.append(file);
        if (file.size > 0)
            lost_by_file[{nameKey(QFileInfo(file.path).fileName()), file.size}].append(file);
    }

    SearchResult result;
    result.folder = root;
    const auto link = [&](const Episode& episode, const QString& path, qint64 size) {
        result.found.append(
            {episode.first, library->works.value(episode.first).title, episode.second, path, size});
    };
    QSet<Episode> found;
    int videos = 0;
    QDirIterator files(root, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        const auto path = files.next();
        if (!isVideo(path))
            continue;
        if (looked && ++videos % 50 == 0)
            looked(videos);
        const auto info = files.fileInfo();
        const auto size = info.size();
        if (present_paths.contains(nameKey(cleaned(path)))) {
            ++result.alreadyLinked;
            continue;
        }
        // The file the library had. Equal ones of several works are told by their folder.
        auto had = lost_by_file.value({nameKey(info.fileName()), size});
        if (had.size() > 1) {
            QList<KnownFile> here;
            const auto parent = nameKey(info.dir().dirName());
            std::ranges::copy_if(had, std::back_inserter(here), [&](const KnownFile& file) {
                return nameKey(QFileInfo(file.path).dir().dirName()) == parent;
            });
            if (!here.isEmpty())
                had = here;
            const auto first = had.first().path;
            if (std::ranges::any_of(
                    had, [&first](const KnownFile& file) { return file.path != first; })) {
                result.unknown.append({path, size, NotRecognised::SeveralWorks});
                continue;
            }
        }
        if (!had.isEmpty()) {
            for (const auto& file : std::as_const(had)) {
                link({file.slug, file.number}, path, size);
                found.insert({file.slug, file.number});
            }
            continue;
        }
        if (size > 0 && present_files.contains({nameKey(info.fileName()), size})) {
            ++result.alreadyLinked; // another copy of a file the library has
            continue;
        }
        const auto named = episodesNamed(*library, info);
        if (named.isEmpty()) {
            result.unknown.append({path, size, NotRecognised::UnknownName});
            continue;
        }
        if (named.size() > 1) {
            result.unknown.append({path, size, NotRecognised::SeveralWorks});
            continue;
        }
        const auto& episode = named.first();
        if (present.contains(episode)) {
            ++result.alreadyLinked;
            continue;
        }
        const auto known = lost_by_episode.value(episode);
        const bool contradicts =
            std::ranges::any_of(known, [](const KnownFile& file) { return file.size > 0; }) &&
            std::ranges::none_of(known,
                                 [size](const KnownFile& file) { return file.size == size; });
        if (size == 0 || contradicts) {
            result.unknown.append({path, size, NotRecognised::OtherSize});
            continue;
        }
        link(episode, path, size);
        found.insert(episode);
    }
    for (auto it = lost_by_episode.cbegin(); it != lost_by_episode.cend(); ++it) {
        if (!found.contains(it.key())) {
            const auto& file = it->first();
            result.missing.append({file.slug, library->works.value(file.slug).title, file.number,
                                   file.path, file.size});
        }
    }
    const auto order = [](const FoundEpisode& a, const FoundEpisode& b) {
        const int titles = a.title.localeAwareCompare(b.title);
        return titles != 0
                   ? titles < 0
                   : std::tie(a.slug, a.number, a.path) < std::tie(b.slug, b.number, b.path);
    };
    std::ranges::sort(result.found, order);
    std::ranges::sort(result.missing, order);
    std::ranges::sort(result.unknown, {}, &UnknownVideo::path);
    return result;
}

Backed<QStringList> linkFound(const QString& data, const QList<FoundEpisode>& found,
                              std::stop_token stop, const std::function<void(int)>& done) {
    const auto database = Database::open(libraryPath(data));
    if (!database)
        return failed(BackupIssue::LibraryDamaged, database.error().message);
    library::LibraryRepository library(**database);
    int gone_through = 0;
    QStringList works;
    QSet<Episode> linked;
    for (const auto& episode : found) {
        if (stop.stop_requested())
            break;
        if (done && ++gone_through % 25 == 0)
            done(gone_through);
        const QFileInfo file(episode.path);
        if (!file.isFile() || file.size() != episode.size)
            continue;
        const auto before = library.episodeLocations(episode.slug, episode.number);
        // Taken out of the library since the search: linking would bring it back.
        const auto known = library.hasEpisode(episode.slug, episode.number);
        if (!before || !known)
            return failed(BackupIssue::LibraryDamaged,
                          (before ? known.error() : before.error()).message);
        if (!*known)
            continue;
        if (auto stored = library.importEpisodeFile(episode.slug, episode.number, episode.path,
                                                    episode.size, false);
            !stored)
            return failed(BackupIssue::CannotWrite, stored.error().message);
        for (const auto& location : *before) {
            if (QFileInfo::exists(location.path))
                continue;
            if (auto removed =
                    library.removeEpisodeFile(episode.slug, episode.number, location.path);
                !removed)
                return failed(BackupIssue::CannotWrite, removed.error().message);
        }
        linked.insert({episode.slug, episode.number});
        if (!works.contains(episode.slug))
            works.append(episode.slug);
    }
    auto missing = readMissing(data);
    if (!missing)
        return std::unexpected(missing.error());
    missing->removeIf(
        [&linked](const KnownFile& file) { return linked.contains({file.slug, file.number}); });
    if (auto written = writeMissing(data, *missing); !written)
        return std::unexpected(written.error());
    return works;
}

} // namespace animehub::backup
