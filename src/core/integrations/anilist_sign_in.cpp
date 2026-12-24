#include "anilist_sign_in.h"

#include <QUrlQuery>

#include <algorithm>
#include <utility>

namespace animehub::integrations::anilist {

SignIn::SignIn(Options options, QObject* parent) : QObject(parent), options_(std::move(options)) {
    patience_.setSingleShot(true);
    patience_.setInterval(options_.patience);
    connect(&patience_, &QTimer::timeout, this, [this] {
        options_.release();
        emit expired();
    });
}

SignIn::~SignIn() {
    stop();
}

bool SignIn::start() {
    stop();
    if (!options_.claim()) {
        return false;
    }
    patience_.start();
    return true;
}

void SignIn::stop() {
    if (isActive()) {
        patience_.stop();
        options_.release();
    }
}

QUrl SignIn::page() const {
    auto url = options_.authorize;
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("client_id"), options_.clientId);
    query.addQueryItem(QStringLiteral("response_type"), QStringLiteral("token"));
    url.setQuery(query);
    return url;
}

void SignIn::returned(const QString& address) {
    if (!isActive()) {
        return;
    }
    if (const auto token = tokenIn(address)) {
        stop();
        emit authorized(*token);
    } else if (address.contains(u"error=")) {
        stop();
        emit denied();
    }
}

std::optional<QByteArray> SignIn::tokenIn(const QString& text) {
    auto token = text.trimmed();
    if (const auto at = token.indexOf(u"access_token="); at >= 0) {
        token = QUrlQuery(token.mid(at))
                    .queryItemValue(QStringLiteral("access_token"), QUrl::FullyDecoded);
    }
    // A JWT, which is all AniList gives: letters, digits and three parts.
    const auto valid = [](QChar c) {
        return (c.unicode() < 128 && c.isLetterOrNumber()) || c == u'-' || c == u'_' || c == u'.' ||
               c == u'=';
    };
    if (token.count(u'.') != 2 || !std::ranges::all_of(token, valid)) {
        return std::nullopt;
    }
    return token.toLatin1();
}

} // namespace animehub::integrations::anilist
