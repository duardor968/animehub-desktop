#ifndef ANIMEHUB_CORE_NETWORK_PROXY_CONFIG_H
#define ANIMEHUB_CORE_NETWORK_PROXY_CONFIG_H

#include "platform/system_proxy.h"

#include <QNetworkProxy>
#include <QString>
#include <QUrl>

#include <expected>

class QNetworkAccessManager;

namespace animehub::network {

enum class ProxyMode { None, System, Manual };
enum class ProxyProtocol { Http, Socks5 };

struct ProxyConfig {
    ProxyMode mode = ProxyMode::System;
    ProxyProtocol protocol = ProxyProtocol::Http;
    QString host;
    int port = 8080;
    bool authEnabled = false;
    QString username;

    bool operator==(const ProxyConfig&) const = default;
};

struct Aria2ProxyOptions {
    QString allProxy;
    QString user;
    QString password;
    QString noProxy;
    bool clear = false;
    bool aria2UnsupportedSocks5 = false;

    bool operator==(const Aria2ProxyOptions&) const = default;
};

// Validates manual proxy settings (host, port 1..65535, and non-empty username when authEnabled).
// ProxyMode::None and ProxyMode::System are always valid regardless of manual field values.
[[nodiscard]] std::expected<void, QString> validateProxyConfig(const ProxyConfig& config);

// OS credential store target scoped to `data_dir` (and separated when `isolated` is true),
// matching MyJDownloader's isolated `--data-dir` convention so test profiles never touch the
// user's real proxy credential.
[[nodiscard]] QString proxyCredentialTarget(const QString& data_dir, bool isolated);

// Converts `config` into a Qt QNetworkProxy. Invalid manual configs fail safe to NoProxy.
[[nodiscard]] QNetworkProxy toQtProxy(const ProxyConfig& config, const QString& password = {});

// Applies `config` to `manager` per-manager without mutating global QNetworkProxyFactory state,
// clears stale access/connection caches, and installs/updates a single owned
// `proxyAuthenticationRequired` handler that supplies manual credentials at most once per failing
// challenge so bad credentials fail cleanly with HTTP 407 instead of looping.
void applyProxy(QNetworkAccessManager& manager, const ProxyConfig& config,
                const QString& password = {});

// Resolves proxy options for aria2c. Native aria2c supports HTTP/HTTPS proxies via `--all-proxy`
// and does NOT support SOCKS5; when SOCKS5 is configured (manually or by the OS),
// `aria2UnsupportedSocks5` is set to true and `clear` is set to true so the UI can warn honestly.
[[nodiscard]] Aria2ProxyOptions
resolveAria2Proxy(const ProxyConfig& config, const QString& password,
                  const QUrl& probe_url = QUrl(QStringLiteral("https://animehub-api.duardo.dev")));

// Pure overload taking an already-resolved SystemProxyInfo (for deterministic tests and avoiding
// duplicate OS queries).
[[nodiscard]] Aria2ProxyOptions resolveAria2Proxy(const ProxyConfig& config,
                                                  const QString& password,
                                                  const platform::SystemProxyInfo& system_proxy);

// Safe summary for logs and diagnostics; never exposes passwords or usernames.
[[nodiscard]] QString redactedSummary(const ProxyConfig& config);

} // namespace animehub::network

#endif // ANIMEHUB_CORE_NETWORK_PROXY_CONFIG_H
