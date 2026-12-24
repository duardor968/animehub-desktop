#ifndef ANIMEHUB_CORE_INTEGRATIONS_DISCORD_PRESENCE_H
#define ANIMEHUB_CORE_INTEGRATIONS_DISCORD_PRESENCE_H

#include "api/api_client.h"
#include "discord_ipc.h"
#include "now_playing.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <functional>
#include <optional>

namespace animehub::integrations {

// The page of an anime on AnimeHub's site, which anyone can open.
[[nodiscard]] QUrl publicPage(const QString& slug);

// The person's Discord profile tells the episode on the player: title, episode, time left, poster
// and the anime's public page. Off until the person turns it on. A work marked as mature, or one
// nobody can say about, is never told. Connected to Discord only while there is something to tell.
class DiscordPresence final : public QObject {
    Q_OBJECT

public:
    // Refused: Discord does not know the application.
    enum class State { Off, Idle, Unreachable, Refused, Shown };

    struct Options {
        QString applicationId;
        std::function<QStringList()> servers = &DiscordIpc::platformServers;
        std::chrono::milliseconds answerTime{5000};
        // Discord may be opened, or restarted, halfway through an episode.
        std::chrono::milliseconds retry{15'000};
        // Discord takes five updates every twenty seconds.
        std::chrono::milliseconds spacing{4000};
        NowPlaying::Timing timing;
    };

    DiscordPresence(library::LibraryRepository& library, api::ApiClient& api,
                    std::function<bool()> following, Options options, QObject* parent = nullptr);

    void setEnabled(bool enabled);
    [[nodiscard]] State state() const {
        return state_;
    }
    // Player::progressChanged.
    void heard(const QString& slug, double number) {
        playing_.heard(slug, number);
    }

    // The player says at once whether it goes on or stopped, without waiting for its silence.
    void playbackChanged(const QString& slug, double number, bool paused) {
        playing_.playbackChanged(slug, number, paused);
    }

signals:
    void changed();

private:
    void update();
    void present();
    void withdraw();
    void askMature(const QString& slug);
    void setState(State state);
    // Empty when the episode is no longer stored.
    [[nodiscard]] QJsonObject activityFor(const NowPlaying::Episode& episode) const;

    library::LibraryRepository& library_;
    api::ApiClient& api_;
    Options options_;
    NowPlaying playing_;
    DiscordIpc ipc_;
    QTimer retry_;   // while something plays and it could not be told
    QTimer spacing_; // the next update, when they come too close
    QElapsedTimer sent_at_;
    QJsonObject sent_;
    QHash<QString, bool> mature_;
    QString asking_;
    bool enabled_ = false;
    State state_ = State::Off;
};

} // namespace animehub::integrations

#endif // ANIMEHUB_CORE_INTEGRATIONS_DISCORD_PRESENCE_H
