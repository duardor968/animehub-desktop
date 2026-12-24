#include "anilist_sign_in.h"

#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QUrlQuery>

#include <array>
#include <memory>
#include <utility>

namespace animehub::integrations::anilist {
namespace {

constexpr auto kPath = "/anilist";
constexpr qsizetype kMaxRequestBytes = 32 * 1024;

// The page AniList sends the browser back to: it hands over what came after the "#", takes it off
// the address and the history, and says how it went.
constexpr auto kPage = R"html(<!doctype html>
<html lang="es"><head><meta charset="utf-8"><title>AnimeHub</title>
<meta name="viewport" content="width=device-width">
<style nonce="%SECRET%">
body{margin:0;min-height:100vh;display:grid;place-content:center;text-align:center;
font:16px/1.5 system-ui,sans-serif;background:#101216;color:#f2f4f8}
h1{font-size:24px;margin:0 0 8px}p{margin:0;color:#b4bac6}
</style></head><body><main><h1 id="t">Conectando con AnimeHub…</h1><p id="d"></p></main>
<script nonce="%SECRET%">
const answer = location.hash.slice(1) || location.search.slice(1);
history.replaceState(null, "", location.pathname);
const say = (title, detail) => {
  document.getElementById("t").textContent = title;
  document.getElementById("d").textContent = detail;
};
fetch("/anilist", {method: "POST", headers: {"X-AnimeHub": "%SECRET%"}, body: answer})
  .then(r => r.status === 204 ? say("AniList conectado", "Ya puedes volver a AnimeHub.")
    : say("No se conectó AniList", "Vuelve a AnimeHub e inténtalo de nuevo."))
  .catch(() => say("No se conectó AniList", "Vuelve a AnimeHub e inténtalo de nuevo."));
</script></body></html>)html";

QByteArray randomSecret() {
    std::array<quint32, 6> words{};
    QRandomGenerator::system()->fillRange(words.data(), static_cast<qsizetype>(words.size()));
    return QByteArray(reinterpret_cast<const char*>(words.data()), sizeof(words)).toHex();
}

QByteArray headerOf(const QByteArray& head, const QByteArray& name) {
    for (const auto& line : head.split('\n')) {
        const auto colon = line.indexOf(':');
        if (colon > 0 && line.left(colon).trimmed().compare(name, Qt::CaseInsensitive) == 0) {
            return line.mid(colon + 1).trimmed();
        }
    }
    return {};
}

void reply(QTcpSocket* socket, const QByteArray& status, const QByteArray& body = {},
           const QByteArray& secret = {}) {
    QByteArray head = "HTTP/1.1 " + status +
                      "\r\nContent-Length: " + QByteArray::number(body.size()) +
                      "\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
                      "X-Content-Type-Options: nosniff\r\nConnection: close\r\n";
    if (!body.isEmpty()) {
        head += "Content-Type: text/html; charset=utf-8\r\n"
                "Content-Security-Policy: default-src 'none'; connect-src 'self'; "
                "frame-ancestors 'none'; base-uri 'none'; script-src 'nonce-" +
                secret + "'; style-src 'nonce-" + secret + "'\r\n";
    }
    socket->write(head + "\r\n" + body);
    socket->disconnectFromHost();
}

} // namespace

SignIn::SignIn(Options options, QObject* parent) : QObject(parent), options_(std::move(options)) {
    server_.setProxy(QNetworkProxy::NoProxy);
    patience_.setSingleShot(true);
    patience_.setInterval(options_.patience);
    connect(&server_, &QTcpServer::newConnection, this, &SignIn::accept);
    connect(&patience_, &QTimer::timeout, this, [this] {
        stop();
        emit expired();
    });
}

bool SignIn::start() {
    stop();
    secret_ = randomSecret();
    patience_.start();
    return server_.listen(QHostAddress::LocalHost, options_.port);
}

void SignIn::stop() {
    patience_.stop();
    server_.close();
}

QUrl SignIn::page() const {
    auto url = options_.authorize;
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("client_id"), options_.clientId);
    query.addQueryItem(QStringLiteral("response_type"), QStringLiteral("token"));
    url.setQuery(query);
    return url;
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

void SignIn::accept() {
    while (auto* socket = server_.nextPendingConnection()) {
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer] {
            *buffer += socket->readAll();
            const auto end = buffer->indexOf("\r\n\r\n");
            const auto length =
                end < 0 ? 0 : headerOf(buffer->left(end), "Content-Length").toLongLong();
            if (buffer->size() > kMaxRequestBytes || length < 0 || length > kMaxRequestBytes) {
                socket->abort();
                return;
            }
            if (end >= 0 && buffer->size() >= end + 4 + length) {
                const auto request = std::exchange(*buffer, {});
                answer(socket, request.left(end), request.mid(end + 4, length));
            }
        });
    }
}

void SignIn::answer(QTcpSocket* socket, const QByteArray& head, const QByteArray& body) {
    const auto start = head.left(head.indexOf('\r')).split(' ');
    const auto path = start.value(1).split('?').value(0);
    // Another name for this computer is a page elsewhere trying to pass for ours.
    const auto host = "127.0.0.1:" + QByteArray::number(server_.serverPort());
    if (!isActive() || path != kPath || headerOf(head, "Host") != host) {
        reply(socket, "404 Not Found");
        return;
    }
    if (start.value(0) == "GET") {
        reply(socket, "200 OK", QByteArray(kPage).replace("%SECRET%", secret_), secret_);
        return;
    }
    if (start.value(0) != "POST" || headerOf(head, "X-AnimeHub") != secret_) {
        reply(socket, "403 Forbidden");
        return;
    }
    const auto text = QString::fromLatin1(body);
    if (const auto token = tokenIn(text)) {
        reply(socket, "204 No Content");
        stop();
        emit authorized(*token);
        return;
    }
    reply(socket, "400 Bad Request");
    if (text.contains(u"error=")) {
        stop();
        emit denied();
    }
}

} // namespace animehub::integrations::anilist
