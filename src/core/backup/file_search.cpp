#include "file_search.h"

#include "library_copy.h"
#include "restore.h"
#include "util/file_names.h"
#include "util/title_order.h"

#include <QCryptographicHash>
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
#include <filesystem>
#include <optional>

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

QString lastLinkPath(const QString& data) {
    return QDir(data).filePath(QStringLiteral("last-link.json"));
}

// An empty value when there is no such file.
Backed<QJsonDocument> readJson(const QString& path) {
    QFile file(path);
    if (!file.exists())
        return QJsonDocument();
    if (!file.open(QIODevice::ReadOnly))
        return failed(BackupIssue::CannotRead, file.errorString());
    return QJsonDocument::fromJson(file.readAll());
}

Backed<void> writeJson(const QString& path, const QJsonDocument& json) {
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(json.toJson(QJsonDocument::Compact)) < 0 ||
        !out.commit())
        return failed(BackupIssue::CannotWrite, out.errorString());
    return {};
}

QJsonObject toJson(const KnownFile& file) {
    QJsonObject entry{{QStringLiteral("slug"), file.slug},
                      {QStringLiteral("number"), file.number},
                      {QStringLiteral("path"), file.path},
                      {QStringLiteral("size"), file.size}};
    if (file.dismissed)
        entry.insert(QStringLiteral("dismissed"), true);
    return entry;
}

QJsonArray toJson(const QList<KnownFile>& files) {
    QJsonArray entries;
    for (const auto& file : files)
        entries.append(toJson(file));
    return entries;
}

QList<KnownFile> filesFrom(const QJsonArray& entries) {
    QList<KnownFile> files;
    for (const auto& value : entries) {
        const auto entry = value.toObject();
        files.append({entry.value(QStringLiteral("slug")).toString(),
                      entry.value(QStringLiteral("number")).toDouble(),
                      entry.value(QStringLiteral("path")).toString(),
                      entry.value(QStringLiteral("size")).toInteger(),
                      entry.value(QStringLiteral("dismissed")).toBool()});
    }
    return files;
}

Backed<QList<KnownFile>> readMissing(const QString& data) {
    const auto json = readJson(missingPath(data));
    if (!json)
        return std::unexpected(json.error());
    return filesFrom(json->array());
}

Backed<void> writeMissing(const QString& data, const QList<KnownFile>& missing) {
    if (missing.isEmpty()) {
        QFile old(missingPath(data));
        if (old.exists() && !old.remove())
            return failed(BackupIssue::CannotWrite, old.errorString());
        return {};
    }
    return writeJson(missingPath(data), QJsonDocument(toJson(missing)));
}

// What one linkFound() does. `replaced`: the links to files that were not there, which each new one
// takes the place of; `forgotten`: what missing-files.json said of those episodes.
struct Linking {
    LinkOrigin origin;
    QList<KnownFile> linked;
    QList<KnownFile> replaced;
    QList<KnownFile> forgotten;
    QByteArray files; // as digestOf() all those of the library, once linked
};

QByteArray digestOf(const QList<KnownFile>& files) {
    QStringList lines;
    lines.reserve(files.size());
    for (const auto& file : files)
        lines.append(file.slug + u'/' + QString::number(file.number, 'g', 17) + u'/' +
                     nameKey(file.path));
    lines.sort();
    return QCryptographicHash::hash(lines.join(u'\n').toUtf8(), QCryptographicHash::Sha256).toHex();
}

QJsonObject toJson(const library::LibraryImage& image) {
    const auto& around = image.around;
    QJsonArray outside;
    for (const auto& [slug, place] : image.outside.asKeyValueRange())
        outside.append(QJsonArray{slug, place.archived, place.notify, place.autoDownload});
    QJsonArray franchises;
    for (const auto& [id, title] : around.franchises.asKeyValueRange())
        franchises.append(QJsonArray{id, title});
    QJsonArray members;
    for (const auto& [id, slug] : around.members)
        members.append(QJsonArray{id, slug});
    QJsonArray relations;
    for (const auto& [source, target] : around.relations)
        relations.append(QJsonArray{source, target});
    return {{QStringLiteral("library"), QJsonArray::fromStringList(around.library.values())},
            {QStringLiteral("excluded"), QJsonArray::fromStringList(around.excluded.values())},
            {QStringLiteral("franchises"), franchises},
            {QStringLiteral("members"), members},
            {QStringLiteral("relations"), relations},
            {QStringLiteral("outside"), outside},
            {QStringLiteral("personal"), QString::fromLatin1(image.personal)}};
}

std::optional<library::LibraryImage> imageFrom(const QJsonObject& record) {
    for (const auto& part :
         {"library", "excluded", "franchises", "members", "relations", "outside"}) {
        if (!record.value(QLatin1StringView(part)).isArray())
            return std::nullopt;
    }
    library::LibraryImage image;
    auto& around = image.around;
    for (const auto& slug : record.value(QStringLiteral("library")).toArray())
        around.library.insert(slug.toString());
    for (const auto& slug : record.value(QStringLiteral("excluded")).toArray())
        around.excluded.insert(slug.toString());
    for (const auto& franchise : record.value(QStringLiteral("franchises")).toArray())
        around.franchises.insert(franchise[0].toInteger(), franchise[1].toString());
    for (const auto& member : record.value(QStringLiteral("members")).toArray())
        around.members.insert({member[0].toInteger(), member[1].toString()});
    for (const auto& relation : record.value(QStringLiteral("relations")).toArray())
        around.relations.insert({relation[0].toString(), relation[1].toString()});
    for (const auto& place : record.value(QStringLiteral("outside")).toArray())
        image.outside.insert(place[0].toString(), {.archived = place[1].toBool(),
                                                   .notify = place[2].toBool(),
                                                   .autoDownload = place[3].toBool()});
    image.personal = record.value(QStringLiteral("personal")).toString().toLatin1();
    return image;
}

// Nothing when there is none, or it does not say what the library was before.
Backed<std::optional<Linking>> readLinking(const QString& data) {
    const auto json = readJson(lastLinkPath(data));
    if (!json)
        return std::unexpected(json.error());
    const auto record = json->object();
    auto before = imageFrom(record.value(QStringLiteral("before")).toObject());
    if (!before)
        return std::nullopt;
    LinkOrigin origin{.folder = record.value(QStringLiteral("folder")).toString(),
                      .downloads = record.value(QStringLiteral("downloads")).toString(),
                      .added = record.value(QStringLiteral("added")).toVariant().toStringList(),
                      .before = LibraryBefore{.library = std::move(*before), .files = {}}};
    return Linking{std::move(origin), filesFrom(record.value(QStringLiteral("linked")).toArray()),
                   filesFrom(record.value(QStringLiteral("replaced")).toArray()),
                   filesFrom(record.value(QStringLiteral("forgotten")).toArray()),
                   record.value(QStringLiteral("files")).toString().toLatin1()};
}

Backed<void> writeLinking(const QString& data, const Linking& linking) {
    const QJsonObject record{
        {QStringLiteral("folder"), linking.origin.folder},
        {QStringLiteral("downloads"), linking.origin.downloads},
        {QStringLiteral("added"), QJsonArray::fromStringList(linking.origin.added)},
        {QStringLiteral("before"), toJson(linking.origin.before->library)},
        {QStringLiteral("linked"), toJson(linking.linked)},
        {QStringLiteral("replaced"), toJson(linking.replaced)},
        {QStringLiteral("forgotten"), toJson(linking.forgotten)},
        {QStringLiteral("files"), QString::fromLatin1(linking.files)}};
    return writeJson(lastLinkPath(data), QJsonDocument(record));
}

QJsonValue relocated(const QJsonValue& value, const QString& from, const QString& to) {
    if (value.isString()) {
        const auto path = value.toString();
        // Titles and slugs are text too, and would pass for names in the working folder.
        return QDir::isAbsolutePath(path) && util::isInside(path, from) ? to + path.mid(from.size())
                                                                        : path;
    }
    if (value.isArray()) {
        QJsonArray items;
        for (const auto& item : value.toArray())
            items.append(relocated(item, from, to));
        return items;
    }
    if (value.isObject()) {
        auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            *it = relocated(*it, from, to);
        return object;
    }
    return value;
}

// Whether a missing file is where it was; with another size it is another file, and a search tells
// which.
bool isBack(const KnownFile& file) {
    const QFileInfo there(file.path);
    return there.isFile() && there.size() > 0 && (file.size == 0 || there.size() == file.size);
}

int episodesIn(const QList<KnownFile>& files) {
    QSet<Episode> episodes;
    for (const auto& file : files) {
        if (!file.dismissed && !isBack(file))
            episodes.insert({file.slug, file.number});
    }
    return static_cast<int>(episodes.size());
}

Backed<QList<KnownFile>> readLinks(const Database& library) {
    auto rows = library.run(QStringLiteral("SELECT e.slug, e.number, f.path, f.size FROM "
                                           "episode_file e JOIN media_file f ON f.id = e.file_id"));
    if (!rows)
        return failed(issueOf(rows.error()), rows.error().message);
    QList<KnownFile> links;
    while (rows->next())
        links.append({rows->value(0).toString(), rows->value(1).toDouble(),
                      cleaned(rows->value(2).toString()), rows->value(3).toLongLong()});
    return links;
}

struct Work {
    QString title;
    QSet<QString> folders; // the names its folder can have
    QString posterUrl;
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
    auto anime =
        database.run(QStringLiteral("SELECT slug, title, start_year, poster_url FROM anime "
                                    "WHERE in_library = 1"));
    if (!anime)
        return failed(issueOf(anime.error()), anime.error().message);
    while (anime->next()) {
        const auto slug = anime->value(0).toString();
        Work work{anime->value(1).toString(),
                  {nameKey(util::legacyWorkFolderName(slug))},
                  anime->value(3).toString()};
        const auto year =
            anime->value(2).isNull() ? std::nullopt : std::optional(anime->value(2).toInt());
        for (int attempt = 0; attempt < 3; ++attempt)
            work.folders.insert(nameKey(util::workFolderName(work.title, year, slug, attempt)));
        library.works.insert(slug, work);
    }
    auto episodes = database.run(QStringLiteral("SELECT slug, number FROM episode JOIN anime "
                                                "USING (slug) WHERE in_library = 1"));
    if (!episodes)
        return failed(issueOf(episodes.error()), episodes.error().message);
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

// Whether a folder that is there cannot be looked into: its list, or on Linux what is in it, is
// denied, or its disk fails. The iterator below passes over one without a word.
bool isUnreadable(const QString& folder) {
    const auto path = QFileInfo(folder).filesystemFilePath();
    std::error_code problem;
    const std::filesystem::directory_iterator list(path, problem);
    if (!problem)
        (void)std::filesystem::exists(path / ".", problem);
    // Windows says "no such file" of an empty disk.
    return problem == std::errc::permission_denied ||
           (problem && problem != std::errc::no_such_file_or_directory &&
            QFileInfo(folder).isDir());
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

BackupError errorOf(const storage::StorageError& error) {
    return {issueOf(error), error.message};
}

// Whether the library is as it was left by a linkFound(), but for what its works have brought.
Backed<bool> asLinked(const Database& database, const library::LibraryRepository& library,
                      const Linking& linking) {
    const auto links = readLinks(database);
    if (!links)
        return std::unexpected(links.error());
    if (digestOf(*links) != linking.files)
        return false;
    const auto only = library.onlyAdded(linking.origin.before->library, linking.origin.added);
    if (!only)
        return std::unexpected(errorOf(only.error()));
    return *only;
}

// Leaves the episodes of a linkFound() as they were before it, within the caller's transaction.
Backed<void> takeBack(const QString& data, library::LibraryRepository& library,
                      const Linking& linking) {
    for (const auto& file : linking.linked) {
        if (auto done = library.dropEpisodeFile(file.slug, file.number, file.path); !done)
            return std::unexpected(errorOf(done.error()));
    }
    for (const auto& file : linking.replaced) {
        if (auto done = library.storeEpisodeFile(file.slug, file.number, file.path, file.size);
            !done)
            return std::unexpected(errorOf(done.error()));
    }
    auto missing = readMissing(data);
    if (!missing)
        return std::unexpected(missing.error());
    for (const auto& file : linking.forgotten) {
        if (std::ranges::none_of(*missing, [&file](const KnownFile& other) {
                return other.slug == file.slug && other.number == file.number &&
                       other.path == file.path;
            }))
            missing->append(file);
    }
    return writeMissing(data, *missing);
}

// `body` in one transaction, or as one moment when it only reads. An error undoes it.
Backed<void> within(Database& database, bool reads, const std::function<Backed<void>()>& body) {
    Backed<void> done;
    const std::function<storage::Stored<void>()> all = [&]() -> storage::Stored<void> {
        done = body();
        if (!done)
            return std::unexpected(storage::StorageError{done.error().detail});
        return {};
    };
    const auto ended = reads ? database.moment(all) : database.transaction(all);
    if (done && !ended)
        return std::unexpected(errorOf(ended.error()));
    return done;
}

Backed<LibraryBefore> readBefore(Database& database) {
    LibraryBefore before;
    const auto read = within(database, true, [&]() -> Backed<void> {
        auto image = library::LibraryRepository(database).image();
        if (!image)
            return std::unexpected(errorOf(image.error()));
        auto files = readLinks(database);
        if (!files)
            return std::unexpected(files.error());
        before = {std::move(*image), std::move(*files)};
        return {};
    });
    return read ? Backed<LibraryBefore>(std::move(before)) : std::unexpected(read.error());
}

} // namespace

int SearchResult::foundEpisodes() const {
    QSet<Episode> episodes;
    for (const auto& episode : found)
        episodes.insert({episode.slug, episode.number});
    return static_cast<int>(episodes.size());
}

Backed<QList<KnownFile>> linkedFiles(const QString& data) {
    const auto library = openLibrary(libraryPath(data));
    if (!library)
        return std::unexpected(library.error());
    return readLinks(**library);
}

Backed<LibraryBefore> libraryNow(const QString& data) {
    const auto library = openLibrary(libraryPath(data));
    if (!library)
        return std::unexpected(library.error());
    return readBefore(**library);
}

Backed<int> rememberMissing(const QString& data, const QList<KnownFile>& linked,
                            std::stop_token stop, const library::Whereabouts::Ask& ask) {
    const auto before = readMissing(data);
    if (!before)
        return std::unexpected(before.error());
    const auto database = openLibrary(libraryPath(data));
    if (!database)
        return std::unexpected(database.error());
    QSet<QString> works;
    auto slugs = (*database)->run(QStringLiteral("SELECT slug FROM anime WHERE in_library = 1"));
    if (!slugs)
        return failed(issueOf(slugs.error()), slugs.error().message);
    while (slugs->next())
        works.insert(slugs->value(0).toString());
    QSet<std::pair<Episode, QString>> dismissed;
    for (const auto& file : *before) {
        if (file.dismissed)
            dismissed.insert({{file.slug, file.number}, nameKey(file.path)});
    }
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
            const std::pair key{episode, nameKey(file.path)};
            missing.append(file);
            missing.last().dismissed = dismissed.contains(key);
            listed.insert(key);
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
    // It is not missing from its folder: the folder is not there.
    if (ask)
        missing.removeIf([&ask](const KnownFile& file) { return isAway(ask(file.path)); });
    return episodesIn(missing);
}

Backed<QStringList> relinkReturned(const QString& data, std::stop_token stop) {
    auto missing = readMissing(data);
    if (!missing)
        return std::unexpected(missing.error());
    if (missing->isEmpty())
        return QStringList();
    const auto database = openLibrary(libraryPath(data));
    if (!database)
        return std::unexpected(database.error());
    library::LibraryRepository library(**database);
    QStringList works;
    QSet<Episode> back;
    for (const auto& file : *missing) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        if (!isBack(file))
            continue;
        const auto known = library.hasEpisode(file.slug, file.number);
        if (!known)
            return failed(issueOf(known.error()), known.error().message);
        if (!*known)
            continue;
        if (auto stored = library.importEpisodeFile(file.slug, file.number, file.path,
                                                    QFileInfo(file.path).size(), false);
            !stored)
            return failed(issueOf(stored.error()), stored.error().message);
        back.insert({file.slug, file.number});
        if (!works.contains(file.slug))
            works.append(file.slug);
    }
    if (back.isEmpty())
        return works;
    missing->removeIf(
        [&back](const KnownFile& file) { return back.contains({file.slug, file.number}); });
    if (auto written = writeMissing(data, *missing); !written)
        return std::unexpected(written.error());
    return works;
}

Backed<void> dismissMissing(const QString& data) {
    auto missing = readMissing(data);
    if (!missing)
        return std::unexpected(missing.error());
    for (auto& file : *missing)
        file.dismissed = true;
    return writeMissing(data, *missing);
}

Backed<void> relocateRecords(const QString& data, const QString& from, const QString& to) {
    for (const auto& path : {missingPath(data), lastLinkPath(data)}) {
        const auto json = readJson(path);
        if (!json)
            return std::unexpected(json.error());
        if (json->isNull())
            continue;
        const auto moved = json->isArray() ? relocated(json->array(), from, to)
                                           : relocated(json->object(), from, to);
        const auto written = writeJson(path, moved.isArray() ? QJsonDocument(moved.toArray())
                                                             : QJsonDocument(moved.toObject()));
        if (!written)
            return written;
    }
    return {};
}

Backed<SearchResult> searchFolder(const QString& data, const QString& folder, std::stop_token stop,
                                  const std::function<void(int)>& looked) {
    const auto root = cleaned(folder);
    if (isUnreadable(root))
        return failed(BackupIssue::FolderUnreadable, folder);
    if (!QFileInfo(root).isDir())
        return failed(BackupIssue::FolderMissing, folder);
    const auto database = openLibrary(libraryPath(data));
    if (!database)
        return std::unexpected(database.error());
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
        const auto work = library->works.value(episode.first);
        result.found.append(
            {episode.first, work.title, episode.second, path, size, work.posterUrl});
    };
    QSet<Episode> found;
    int videos = 0;
    QDirIterator files(root, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                       QDirIterator::Subdirectories);
    while (files.hasNext()) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        const auto path = files.next();
        if (const auto entry = files.fileInfo(); entry.isDir()) {
            // Links are not followed. Every ext4 disk has a lost+found of the system's.
            if (!entry.isSymLink() && entry.fileName() != u"lost+found" && isUnreadable(path))
                result.unreadable.append(path);
            continue;
        }
        if (!isVideo(path) || !QFileInfo::exists(path))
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
    // Its disk went away meanwhile: what was not seen is not missing.
    if (!QFileInfo(root).isDir())
        return failed(BackupIssue::FolderMissing, folder);
    for (auto it = lost_by_episode.cbegin(); it != lost_by_episode.cend(); ++it) {
        if (!found.contains(it.key())) {
            const auto& file = it->first();
            const auto work = library->works.value(file.slug);
            result.missing.append(
                {file.slug, work.title, file.number, file.path, file.size, work.posterUrl});
        }
    }
    const auto order = [](const FoundEpisode& a, const FoundEpisode& b) {
        const int titles = util::compareTitles(a.title, b.title);
        return titles != 0
                   ? titles < 0
                   : std::tie(a.slug, a.number, a.path) < std::tie(b.slug, b.number, b.path);
    };
    std::ranges::sort(result.found, order);
    std::ranges::sort(result.missing, order);
    std::ranges::sort(result.unknown, {}, &UnknownVideo::path);
    result.unreadable.sort();
    return result;
}

Backed<QStringList> linkFound(const QString& data, const QList<FoundEpisode>& found,
                              std::stop_token stop, const std::function<void(int)>& done,
                              const LinkOrigin& origin) {
    const auto database = openLibrary(libraryPath(data));
    if (!database)
        return std::unexpected(database.error());
    library::LibraryRepository library(**database);
    auto missing = readMissing(data);
    if (!missing)
        return std::unexpected(missing.error());
    Linking linking{.origin = origin, .linked = {}, .replaced = {}, .forgotten = {}, .files = {}};
    if (!origin.before) {
        auto before = readBefore(**database);
        if (!before)
            return std::unexpected(before.error());
        linking.origin.before = std::move(*before);
    }
    QSet<Episode> episodes;
    for (const auto& episode : found) {
        if (stop.stop_requested())
            return failed(BackupIssue::Cancelled);
        const auto before = library.episodeLocations(episode.slug, episode.number);
        // Taken out of the library since the search: linking would bring it back.
        const auto known = library.hasEpisode(episode.slug, episode.number);
        if (!before || !known) {
            const auto& error = before ? known.error() : before.error();
            return failed(issueOf(error), error.message);
        }
        const auto path = cleaned(episode.path);
        const QFileInfo file(path);
        if (!*known || !file.isFile() || file.size() != episode.size ||
            std::ranges::any_of(*before, [&path](const auto& location) {
                return nameKey(cleaned(location.path)) == nameKey(path);
            }))
            continue;
        linking.linked.append({episode.slug, episode.number, path, episode.size});
        if (episodes.contains({episode.slug, episode.number}))
            continue;
        episodes.insert({episode.slug, episode.number});
        for (const auto& location : *before) {
            if (!QFileInfo::exists(location.path))
                linking.replaced.append(
                    {episode.slug, episode.number, cleaned(location.path), location.size});
        }
    }
    std::ranges::copy_if(
        *missing, std::back_inserter(linking.forgotten),
        [&episodes](const KnownFile& file) { return episodes.contains({file.slug, file.number}); });
    if (linking.linked.isEmpty())
        return QStringList();

    const auto give_up = [&](BackupError error) {
        if (auto back = within(**database, false, [&] { return takeBack(data, library, linking); });
            !back)
            qWarning("linking: what it did stays: %s", qPrintable(back.error().detail));
        return std::unexpected(std::move(error));
    };
    int gone_through = 0;
    QStringList works;
    QSet<Episode> linked;
    for (const auto& episode : std::as_const(linking.linked)) {
        if (stop.stop_requested())
            return give_up({BackupIssue::Cancelled});
        if (done && ++gone_through % 25 == 0)
            done(gone_through);
        const QFileInfo file(episode.path);
        if (!file.isFile() || file.size() != episode.size)
            continue;
        if (auto stored = library.importEpisodeFile(episode.slug, episode.number, episode.path,
                                                    episode.size, false);
            !stored)
            return give_up({issueOf(stored.error()), stored.error().message});
        linked.insert({episode.slug, episode.number});
        if (!works.contains(episode.slug))
            works.append(episode.slug);
    }
    for (const auto& file : std::as_const(linking.replaced)) {
        if (!linked.contains({file.slug, file.number}))
            continue;
        if (auto removed = library.removeEpisodeFile(file.slug, file.number, file.path); !removed)
            return give_up({issueOf(removed.error()), removed.error().message});
    }
    missing->removeIf(
        [&linked](const KnownFile& file) { return linked.contains({file.slug, file.number}); });
    if (auto written = writeMissing(data, *missing); !written)
        return give_up(written.error());
    // From what there was before anything joined: what else has changed since is not undone.
    QSet<std::pair<Episode, QString>> replaced;
    for (const auto& file : std::as_const(linking.replaced))
        replaced.insert({{file.slug, file.number}, file.path});
    auto files = linking.origin.before->files;
    files.removeIf([&replaced](const KnownFile& file) {
        return replaced.contains({{file.slug, file.number}, file.path});
    });
    linking.files = digestOf(files + linking.linked);
    if (auto written = writeLinking(data, linking); !written)
        return give_up(written.error());
    return works;
}

Backed<LastLink> lastLink(const QString& data) {
    const auto linking = readLinking(data);
    if (!linking)
        return std::unexpected(linking.error());
    LastLink last;
    if (*linking) {
        const auto database = openLibrary(libraryPath(data));
        if (!database)
            return std::unexpected(database.error());
        const auto& origin = (*linking)->origin;
        const auto read = within(**database, true, [&]() -> Backed<void> {
            const library::LibraryRepository library(**database);
            const auto same = asLinked(**database, library, **linking);
            if (!same || !*same)
                return same ? Backed<void>() : std::unexpected(same.error());
            const auto there = library.librarySlugs();
            if (!there)
                return std::unexpected(errorOf(there.error()));
            const auto joined = *there - origin.before->library.around.library;
            QSet<Episode> episodes;
            for (const auto& file : (*linking)->linked)
                episodes.insert({file.slug, file.number});
            last = {origin.folder, static_cast<int>(episodes.size()),
                    static_cast<int>(std::ranges::count_if(
                        origin.added, [&](const QString& slug) { return joined.contains(slug); }))};
            return {};
        });
        if (!read)
            return std::unexpected(read.error());
    }
    if (last == LastLink{})
        forgetLastLink(data); // though it were as it was again
    return last;
}

Backed<UndoneLink> undoLink(const QString& data) {
    const auto linking = readLinking(data);
    if (!linking)
        return std::unexpected(linking.error());
    UndoneLink undone;
    if (*linking) {
        const auto database = openLibrary(libraryPath(data));
        if (!database)
            return std::unexpected(database.error());
        const auto done = within(**database, false, [&]() -> Backed<void> {
            library::LibraryRepository library(**database);
            const auto same = asLinked(**database, library, **linking);
            if (!same || !*same)
                return same ? Backed<void>() : std::unexpected(same.error());
            if (auto back = takeBack(data, library, **linking); !back)
                return back;
            auto out = library.putBack((*linking)->origin.before->library);
            if (!out)
                return std::unexpected(errorOf(out.error()));
            for (const auto& file : (*linking)->linked) {
                if (!undone.works.contains(file.slug))
                    undone.works.append(file.slug);
            }
            undone.out = std::move(*out);
            undone.origin = (*linking)->origin;
            return {};
        });
        if (!done)
            return std::unexpected(done.error());
    }
    forgetLastLink(data);
    return undone;
}

void forgetLastLink(const QString& data) {
    QFile::remove(lastLinkPath(data));
}

} // namespace animehub::backup
