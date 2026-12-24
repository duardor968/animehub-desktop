#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SIGN_IN_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SIGN_IN_H

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <optional>

class QTcpSocket;

namespace animehub::integrations::anilist {

// Signing in to AniList from the person's browser. A desktop app keeps no secret, so it is the
// implicit grant (docs.anilist.co, guide/auth/implicit): AniList sends the browser back to this
// computer with the token in the address, after the "#", which only the page there can read. That
// page is served here, for as long as the sign-in lasts and to this computer only.
class SignIn final : public QObject {
    Q_OBJECT

public:
    struct Options {
        QUrl authorize{QStringLiteral("https://anilist.co/api/v2/oauth/authorize")};
        QString clientId;
        // The redirect URL registered with the client: http://127.0.0.1:38917/anilist
        quint16 port = 38917;
        std::chrono::milliseconds patience{std::chrono::minutes(10)};
    };

    explicit SignIn(Options options, QObject* parent = nullptr);

    // Whether the browser can come back by itself; if not, tokenIn() still finishes it.
    bool start();
    void stop();
    [[nodiscard]] bool isActive() const {
        return patience_.isActive();
    }
    // Where the person signs in.
    [[nodiscard]] QUrl page() const;
    [[nodiscard]] quint16 port() const {
        return server_.serverPort();
    }
    // By hand: the address the browser ended at, or the token alone.
    [[nodiscard]] static std::optional<QByteArray> tokenIn(const QString& text);

signals:
    void authorized(const QByteArray& token);
    // The person said no there.
    void denied();
    void expired();

private:
    void accept();
    void answer(QTcpSocket* socket, const QByteArray& head, const QByteArray& body);

    Options options_;
    QTcpServer server_;
    QTimer patience_;
    QByteArray secret_; // of the page served, so that no other page can answer for it
};

} // namespace animehub::integrations::anilist

#endif // ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SIGN_IN_H
