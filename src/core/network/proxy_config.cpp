#include "proxy_config.h"

#include <QAuthenticator>
#include <QCryptographicHash>
#include <QDir>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace animehub::network {
namespace {

constexpr int kMinPort = 1;
constexpr int kMaxPort = 65535;

QString authHandlerName() {
    return QStringLiteral("animehub.proxyAuthHandler");
}

QString authAttemptOption() {
    return QStringLiteral("animehub.proxyAuthAttempted");
}

bool hasControlOrNewline(const QString& value) {
    return std::ranges::any_of(value, [](QChar ch) {
        const auto code = ch.unicode();
        return code < 0x20U || code == 0x7FU;
    });
}

// Strips optional IPv6 brackets (`[::1]` -> `::1`) after trimming whitespace.
QString stripHostBrackets(const QString& raw_host, bool* had_brackets = nullptr) {
    auto host = raw_host.trimmed();
    const bool bracketed = host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']'));
    if (had_brackets != nullptr) {
        *had_brackets = bracketed;
    }
    if (bracketed) {
        host = host.mid(1, host.size() - 2);
    }
    return host;
}

bool isValidIpv6Literal(const QString& host) {
    QHostAddress address;
    return address.setAddress(host) && address.protocol() == QAbstractSocket::IPv6Protocol;
}

bool isSocksScheme(const QString& scheme) {
    const auto lower = scheme.toLower();
    return lower == u"socks" || lower == u"socks4" || lower == u"socks4a" || lower == u"socks5" ||
           lower == u"socks5h";
}

QString sanitizeAria2NoProxy(const QString& raw_bypass) {
    if (raw_bypass.isEmpty()) {
        return {};
    }
    static const QRegularExpression kSeparator(QStringLiteral("[;,\\s]+"));
    const auto tokens = raw_bypass.split(kSeparator, Qt::SkipEmptyParts);
    QStringList kept;
    for (const auto& token : tokens) {
        const auto cleaned = token.trimmed();
        if (cleaned.isEmpty() || cleaned.compare(u"<local>", Qt::CaseInsensitive) == 0 ||
            cleaned.contains(QLatin1Char('*')) || hasControlOrNewline(cleaned)) {
            continue;
        }
        kept.append(cleaned);
    }
    return kept.join(QLatin1Char(','));
}

QString instanceHash(const QString& data_dir) {
    const auto key = data_dir.trimmed().isEmpty()
                         ? QByteArrayLiteral("default")
                         : QDir::cleanPath(QDir(data_dir).absolutePath()).toLower().toUtf8();
    return QStringLiteral("animehub-") +
           QString::fromLatin1(
               QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(16));
}

class ProxyAuthHandler final : public QObject {
public:
    explicit ProxyAuthHandler(QNetworkAccessManager& manager)
        : QObject(&manager), manager_(&manager) {
        setObjectName(authHandlerName());
        connect(&manager, &QNetworkAccessManager::proxyAuthenticationRequired, this,
                [this](const QNetworkProxy& proxy, QAuthenticator* authenticator) {
                    onProxyAuthenticationRequired(proxy, authenticator);
                });
        connect(&manager, &QNetworkAccessManager::finished, this,
                [this](QNetworkReply* reply) { onReplyFinished(reply); });
    }

    void configure(const ProxyConfig& config, const QString& password) {
        const bool valid = config.mode == ProxyMode::Manual && config.authEnabled &&
                           validateProxyConfig(config).has_value();
        enabled_ = valid;
        if (valid) {
            host_ = stripHostBrackets(config.host);
            port_ = static_cast<quint16>(config.port);
            username_ = config.username.trimmed();
            password_ = password;
        } else {
            host_.clear();
            port_ = 0;
            username_.clear();
            password_.clear();
        }
        in_flight_auth_attempts_ = 0;
    }

private:
    void onProxyAuthenticationRequired(const QNetworkProxy& proxy, QAuthenticator* authenticator) {
        if (!enabled_ || authenticator == nullptr) {
            return;
        }
        if (proxy.hostName().compare(host_, Qt::CaseInsensitive) != 0 || proxy.port() != port_) {
            return;
        }
        if (authenticator->user() == username_ && authenticator->password() == password_) {
            return;
        }
        const auto attempt_key = authAttemptOption();
        if (authenticator->option(attempt_key).toBool()) {
            return;
        }
        const int active_replies = countActiveReplies();
        if (in_flight_auth_attempts_ >= std::max(active_replies, 1)) {
            return;
        }
        ++in_flight_auth_attempts_;
        authenticator->setOption(attempt_key, true);
        authenticator->setUser(username_);
        authenticator->setPassword(password_);
    }

    void onReplyFinished(QNetworkReply* reply) {
        if (reply == nullptr) {
            return;
        }
        if (in_flight_auth_attempts_ > 0) {
            --in_flight_auth_attempts_;
        }
        if (countActiveReplies() == 0) {
            in_flight_auth_attempts_ = 0;
        }
    }

    [[nodiscard]] int countActiveReplies() const {
        if (manager_ == nullptr) {
            return 0;
        }
        int active = 0;
        const auto replies = manager_->findChildren<QNetworkReply*>(Qt::FindDirectChildrenOnly);
        for (const auto* reply : replies) {
            if (reply != nullptr && !reply->isFinished()) {
                ++active;
            }
        }
        return active;
    }

    QNetworkAccessManager* manager_ = nullptr;
    bool enabled_ = false;
    QString host_;
    quint16 port_ = 0;
    QString username_;
    QString password_;
    int in_flight_auth_attempts_ = 0;
};

} // namespace

std::expected<void, QString> validateProxyConfig(const ProxyConfig& config) {
    if (config.mode != ProxyMode::Manual) {
        return {};
    }

    bool had_brackets = false;
    const auto host = stripHostBrackets(config.host, &had_brackets);
    if (host.isEmpty()) {
        return std::unexpected(QStringLiteral("proxy host cannot be empty"));
    }
    if (hasControlOrNewline(host) || host.contains(u"://") ||
        std::ranges::any_of(host, [](QChar ch) {
            return ch.isSpace() || ch == u'/' || ch == u'\\' || ch == u'@' || ch == u'?' ||
                   ch == u'#';
        })) {
        return std::unexpected(QStringLiteral("proxy host contains invalid characters"));
    }

    const bool ipv6 = isValidIpv6Literal(host);
    if (had_brackets && !ipv6) {
        return std::unexpected(QStringLiteral("bracketed proxy host must be a valid IPv6 address"));
    }
    if (!ipv6 && host.contains(QLatin1Char(':'))) {
        return std::unexpected(QStringLiteral("proxy host must not include a port"));
    }
    if (config.port < kMinPort || config.port > kMaxPort) {
        return std::unexpected(QStringLiteral("proxy port must be between 1 and 65535"));
    }

    QUrl probe;
    probe.setScheme(QStringLiteral("http"));
    probe.setHost(host);
    probe.setPort(config.port);
    if (!probe.isValid() || probe.host().isEmpty()) {
        return std::unexpected(QStringLiteral("proxy host is not a valid hostname or IP address"));
    }

    if (config.authEnabled) {
        const auto trimmed_user = config.username.trimmed();
        if (trimmed_user.isEmpty()) {
            return std::unexpected(
                QStringLiteral("proxy username cannot be empty when authentication is enabled"));
        }
        if (hasControlOrNewline(trimmed_user)) {
            return std::unexpected(QStringLiteral("proxy username contains invalid characters"));
        }
    }

    return {};
}

QString proxyCredentialTarget(const QString& data_dir, bool isolated) {
    const auto prefix =
        isolated ? QStringLiteral("AnimeHub/Proxy/isolated/") : QStringLiteral("AnimeHub/Proxy/");
    return prefix + instanceHash(data_dir);
}

QNetworkProxy toQtProxy(const ProxyConfig& config, const QString& password) {
    switch (config.mode) {
    case ProxyMode::None:
        return QNetworkProxy(QNetworkProxy::NoProxy);
    case ProxyMode::System:
        return QNetworkProxy(QNetworkProxy::DefaultProxy);
    case ProxyMode::Manual: {
        if (!validateProxyConfig(config)) {
            return QNetworkProxy(QNetworkProxy::NoProxy);
        }
        const auto type = config.protocol == ProxyProtocol::Socks5 ? QNetworkProxy::Socks5Proxy
                                                                   : QNetworkProxy::HttpProxy;
        const auto host = stripHostBrackets(config.host);
        const auto port = static_cast<quint16>(config.port);
        if (config.authEnabled) {
            return QNetworkProxy(type, host, port, config.username.trimmed(), password);
        }
        return QNetworkProxy(type, host, port);
    }
    }
    return QNetworkProxy(QNetworkProxy::DefaultProxy);
}

void applyProxy(QNetworkAccessManager& manager, const ProxyConfig& config,
                const QString& password) {
    auto* existing = dynamic_cast<ProxyAuthHandler*>(
        manager.findChild<QObject*>(authHandlerName(), Qt::FindDirectChildrenOnly));
    if (existing == nullptr) {
        existing = new ProxyAuthHandler(manager);
    }
    existing->configure(config, password);
    manager.setProxy(toQtProxy(config, password));
    manager.clearAccessCache();
}

Aria2ProxyOptions resolveAria2Proxy(const ProxyConfig& config, const QString& password,
                                    const platform::SystemProxyInfo& system_proxy) {
    switch (config.mode) {
    case ProxyMode::None:
        return Aria2ProxyOptions{.clear = true};
    case ProxyMode::Manual: {
        if (!validateProxyConfig(config)) {
            return Aria2ProxyOptions{.clear = true};
        }
        if (config.protocol == ProxyProtocol::Socks5) {
            // aria2c only supports HTTP/HTTPS proxies via --all-proxy, never SOCKS5.
            return Aria2ProxyOptions{.clear = true, .aria2UnsupportedSocks5 = true};
        }
        QUrl url;
        url.setScheme(QStringLiteral("http"));
        url.setHost(stripHostBrackets(config.host));
        url.setPort(config.port);
        Aria2ProxyOptions options;
        options.allProxy = url.toString(QUrl::FullyEncoded);
        if (config.authEnabled) {
            options.user = config.username.trimmed();
            options.password = password;
        }
        return options;
    }
    case ProxyMode::System: {
        if (!system_proxy.active || system_proxy.proxyUrl.trimmed().isEmpty()) {
            return {};
        }
        QUrl parsed(system_proxy.proxyUrl.trimmed());
        if (!parsed.isValid() || parsed.host().isEmpty()) {
            return {};
        }
        if (isSocksScheme(parsed.scheme())) {
            return Aria2ProxyOptions{.clear = true, .aria2UnsupportedSocks5 = true};
        }
        Aria2ProxyOptions options;
        options.user = parsed.userName(QUrl::FullyDecoded);
        options.password = parsed.password(QUrl::FullyDecoded);
        parsed.setUserInfo(QString());
        if (parsed.scheme().isEmpty()) {
            parsed.setScheme(QStringLiteral("http"));
        }
        options.allProxy = parsed.toString(QUrl::FullyEncoded);
        options.noProxy = sanitizeAria2NoProxy(system_proxy.bypassList);
        return options;
    }
    }
    return {};
}

Aria2ProxyOptions resolveAria2Proxy(const ProxyConfig& config, const QString& password,
                                    const QUrl& probe_url) {
    if (config.mode != ProxyMode::System) {
        return resolveAria2Proxy(config, password, platform::SystemProxyInfo{});
    }
    return resolveAria2Proxy(config, password, platform::resolveSystemProxy(probe_url));
}

QString redactedSummary(const ProxyConfig& config) {
    switch (config.mode) {
    case ProxyMode::None:
        return QStringLiteral("none");
    case ProxyMode::System:
        return QStringLiteral("system");
    case ProxyMode::Manual: {
        const auto host = stripHostBrackets(config.host);
        if (host.isEmpty()) {
            return QStringLiteral("manual (unconfigured)");
        }
        const auto scheme = config.protocol == ProxyProtocol::Socks5 ? QStringLiteral("socks5")
                                                                     : QStringLiteral("http");
        const auto display_host =
            host.contains(QLatin1Char(':')) ? QLatin1Char('[') + host + QLatin1Char(']') : host;
        if (config.authEnabled) {
            return QStringLiteral("manual %1://***@%2:%3")
                .arg(scheme, display_host, QString::number(config.port));
        }
        return QStringLiteral("manual %1://%2:%3")
            .arg(scheme, display_host, QString::number(config.port));
    }
    }
    return QStringLiteral("system");
}

} // namespace animehub::network
