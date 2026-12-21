#include "system_proxy.h"

#include <QStringList>
#include <QUrl>
#include <QtGlobal>

#include <initializer_list>

namespace animehub::platform {
namespace {

QString firstEnvValue(std::initializer_list<const char*> names) {
    for (const char* name : names) {
        const auto value = qEnvironmentVariable(name).trimmed();
        if (!value.isEmpty()) {
            return value;
        }
    }
    return {};
}

bool shouldBypassHost(const QUrl& target_url, const QString& raw_no_proxy) {
    const auto host = target_url.host().toLower();
    if (host.isEmpty() || raw_no_proxy.isEmpty()) {
        return false;
    }
    const auto host_port =
        target_url.port() > 0 ? host + QLatin1Char(':') + QString::number(target_url.port()) : host;

    const auto entries = raw_no_proxy.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const auto& entry : entries) {
        const auto rule = entry.trimmed().toLower();
        if (rule.isEmpty()) {
            continue;
        }
        if (rule == u"*") {
            return true;
        }
        if (rule == host || rule == host_port) {
            return true;
        }
        const auto domain = rule.startsWith(QLatin1Char('.')) ? rule.mid(1) : rule;
        if (!domain.isEmpty() && (host == domain || host.endsWith(QLatin1Char('.') + domain))) {
            return true;
        }
    }
    return false;
}

QString redactedDisplaySummary(const QUrl& parsed) {
    QUrl clean = parsed;
    clean.setUserInfo(QString());
    return clean.toString(QUrl::RemoveUserInfo);
}

} // namespace

SystemProxyInfo resolveSystemProxy(const QUrl& target_url) {
    const QUrl effective_url = target_url.isValid() && !target_url.host().isEmpty()
                                   ? target_url
                                   : QUrl(QStringLiteral("https://animehub-api.duardo.dev"));

    const auto no_proxy = firstEnvValue({"no_proxy", "NO_PROXY"});
    if (shouldBypassHost(effective_url, no_proxy)) {
        return {};
    }

    const auto scheme = effective_url.scheme().toLower();
    QString raw_proxy;
    if (scheme == u"https") {
        raw_proxy = firstEnvValue({"https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"});
    } else if (scheme == u"http") {
        raw_proxy = firstEnvValue({"http_proxy", "HTTP_PROXY", "all_proxy", "ALL_PROXY"});
    } else {
        raw_proxy = firstEnvValue({"all_proxy", "ALL_PROXY"});
    }

    if (raw_proxy.isEmpty()) {
        return {};
    }

    if (!raw_proxy.contains(u"://")) {
        raw_proxy.prepend(QStringLiteral("http://"));
    }

    const QUrl parsed(raw_proxy);
    if (!parsed.isValid() || parsed.host().isEmpty()) {
        return {};
    }

    return SystemProxyInfo{
        .active = true,
        .proxyUrl = parsed.toString(QUrl::FullyEncoded),
        .bypassList = no_proxy,
        .displaySummary = redactedDisplaySummary(parsed),
    };
}

} // namespace animehub::platform
