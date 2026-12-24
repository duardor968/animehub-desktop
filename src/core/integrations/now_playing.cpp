#include "now_playing.h"

#include <QDateTime>

#include <cstdlib>
#include <utility>

namespace animehub::integrations {

NowPlaying::NowPlaying(library::LibraryRepository& library, std::function<bool()> following,
                       Timing timing, QObject* parent)
    : QObject(parent), library_(library), following_(std::move(following)), timing_(timing) {
    timer_.setInterval(timing_.check);
    connect(&timer_, &QTimer::timeout, this, &NowPlaying::check);
}

void NowPlaying::setActive(bool active) {
    active_ = active;
    if (!active) {
        forget();
    }
}

void NowPlaying::heard(const QString& slug, double number) {
    if (!active_) {
        return;
    }
    if (!following_()) {
        forget();
        return;
    }
    const auto stored = library_.episode(slug, number);
    if (!stored || !*stored) {
        return;
    }
    const auto& episode = **stored;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const bool same = slug == slug_ && number == number_ && position_ms_ >= 0;
    if (paused_ && same) {
        return; // the position it was left at
    }
    paused_.reset();
    if (episode.state == library::WatchState::Watched) {
        if (!same) {
            forget(); // its last minutes, and nobody knows how many
            return;
        }
        finishing_ = true;
    } else {
        // The same position again: a player that goes on telling it while paused.
        const bool paused = same && episode.positionMs > 0 && episode.positionMs == position_ms_;
        slug_ = slug;
        number_ = number;
        position_ms_ = episode.positionMs;
        finishing_ = false;
        if (paused) {
            show(std::nullopt);
        } else {
            heard_at_ = now;
            Episode next{.slug = slug, .number = number, .startedAtMs = now - episode.positionMs};
            if (episode.durationMs > episode.positionMs) {
                next.endsAtMs = next.startedAtMs + episode.durationMs;
            }
            const bool moved =
                !current_ || current_->slug != slug || current_->number != number ||
                current_->endsAtMs.has_value() != next.endsAtMs.has_value() ||
                std::abs(current_->startedAtMs - next.startedAtMs) > timing_.drift.count();
            if (moved) {
                show(std::move(next));
            }
        }
    }
    // The position stored as the player closes looks like any other until the player is gone.
    QTimer::singleShot(0, this, &NowPlaying::check);
}

void NowPlaying::playbackChanged(const QString& slug, double number, bool paused) {
    if (!active_) {
        return;
    }
    if (slug.isEmpty()) {
        forget();
        return;
    }
    if (slug != slug_ || number != number_) {
        return; // its first position says the rest
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (paused && current_) {
        paused_ = current_;
        paused_at_ = now;
        show(std::nullopt);
    } else if (!paused && paused_) {
        auto next = *std::exchange(paused_, std::nullopt);
        next.startedAtMs += now - paused_at_;
        if (next.endsAtMs) {
            *next.endsAtMs += now - paused_at_;
        }
        heard_at_ = now;
        show(std::move(next));
    }
}

void NowPlaying::check() {
    if (!following_()) {
        forget();
        return;
    }
    if (!current_) {
        return;
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (finishing_) {
        if (!current_->endsAtMs || now >= *current_->endsAtMs) {
            forget();
        }
    } else if (now - heard_at_ > timing_.silence.count()) {
        show(std::nullopt);
    }
}

void NowPlaying::show(std::optional<Episode> episode) {
    if (current_ == episode) {
        return;
    }
    current_ = std::move(episode);
    if (current_) {
        timer_.start();
    } else {
        timer_.stop();
    }
    emit changed();
}

void NowPlaying::forget() {
    slug_.clear();
    paused_.reset();
    position_ms_ = -1;
    finishing_ = false;
    show(std::nullopt);
}

} // namespace animehub::integrations
