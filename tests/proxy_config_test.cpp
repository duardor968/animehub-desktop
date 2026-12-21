#include "network/proxy_config.h"
#include "platform/system_proxy.h"

#include <QAuthenticator>
#include <QByteArray>
#include <QDir>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUrl>

#include <memory>

using namespace animehub;
using namespace animehub::network;

namespace {

// Minimal local HTTP proxy server for testing 407 authentication and anti-loop guards without
// touching the network.
class MockHttpProxy final : public QObject {
public:
    explicit MockHttpProxy(QByteArray expected_auth_header, QObject* parent = nullptr)
        : QObject(parent), expected_auth_(std::move(expected_auth_header)) {
        server_.setProxy(QNetworkProxy::NoProxy);
        connect(&server_, &QTcpServer::newConnection, this, [this] { accept(); });
    }

    [[nodiscard]] bool listen() {
        return server_.listen(QHostAddress::LocalHost, 0);
    }

    [[nodiscard]] quint16 port() const {
        return server_.serverPort();
    }

    [[nodiscard]] int requestCount() const {
        return request_count_;
    }

    [[nodiscard]] int authRequestCount() const {
        return auth_request_count_;
    }

    void setForceReject(bool reject) {
        force_reject_ = reject;
    }

private:
    void accept() {
        while (auto* socket = server_.nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer] {
                buffer->append(socket->readAll());
                const auto header_end = buffer->indexOf("\r\n\r\n");
                if (header_end < 0) {
                    return;
                }
                ++request_count_;
                const auto raw_head = buffer->left(header_end);
                buffer->clear();

                QByteArray proxy_auth;
                const auto lines = raw_head.split('\n');
                for (qsizetype i = 1; i < lines.size(); ++i) {
                    const auto colon = lines[i].indexOf(':');
                    if (colon > 0 &&
                        lines[i].left(colon).trimmed().toLower() == "proxy-authorization") {
                        proxy_auth = lines[i].mid(colon + 1).trimmed();
                        break;
                    }
                }

                if (!proxy_auth.isEmpty()) {
                    ++auth_request_count_;
                }

                if (!force_reject_ && !expected_auth_.isEmpty() && proxy_auth == expected_auth_) {
                    socket->write("HTTP/1.1 200 OK\r\n"
                                  "Content-Type: text/plain\r\n"
                                  "Content-Length: 10\r\n"
                                  "Connection: close\r\n\r\n"
                                  "proxied-ok");
                } else {
                    socket->write("HTTP/1.1 407 Proxy Authentication Required\r\n"
                                  "Proxy-Authenticate: Basic realm=\"AnimeHubTest\"\r\n"
                                  "Content-Length: 0\r\n"
                                  "Connection: close\r\n\r\n");
                }
                socket->disconnectFromHost();
            });
        }
    }

    QTcpServer server_;
    QByteArray expected_auth_;
    int request_count_ = 0;
    int auth_request_count_ = 0;
    bool force_reject_ = false;
};

#ifndef Q_OS_WIN
struct EnvGuard {
    QByteArray name;
    bool had_value = false;
    QByteArray old_value;

    explicit EnvGuard(QByteArray var_name)
        : name(std::move(var_name)), had_value(qEnvironmentVariableIsSet(name.constData())),
          old_value(qgetenv(name.constData())) {}
    ~EnvGuard() {
        if (had_value) {
            qputenv(name.constData(), old_value);
        } else {
            qunsetenv(name.constData());
        }
    }
    EnvGuard(const EnvGuard&) = delete;
    EnvGuard& operator=(const EnvGuard&) = delete;
};
#endif

} // namespace

class ProxyConfigTest final : public QObject {
    Q_OBJECT

private slots:
    void validatesConfigsAndRejectsBadInputs() {
        // None and System are always valid even when manual fields are empty/invalid.
        QVERIFY(validateProxyConfig(ProxyConfig{.mode = ProxyMode::None, .host = {}, .port = 0})
                    .has_value());
        QVERIFY(validateProxyConfig(ProxyConfig{.mode = ProxyMode::System, .host = {}, .port = 0})
                    .has_value());

        // Valid manual HTTP / SOCKS5 / IPv6 / auth configurations.
        QVERIFY(validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                .protocol = ProxyProtocol::Http,
                                                .host = QStringLiteral("proxy.example.com"),
                                                .port = 8080})
                    .has_value());
        QVERIFY(validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                .protocol = ProxyProtocol::Socks5,
                                                .host = QStringLiteral("127.0.0.1"),
                                                .port = 1080,
                                                .authEnabled = true,
                                                .username = QStringLiteral("alice")})
                    .has_value());
        QVERIFY(validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                .protocol = ProxyProtocol::Http,
                                                .host = QStringLiteral("[::1]"),
                                                .port = 3128})
                    .has_value());
        QVERIFY(validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                .protocol = ProxyProtocol::Http,
                                                .host = QStringLiteral("::1"),
                                                .port = 3128})
                    .has_value());

        // Invalid manual hosts and ports.
        QVERIFY(!validateProxyConfig(
                     ProxyConfig{.mode = ProxyMode::Manual, .host = QString(), .port = 8080})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("   "),
                                                 .port = 8080})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("http://proxy.local"),
                                                 .port = 8080})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("proxy.local:8080"),
                                                 .port = 8080})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("proxy.local\nfoo"),
                                                 .port = 8080})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("[not-ipv6]"),
                                                 .port = 8080})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("proxy.local"),
                                                 .port = 0})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("proxy.local"),
                                                 .port = -1})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("proxy.local"),
                                                 .port = 70000})
                     .has_value());

        // Auth enabled requires non-empty single-line username.
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("proxy.local"),
                                                 .port = 8080,
                                                 .authEnabled = true,
                                                 .username = QStringLiteral("  ")})
                     .has_value());
        QVERIFY(!validateProxyConfig(ProxyConfig{.mode = ProxyMode::Manual,
                                                 .host = QStringLiteral("proxy.local"),
                                                 .port = 8080,
                                                 .authEnabled = true,
                                                 .username = QStringLiteral("alice\nadmin")})
                     .has_value());
    }

    void isolatesCredentialTargetsPerDataDirAndProfile() {
        const auto prod_a = proxyCredentialTarget(QStringLiteral("C:/Users/Test/AnimeHub"), false);
        const auto prod_b = proxyCredentialTarget(QStringLiteral("C:/Users/Test/AnimeHub/"), false);
        const auto isolated = proxyCredentialTarget(QStringLiteral("C:/Users/Test/AnimeHub"), true);
        const auto other_dir =
            proxyCredentialTarget(QStringLiteral("C:/Users/Test/OtherProfile"), false);

        QVERIFY(prod_a.startsWith(QStringLiteral("AnimeHub/Proxy/")));
        QCOMPARE(prod_a, prod_b);
        QVERIFY(prod_a != isolated);
        QVERIFY(prod_a != other_dir);
        QVERIFY(isolated.startsWith(QStringLiteral("AnimeHub/Proxy/isolated/")));
    }

    void convertsModesToQtProxy() {
        const auto none_proxy = toQtProxy(ProxyConfig{.mode = ProxyMode::None}, QString());
        QCOMPARE(none_proxy.type(), QNetworkProxy::NoProxy);

        const auto system_proxy = toQtProxy(ProxyConfig{.mode = ProxyMode::System}, QString());
        QCOMPARE(system_proxy.type(), QNetworkProxy::DefaultProxy);

        // Manual HTTP without auth ignores any stale password argument.
        const auto http_no_auth = toQtProxy(ProxyConfig{.mode = ProxyMode::Manual,
                                                        .protocol = ProxyProtocol::Http,
                                                        .host = QStringLiteral("proxy.corp"),
                                                        .port = 3128,
                                                        .authEnabled = false,
                                                        .username = QStringLiteral("stale")},
                                            QStringLiteral("stale-pass"));
        QCOMPARE(http_no_auth.type(), QNetworkProxy::HttpProxy);
        QCOMPARE(http_no_auth.hostName(), QStringLiteral("proxy.corp"));
        QCOMPARE(http_no_auth.port(), quint16{3128});
        QVERIFY(http_no_auth.user().isEmpty());
        QVERIFY(http_no_auth.password().isEmpty());

        // Manual HTTP with auth.
        const auto http_auth = toQtProxy(ProxyConfig{.mode = ProxyMode::Manual,
                                                     .protocol = ProxyProtocol::Http,
                                                     .host = QStringLiteral("proxy.corp"),
                                                     .port = 8080,
                                                     .authEnabled = true,
                                                     .username = QStringLiteral(" alice ")},
                                         QStringLiteral("s3cr3t"));
        QCOMPARE(http_auth.type(), QNetworkProxy::HttpProxy);
        QCOMPARE(http_auth.hostName(), QStringLiteral("proxy.corp"));
        QCOMPARE(http_auth.port(), quint16{8080});
        QCOMPARE(http_auth.user(), QStringLiteral("alice"));
        QCOMPARE(http_auth.password(), QStringLiteral("s3cr3t"));

        // Manual SOCKS5 with IPv6 brackets and auth.
        const auto socks_auth = toQtProxy(ProxyConfig{.mode = ProxyMode::Manual,
                                                      .protocol = ProxyProtocol::Socks5,
                                                      .host = QStringLiteral("[::1]"),
                                                      .port = 1080,
                                                      .authEnabled = true,
                                                      .username = QStringLiteral("bob")},
                                          QStringLiteral("pw"));
        QCOMPARE(socks_auth.type(), QNetworkProxy::Socks5Proxy);
        QCOMPARE(socks_auth.hostName(), QStringLiteral("::1"));
        QCOMPARE(socks_auth.port(), quint16{1080});
        QCOMPARE(socks_auth.user(), QStringLiteral("bob"));
        QCOMPARE(socks_auth.password(), QStringLiteral("pw"));

        // Invalid manual config fails safe to NoProxy.
        const auto invalid = toQtProxy(
            ProxyConfig{.mode = ProxyMode::Manual, .host = QString(), .port = 70000}, QString());
        QCOMPARE(invalid.type(), QNetworkProxy::NoProxy);
    }

    void resolvesAria2ProxyOptions() {
        // Mode None explicitly clears inherited env proxies.
        const auto none_opts = resolveAria2Proxy(ProxyConfig{.mode = ProxyMode::None}, QString());
        QVERIFY(none_opts.allProxy.isEmpty());
        QVERIFY(none_opts.user.isEmpty());
        QVERIFY(none_opts.password.isEmpty());
        QVERIFY(none_opts.clear);
        QVERIFY(!none_opts.aria2UnsupportedSocks5);

        // Manual HTTP without auth.
        const auto manual_http = resolveAria2Proxy(ProxyConfig{.mode = ProxyMode::Manual,
                                                               .protocol = ProxyProtocol::Http,
                                                               .host = QStringLiteral("proxy.corp"),
                                                               .port = 8080,
                                                               .authEnabled = false},
                                                   QStringLiteral("ignored"));
        QCOMPARE(manual_http.allProxy, QStringLiteral("http://proxy.corp:8080"));
        QVERIFY(manual_http.user.isEmpty());
        QVERIFY(manual_http.password.isEmpty());
        QVERIFY(!manual_http.clear);
        QVERIFY(!manual_http.aria2UnsupportedSocks5);

        // Manual HTTP with auth and IPv6.
        const auto manual_auth = resolveAria2Proxy(ProxyConfig{.mode = ProxyMode::Manual,
                                                               .protocol = ProxyProtocol::Http,
                                                               .host = QStringLiteral("[::1]"),
                                                               .port = 8888,
                                                               .authEnabled = true,
                                                               .username = QStringLiteral("alice")},
                                                   QStringLiteral("s3cr3t"));
        QCOMPARE(manual_auth.allProxy, QStringLiteral("http://[::1]:8888"));
        QCOMPARE(manual_auth.user, QStringLiteral("alice"));
        QCOMPARE(manual_auth.password, QStringLiteral("s3cr3t"));
        QVERIFY(!manual_auth.clear);
        QVERIFY(!manual_auth.aria2UnsupportedSocks5);

        // Manual SOCKS5 sets aria2UnsupportedSocks5 and clears proxy cleanly instead of lying.
        const auto manual_socks = resolveAria2Proxy(ProxyConfig{.mode = ProxyMode::Manual,
                                                                .protocol = ProxyProtocol::Socks5,
                                                                .host = QStringLiteral("127.0.0.1"),
                                                                .port = 1080,
                                                                .authEnabled = true,
                                                                .username = QStringLiteral("bob")},
                                                    QStringLiteral("pw"));
        QVERIFY(manual_socks.allProxy.isEmpty());
        QVERIFY(manual_socks.user.isEmpty());
        QVERIFY(manual_socks.password.isEmpty());
        QVERIFY(manual_socks.clear);
        QVERIFY(manual_socks.aria2UnsupportedSocks5);

        // System proxy active HTTP with embedded credentials and bypass entries.
        const platform::SystemProxyInfo sys_http{
            .active = true,
            .proxyUrl = QStringLiteral("http://bob:p%40ss@corp.proxy:3128"),
            .bypassList = QStringLiteral("localhost;127.0.0.1;<local>;*.internal"),
            .displaySummary = QStringLiteral("http://corp.proxy:3128"),
        };
        const auto from_sys_http =
            resolveAria2Proxy(ProxyConfig{.mode = ProxyMode::System}, QString(), sys_http);
        QCOMPARE(from_sys_http.allProxy, QStringLiteral("http://corp.proxy:3128"));
        QCOMPARE(from_sys_http.user, QStringLiteral("bob"));
        QCOMPARE(from_sys_http.password, QStringLiteral("p@ss"));
        QCOMPARE(from_sys_http.noProxy, QStringLiteral("localhost,127.0.0.1"));
        QVERIFY(!from_sys_http.clear);
        QVERIFY(!from_sys_http.aria2UnsupportedSocks5);

        // System proxy active SOCKS5 flags aria2UnsupportedSocks5 honestly.
        const platform::SystemProxyInfo sys_socks{
            .active = true,
            .proxyUrl = QStringLiteral("socks5://127.0.0.1:1080"),
            .bypassList = QString(),
            .displaySummary = QStringLiteral("socks5://127.0.0.1:1080"),
        };
        const auto from_sys_socks =
            resolveAria2Proxy(ProxyConfig{.mode = ProxyMode::System}, QString(), sys_socks);
        QVERIFY(from_sys_socks.allProxy.isEmpty());
        QVERIFY(from_sys_socks.clear);
        QVERIFY(from_sys_socks.aria2UnsupportedSocks5);

        // System proxy inactive produces empty non-clear options.
        const auto from_sys_none = resolveAria2Proxy(ProxyConfig{.mode = ProxyMode::System},
                                                     QString(), platform::SystemProxyInfo{});
        QVERIFY(from_sys_none.allProxy.isEmpty());
        QVERIFY(!from_sys_none.clear);
        QVERIFY(!from_sys_none.aria2UnsupportedSocks5);
    }

    void redactsCredentialsInSummary() {
        QCOMPARE(redactedSummary(ProxyConfig{.mode = ProxyMode::None}), QStringLiteral("none"));
        QCOMPARE(redactedSummary(ProxyConfig{.mode = ProxyMode::System}), QStringLiteral("system"));
        QCOMPARE(redactedSummary(ProxyConfig{.mode = ProxyMode::Manual}),
                 QStringLiteral("manual (unconfigured)"));

        const auto plain = redactedSummary(ProxyConfig{.mode = ProxyMode::Manual,
                                                       .protocol = ProxyProtocol::Http,
                                                       .host = QStringLiteral("proxy.corp"),
                                                       .port = 8080,
                                                       .authEnabled = false});
        QCOMPARE(plain, QStringLiteral("manual http://proxy.corp:8080"));

        const auto with_auth =
            redactedSummary(ProxyConfig{.mode = ProxyMode::Manual,
                                        .protocol = ProxyProtocol::Socks5,
                                        .host = QStringLiteral("proxy.corp"),
                                        .port = 1080,
                                        .authEnabled = true,
                                        .username = QStringLiteral("secretuser")});
        QCOMPARE(with_auth, QStringLiteral("manual socks5://***@proxy.corp:1080"));
        QVERIFY(!with_auth.contains(QStringLiteral("secretuser")));
    }

    void appliesProxyAndPrevents407InfiniteLoop() {
        const bool initial_system_cfg = QNetworkProxyFactory::usesSystemConfiguration();

        QNetworkAccessManager manager;
        applyProxy(manager, ProxyConfig{.mode = ProxyMode::None});
        QCOMPARE(manager.proxy().type(), QNetworkProxy::NoProxy);
        QCOMPARE(QNetworkProxyFactory::usesSystemConfiguration(), initial_system_cfg);

        applyProxy(manager, ProxyConfig{.mode = ProxyMode::System});
        QCOMPARE(manager.proxy().type(), QNetworkProxy::DefaultProxy);

        const ProxyConfig auth_cfg{
            .mode = ProxyMode::Manual,
            .protocol = ProxyProtocol::Http,
            .host = QStringLiteral("127.0.0.1"),
            .port = 18080,
            .authEnabled = true,
            .username = QStringLiteral("alice"),
        };
        applyProxy(manager, auth_cfg, QStringLiteral("pass1"));
        applyProxy(manager, auth_cfg, QStringLiteral("pass2"));
        // Re-applying updates the single owned helper instead of stacking duplicate connections.
        QCOMPARE(manager
                     .findChildren<QObject*>(QStringLiteral("animehub.proxyAuthHandler"),
                                             Qt::FindDirectChildrenOnly)
                     .size(),
                 1);

        // Direct signal probe: supplies credentials once, then stops on repeat challenges.
        QAuthenticator first_auth;
        emit manager.proxyAuthenticationRequired(manager.proxy(), &first_auth);
        QCOMPARE(first_auth.user(), QStringLiteral("alice"));
        QCOMPARE(first_auth.password(), QStringLiteral("pass2"));

        QAuthenticator second_auth;
        emit manager.proxyAuthenticationRequired(manager.proxy(), &second_auth);
        QVERIFY(second_auth.user().isEmpty());
        QVERIFY(second_auth.password().isEmpty());

        // Real local HTTP proxy rejecting wrong credentials: must fail cleanly with 407, never
        // enter an infinite retry loop.
        const QByteArray good_header = "Basic " + QByteArrayLiteral("alice:good-pass").toBase64();
        MockHttpProxy proxy(good_header);
        QVERIFY(proxy.listen());

        ProxyConfig live_cfg = auth_cfg;
        live_cfg.port = proxy.port();
        applyProxy(manager, live_cfg, QStringLiteral("wrong-pass"));

        {
            QNetworkRequest request(QUrl(QStringLiteral("http://example.invalid/denied")));
            request.setTransferTimeout(3000);
            auto* reply = manager.get(request);
            QVERIFY(QTest::qWaitFor([reply] { return reply->isFinished(); }, 3000));
            QCOMPARE(reply->error(), QNetworkReply::ProxyAuthenticationRequiredError);
            QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 407);
            reply->deleteLater();
        }
        const int failed_requests = proxy.requestCount();
        QVERIFY2(
            failed_requests >= 1 && failed_requests <= 2,
            qPrintable(
                QStringLiteral("expected at most 2 proxy attempts, saw %1").arg(failed_requests)));

        // Switching to valid credentials clears cached auth and succeeds with 200 OK.
        applyProxy(manager, live_cfg, QStringLiteral("good-pass"));
        {
            QNetworkRequest request(QUrl(QStringLiteral("http://example.invalid/ok")));
            request.setTransferTimeout(3000);
            auto* reply = manager.get(request);
            QVERIFY(QTest::qWaitFor([reply] { return reply->isFinished(); }, 3000));
            QCOMPARE(reply->error(), QNetworkReply::NoError);
            QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);
            QCOMPARE(reply->readAll(), QByteArrayLiteral("proxied-ok"));
            reply->deleteLater();
        }

        // Transient 407 rejection must NOT permanently lock out later requests on the same manager.
        {
            QNetworkAccessManager transient_mgr;
            applyProxy(transient_mgr, live_cfg, QStringLiteral("good-pass"));
            proxy.setForceReject(true);
            QNetworkRequest first_req(QUrl(QStringLiteral("http://example.invalid/retry-1")));
            first_req.setTransferTimeout(3000);
            auto* first_reply = transient_mgr.get(first_req);
            QVERIFY(QTest::qWaitFor([first_reply] { return first_reply->isFinished(); }, 3000));
            QCOMPARE(first_reply->error(), QNetworkReply::ProxyAuthenticationRequiredError);
            first_reply->deleteLater();

            const int auth_after_first = proxy.authRequestCount();
            proxy.setForceReject(false);
            QNetworkRequest second_req(QUrl(QStringLiteral("http://example.invalid/retry-2")));
            second_req.setTransferTimeout(3000);
            auto* second_reply = transient_mgr.get(second_req);
            QVERIFY(QTest::qWaitFor([second_reply] { return second_reply->isFinished(); }, 3000));
            QCOMPARE(second_reply->error(), QNetworkReply::NoError);
            QCOMPARE(second_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(),
                     200);
            QCOMPARE(second_reply->readAll(), QByteArrayLiteral("proxied-ok"));
            second_reply->deleteLater();
            QVERIFY2(proxy.authRequestCount() > auth_after_first,
                     "second request after transient 407 must send Proxy-Authorization");
        }
    }

    void resolvesOsSystemProxySafely() {
#ifdef Q_OS_WIN
        // Read-only probe against current user WinHTTP settings (never mutates Windows state).
        const auto info =
            platform::resolveSystemProxy(QUrl(QStringLiteral("https://animehub-api.duardo.dev")));
        if (info.active) {
            QVERIFY(QUrl(info.proxyUrl).isValid());
            QVERIFY(!info.displaySummary.isEmpty());
            QVERIFY(!info.displaySummary.contains(QLatin1Char('@')));
        } else {
            QVERIFY(info.proxyUrl.isEmpty());
        }
#else
        const EnvGuard guard_https("https_proxy");
        const EnvGuard guard_https_upper("HTTPS_PROXY");
        const EnvGuard guard_http("http_proxy");
        const EnvGuard guard_http_upper("HTTP_PROXY");
        const EnvGuard guard_all("all_proxy");
        const EnvGuard guard_all_upper("ALL_PROXY");
        const EnvGuard guard_no("no_proxy");
        const EnvGuard guard_no_upper("NO_PROXY");

        qunsetenv("https_proxy");
        qunsetenv("HTTPS_PROXY");
        qunsetenv("http_proxy");
        qunsetenv("HTTP_PROXY");
        qunsetenv("all_proxy");
        qunsetenv("ALL_PROXY");
        qunsetenv("no_proxy");
        qunsetenv("NO_PROXY");

        qputenv("HTTPS_PROXY", "http://alice:s3cr3t@proxy.linux.test:8080");
        qputenv("NO_PROXY", "localhost,.internal.test");

        const auto active =
            platform::resolveSystemProxy(QUrl(QStringLiteral("https://animehub-api.duardo.dev")));
        QVERIFY(active.active);
        QCOMPARE(active.displaySummary, QStringLiteral("http://proxy.linux.test:8080"));
        QVERIFY(!active.displaySummary.contains(QStringLiteral("s3cr3t")));
        QCOMPARE(active.bypassList, QStringLiteral("localhost,.internal.test"));

        const auto bypassed =
            platform::resolveSystemProxy(QUrl(QStringLiteral("https://api.internal.test/v1")));
        QVERIFY(!bypassed.active);
#endif
    }
};

QTEST_GUILESS_MAIN(ProxyConfigTest)
#include "proxy_config_test.moc"
