#include "storage_cleaner.h"

#include "util/file_names.h"
#include "util/in_pool.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPointer>

#include <algorithm>
#include <chrono>
#include <future>
#include <optional>
#include <utility>

namespace animehub::library {
namespace {

// Runs `work` on a worker and `then` with its answer on the thread of `context`, if it still lives.
// The answer can also be waited for.
template <class Work, class Then> auto offThread(QObject* context, Work work, Then then) {
    auto promise = std::make_shared<std::promise<decltype(work())>>();
    const auto answer = promise->get_future().share();
    util::pool().start([receiver = QPointer<QObject>(context), promise, answer,
                        work = std::move(work), then = std::move(then)]() mutable {
        promise->set_value(work());
        auto* app = QCoreApplication::instance();
        if (!app) {
            return;
        }
        QMetaObject::invokeMethod(
            app,
            [receiver, then = std::move(then), answer] {
                if (receiver) {
                    then(answer.get());
                }
            },
            Qt::QueuedConnection);
    });
    return answer;
}

// Whether the disk answers while AnimeHub closes. The next start settles what it did later.
template <class Answer> bool answersNow(const Answer& answer) {
    return answer.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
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

void KeptCount::add(Kept reason, const StoredFile& file) {
    if (file.episodes.size() == 1) {
        const auto& episode = file.episodes.first();
        const std::pair key{static_cast<int>(reason), EpisodeKey{episode.slug, episode.number}};
        if (seen_.contains(key)) {
            return;
        }
        seen_.insert(key);
    }
    ++by_reason_[reason];
}

int episodesIn(const QList<CleanedFile>& files) {
    QSet<EpisodeKey> episodes;
    for (const auto& cleaned : files) {
        episodes.insert({cleaned.slug, cleaned.file.number});
    }
    return static_cast<int>(episodes.size());
}

// What became of a file on its way to the bin.
struct StorageCleaner::Moved {
    std::optional<Kept> kept;
    QString trashPath;
    qint64 size = 0;
};

struct StorageCleaner::Job {
    CleanupRules rules;
    QStringList paths;
    NameSakes nameSakes{{}};
    QList<CleanedFile> files; // to restore
    qsizetype next = 0;
    Cleanup result;
    KeptCount kept;
    QSet<EpisodeKey> restored;
    int missing = 0;
    bool stopped = false;
    QString error;
    QString touched; // the work whose files are being moved: announced once they all are
    // Waits a moment for the file under way and writes down where it ended.
    std::function<void()> settle;
};

StorageCleaner::StorageCleaner(LibraryService& library, QObject* parent)
    : QObject(parent), library_(library) {}

StorageCleaner::~StorageCleaner() {
    // AnimeHub closes: a file that went would keep its row, and one that came back would have none.
    if (job_ && job_->settle) {
        job_->settle();
    }
}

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

void StorageCleaner::follow(const QString& slug) {
    if (job_->touched != slug) {
        announce();
        job_->touched = slug;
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
            job.kept.add(*kept, file);
            continue;
        }
        const auto moved = offThread(
            this,
            [ask = library_.asker(), path = file.path, others = job.nameSakes.of(file.path),
             root = job.rules.downloadDirectory, disk = library_.disk(),
             beside = job.result.bytes]() -> Moved {
                if (const auto state = ask(path); state != FileState::Here) {
                    return {.kept = keptOn(state)};
                }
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
                if (!moved.kept) {
                    follow(file.episodes.first().slug);
                }
                noteCleaned(file, moved);
                emit progress(static_cast<int>(job_->next), static_cast<int>(job_->paths.size()));
                cleanNext();
            });
        job.settle = [this, file, moved] {
            if (answersNow(moved)) {
                noteCleaned(file, moved.get());
            }
        };
        return;
    }
    announce();
    const auto done = std::exchange(job_, nullptr);
    done->result.count = episodesIn(done->result.files);
    done->result.kept = done->kept.byReason();
    emit cleaned(done->result);
}

void StorageCleaner::noteCleaned(const StoredFile& file, const Moved& moved) {
    if (moved.kept) {
        job_->kept.add(*moved.kept, file);
        return;
    }
    auto& result = job_->result;
    const auto& episode = file.episodes.first();
    result.bytes += moved.size;
    result.files.append({.slug = episode.slug,
                         .file = {.number = episode.number,
                                  .path = file.path,
                                  .trashPath = moved.trashPath,
                                  .size = moved.size,
                                  .id = file.id}});
    if (const auto removed =
            library_.repository().removeEpisodeFile(episode.slug, episode.number, file.path);
        !removed) {
        result.error = removed.error().message;
    }
    if (const auto folder = QFileInfo(file.path).absolutePath();
        QDir(folder) != QDir(job_->rules.downloadDirectory)) {
        library_.leaveFolder(folder);
    }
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
    enum class Outcome { Moved, Already, Missing, Away };
    auto& job = *job_;
    while (job.next < job.files.size() && job.error.isEmpty() && !job.stopped) {
        const auto cleaned = job.files.at(job.next++);
        const auto back = offThread(
            this,
            [ask = library_.asker(), file = cleaned.file, disk = library_.disk()]() -> Outcome {
                if (isAway(ask(file.path))) {
                    return Outcome::Away; // it would come back to whatever has its disk's place
                }
                // Its folder may have gone with its last file. A newer file in its place stays.
                if (QFileInfo::exists(file.path)) {
                    return Outcome::Already;
                }
                return QDir().mkpath(QFileInfo(file.path).absolutePath()) &&
                               disk.restoreFromTrash(file.trashPath, file.path)
                           ? Outcome::Moved
                           : Outcome::Missing;
            },
            [this, cleaned](Outcome outcome) {
                if (outcome == Outcome::Away) {
                    --job_->next;
                    job_->stopped = true;
                    restoreNext();
                    return;
                }
                if (outcome == Outcome::Moved) {
                    follow(cleaned.slug);
                    noteRestored(cleaned, true);
                } else if (outcome == Outcome::Already) {
                    const auto known = library_.repository().storedFile(cleaned.file.path);
                    if (!known || !*known) {
                        noteRestored(cleaned, false);
                    }
                } else {
                    noteRestored(cleaned, false);
                }
                emit progress(static_cast<int>(job_->next), static_cast<int>(job_->files.size()));
                restoreNext();
            });
        job.settle = [this, cleaned, back] {
            if (answersNow(back)) {
                if (const auto outcome = back.get(); outcome == Outcome::Moved) {
                    noteRestored(cleaned, true);
                } else if (outcome == Outcome::Already) {
                    const auto known = library_.repository().storedFile(cleaned.file.path);
                    if (!known || !*known) {
                        noteRestored(cleaned, false);
                    }
                } else if (outcome == Outcome::Missing) {
                    noteRestored(cleaned, false);
                }
            }
        };
        return;
    }
    announce();
    const auto done = std::exchange(job_, nullptr);
    emit restored(static_cast<int>(done->restored.size()), done->missing, done->error,
                  done->files.sliced(done->next));
}

void StorageCleaner::noteRestored(const CleanedFile& cleaned, bool back) {
    if (!back) {
        ++job_->missing;
        library_.leaveFolder(QFileInfo(cleaned.file.path).absolutePath());
        return;
    }
    job_->restored.insert({cleaned.slug, cleaned.file.number});
    if (const auto stored = library_.repository().setEpisodeFile(
            cleaned.slug, cleaned.file.number, cleaned.file.path, cleaned.file.size,
            cleaned.file.id);
        !stored) {
        job_->error = stored.error().message;
    }
}

} // namespace animehub::library
