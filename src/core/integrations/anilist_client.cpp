#include "anilist_client.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

#include <algorithm>
#include <utility>

namespace animehub::integrations::anilist {
namespace {

// A list of thousands of works comes in parts of 500, under a megabyte each.
constexpr qint64 kMaxAnswerBytes = 16LL * 1024 * 1024;
constexpr int kTooManyRequests = 429;

// The status of an error is in its body too, and a GraphQL error may come with a 200.
Failure failureOf(int status, const QJsonObject& body, bool json) {
    int code = status;
    bool token = false;
    for (const auto& value : body.value(u"errors").toArray()) {
        const auto error = value.toObject();
        code = std::max(code, error.value(u"status").toInt());
        // A token that expired, was revoked or is not one: a 400 with this text.
        token =
            token ||
            error.value(u"message").toString().compare(u"Invalid token", Qt::CaseInsensitive) == 0;
    }
    if (token || code == 401) {
        return Failure::Unauthorized;
    }
    // 403 is how AniList says its API is closed for a while; a page that is not JSON, something
    // in between.
    if (!json || code == 403 || code == 408 || code >= 500) {
        return Failure::Unavailable;
    }
    return Failure::Rejected;
}

// A tenth slower than allowed, which leaves room for what the person asks meanwhile.
std::chrono::milliseconds paceOf(std::chrono::milliseconds window, int requests) {
    return window * 11 / (10 * std::max(1, requests));
}

} // namespace

Client::Client(QNetworkAccessManager& network, Options options, QObject* parent)
    : QObject(parent), network_(network), options_(std::move(options)),
      pace_(paceOf(options_.window, options_.perWindow)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (std::exchange(held_, false)) {
            emit heldChanged();
        }
        next();
    });
}

Client::~Client() {
    cancel();
}

void Client::send(const QString& query, const QJsonObject& variables, Order order, Callback done) {
    if (order == Order::AtOnce && (reply_ || held_)) {
        done(std::unexpected(Failure::Held));
        return;
    }
    Request request{.body = QJsonDocument(QJsonObject{{QStringLiteral("query"), query},
                                                      {QStringLiteral("variables"), variables}})
                                .toJson(QJsonDocument::Compact),
                    .order = order,
                    .done = std::move(done)};
    auto place = waiting_.end();
    if (order == Order::Now) {
        place = std::ranges::find(waiting_, Order::InTurn, &Request::order);
    } else if (order == Order::AtOnce) {
        place = waiting_.begin();
    }
    waiting_.insert(place, std::move(request));
    next();
}

void Client::cancel() {
    waiting_.clear();
    current_ = {};
    timer_.stop();
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
        reply_ = nullptr;
    }
    if (std::exchange(held_, false)) {
        emit heldChanged();
    }
}

void Client::goOn() {
    if (std::exchange(held_, false)) {
        timer_.stop();
        emit heldChanged();
        next();
    }
}

void Client::next() {
    if (reply_ || held_ || waiting_.isEmpty()) {
        return;
    }
    if (waiting_.first().order == Order::InTurn && !turn_.hasExpired()) {
        timer_.start(std::chrono::ceil<std::chrono::milliseconds>(turn_.remainingTimeAsDuration()));
        return;
    }
    timer_.stop();
    current_ = waiting_.takeFirst();
    start();
}

void Client::start() {
    QNetworkRequest request(options_.endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setHeader(QNetworkRequest::UserAgentHeader, options_.userAgent);
    request.setRawHeader("Accept", "application/json");
    if (!token_.isEmpty()) {
        request.setRawHeader("Authorization", "Bearer " + token_);
    }
    request.setTransferTimeout(options_.timeout);
    // The token goes to AniList and nowhere else, and nothing of it stays: no cookies, no cache.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    turn_ = QDeadlineTimer((turn_.hasExpired() ? std::chrono::milliseconds(0)
                                               : std::chrono::ceil<std::chrono::milliseconds>(
                                                     turn_.remainingTimeAsDuration())) +
                           pace_);
    auto* reply = network_.post(request, current_.body);
    reply_ = reply;
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received, qint64) {
        if (received > kMaxAnswerBytes) {
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { finish(reply); });
}

void Client::finish(QNetworkReply* reply) {
    reply_ = nullptr;
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (const int limit = reply->rawHeader("X-RateLimit-Limit").toInt(); limit > 0) {
        pace_ = paceOf(options_.window, limit);
    }
    if (status == kTooManyRequests) {
        // Once AniList says so, the same request again.
        auto wait = options_.window;
        bool told = false;
        if (const auto seconds = reply->rawHeader("Retry-After").toInt(&told);
            told && seconds >= 0) {
            wait = std::chrono::seconds(std::max(1, seconds));
        } else if (const auto reset = reply->rawHeader("X-RateLimit-Reset").toLongLong(&told);
                   told) {
            // By this computer's clock, which may be wrong: never longer than the window.
            wait = std::clamp<std::chrono::milliseconds>(
                std::chrono::milliseconds((reset * 1000) - QDateTime::currentMSecsSinceEpoch()),
                std::min<std::chrono::milliseconds>(std::chrono::seconds(1), wait), wait);
        }
        hold(std::min(wait, options_.longestWait));
        auto refused = std::exchange(current_, {});
        if (refused.order == Order::AtOnce) {
            refused.done(std::unexpected(Failure::Held));
        } else {
            waiting_.prepend(std::move(refused));
        }
        return;
    }
    Answer answer = std::unexpected(Failure::Network);
    // Cut halfway, an answer with its status is still no answer.
    if (status != 0 && (reply->error() == QNetworkReply::NoError ||
                        reply->error() >= QNetworkReply::ContentAccessDenied)) {
        const auto document = QJsonDocument::fromJson(reply->readAll());
        const auto body = document.object();
        if (status == 200 && body.value(u"errors").toArray().isEmpty() &&
            body.value(u"data").isObject()) {
            answer = body.value(u"data").toObject();
        } else {
            const auto failure = failureOf(status, body, document.isObject());
            qWarning("anilist: request failed (HTTP %d)", status);
            answer = std::unexpected(failure);
        }
    }
    const auto done = std::exchange(current_, {}).done;
    if (reply->rawHeader("X-RateLimit-Remaining") == "0") {
        hold(options_.window); // the next one would be one too many
    }
    const QPointer<Client> alive(this);
    done(answer);
    if (alive) {
        next();
    }
}

void Client::hold(std::chrono::milliseconds time) {
    timer_.start(time);
    if (!std::exchange(held_, true)) {
        emit heldChanged();
    }
}

} // namespace animehub::integrations::anilist
