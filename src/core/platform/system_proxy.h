#ifndef ANIMEHUB_CORE_PLATFORM_SYSTEM_PROXY_H
#define ANIMEHUB_CORE_PLATFORM_SYSTEM_PROXY_H

#include <QString>
#include <QUrl>

namespace animehub::platform {

struct SystemProxyInfo {
    bool active = false;
    QString proxyUrl;
    QString bypassList;
    QString displaySummary;

    bool operator==(const SystemProxyInfo&) const = default;
};

// Resolves the OS proxy for `target_url` (WinHTTP/WinINet + PAC on Windows; standard proxy
// environment variables on Linux). `displaySummary` never exposes embedded credentials.
[[nodiscard]] SystemProxyInfo resolveSystemProxy(const QUrl& target_url);

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_SYSTEM_PROXY_H
