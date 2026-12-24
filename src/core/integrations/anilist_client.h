#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_CLIENT_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_CLIENT_H

#include <QByteArray>
#include <QDeadlineTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <expected>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

namespace animehub::integrations::anilist {

enum class Failure {
    Network,      // no connection, or it was cut
    Unavailable,  // AniList is down, or closed its API for a while
    Unauthorized, // the session expired or was revoked
    Rejected,     // it will never take this request
    Held,         // it would have had to wait (Order::AtOnce)
};

using Answer = std::expected<QJsonObject, Failure>;

// AniList's GraphQL API, one request at a time and at the pace it allows: it says how many it
// takes a minute, and for how long to wait past that, which happens here without anyone noticing
// but the delay. Neither the token nor what is asked is ever logged.
class Client final : public QObject {
    Q_OBJECT

public:
    struct Options {
        QUrl endpoint{QStringLiteral("https://graphql.anilist.co")};
        QByteArray userAgent{"AnimeHub-Desktop"};
        std::chrono::milliseconds timeout{20'000};
        // The minute AniList counts its requests over.
        std::chrono::milliseconds window{60'000};
        // It is asked again after this long, whatever it said.
        std::chrono::milliseconds longestWait{std::chrono::minutes(5)};
        // Without an answer yet: what AniList takes in that time as of December 2026.
        int perWindow = 30;
    };

    using Callback = std::function<void(const Answer&)>;

    Client(QNetworkAccessManager& network, Options options, QObject* parent = nullptr);
    ~Client() override;

    void setToken(const QByteArray& token) {
        token_ = token;
    }
    // Its answer's `data`. What the person waits for goes first (Now) and the rest keeps the pace
    // (InTurn). AtOnce is for what stops being true if it waits: it goes this moment or not at
    // all, and it is never sent again by itself.
    enum class Order { Now, InTurn, AtOnce };
    void send(const QString& query, const QJsonObject& variables, Order order, Callback done);
    // Forgets every request, the one on its way included: no callback runs.
    void cancel();
    // Goes on now, whatever AniList asked to wait.
    void goOn();
    // AniList asked to wait.
    [[nodiscard]] bool isHeld() const {
        return held_;
    }

signals:
    void heldChanged();

private:
    struct Request {
        QByteArray body;
        Order order = Order::InTurn;
        Callback done;
    };

    void next();
    void start();
    void finish(QNetworkReply* reply);
    void hold(std::chrono::milliseconds time);

    QNetworkAccessManager& network_;
    Options options_;
    QByteArray token_;
    QList<Request> waiting_;
    Request current_;
    QPointer<QNetworkReply> reply_;
    QTimer timer_;
    QDeadlineTimer turn_; // when the next one keeps the pace, those of the person counted
    std::chrono::milliseconds pace_;
    bool held_ = false;
};

} // namespace animehub::integrations::anilist

#endif // ANIMEHUB_CORE_INTEGRATIONS_ANILIST_CLIENT_H
