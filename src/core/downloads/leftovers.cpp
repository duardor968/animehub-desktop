#include "leftovers.h"

#include "platform/file_use.h"
#include "util/file_names.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace animehub::downloads {
using namespace Qt::StringLiterals;

namespace {

// The names of the works each folder is for, by folder.
using Folders = QHash<QString, QSet<QString>>;

// Inside `directory` by its path, with no link on the way there.
bool isPlainlyInside(const QString& folder, const QString& directory) {
    if (!util::isInside(folder, directory)) {
        return false;
    }
    const auto top = QDir::cleanPath(directory);
    for (auto at = folder; at.size() > top.size(); at = QFileInfo(at).absolutePath()) {
        if (isLink(at)) {
            return false;
        }
    }
    return true;
}

Folders ownFolders(const QString& directory, const QList<KnownWork>& works,
                   const QList<KnownDownload>& downloads) {
    Folders folders;
    if (directory.isEmpty()) {
        return folders;
    }
    for (const auto& download : downloads) {
        folders[QDir::cleanPath(QFileInfo(download.path).absolutePath())].insert(download.title);
    }
    folders.removeIf([&directory](const Folders::iterator& folder) {
        return !isPlainlyInside(folder.key(), directory);
    });
    QHash<QString, QString> present; // by their name in lower case, as Windows compares them
    for (const auto& folder :
         QDir(directory).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        if (!folder.isJunction()) { // a plain folder for Qt
            present.insert(folder.fileName().toLower(), QDir::cleanPath(folder.absoluteFilePath()));
        }
    }
    if (present.isEmpty()) {
        return folders;
    }
    for (const auto& work : works) {
        for (const auto& name : {util::workFolderName(work.title, work.year, work.slug, 0),
                                 util::workFolderName(work.title, work.year, work.slug, 1),
                                 util::workFolderName(work.title, work.year, work.slug, 2),
                                 util::legacyWorkFolderName(work.slug)}) {
            if (const auto folder = present.constFind(name.toLower()); folder != present.cend()) {
                folders[*folder].insert(work.title);
            }
        }
    }
    return folders;
}

// Whether AnimeHub names an episode of one of these works `name`, in `folder`.
bool namesAnEpisode(const QString& folder, const QString& name, const QSet<QString>& titles) {
    bool numbered = false;
    const auto number = name.sliced(name.lastIndexOf(u'-') + 1).trimmed().toDouble(&numbered);
    return numbered && std::ranges::any_of(titles, [&](const QString& title) {
               return QFileInfo(util::downloadBasePath(folder, title, number)).fileName() == name;
           });
}

// Six letters drawn at random, not something a person adds to a name: "backup", "BACKUP" and
// "Backup" read as words, "aXbQzR" and "bcdfgh" do not.
bool drawnAtRandom(const QString& letters) {
    if (std::ranges::none_of(letters.toLower(), [](QChar letter) {
            return QStringView(u"aeiouy").contains(letter);
        })) {
        return true;
    }
    const auto rest = QStringView(letters).sliced(1);
    const bool lower = std::ranges::all_of(rest, [](QChar letter) { return letter.isLower(); });
    const bool upper = letters.front().isUpper() &&
                       std::ranges::all_of(rest, [](QChar letter) { return letter.isUpper(); });
    return !lower && !upper;
}

// `copy` holds the beginning of `video` and nothing else: its first and its last bytes are there.
bool isCutCopy(const QString& copy, const QString& video) {
    constexpr qint64 kSample = 256 * 1024;
    QFile part(copy);
    QFile whole(video);
    if (!part.open(QIODevice::ReadOnly) || !whole.open(QIODevice::ReadOnly)) {
        return false;
    }
    const auto size = part.size();
    if (size == 0 || size >= whole.size()) {
        return false;
    }
    for (const auto offset : {qint64{0}, std::max<qint64>(0, size - kSample)}) {
        const auto length = std::min(kSample, size - offset);
        if (!part.seek(offset) || !whole.seek(offset)) {
            return false;
        }
        const auto expected = whole.read(length);
        if (expected.size() != length || part.read(length) != expected) {
            return false;
        }
    }
    return true;
}

} // namespace

bool isLink(const QString& folder) {
    const QFileInfo info(folder);
    return info.isSymLink() || info.isJunction();
}

void removeEmptyFolder(const QString& folder) {
    if (!isLink(folder) && QDir(folder).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System |
                                                QDir::NoDotAndDotDot)) {
        QDir().rmdir(folder);
    }
}

QString episodeOf(const QString& path) {
    static const QRegularExpression kExtension(
        QStringLiteral("\\.(?:mp4|mkv|avi|webm|mov|m4v|ts)$"),
        QRegularExpression::CaseInsensitiveOption);
    auto episode = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    episode.remove(kExtension);
    return episode;
}

QList<Leftover> findLeftovers(const QString& directory, const QList<KnownWork>& works,
                              const QList<KnownDownload>& downloads) {
    // <episode>[ (2)].<video>.<what was left>
    static const QRegularExpression kLeft(
        QStringLiteral("^(.+ - \\d{2,}(?:\\.\\d+)?)( \\(\\d+\\))?\\.(?:mp4|mkv|avi|webm|mov|m4v|ts)"
                       "\\.(?:((?:part|mega)(?:\\.aria2(?:__temp)?)?)|([A-Za-z]{6}))$"));
    QSet<QString> recorded;
    for (const auto& download : downloads) {
        recorded.insert(episodeOf(download.path).toLower());
    }
    QList<Leftover> found;
    const auto folders = ownFolders(directory, works, downloads);
    for (auto folder = folders.cbegin(); folder != folders.cend(); ++folder) {
        const QDir files(folder.key());
        for (const auto& file :
             files.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoSymLinks)) {
            const auto match = kLeft.match(file.fileName());
            if (!match.hasMatch() || !namesAnEpisode(folder.key(), match.captured(1), *folder)) {
                continue;
            }
            const auto letters = match.captured(4);
            const auto episode = QDir::cleanPath(files.absoluteFilePath(match.captured(1)));
            if (letters.isEmpty()) {
                // A transfer writes under the episode's own name, never a "(2)".
                if (match.hasCaptured(2) && !match.captured(2).isEmpty()) {
                    continue;
                }
                const auto path = file.absoluteFilePath();
                const auto control = u".aria2"_s;
                const auto saving = u".aria2__temp"_s;
                if (!recorded.contains(episode.toLower()) && !path.endsWith(control) &&
                    !path.endsWith(saving) && !QFileInfo::exists(path + control) &&
                    !QFileInfo::exists(path + saving)) {
                    continue;
                }
            } else {
                const auto video = file.absoluteFilePath().chopped(letters.size() + 1);
                const bool has_video = QFileInfo(video).isFile();
                const bool decrypted = (drawnAtRandom(letters) && (!has_video || !file.size())) ||
                                       (has_video && isCutCopy(file.absoluteFilePath(), video));
                if (!decrypted) {
                    continue;
                }
            }
            if (platform::isFileInUse(file.absoluteFilePath())) {
                continue;
            }
            found.append({.path = file.absoluteFilePath(),
                          .episode = episode,
                          .decryption = !letters.isEmpty()});
        }
    }
    return found;
}

} // namespace animehub::downloads
