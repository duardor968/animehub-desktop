#include "backup_service.h"

#include "library_copy.h"
#include "portable.h"
#include "recover.h"
#include "restore.h"
#include "settings_copy.h"
#include "util/in_pool.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QTemporaryDir>

#include <algorithm>

namespace animehub::backup {
namespace {

using storage::Database;

const auto kAutomaticPrefix = QStringLiteral("auto-");
const auto kExtension = QStringLiteral(".ahbackup");

// Where a copy is prepared; whatever is there was left by one that was cut short.
class WorkFolder {
public:
    explicit WorkFolder(const QString& data)
        : folder_(QDir(copiesFolder(data)).filePath(QStringLiteral("work"))) {
        folder_.removeRecursively();
        ready_ = QDir().mkpath(folder_.path());
    }
    ~WorkFolder() {
        folder_.removeRecursively();
    }
    WorkFolder(const WorkFolder&) = delete;
    WorkFolder& operator=(const WorkFolder&) = delete;

    [[nodiscard]] bool ready() const {
        return ready_;
    }
    [[nodiscard]] QString library() const {
        return folder_.filePath(QStringLiteral("library.sqlite3"));
    }

private:
    QDir folder_;
    bool ready_ = false;
};

// The library and settings of this moment, ready to be written as a copy.
Backed<BackupManifest> prepare(const QString& data, const WorkFolder& work, BackupKind kind) {
    if (!work.ready())
        return failed(BackupIssue::CannotWrite, copiesFolder(data));
    if (!QFileInfo::exists(libraryPath(data)))
        return failed(BackupIssue::LibraryUnavailable, QStringLiteral("no library"));
    const auto settings = readSettings(settingsPath(data));
    if (!settings)
        return std::unexpected(settings.error());
    const auto library = openLibrary(libraryPath(data));
    if (!library)
        return std::unexpected(library.error());
    auto manifest = copyLibrary(**library, work.library());
    if (!manifest)
        return manifest;
    manifest->kind = kind;
    manifest->settings = *settings;
    manifest->folder = portableFolder(data);
    manifest->digest =
        QCryptographicHash::hash(manifest->digest + QJsonDocument(manifest->settings).toJson(),
                                 QCryptographicHash::Sha256)
            .toHex();
    return manifest;
}

// How much of what a person puts in a library is in this one, table by table: what AnimeHub looks
// up again by itself does not count, nor the queue, which no restore brings back.
int belongings(const QString& library) {
    const auto opened = Database::open(library);
    auto rows = opened ? (*opened)->run(QStringLiteral(R"sql(
SELECT (SELECT COUNT(*) + TOTAL(score IS NOT NULL) + TOTAL(note <> '') + TOTAL(audio IS NOT NULL)
               + TOTAL(favorite) + TOTAL(archived) + TOTAL(watch_later) + TOTAL(auto_download)
               + TOTAL(keep_ahead > 0) + TOTAL(notify = 0) FROM anime WHERE in_library = 1)
     + (SELECT TOTAL(state) FROM episode)
     + (SELECT COUNT(*) FROM viewing)
     + (SELECT COUNT(*) FROM up_next)
     + (SELECT COUNT(*) FROM franchise)
     + (SELECT COUNT(*) FROM franchise_member)
     + (SELECT COUNT(*) FROM personal_exclusion)
     + (SELECT COUNT(*) FROM media_file)
     + (SELECT COUNT(*) FROM episode_file)
     + (SELECT COUNT(*) FROM anilist_match WHERE manual = 1)
)sql"))
                       : std::unexpected(opened.error());
    return rows && rows->next() ? rows->value(0).toInt() : 0;
}

qint64 writtenAt(const QString& path) {
    const QFileInfo file(path);
    return file.exists() ? file.lastModified().toMSecsSinceEpoch() : 0;
}

struct Automatic {
    bool made = false;
    Written lookedAt{}; // what it read, or what was read the last time
};

// The automatic copy, if one is due and there is something new since `looked_at`.
Backed<Automatic> copyOfToday(const QString& data, const BackupOptions& options,
                              const Written& looked_at, std::stop_token stop) {
    const Automatic none{.lookedAt = looked_at};
    if (!QFileInfo::exists(libraryPath(data)))
        return none;
    pruneCopies(data, options.retention);
    const auto now = options.now();
    const auto copies = copiesIn(data);
    const auto today = now.toLocalTime().date();
    const auto name = kAutomaticPrefix + today.toString(Qt::ISODate) + kExtension;
    // Any of today's, not the newest: while the clock was ahead it made later ones.
    if (std::ranges::any_of(copies, [&](const BackupCopy& copy) {
            return copy.manifest.kind == BackupKind::Automatic &&
                   (QFileInfo(copy.path).fileName() == name ||
                    copy.manifest.createdAt.toLocalTime().date() == today);
        }))
        return none;
    const auto last = std::ranges::find_if(
        copies, [](const BackupCopy& copy) { return copy.manifest.kind == BackupKind::Automatic; });
    const Written written{writtenAt(libraryPath(data)),
                          writtenAt(libraryPath(data) + QStringLiteral("-wal")),
                          writtenAt(settingsPath(data))};
    if (written == looked_at)
        return none;
    const WorkFolder work(data);
    auto manifest = prepare(data, work, BackupKind::Automatic);
    if (!manifest)
        return std::unexpected(manifest.error());
    // An empty library must not push out the copies of the one that was lost.
    const bool worth =
        manifest->works > 0 && (last == copies.end() || last->manifest.digest != manifest->digest);
    if (worth) {
        manifest->createdAt = now.toUTC();
        if (auto copied = writeArchive(QDir(copiesFolder(data)).filePath(name), *manifest,
                                       work.library(), stop);
            !copied)
            return std::unexpected(copied.error());
    }
    return Automatic{.made = worth, .lookedAt = written};
}

} // namespace

Backed<BackupManifest> createCopy(const QString& data, const QString& path, BackupKind kind,
                                  std::stop_token stop) {
    const WorkFolder work(data);
    const auto manifest = prepare(data, work, kind);
    if (!manifest)
        return manifest;
    if (auto written = writeArchive(path, *manifest, work.library(), stop); !written)
        return std::unexpected(written.error());
    return manifest;
}

QList<BackupCopy> copiesIn(const QString& data) {
    QList<BackupCopy> copies;
    const auto files =
        QDir(copiesFolder(data)).entryInfoList({u'*' + kExtension}, QDir::Files, QDir::Name);
    for (const auto& file : files) {
        if (const auto manifest = readManifest(file.absoluteFilePath()))
            copies.append({file.absoluteFilePath(), file.size(), *manifest});
    }
    const auto aside = librariesAside(data);
    for (const auto& library : aside) {
        BackupManifest manifest;
        manifest.kind = BackupKind::Damaged;
        manifest.createdAt = library.at;
        copies.append({library.path, library.size, manifest});
    }
    std::ranges::stable_sort(copies, std::ranges::greater{},
                             [](const BackupCopy& copy) { return copy.manifest.createdAt; });
    return copies;
}

Backed<BackupManifest> checkCopy(const QString& path, std::stop_token stop,
                                 std::optional<bool> in_use) {
    if (isLibrary(path)) {
        const QTemporaryDir work(QFileInfo(path).dir().filePath(QStringLiteral("check-XXXXXX")));
        return recoverLibrary(path, work.filePath(QStringLiteral("library.sqlite3")), stop, in_use);
    }
    auto manifest = readArchive(path, {}, stop);
    if (manifest && manifest->schema > currentSchema())
        return failed(BackupIssue::NewerVersion, QStringLiteral("schema %1").arg(manifest->schema),
                      manifest->appVersion);
    return manifest;
}

std::optional<Rescue> findRescue(const QString& data) {
    const auto copies = copiesIn(data);
    for (const auto& copy : copies) {
        // One a restore put aside is in pieces: that is for the person to choose, from Ajustes.
        if (copy.manifest.kind == BackupKind::Damaged)
            continue;
        if (const auto whole = checkCopy(copy.path))
            return Rescue{Rescue::From::Copy, copy.path, *whole};
    }
    std::optional<Rescue> best;
    int most = 0;
    const auto consider = [&best, &most](Rescue::From from, const QString& path) {
        const QTemporaryDir work(QFileInfo(path).dir().filePath(QStringLiteral("check-XXXXXX")));
        const auto library = work.filePath(QStringLiteral("library.sqlite3"));
        const auto readable = recoverLibrary(path, library);
        if (!readable)
            return;
        if (const int holds = belongings(library); holds > most) {
            best = Rescue{from, path, *readable};
            most = holds;
        }
    };
    // The damaged one last: with as much in both, the one that is whole.
    for (const auto& library : librariesBeforeUpdates(data))
        consider(Rescue::From::BeforeUpdate, library);
    consider(Rescue::From::Damaged, libraryPath(data));
    return best;
}

void pruneCopies(const QString& data, const Retention& retention) {
    const QDir folder(copiesFolder(data));
    // Automatic copies that are not one any more: today's would be made again.
    const auto files = folder.entryInfoList({kAutomaticPrefix + u'*' + kExtension}, QDir::Files);
    for (const auto& file : files) {
        const auto manifest = readManifest(file.absoluteFilePath());
        if (!manifest && (manifest.error().issue == BackupIssue::Damaged ||
                          manifest.error().issue == BackupIssue::NotABackup))
            QFile::remove(file.absoluteFilePath());
    }
    int daily = 0;
    int before_restore = 0;
    int kept = 0;
    qint64 bytes = 0;
    QSet<std::pair<int, int>> weeks;
    const auto copies = copiesIn(data);
    for (const auto& copy : copies) {
        bool keep = true;
        if (copy.manifest.kind == BackupKind::BeforeRestore) {
            keep = ++before_restore <= retention.beforeRestore;
        } else if (copy.manifest.kind == BackupKind::Automatic) {
            if (daily < retention.daily) {
                ++daily;
            } else {
                int year = 0;
                const int week = copy.manifest.createdAt.toLocalTime().date().weekNumber(&year);
                keep = weeks.size() < retention.weekly && !weeks.contains({year, week});
                if (keep)
                    weeks.insert({year, week});
            }
            keep = keep && (kept < 2 || bytes + copy.size <= retention.bytes);
            if (keep) {
                ++kept;
                bytes += copy.size;
            }
        }
        if (!keep)
            QFile::remove(copy.path);
    }
}

BackupService::BackupService(QString data, BackupOptions options, QObject* parent)
    : QObject(parent), data_(std::move(data)), options_(std::move(options)) {
    pool_->setMaxThreadCount(1);
    automatic_timer_.setSingleShot(true);
    connect(&automatic_timer_, &QTimer::timeout, this, &BackupService::makeAutomatic);
}

BackupService::~BackupService() {
    closing_.request_stop();
    personal_.request_stop();
    if (!pool_->waitForDone(500)) {
        (void)pool_.release();
    }
}

template <class T>
void BackupService::run(std::stop_token stop, std::function<Backed<T>(std::stop_token)> work,
                        Done<T> done) {
    util::inPool(
        this,
        [stop = std::move(stop), work = std::move(work)] {
            return stop.stop_requested() ? Backed<T>(failed(BackupIssue::Cancelled)) : work(stop);
        },
        std::move(done), *pool_);
}

std::function<void(int)> BackupService::here(std::function<void(int)> progress) {
    return [self = QPointer(this), progress = std::move(progress)](int count) {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, progress, count] {
                if (self) {
                    progress(count);
                }
            },
            Qt::QueuedConnection);
    };
}

std::stop_token BackupService::personal() {
    if (personal_.stop_requested() && !closing_.stop_requested())
        personal_ = std::stop_source();
    return personal_.get_token();
}

void BackupService::cancel() {
    personal_.request_stop();
}

void BackupService::create(const QString& path, Done<BackupManifest> done) {
    run<BackupManifest>(
        personal(),
        [data = data_, path](std::stop_token stop) {
            return createCopy(data, path, BackupKind::Manual, stop);
        },
        std::move(done));
}

void BackupService::list(Done<QList<BackupCopy>> done) {
    run<QList<BackupCopy>>(
        closing_.get_token(),
        [data = data_](std::stop_token) -> Backed<QList<BackupCopy>> { return copiesIn(data); },
        std::move(done));
}

void BackupService::check(const QString& path, Done<BackupManifest> done) {
    run<BackupManifest>(
        personal(),
        [data = data_, path](std::stop_token stop) {
            return checkCopy(path, stop, QFileInfo(path) == QFileInfo(libraryPath(data)));
        },
        std::move(done));
}

void BackupService::describe(Done<BackupManifest> done) {
    run<BackupManifest>(
        personal(),
        [data = data_](std::stop_token stop) -> Backed<BackupManifest> {
            const auto library = openLibrary(libraryPath(data));
            if (!library)
                return std::unexpected(library.error());
            auto now = describeLibrary(**library);
            if (!now)
                return failed(issueOf(now.error()), now.error().message);
            if (stop.stop_requested())
                return failed(BackupIssue::Cancelled);
            return *std::move(now);
        },
        std::move(done));
}

void BackupService::stage(const QString& path, Done<BackupManifest> done) {
    run<BackupManifest>(
        personal(),
        [data = data_, path](std::stop_token stop) { return stageRestore(data, path, stop); },
        std::move(done));
}

void BackupService::search(const QString& folder, std::function<void(int)> looked,
                           Done<SearchResult> done) {
    run<SearchResult>(
        personal(),
        [data = data_, folder, looked = here(std::move(looked))](std::stop_token stop) {
            return searchFolder(data, folder, stop, looked);
        },
        std::move(done));
}

void BackupService::askLibrary(Done<LibraryBefore> done) {
    const auto stop = personal();
    run<LibraryBefore>(
        stop, [data = data_](std::stop_token) { return libraryNow(data); },
        [stop, done = std::move(done)](const Backed<LibraryBefore>& now) {
            // Stopped with the answer on its way, nothing is begun from it.
            done(stop.stop_requested() ? Backed<LibraryBefore>(failed(BackupIssue::Cancelled))
                                       : now);
        });
}

void BackupService::link(const QList<FoundEpisode>& found, std::function<void(int)> gone_through,
                         Done<QStringList> done, const LinkOrigin& origin) {
    run<QStringList>(
        personal(),
        [data = data_, found, gone_through = here(std::move(gone_through)), origin](
            std::stop_token stop) { return linkFound(data, found, stop, gone_through, origin); },
        std::move(done));
}

void BackupService::undoLink(Done<UndoneLink> done) {
    run<UndoneLink>(
        closing_.get_token(), [data = data_](std::stop_token) { return backup::undoLink(data); },
        std::move(done));
}

void BackupService::forgetLastLink() {
    pool_->start([data = data_] { backup::forgetLastLink(data); });
}

void BackupService::askLastLink(Done<LastLink> done) {
    run<LastLink>(
        closing_.get_token(), [data = data_](std::stop_token) { return lastLink(data); },
        std::move(done));
}

void BackupService::watchFiles(library::Whereabouts::Ask ask, Done<FilesNow> done) {
    run<FilesNow>(
        closing_.get_token(),
        [data = data_, linked = linkedFiles(data_),
         ask = std::move(ask)](std::stop_token stop) -> Backed<FilesNow> {
            if (!linked)
                return std::unexpected(linked.error());
            FilesNow now;
            const auto returned = relinkReturned(data, stop);
            const auto missing = rememberMissing(data, *linked, stop, ask);
            const auto last = lastLink(data);
            if (!missing)
                return std::unexpected(missing.error());
            now.returned = returned.value_or(QStringList());
            now.missing = *missing;
            now.lastLink = last.value_or(LastLink{});
            return now;
        },
        std::move(done));
}

void BackupService::dismissMissing() {
    pool_->start([data = data_] {
        if (const auto dismissed = backup::dismissMissing(data); !dismissed)
            qWarning("missing files: %s", qPrintable(dismissed.error().detail));
    });
}

void BackupService::startAutomatic() {
    automatic_timer_.start(options_.automaticDelay);
}

void BackupService::makeAutomatic() {
    run<Automatic>(
        closing_.get_token(),
        [data = data_, options = options_, looked_at = looked_at_](std::stop_token stop) {
            return copyOfToday(data, options, looked_at, stop);
        },
        [this](const Backed<Automatic>& today) {
            if (today) {
                looked_at_ = today->lookedAt;
                emit automaticFinished(today->made);
            } else {
                emit automaticFailed(today.error());
            }
            automatic_timer_.start(options_.automaticInterval);
        });
}

} // namespace animehub::backup
