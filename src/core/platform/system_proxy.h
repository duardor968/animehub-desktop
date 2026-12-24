#ifndef ANIMEHUB_CORE_PLATFORM_SYSTEM_PROXY_H
#define ANIMEHUB_CORE_PLATFORM_SYSTEM_PROXY_H

#include <QFuture>
#include <QPromise>
#include <QString>
#include <QThreadPool>
#include <QUrl>

#include <functional>
#include <memory>

namespace animehub::platform {

struct SystemProxyInfo {
    bool active = false;
    QString proxyUrl;
    QString bypassList;
    QString displaySummary;

    bool operator==(const SystemProxyInfo&) const = default;
};

// Resolves the OS proxy for `target_url` (WinHTTP/WinINet + PAC on Windows; standard proxy
// environment variables on Linux). `displaySummary` never exposes embedded credentials. With
// Windows' automatic detection it asks the network and can take seconds: not for the GUI thread.
[[nodiscard]] SystemProxyInfo resolveSystemProxy(const QUrl& target_url);

// The same, on another thread.
[[nodiscard]] inline QFuture<SystemProxyInfo>
lookUpSystemProxy(const QUrl& target_url = {},
                  std::function<SystemProxyInfo(const QUrl&)> resolve = resolveSystemProxy) {
    auto promise = std::make_shared<QPromise<SystemProxyInfo>>();
    promise->start();
    QThreadPool::globalInstance()->start([promise, target_url, resolve = std::move(resolve)] {
        promise->addResult(resolve(target_url));
        promise->finish();
    });
    return promise->future();
}

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_SYSTEM_PROXY_H
