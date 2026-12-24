#include "playlist_tracker.h"

#include "player.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QThreadPool>

namespace animehub::playback {
namespace {

constexpr qint64 kSaveIntervalMs = 5000; // as often as mpv's progress is stored

QString episodeKey(const QString& slug, double number) {
    return slug + QLatin1Char('\n') + QString::number(number, 'g', 15);
}

bool hasDelimitedMatch(const QString& haystack, const QString& needle) {
    if (needle.isEmpty() || haystack.size() < needle.size()) {
        return false;
    }
    qsizetype pos = 0;
    while ((pos = haystack.indexOf(needle, pos, Qt::CaseInsensitive)) >= 0) {
        const bool left_ok = pos == 0 || !haystack.at(pos - 1).isLetterOrNumber();
        const qsizetype end = pos + needle.size();
        const bool right_ok = end == haystack.size() || !haystack.at(end).isLetterOrNumber();
        if (left_ok && right_ok) {
            return true;
        }
        ++pos;
    }
    return false;
}

} // namespace

struct PlaylistTracker::Token {
    PlaylistTracker* tracker;
};

PlaylistTracker::PlaylistTracker(library::LibraryRepository& library, QStringList folders,
                                 Sampler sampler, std::chrono::milliseconds interval,
                                 QObject* parent)
    : QObject(parent), library_(library), folders_(std::move(folders)),
      sampler_(std::move(sampler)), token_(std::make_shared<Token>(Token{this})) {
    timer_.setInterval(interval);
    connect(&timer_, &QTimer::timeout, this, &PlaylistTracker::sample);
    timer_.start();
}

PlaylistTracker::~PlaylistTracker() {
    finish();
}

void PlaylistTracker::finish() {
    if (!token_) {
        return;
    }
    timer_.stop();
    token_.reset(); // a sample still in flight is dropped
    save(true);
}

// The window is asked on a worker: a busy player answers late, never the interface.
void PlaylistTracker::sample() {
    if (sampling_ || !token_) {
        return;
    }
    sampling_ = true;
    QThreadPool::globalInstance()->start(
        [sampler = sampler_, token = std::weak_ptr<Token>(token_)] {
            auto sample = sampler();
            QMetaObject::invokeMethod(QCoreApplication::instance(), [token, sample] {
                if (const auto alive = token.lock()) {
                    alive->tracker->sampling_ = false;
                    alive->tracker->apply(sample);
                }
            });
        });
}

void PlaylistTracker::apply(const std::optional<platform::PlayerWindowSample>& sample) {
    // Stopped, between two files or behind a dialog: what was seen last stands.
    if (!sample) {
        return;
    }
    if (sample->fileName != current_.fileName) {
        const auto next_episode = episodeFor(sample->fileName);
        const bool same_episode = current_.episode && next_episode &&
                                  current_.episode->slug == next_episode->slug &&
                                  current_.episode->number == next_episode->number;
        if (!same_episode) {
            save(true); // the file it left, at the last position seen
            current_ = {.fileName = sample->fileName, .episode = next_episode};
        } else {
            current_.fileName = sample->fileName;
        }
    } else if (!current_.episode) {
        current_.episode = episodeFor(sample->fileName);
    }
    current_.positionMs = sample->positionMs;
    current_.durationMs = sample->durationMs;
    save(false);
}

void PlaylistTracker::save(bool final_save) {
    auto& c = current_;
    if (!c.episode || c.positionMs < 0) {
        return;
    }
    const bool watched = countsAsWatched(c.positionMs, c.durationMs);
    const auto marked = library_.recordPlayback({.slug = c.episode->slug,
                                                 .number = c.episode->number,
                                                 .positionMs = c.positionMs,
                                                 .durationMs = c.durationMs,
                                                 .finished = watched,
                                                 .closed = final_save});
    if (!marked) {
        qWarning("playback: %s", qPrintable(marked.error().message));
    }
    const QString key = episodeKey(c.episode->slug, c.episode->number);
    // Watched already, by this playback or because the person said so meanwhile.
    if (watched_.contains(key) || marked.value_or(false)) {
        if (final_save) {
            emit progressChanged(c.episode->slug, c.episode->number); // how long it was watched
        }
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    if (!final_save && c.savedAt.isValid() && c.savedAt.msecsTo(now) < kSaveIntervalMs) {
        return;
    }
    c.savedAt = now;
    const auto stored =
        watched ? library_.setWatchState(c.episode->slug, c.episode->number,
                                         library::WatchState::Watched)
                : library_.setWatchState(c.episode->slug, c.episode->number,
                                         library::WatchState::Watching, c.positionMs, c.durationMs);
    if (!stored) {
        qWarning("playback: %s", qPrintable(stored.error().message));
        return;
    }
    if (watched) {
        watched_.insert(key);
    }
    emit progressChanged(c.episode->slug, c.episode->number);
}

std::optional<PlaylistTracker::Episode> PlaylistTracker::episodeFor(const QString& file_name) {
    const QString trimmed = file_name.trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }
    if (const auto it = known_.constFind(trimmed); it != known_.cend()) {
        return *it;
    }
    const auto lookupPath = [this](const QString& path) -> std::optional<Episode> {
        if (!QFileInfo(path).isFile()) {
            return std::nullopt;
        }
        if (const auto mappings = library_.episodeFileMappings(path);
            mappings && !mappings->isEmpty()) {
            const auto& [slug, number] = mappings->first();
            return Episode{.slug = slug, .number = number};
        }
        return std::nullopt;
    };

    std::optional<Episode> found;
    if (QFileInfo(trimmed).isAbsolute()) {
        found = lookupPath(trimmed);
    } else if (!trimmed.contains(QLatin1Char('/')) && !trimmed.contains(QLatin1Char('\\')) &&
               trimmed != QLatin1StringView(".") && trimmed != QLatin1StringView("..")) {
        for (const auto& folder : std::as_const(folders_)) {
            if (found = lookupPath(QDir(folder).filePath(trimmed)); found) {
                break;
            }
        }
    }

    // Fallback when PotPlayer includes playlist/status metadata in the window title or hides the
    // file extension: match uniquely against library-mapped files in the tracked folders.
    if (!found) {
        qsizetype best_score = 0;
        bool ambiguous = false;
        std::optional<Episode> candidate;
        for (const auto& folder : std::as_const(folders_)) {
            const auto entries = QDir(folder).entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
            for (const auto& entry : entries) {
                const QString fname = entry.fileName();
                const QString stem = entry.completeBaseName();
                qsizetype score = 0;
                if (hasDelimitedMatch(trimmed, fname)) {
                    score = fname.size() * 2 + 1;
                } else if (!stem.isEmpty() && trimmed.compare(stem, Qt::CaseInsensitive) == 0) {
                    score = stem.size() * 2;
                }
                if (score <= 0) {
                    continue;
                }
                const auto mapped = lookupPath(entry.absoluteFilePath());
                if (!mapped) {
                    continue;
                }
                if (score > best_score) {
                    best_score = score;
                    candidate = mapped;
                    ambiguous = false;
                } else if (score == best_score && candidate &&
                           (candidate->slug != mapped->slug ||
                            candidate->number != mapped->number)) {
                    ambiguous = true;
                }
            }
        }
        if (candidate && !ambiguous) {
            found = candidate;
        }
    }

    // Cache positive matches only so transient misses while PotPlayer's title settles or a file
    // mapping is not yet recorded are re-evaluated on later samples instead of stuck for the
    // entire session.
    if (found) {
        known_.insert(trimmed, found);
    }
    return found;
}

} // namespace animehub::playback
