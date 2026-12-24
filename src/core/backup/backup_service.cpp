#include "backup_service.h"

#include "library_copy.h"
#include "restore.h"
#include "settings_copy.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMetaObject>
#include <QSet>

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
        return failed(BackupIssue::LibraryDamaged, QStringLiteral("no library"));
    const auto library = Database::open(libraryPath(data));
    if (!library)
        return failed(BackupIssue::LibraryDamaged, library.error().message);
    auto manifest = copyLibrary(**library, work.library());
    if (!manifest)
        return manifest;
    manifest->kind = kind;
    manifest->settings = readSettings(settingsPath(data));
    manifest->digest =
        QCryptographicHash::hash(manifest->digest + QJsonDocument(manifest->settings).toJson(),
                                 QCryptographicHash::Sha256)
            .toHex();
    return manifest;
}

qint64 writtenAt(const QString& path) {
    const QFileInfo file(path);
    return file.exists() ? file.lastModified().toMSecsSinceEpoch() : 0;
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
    std::ranges::stable_sort(copies, std::ranges::greater{},
                             [](const BackupCopy& copy) { return copy.manifest.createdAt; });
    return copies;
}

Backed<BackupManifest> checkCopy(const QString& path, std::stop_token stop) {
    auto manifest = readArchive(path, {}, stop);
    if (manifest && manifest->schema > currentSchema())
        return failed(BackupIssue::NewerVersion, QStringLiteral("schema %1").arg(manifest->schema),
                      manifest->appVersion);
    return manifest;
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
    // Damaged libraries a restore set aside: the last one, whole.
    const auto aside = folder.entryInfoList({QStringLiteral("library-before-restore-*.sqlite3")},
                                            QDir::Files, QDir::Name | QDir::Reversed);
    for (qsizetype index = 1; index < aside.size(); ++index) {
        for (const auto* suffix : {"", "-wal", "-shm"})
            QFile::remove(aside[index].absoluteFilePath() + QLatin1StringView(suffix));
    }
}

BackupService::BackupService(QString data, BackupOptions options, QObject* parent)
    : QObject(parent), data_(std::move(data)), options_(std::move(options)) {
    pool_.setMaxThreadCount(1);
    automatic_timer_.setSingleShot(true);
    connect(&automatic_timer_, &QTimer::timeout, this, &BackupService::makeAutomatic);
}

BackupService::~BackupService() {
    closing_.request_stop();
    personal_.request_stop();
    pool_.waitForDone();
}

template <class T>
void BackupService::run(std::stop_token stop, std::function<Backed<T>(std::stop_token)> work,
                        Done<T> done) {
    pool_.start([this, stop = std::move(stop), work = std::move(work), done = std::move(done)] {
        const Backed<T> result =
            stop.stop_requested() ? Backed<T>(failed(BackupIssue::Cancelled)) : work(stop);
        QMetaObject::invokeMethod(this, [done, result] { done(result); }, Qt::QueuedConnection);
    });
}

std::function<void(int)> BackupService::here(std::function<void(int)> progress) {
    return [this, progress = std::move(progress)](int count) {
        QMetaObject::invokeMethod(
            this, [progress, count] { progress(count); }, Qt::QueuedConnection);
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
        personal(), [path](std::stop_token stop) { return checkCopy(path, stop); },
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
        [this, data = data_, folder, looked = std::move(looked)](std::stop_token stop) {
            return searchFolder(data, folder, stop, here(looked));
        },
        std::move(done));
}

void BackupService::link(const QList<FoundEpisode>& found, std::function<void(int)> gone_through,
                         Done<QStringList> done) {
    run<QStringList>(
        personal(),
        [this, data = data_, found, gone_through = std::move(gone_through)](std::stop_token stop) {
            return linkFound(data, found, stop, here(gone_through));
        },
        std::move(done));
}

void BackupService::rememberMissing(Done<int> done) {
    run<int>(
        closing_.get_token(),
        [data = data_, linked = linkedFiles(data_)](std::stop_token stop) -> Backed<int> {
            return linked ? backup::rememberMissing(data, *linked, stop)
                          : std::unexpected(linked.error());
        },
        std::move(done));
}

void BackupService::startAutomatic() {
    automatic_timer_.start(options_.automaticDelay);
}

void BackupService::makeAutomatic() {
    run<bool>(
        closing_.get_token(),
        [this](std::stop_token stop) -> Backed<bool> {
            if (!QFileInfo::exists(libraryPath(data_)))
                return false;
            pruneCopies(data_, options_.retention);
            const auto now = options_.now();
            const auto copies = copiesIn(data_);
            const auto last = std::ranges::find_if(copies, [](const BackupCopy& copy) {
                return copy.manifest.kind == BackupKind::Automatic;
            });
            if (last != copies.end() &&
                last->manifest.createdAt.toLocalTime().date() == now.toLocalTime().date())
                return false;
            const Written written{writtenAt(libraryPath(data_)),
                                  writtenAt(libraryPath(data_) + QStringLiteral("-wal")),
                                  writtenAt(settingsPath(data_))};
            if (written == looked_at_)
                return false;
            const WorkFolder work(data_);
            auto manifest = prepare(data_, work, BackupKind::Automatic);
            if (!manifest)
                return std::unexpected(manifest.error());
            // An empty library must not push out the copies of the one that was lost.
            const bool worth = manifest->works > 0 &&
                               (last == copies.end() || last->manifest.digest != manifest->digest);
            if (worth) {
                manifest->createdAt = now.toUTC();
                const auto name =
                    kAutomaticPrefix + now.toLocalTime().date().toString(Qt::ISODate) + kExtension;
                if (auto copied = writeArchive(QDir(copiesFolder(data_)).filePath(name), *manifest,
                                               work.library(), stop);
                    !copied)
                    return std::unexpected(copied.error());
            }
            looked_at_ = written;
            return worth;
        },
        [this](const Backed<bool>& made) {
            if (made)
                emit automaticFinished(*made);
            else
                emit automaticFailed(made.error());
            automatic_timer_.start(options_.automaticInterval);
        });
}

} // namespace animehub::backup
