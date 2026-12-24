#include "discord_presence.h"

#include "library/library_types.h"

#include <QJsonArray>

#include <algorithm>
#include <utility>

namespace animehub::integrations {
namespace {

constexpr int kWatching = 3;      // "Viendo …"
constexpr int kDetailsAsName = 2; // the title, not the application, in the list of friends
constexpr qsizetype kMinText = 2; // Discord's limits for a line of text
constexpr qsizetype kMaxText = 128;

QString line(QString text) {
    if (text.size() > kMaxText) {
        text = text.left(kMaxText - 1).trimmed() + QChar(0x2026);
    }
    while (text.size() < kMinText) {
        text += QChar(0x200b); // "K" is a title: an invisible character completes it
    }
    return text;
}

// "Episodio 12,5", in the person's language as the rest of the app.
QString episodeLine(const library::AnimeRecord& anime, int known_episodes, double number) {
    if (anime.episodeCount.value_or(known_episodes) == 1) {
        return anime.category == u"Película" ? anime.category : QString();
    }
    auto text =
        QStringLiteral("Episodio ") + library::formatEpisodeNumber(number).replace(u'.', u',');
    if (anime.status == api::AnimeStatus::Finished && anime.episodeCount.value_or(0) >= number) {
        text += QStringLiteral(" de %1").arg(*anime.episodeCount);
    }
    return text;
}

} // namespace

QUrl publicPage(const QString& slug) {
    return QUrl(QStringLiteral("https://animehub.duardo.dev/anime/") +
                QString::fromLatin1(QUrl::toPercentEncoding(slug)));
}

DiscordPresence::DiscordPresence(library::LibraryRepository& library, api::ApiClient& api,
                                 std::function<bool()> following, Options options, QObject* parent)
    : QObject(parent), library_(library), api_(api), options_(std::move(options)),
      playing_(library, std::move(following), options_.timing), ipc_(options_.answerTime) {
    retry_.setSingleShot(true);
    retry_.setInterval(options_.retry);
    spacing_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, &DiscordPresence::update);
    connect(&spacing_, &QTimer::timeout, this, &DiscordPresence::present);
    connect(&playing_, &NowPlaying::changed, this, &DiscordPresence::update);
    connect(&ipc_, &DiscordIpc::ready, this, &DiscordPresence::present);
    connect(&ipc_, &DiscordIpc::closed, this, [this] {
        sent_ = {};
        if (playing_.current()) {
            setState(State::Unreachable);
            retry_.start();
        }
    });
    connect(&ipc_, &DiscordIpc::refused, this, [this] {
        withdraw();
        setState(State::Refused);
    });
}

void DiscordPresence::setEnabled(bool enabled) {
    enabled = enabled && !options_.applicationId.isEmpty();
    if (enabled == enabled_) {
        return;
    }
    enabled_ = enabled;
    playing_.setActive(enabled);
    if (!enabled) {
        withdraw();
        mature_.clear();
    }
    setState(enabled ? State::Idle : State::Off);
}

void DiscordPresence::update() {
    if (!enabled_ || state_ == State::Refused) {
        return;
    }
    const auto& episode = playing_.current();
    if (!episode) {
        withdraw();
        setState(State::Idle);
        return;
    }
    const auto known = mature_.constFind(episode->slug);
    if (known == mature_.cend()) {
        withdraw(); // the previous work's, if any
        setState(State::Idle);
        askMature(episode->slug);
        return;
    }
    if (*known) {
        withdraw();
        setState(State::Idle);
        return;
    }
    if (ipc_.isReady()) {
        present();
    } else if (ipc_.isIdle()) {
        ipc_.open(options_.servers(), options_.applicationId);
    }
}

void DiscordPresence::askMature(const QString& slug) {
    if (asking_ == slug) {
        return;
    }
    asking_ = slug;
    api_.anime(
        slug, this,
        [this, slug](const api::Result<api::AnimeDetail>& detail) {
            if (asking_ == slug) {
                asking_.clear();
            }
            if (!enabled_) {
                return;
            }
            if (detail) {
                mature_.insert(slug, detail->value.mature);
                update();
            } else if (playing_.current()) {
                retry_.start(); // unknown: not told, and asked again while it plays
            }
        },
        api::CachePolicy::NetworkElseCache);
}

void DiscordPresence::present() {
    const auto& episode = playing_.current();
    if (!episode || !ipc_.isReady() || mature_.value(episode->slug, true)) {
        return;
    }
    const auto activity = activityFor(*episode);
    if (activity.isEmpty() || activity == sent_) {
        return;
    }
    if (sent_at_.isValid() && !sent_at_.hasExpired(options_.spacing.count())) {
        // The latest one, when its turn comes.
        spacing_.start(options_.spacing - std::chrono::milliseconds(sent_at_.elapsed()));
        return;
    }
    sent_ = activity;
    sent_at_.start();
    ipc_.setActivity(activity);
    setState(State::Shown);
}

void DiscordPresence::withdraw() {
    retry_.stop();
    spacing_.stop();
    if (!sent_.isEmpty()) {
        ipc_.setActivity({});
        sent_ = {};
    }
    ipc_.close();
}

QJsonObject DiscordPresence::activityFor(const NowPlaying::Episode& episode) const {
    const auto stored = library_.entry(episode.slug);
    if (!stored || !*stored) {
        return {};
    }
    const auto& anime = **stored;
    const auto page = publicPage(anime.slug).toString(QUrl::FullyEncoded);
    QJsonObject timestamps{{QStringLiteral("start"), episode.startedAtMs}};
    if (episode.endsAtMs) {
        timestamps.insert(QStringLiteral("end"), *episode.endsAtMs);
    }
    QJsonObject activity{
        {QStringLiteral("type"), kWatching},
        {QStringLiteral("status_display_type"), kDetailsAsName},
        {QStringLiteral("details"), line(anime.title)},
        {QStringLiteral("details_url"), page},
        {QStringLiteral("timestamps"), timestamps},
        {QStringLiteral("buttons"),
         QJsonArray{QJsonObject{{QStringLiteral("label"), QStringLiteral("Ver en AnimeHub")},
                                {QStringLiteral("url"), page}}}}};
    if (const auto text = episodeLine(anime, anime.knownEpisodes, episode.number);
        !text.isEmpty()) {
        activity.insert(QStringLiteral("state"), text);
    }
    // Discord fetches the image itself: only one anyone can reach.
    if (anime.posterUrl.scheme() == u"https") {
        activity.insert(QStringLiteral("assets"),
                        QJsonObject{{QStringLiteral("large_image"),
                                     anime.posterUrl.toString(QUrl::FullyEncoded)},
                                    {QStringLiteral("large_text"), line(anime.title)}});
    }
    return activity;
}

void DiscordPresence::setState(State state) {
    if (state != state_) {
        state_ = state;
        emit changed();
    }
}

} // namespace animehub::integrations
