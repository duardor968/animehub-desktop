#include "playlist_tracker.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QThreadPool>

namespace animehub::playback {
namespace {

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
                                 std::function<void()> close_player, QObject* parent)
    : PlaybackSession(library, std::move(folders), parent), sampler_(std::move(sampler)),
      close_player_(std::move(close_player)), token_(std::make_shared<Token>(Token{this})) {
    timer_.setInterval(interval);
    connect(&timer_, &QTimer::timeout, this, &PlaylistTracker::sample);
    timer_.start();
}

PlaylistTracker::~PlaylistTracker() {
    PlaylistTracker::stopFollowing();
}

void PlaylistTracker::stopFollowing() {
    timer_.stop();
    token_.reset(); // a sample still in flight is dropped
}

void PlaylistTracker::closePlayer() {
    stopFollowing();
    if (close_player_) {
        close_player_();
    }
    emit gone(); // its window is on its own now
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
        nothingPlaying();
        return;
    }
    playing(sample->fileName);
    setPaused(sample->paused);
    setDuration(sample->durationMs);
    setPosition(sample->positionMs);
}

std::optional<PlaybackSession::Episode> PlaylistTracker::episodeFor(const QString& file) {
    if (auto found = PlaybackSession::episodeFor(file)) {
        return found;
    }
    const QString trimmed = file.trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }
    // PotPlayer may add its playlist or status to the title, or hide the extension: the one
    // library file of the folders the title names.
    qsizetype best_score = 0;
    bool ambiguous = false;
    std::optional<Episode> candidate;
    for (const auto& folder : folders()) {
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
            const auto mapped = episodeAt(entry.absoluteFilePath());
            if (!mapped) {
                continue;
            }
            if (score > best_score) {
                best_score = score;
                candidate = mapped;
                ambiguous = false;
            } else if (score == best_score && candidate != mapped) {
                ambiguous = true;
            }
        }
    }
    return ambiguous ? std::nullopt : candidate;
}

} // namespace animehub::playback
