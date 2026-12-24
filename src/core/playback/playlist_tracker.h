#ifndef ANIMEHUB_CORE_PLAYBACK_PLAYLIST_TRACKER_H
#define ANIMEHUB_CORE_PLAYBACK_PLAYLIST_TRACKER_H

#include "platform/player_window.h"
#include "playback_session.h"

#include <QTimer>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace animehub::playback {

// Follows a player that tells nothing by itself (PotPlayer), by sampling what its window shows.
class PlaylistTracker final : public PlaybackSession {
    Q_OBJECT

public:
    using Sampler = std::function<std::optional<platform::PlayerWindowSample>()>;

    // `folders`: where the files the player got are. `sampler` runs off this thread, one sample
    // at a time, every `interval`; the last one may still be running when the tracker is gone, so
    // it owns what it uses. `close_player` asks the player to close.
    PlaylistTracker(library::LibraryRepository& library, QStringList folders, Sampler sampler,
                    std::chrono::milliseconds interval, std::function<void()> close_player = {},
                    QObject* parent = nullptr);
    ~PlaylistTracker() override;

protected:
    // Also by a window title that carries more than the name, or that hides the extension.
    [[nodiscard]] std::optional<Episode> episodeFor(const QString& file) override;
    void stopFollowing() override;
    void closePlayer() override;

private:
    struct Token; // what a sample in flight comes back to, if the tracker still exists

    void sample();
    void apply(const std::optional<platform::PlayerWindowSample>& sample);

    Sampler sampler_;
    std::function<void()> close_player_;
    QTimer timer_;
    std::shared_ptr<Token> token_;
    bool sampling_ = false;
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_PLAYLIST_TRACKER_H
