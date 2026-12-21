#include "system_proxy.h"

#include <QRegularExpression>
#include <QStringList>

#include <qt_windows.h>

#include <winhttp.h>

namespace animehub::platform {
namespace {

constexpr int kWinHttpTimeoutMs = 2000;

struct WinHttpHandle {
    HINTERNET handle = nullptr;

    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET value) : handle(value) {}
    ~WinHttpHandle() {
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
};

struct IeProxyConfig {
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG value{};

    IeProxyConfig() = default;
    ~IeProxyConfig() {
        if (value.lpszAutoConfigUrl != nullptr) {
            GlobalFree(value.lpszAutoConfigUrl);
        }
        if (value.lpszProxy != nullptr) {
            GlobalFree(value.lpszProxy);
        }
        if (value.lpszProxyBypass != nullptr) {
            GlobalFree(value.lpszProxyBypass);
        }
    }
    IeProxyConfig(const IeProxyConfig&) = delete;
    IeProxyConfig& operator=(const IeProxyConfig&) = delete;
};

struct WinHttpProxyInfo {
    WINHTTP_PROXY_INFO value{};

    WinHttpProxyInfo() = default;
    ~WinHttpProxyInfo() {
        if (value.lpszProxy != nullptr) {
            GlobalFree(value.lpszProxy);
        }
        if (value.lpszProxyBypass != nullptr) {
            GlobalFree(value.lpszProxyBypass);
        }
    }
    WinHttpProxyInfo(const WinHttpProxyInfo&) = delete;
    WinHttpProxyInfo& operator=(const WinHttpProxyInfo&) = delete;
};

QString fromWide(LPCWSTR text) {
    return text != nullptr ? QString::fromWCharArray(text) : QString();
}

QStringList splitBypassEntries(const QString& raw_bypass) {
    static const QRegularExpression kSeparator(QStringLiteral("[;,\\s]+"));
    return raw_bypass.split(kSeparator, Qt::SkipEmptyParts);
}

bool shouldBypassHost(const QUrl& target_url, const QStringList& rules) {
    const auto host = target_url.host().toLower();
    if (host.isEmpty()) {
        return false;
    }
    const auto host_port =
        target_url.port() > 0 ? host + QLatin1Char(':') + QString::number(target_url.port()) : host;

    for (const auto& raw_rule : rules) {
        const auto rule = raw_rule.trimmed().toLower();
        if (rule.isEmpty()) {
            continue;
        }
        if (rule == u"<local>") {
            if (!host.contains(QLatin1Char('.')) || host == u"127.0.0.1" || host == u"::1" ||
                host == u"localhost") {
                return true;
            }
            continue;
        }
        if (rule == u"*") {
            return true;
        }
        if (rule.startsWith(QLatin1Char('.'))) {
            if (host == rule.mid(1) || host.endsWith(rule)) {
                return true;
            }
            continue;
        }
        if (rule.contains(QLatin1Char('*'))) {
            auto pattern = QRegularExpression::escape(rule);
            pattern.replace(QStringLiteral("\\*"), QStringLiteral(".*"));
            const QRegularExpression regex(QStringLiteral("^") + pattern + QStringLiteral("$"),
                                           QRegularExpression::CaseInsensitiveOption);
            if (regex.match(host).hasMatch() || regex.match(host_port).hasMatch()) {
                return true;
            }
            continue;
        }
        if (host == rule || host_port == rule) {
            return true;
        }
    }
    return false;
}

QString normalizeProxyEndpoint(const QString& scheme_key, const QString& raw_endpoint) {
    auto endpoint = raw_endpoint.trimmed();
    if (endpoint.isEmpty() || endpoint.compare(u"DIRECT", Qt::CaseInsensitive) == 0) {
        return {};
    }

    QString default_scheme = QStringLiteral("http");
    const auto lower_key = scheme_key.toLower();
    if (lower_key == u"socks" || lower_key == u"socks5") {
        default_scheme = QStringLiteral("socks5");
    } else if (lower_key == u"socks4") {
        default_scheme = QStringLiteral("socks4");
    }

    // Handle PAC-style tokens such as "PROXY host:port" or "SOCKS5 host:port".
    static const QRegularExpression kWhitespace(QStringLiteral("\\s+"));
    const auto parts = endpoint.split(kWhitespace, Qt::SkipEmptyParts);
    if (parts.size() >= 2) {
        const auto keyword = parts.first().toUpper();
        if (keyword == u"DIRECT") {
            return {};
        }
        if (keyword == u"PROXY" || keyword == u"HTTP") {
            endpoint = parts.at(1);
        } else if (keyword == u"HTTPS") {
            default_scheme = QStringLiteral("https");
            endpoint = parts.at(1);
        } else if (keyword == u"SOCKS" || keyword == u"SOCKS5") {
            default_scheme = QStringLiteral("socks5");
            endpoint = parts.at(1);
        } else if (keyword == u"SOCKS4") {
            default_scheme = QStringLiteral("socks4");
            endpoint = parts.at(1);
        }
    }

    if (!endpoint.contains(u"://")) {
        endpoint = default_scheme + QStringLiteral("://") + endpoint;
    }

    const QUrl parsed(endpoint);
    if (!parsed.isValid() || parsed.host().isEmpty()) {
        return {};
    }
    return parsed.toString(QUrl::FullyEncoded);
}

QString redactedDisplaySummary(const QString& proxy_url) {
    QUrl parsed(proxy_url);
    if (!parsed.isValid() || parsed.host().isEmpty()) {
        return {};
    }
    parsed.setUserInfo(QString());
    return parsed.toString(QUrl::RemoveUserInfo);
}

SystemProxyInfo parseWinHttpProxy(const QString& raw_proxy, const QString& raw_bypass,
                                  const QUrl& target_url) {
    const auto trimmed_proxy = raw_proxy.trimmed();
    if (trimmed_proxy.isEmpty()) {
        return {};
    }

    const auto bypass_entries = splitBypassEntries(raw_bypass);
    if (shouldBypassHost(target_url, bypass_entries)) {
        return {};
    }

    QStringList entries;
    const auto semicolon_parts = trimmed_proxy.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    static const QRegularExpression kWhitespace(QStringLiteral("\\s+"));
    for (const auto& part : semicolon_parts) {
        const auto cleaned = part.trimmed();
        if (cleaned.isEmpty()) {
            continue;
        }
        if (cleaned.contains(QLatin1Char('='))) {
            // IE proxy settings may use spaces instead of semicolons between key=value entries.
            entries.append(cleaned.split(kWhitespace, Qt::SkipEmptyParts));
        } else {
            entries.append(cleaned);
        }
    }

    const auto target_scheme =
        target_url.scheme().isEmpty() ? QStringLiteral("https") : target_url.scheme().toLower();
    QString exact_match;
    QString http_match;
    QString generic_match;
    QString socks_match;

    for (const auto& entry : entries) {
        const auto eq = entry.indexOf(QLatin1Char('='));
        if (eq > 0) {
            const auto key = entry.left(eq).trimmed().toLower();
            const auto value = entry.mid(eq + 1).trimmed();
            const auto normalized = normalizeProxyEndpoint(key, value);
            if (normalized.isEmpty()) {
                continue;
            }
            if (key == target_scheme && exact_match.isEmpty()) {
                exact_match = normalized;
            } else if (key == u"http" && http_match.isEmpty()) {
                http_match = normalized;
            } else if ((key == u"socks" || key == u"socks5" || key == u"socks4") &&
                       socks_match.isEmpty()) {
                socks_match = normalized;
            }
        } else if (generic_match.isEmpty()) {
            generic_match = normalizeProxyEndpoint(QString(), entry);
        }
    }

    QString selected;
    if (!exact_match.isEmpty()) {
        selected = exact_match;
    } else if (!generic_match.isEmpty()) {
        selected = generic_match;
    } else if ((target_scheme == u"https" || target_scheme == u"http") && !http_match.isEmpty()) {
        selected = http_match;
    } else if (!socks_match.isEmpty()) {
        selected = socks_match;
    }

    if (selected.isEmpty()) {
        return {};
    }

    return SystemProxyInfo{
        .active = true,
        .proxyUrl = selected,
        .bypassList = bypass_entries.join(QLatin1Char(',')),
        .displaySummary = redactedDisplaySummary(selected),
    };
}

} // namespace

SystemProxyInfo resolveSystemProxy(const QUrl& target_url) {
    const QUrl effective_url = target_url.isValid() && !target_url.host().isEmpty()
                                   ? target_url
                                   : QUrl(QStringLiteral("https://animehub-api.duardo.dev"));

    IeProxyConfig ie_config;
    if (WinHttpGetIEProxyConfigForCurrentUser(&ie_config.value) != FALSE) {
        const bool has_pac_url = ie_config.value.lpszAutoConfigUrl != nullptr &&
                                 ie_config.value.lpszAutoConfigUrl[0] != L'\0';
        const bool has_auto_detect = ie_config.value.fAutoDetect != FALSE;

        if (has_pac_url || has_auto_detect) {
            WinHttpHandle session(WinHttpOpen(L"AnimeHub-Desktop", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
            if (session.handle != nullptr) {
                WinHttpSetTimeouts(session.handle, kWinHttpTimeoutMs, kWinHttpTimeoutMs,
                                   kWinHttpTimeoutMs, kWinHttpTimeoutMs);
                const auto wide_url = effective_url.toString(QUrl::FullyEncoded).toStdWString();

                if (has_pac_url) {
                    WINHTTP_AUTOPROXY_OPTIONS pac_options{};
                    pac_options.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
                    pac_options.lpszAutoConfigUrl = ie_config.value.lpszAutoConfigUrl;
                    pac_options.fAutoLogonIfChallenged = TRUE;

                    WinHttpProxyInfo pac_info;
                    if (WinHttpGetProxyForUrl(session.handle, wide_url.c_str(), &pac_options,
                                              &pac_info.value) != FALSE) {
                        if (pac_info.value.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY) {
                            return parseWinHttpProxy(fromWide(pac_info.value.lpszProxy),
                                                     fromWide(pac_info.value.lpszProxyBypass),
                                                     effective_url);
                        }
                        if (pac_info.value.dwAccessType == WINHTTP_ACCESS_TYPE_NO_PROXY) {
                            return {};
                        }
                    }
                }

                if (has_auto_detect) {
                    WINHTTP_AUTOPROXY_OPTIONS wpad_options{};
                    wpad_options.dwFlags = WINHTTP_AUTOPROXY_AUTO_DETECT;
                    wpad_options.dwAutoDetectFlags =
                        WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A;
                    wpad_options.fAutoLogonIfChallenged = TRUE;

                    WinHttpProxyInfo wpad_info;
                    if (WinHttpGetProxyForUrl(session.handle, wide_url.c_str(), &wpad_options,
                                              &wpad_info.value) != FALSE &&
                        wpad_info.value.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY) {
                        if (auto resolved = parseWinHttpProxy(
                                fromWide(wpad_info.value.lpszProxy),
                                fromWide(wpad_info.value.lpszProxyBypass), effective_url);
                            resolved.active) {
                            return resolved;
                        }
                    }
                }
            }
        }

        if (ie_config.value.lpszProxy != nullptr && ie_config.value.lpszProxy[0] != L'\0') {
            return parseWinHttpProxy(fromWide(ie_config.value.lpszProxy),
                                     fromWide(ie_config.value.lpszProxyBypass), effective_url);
        }
    }

    // Fallback to machine-wide `netsh winhttp` proxy configuration when no per-user proxy exists.
    WinHttpProxyInfo default_info;
    if (WinHttpGetDefaultProxyConfiguration(&default_info.value) != FALSE &&
        default_info.value.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY) {
        return parseWinHttpProxy(fromWide(default_info.value.lpszProxy),
                                 fromWide(default_info.value.lpszProxyBypass), effective_url);
    }

    return {};
}

} // namespace animehub::platform
