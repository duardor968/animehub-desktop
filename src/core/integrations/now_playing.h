#ifndef ANIMEHUB_CORE_INTEGRATIONS_NOW_PLAYING_H
#define ANIMEHUB_CORE_INTEGRATIONS_NOW_PLAYING_H

#include "library/library_repository.h"

#include <QObject>
#include <QTimer>

#include <chrono>
#include <functional>
#include <optional>

namespace animehub::integrations {

// The episode on the player right now, from what the player already tells: it stores the position
// of the episode it plays every five seconds, and nothing while it is paused. Only a player
// AnimeHub follows counts; one it only opened says nothing of what happens next.
class NowPlaying final : public QObject {
    Q_OBJECT

public:
    struct Episode {
        QString slug;
        double number = 0;
        qint64 startedAtMs = 0;         // when it would have started, played in one go
        std::optional<qint64> endsAtMs; // none while its length is not known
        bool operator==(const Episode&) const = default;
    };

    struct Timing {
        // How often a playback that is shown is checked for its end or its pause.
        std::chrono::milliseconds check{5000};
        // Longer than this without a new position is a pause.
        std::chrono::milliseconds silence{12'000};
        // An end that moves less than this is the same one.
        std::chrono::milliseconds drift{5000};
    };

    // `following`: whether AnimeHub still follows a player.
    NowPlaying(library::LibraryRepository& library, std::function<bool()> following, Timing timing,
               QObject* parent = nullptr);

    // Off, it reads nothing and has nothing.
    void setActive(bool active);
    // The player stored where this episode is.
    void heard(const QString& slug, double number);
    // The person paused this episode, or went on with it; none (an empty slug) once it stopped. A
    // player that never says it is told apart by its silence; one that does is believed until it
    // says the opposite.
    void playbackChanged(const QString& slug, double number, bool paused);

    // None while nothing plays or it is paused.
    [[nodiscard]] const std::optional<Episode>& current() const {
        return current_;
    }

signals:
    void changed();

private:
    void check();
    void show(std::optional<Episode> episode);
    void forget();

    library::LibraryRepository& library_;
    std::function<bool()> following_;
    Timing timing_;
    QTimer timer_; // runs only while something is shown
    bool active_ = false;
    std::optional<Episode> current_;
    // The last episode heard, also while paused.
    QString slug_;
    double number_ = 0;
    qint64 position_ms_ = -1;
    qint64 heard_at_ = 0;
    // What was shown as it was paused by its own word, and when.
    std::optional<Episode> paused_;
    qint64 paused_at_ = 0;
    // Watched already: the player no longer stores its position, and its end is the one foreseen.
    bool finishing_ = false;
};

} // namespace animehub::integrations

#endif // ANIMEHUB_CORE_INTEGRATIONS_NOW_PLAYING_H
