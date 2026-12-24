#include "storage_cleaner.h"

#include "util/file_names.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QThreadPool>

#include <algorithm>
#include <utility>

namespace animehub::library {
namespace {

// Runs `work` on a worker and `then` with its answer on the thread of `context`, if it still lives.
template <class Work, class Then> void offThread(QObject* context, Work work, Then then) {
    QThreadPool::globalInstance()->start([receiver = QPointer<QObject>(context),
                                          work = std::move(work),
                                          then = std::move(then)]() mutable {
        auto answer = work();
        auto* app = QCoreApplication::instance();
        if (!app) {
            return;
        }
        QMetaObject::invokeMethod(
            app,
            [receiver, then = std::move(then), answer = std::move(answer)]() mutable {
                if (receiver) {
                    then(std::move(answer));
                }
            },
            Qt::QueuedConnection);
    });
}

} // namespace

std::optional<Kept> keptBecause(const StoredFile& file, const CleanupRules& rules) {
    if (file.episodes.isEmpty() ||
        !std::ranges::all_of(file.episodes, &StoredFile::Episode::watched)) {
        return Kept::Unwatched;
    }
    if (file.episodes.size() > 1) {
        return Kept::Shared;
    }
    const auto& episode = file.episodes.first();
    if (!rules.queued || rules.queued(episode.slug, episode.number)) {
        return Kept::Queued;
    }
    if (rules.downloadDirectory.isEmpty() || !util::isInside(file.path, rules.downloadDirectory)) {
        return Kept::Outside;
    }
    return std::nullopt;
}

struct StorageCleaner::Job {
    CleanupRules rules;
    QStringList paths;
    NameSakes nameSakes{{}};
    QList<CleanedFile> files; // to restore
    qsizetype next = 0;
    Cleanup result;
    int restored = 0;
    int missing = 0;
    bool stopped = false;
    QString error;
    QString touched; // the work whose files are being moved: announced once they all are
};

StorageCleaner::StorageCleaner(LibraryService& library, QObject* parent)
    : QObject(parent), library_(library) {}

StorageCleaner::~StorageCleaner() = default;

void StorageCleaner::clean(const QStringList& paths, CleanupRules rules) {
    if (job_) {
        return;
    }
    job_ = std::make_unique<Job>();
    job_->rules = std::move(rules);
    job_->paths = paths;
    if (const auto files = library_.repository().storedFiles()) {
        job_->nameSakes = NameSakes(*files);
    } else {
        job_->result.error = files.error().message;
    }
    cleanNext();
}

void StorageCleaner::stop() {
    if (job_) {
        job_->stopped = true;
    }
}

void StorageCleaner::announce() {
    if (const auto slug = std::exchange(job_->touched, {}); !slug.isEmpty()) {
        library_.announce(slug);
    }
}

void StorageCleaner::cleanNext() {
    auto& job = *job_;
    auto& repository = library_.repository();
    while (job.next < job.paths.size() && job.result.error.isEmpty() && !job.stopped) {
        const auto path = job.paths.at(job.next++);
        const auto stored = repository.storedFile(path);
        if (!stored) {
            job.result.error = stored.error().message;
            break;
        }
        if (!*stored) {
            continue; // no longer a file of the library
        }
        const auto file = **stored;
        if (const auto kept = keptBecause(file, job.rules)) {
            ++job.result.kept[*kept];
            continue;
        }
        struct Moved {
            std::optional<Kept> kept;
            QString trashPath;
            qint64 size = 0;
        };
        offThread(
            this,
            [path = file.path, others = job.nameSakes.of(file.path),
             root = job.rules.downloadDirectory, disk = library_.disk(),
             beside = job.result.bytes]() -> Moved {
                const QFileInfo info(path);
                if (!info.isFile()) {
                    return {.kept = Kept::Missing};
                }
                // A link inside the folder to something out of it. What cannot be told stays.
                if (!util::isInside(util::realPath(path), util::realPath(root))) {
                    return {.kept = Kept::Outside};
                }
                // Another episode's too, by another way to it.
                if (std::ranges::any_of(others, [&path](const QString& other) {
                        return isSameFile(path, other);
                    })) {
                    return {.kept = Kept::Shared};
                }
                const auto size = info.size();
                const auto trash_path = disk.toBin(path, beside);
                if (!trash_path) {
                    return {.kept = trash_path.error()};
                }
                return {.trashPath = *trash_path, .size = size};
            },
            [this, file](const Moved& moved) {
                auto& result = job_->result;
                const auto& episode = file.episodes.first();
                if (moved.kept) {
                    ++result.kept[*moved.kept];
                } else {
                    ++result.count;
                    result.bytes += moved.size;
                    result.files.append({.slug = episode.slug,
                                         .file = {.number = episode.number,
                                                  .path = file.path,
                                                  .trashPath = moved.trashPath,
                                                  .size = moved.size}});
                    if (job_->touched != episode.slug) {
                        announce();
                    }
                    job_->touched = episode.slug;
                    if (const auto removed = library_.repository().removeEpisodeFile(
                            episode.slug, episode.number, file.path);
                        !removed) {
                        result.error = removed.error().message;
                    }
                    if (const auto folder = QFileInfo(file.path).absolutePath();
                        QDir(folder) != QDir(job_->rules.downloadDirectory)) {
                        library_.leaveFolder(folder);
                    }
                }
                emit progress(static_cast<int>(job_->next), static_cast<int>(job_->paths.size()));
                cleanNext();
            });
        return;
    }
    announce();
    const auto result = std::exchange(job_, nullptr)->result;
    emit cleaned(result);
}

void StorageCleaner::restore(const QList<CleanedFile>& files) {
    if (job_) {
        return;
    }
    job_ = std::make_unique<Job>();
    job_->files = files;
    restoreNext();
}

void StorageCleaner::restoreNext() {
    auto& job = *job_;
    while (job.next < job.files.size() && job.error.isEmpty() && !job.stopped) {
        const auto cleaned = job.files.at(job.next++);
        offThread(
            this,
            [file = cleaned.file, disk = library_.disk()] {
                // Its folder may have gone with its last file. A newer file in its place stays.
                return !QFileInfo::exists(file.path) &&
                       QDir().mkpath(QFileInfo(file.path).absolutePath()) &&
                       disk.restoreFromTrash(file.trashPath, file.path);
            },
            [this, cleaned](bool back) {
                if (!back) {
                    ++job_->missing;
                    library_.leaveFolder(QFileInfo(cleaned.file.path).absolutePath());
                } else {
                    ++job_->restored;
                    if (job_->touched != cleaned.slug) {
                        announce();
                    }
                    job_->touched = cleaned.slug;
                    if (const auto stored = library_.repository().setEpisodeFile(
                            cleaned.slug, cleaned.file.number, cleaned.file.path,
                            cleaned.file.size);
                        !stored) {
                        job_->error = stored.error().message;
                    }
                }
                emit progress(static_cast<int>(job_->next), static_cast<int>(job_->files.size()));
                restoreNext();
            });
        return;
    }
    announce();
    const auto done = std::exchange(job_, nullptr);
    emit restored(done->restored, done->missing, done->error, done->files.sliced(done->next));
}

} // namespace animehub::library
