#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SIGN_IN_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SIGN_IN_H

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <functional>
#include <optional>

namespace animehub::integrations::anilist {

// Signing in to AniList from the person's browser. A desktop app keeps no secret, so it is the
// implicit grant (docs.anilist.co, guide/auth/implicit): AniList sends the browser to the redirect
// URL registered with the client, animehub://anilist, with the token after the "#". The system
// gives that address to AnimeHub (platform/link_scheme.h) only while a sign-in lasts; the browser
// opens no page with it, so it does not stay in its history.
class SignIn final : public QObject {
    Q_OBJECT

public:
    struct Options {
        QUrl authorize{QStringLiteral("https://anilist.co/api/v2/oauth/authorize")};
        QString clientId;
        std::chrono::milliseconds patience{std::chrono::minutes(10)};
        // Has the system give this AnimeHub those addresses; whether it could.
        std::function<bool()> claim = [] { return true; };
        std::function<void()> release = [] {};
    };

    explicit SignIn(Options options, QObject* parent = nullptr);
    ~SignIn() override;

    // False when the browser could not come back: it must not be opened.
    bool start();
    void stop();
    [[nodiscard]] bool isActive() const {
        return patience_.isActive();
    }
    // Where the person signs in.
    [[nodiscard]] QUrl page() const;
    // The address the browser came back with. Without a sign-in under way, or with nothing in it,
    // nothing happens.
    void returned(const QString& address);
    // By hand: the address the browser ended at, or the token alone.
    [[nodiscard]] static std::optional<QByteArray> tokenIn(const QString& text);

signals:
    void authorized(const QByteArray& token);
    // The person said no there.
    void denied();
    void expired();

private:
    Options options_;
    QTimer patience_;
};

} // namespace animehub::integrations::anilist

#endif // ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SIGN_IN_H
