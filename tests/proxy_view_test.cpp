#include "app/app_settings.h"
#include "app/proxy_view.h"
#include "http_test_server.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QNetworkProxy>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QUrl>

#include <memory>

using namespace animehub;
using app::ProxyView;
using network::ProxyConfig;
using network::ProxyMode;
using network::ProxyProtocol;

namespace {

struct FakePlatform {
    // A lookup still running reads this.
    ~FakePlatform() {
        QThreadPool::globalInstance()->waitForDone();
    }

    QHash<QString, platform::Credential> credentials;
    platform::SystemProxyInfo systemProxy;
    bool storeShouldFail = false;
    int storeCalls = 0;
    int removeCalls = 0;

    ProxyView::Dependencies makeDependencies() {
        return ProxyView::Dependencies{
            .storeCredential =
                [this](const QString& target, const platform::Credential& cred) {
                    ++storeCalls;
                    if (storeShouldFail) {
                        return false;
                    }
                    credentials.insert(target, cred);
                    return true;
                },
            .readCredential = [this](const QString& target) -> std::optional<platform::Credential> {
                const auto it = credentials.constFind(target);
                if (it == credentials.cend()) {
                    return std::nullopt;
                }
                return it.value();
            },
            .removeCredential =
                [this](const QString& target) {
                    ++removeCalls;
                    credentials.remove(target);
                },
            .resolveSystemProxy = [this](const QUrl&) { return systemProxy; },
        };
    }
};

// Minimal local HTTP proxy for verifying HTTP 407 and authenticated 200 OK probes end-to-end.
class LocalTestProxy final : public QObject {
public:
    explicit LocalTestProxy(QByteArray expected_auth_header, QObject* parent = nullptr)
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

                if (!expected_auth_.isEmpty() && proxy_auth == expected_auth_) {
                    socket->write("HTTP/1.1 200 OK\r\n"
                                  "Content-Type: application/json\r\n"
                                  "Content-Length: 15\r\n"
                                  "Connection: close\r\n\r\n"
                                  "{\"status\":\"ok\"}");
                } else {
                    socket->write("HTTP/1.1 407 Proxy Authentication Required\r\n"
                                  "Proxy-Authenticate: Basic realm=\"AnimeHubProxyTest\"\r\n"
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
};

QByteArray readAllFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

} // namespace

class ProxyViewTest final : public QObject {
    Q_OBJECT

private slots:
    // The same portable copy under another drive letter still finds its password.
    void aPortableCopyKeepsItsPasswordWhenItMoves() {
        QTemporaryDir root;
        app::AppSettings settings(root.filePath(QStringLiteral("settings.ini")), root.path());
        FakePlatform fake;
        const auto account = QStringLiteral("0123abcd");
        ProxyView before(settings, QStringLiteral("E:/AnimeHub/data"), false, {},
                         fake.makeDependencies(), nullptr, account);
        QVERIFY(before.saveManual(ProxyView::Protocol::Http, QStringLiteral("proxy.local"), 8080,
                                  true, QStringLiteral("ana"), QStringLiteral("clave"), false));
        const ProxyView after(settings, QStringLiteral("F:/AnimeHub/data"), false, {},
                              fake.makeDependencies(), nullptr, account);
        QVERIFY(after.hasStoredPassword());
        QCOMPARE(after.currentPassword(), QStringLiteral("clave"));
        const ProxyView other(settings, QStringLiteral("F:/AnimeHub/data"), false, {},
                              fake.makeDependencies());
        QVERIFY(!other.hasStoredPassword());
    }

    void persistsModesAndNeverWritesPasswordToIni() {
        QTemporaryDir root;
        app::AppSettings settings(QDir(root.path()).filePath(QStringLiteral("settings.ini")),
                                  root.path());
        QVERIFY(root.isValid());
        FakePlatform fake;
        fake.systemProxy = platform::SystemProxyInfo{
            .active = true,
            .proxyUrl = QStringLiteral("http://sys.proxy.local:3128"),
            .bypassList = QStringLiteral("localhost,127.0.0.1"),
            .displaySummary = QStringLiteral("http://sys.proxy.local:3128"),
        };

        const auto target_key = network::proxyCredentialTarget(root.path(), false);
        const auto ini_path = root.filePath(QStringLiteral("settings.ini"));

        {
            ProxyView view(settings, root.path(), false, {}, fake.makeDependencies());
            QSignalSpy applied_spy(&view, &ProxyView::proxyApplied);

            // The OS proxy is looked up without holding the start back, and finding it applies
            // nothing: everything goes through it already.
            QVERIFY(!view.systemProxyActive());
            QCOMPARE(view.systemProxySummary(), QStringLiteral("Buscando…"));
            QTRY_VERIFY(view.systemProxyActive());
            QCOMPARE(applied_spy.size(), 0);

            // Default state is System with detected OS proxy summary.
            QCOMPARE(view.mode(), ProxyView::Mode::System);
            QCOMPARE(view.protocol(), ProxyView::Protocol::Http);
            QCOMPARE(view.port(), 8080);
            QVERIFY(!view.authEnabled());
            QVERIFY(!view.hasStoredPassword());
            QVERIFY(!view.hasSavedManualConfig());
            QVERIFY(view.systemProxyActive());
            QCOMPARE(view.systemProxySummary(), QStringLiteral("http://sys.proxy.local:3128"));
            QVERIFY(!view.aria2Socks5Warning());
            QCOMPARE(view.testState(), QStringLiteral("idle"));

            // Switch to None persists immediately and emits proxyApplied.
            view.setMode(ProxyView::Mode::None);
            QCOMPARE(view.mode(), ProxyView::Mode::None);
            QCOMPARE(applied_spy.size(), 1);
            QCOMPARE(view.currentConfig().mode, ProxyMode::None);

            // Redundant setMode is a no-op.
            view.setMode(ProxyView::Mode::None);
            QCOMPARE(applied_spy.size(), 1);

            // Save Manual HTTP proxy with credentials.
            const bool saved = view.saveManual(
                ProxyView::Protocol::Http, QStringLiteral("  proxy.corp.lan  "), 8443, true,
                QStringLiteral(" duardo "), QStringLiteral("TopSecret#2026"), false);
            QVERIFY(saved);
            QCOMPARE(applied_spy.size(), 2);
            const auto applied_args = applied_spy.last();
            QCOMPARE(applied_args.at(0).value<ProxyConfig>().mode, ProxyMode::Manual);
            QCOMPARE(applied_args.at(0).value<ProxyConfig>().host,
                     QStringLiteral("proxy.corp.lan"));
            QCOMPARE(applied_args.at(0).value<ProxyConfig>().port, 8443);
            QCOMPARE(applied_args.at(1).toString(), QStringLiteral("TopSecret#2026"));
            QCOMPARE(view.mode(), ProxyView::Mode::Manual);
            QCOMPARE(view.protocol(), ProxyView::Protocol::Http);
            QCOMPARE(view.host(), QStringLiteral("proxy.corp.lan"));
            QCOMPARE(view.port(), 8443);
            QVERIFY(view.authEnabled());
            QCOMPARE(view.username(), QStringLiteral("duardo"));
            QVERIFY(view.hasStoredPassword());
            QVERIFY(view.hasSavedManualConfig());
            QCOMPARE(view.currentPassword(), QStringLiteral("TopSecret#2026"));
            QVERIFY(view.validationError().isEmpty());

            // Password MUST live ONLY in the credential store and NEVER appear in settings.ini.
            QVERIFY(fake.credentials.contains(target_key));
            QCOMPARE(fake.credentials.value(target_key).user, QStringLiteral("duardo"));
            QCOMPARE(fake.credentials.value(target_key).secret,
                     QByteArrayLiteral("TopSecret#2026"));

            const auto raw_ini = readAllFile(ini_path);
            QVERIFY(!raw_ini.isEmpty());
            QVERIFY(!raw_ini.contains("TopSecret#2026"));
            QVERIFY(!raw_ini.toLower().contains("password"));
            QVERIFY(raw_ini.contains("proxy.corp.lan"));
        }

        // Reload in a fresh ProxyView: non-secret fields come from settings.ini, secret from store.
        {
            app::AppSettings reloaded_settings(ini_path, root.path());
            ProxyView reloaded(reloaded_settings, root.path(), false, {}, fake.makeDependencies());
            QCOMPARE(reloaded.mode(), ProxyView::Mode::Manual);
            QCOMPARE(reloaded.protocol(), ProxyView::Protocol::Http);
            QCOMPARE(reloaded.host(), QStringLiteral("proxy.corp.lan"));
            QCOMPARE(reloaded.port(), 8443);
            QVERIFY(reloaded.authEnabled());
            QCOMPARE(reloaded.username(), QStringLiteral("duardo"));
            QVERIFY(reloaded.hasStoredPassword());
            QCOMPARE(reloaded.currentPassword(), QStringLiteral("TopSecret#2026"));

            // Refresh system proxy transitions: SOCKS5 OS proxy triggers aria2Socks5Warning in
            // System mode and re-emits proxyApplied so running network/aria2 layers refresh live.
            QTRY_VERIFY(reloaded.systemProxyActive());
            reloaded.setMode(ProxyView::Mode::System);
            QVERIFY(!reloaded.aria2Socks5Warning());

            QSignalSpy refreshed_apply_spy(&reloaded, &ProxyView::proxyApplied);
            fake.systemProxy = platform::SystemProxyInfo{
                .active = true,
                .proxyUrl = QStringLiteral("socks5://127.0.0.1:1080"),
                .displaySummary = QStringLiteral("socks5://127.0.0.1:1080"),
            };
            reloaded.refreshSystemProxy();
            QTRY_COMPARE(reloaded.systemProxySummary(), QStringLiteral("socks5://127.0.0.1:1080"));
            QVERIFY(reloaded.systemProxyActive());
            QVERIFY(reloaded.aria2Socks5Warning());
            QCOMPARE(refreshed_apply_spy.size(), 1);

            fake.systemProxy = platform::SystemProxyInfo{};
            reloaded.refreshSystemProxy();
            QTRY_VERIFY(!reloaded.systemProxyActive());
            QCOMPARE(reloaded.systemProxySummary(),
                     QStringLiteral("Sin proxy configurado en el sistema"));
            QVERIFY(!reloaded.aria2Socks5Warning());
            QCOMPARE(refreshed_apply_spy.size(), 2);
        }
    }

    void validatesManualInputAndManagesKeyringLifecycle() {
        QTemporaryDir root;
        app::AppSettings settings(QDir(root.path()).filePath(QStringLiteral("settings.ini")),
                                  root.path());
        QVERIFY(root.isValid());
        FakePlatform fake;
        const auto isolated_key = network::proxyCredentialTarget(root.path(), true);

        ProxyView view(settings, root.path(), true, {}, fake.makeDependencies());
        QSignalSpy applied_spy(&view, &ProxyView::proxyApplied);

        // Invalid inputs fail cleanly in Spanish without emitting proxyApplied or touching keyring.
        QVERIFY(!view.saveManual(ProxyView::Protocol::Http, QString(), 8080, false, QString(),
                                 QString(), false));
        QVERIFY(!view.validationError().isEmpty());
        QCOMPARE(applied_spy.size(), 0);

        QVERIFY(!view.saveManual(ProxyView::Protocol::Http, QStringLiteral("proxy.local:8080"),
                                 8080, false, QString(), QString(), false));
        QVERIFY(view.validationError().contains(QStringLiteral("puerto")));

        QVERIFY(!view.saveManual(ProxyView::Protocol::Http, QStringLiteral("proxy.local"), 70000,
                                 false, QString(), QString(), false));
        QVERIFY(view.validationError().contains(QStringLiteral("65535")));

        QVERIFY(!view.saveManual(ProxyView::Protocol::Http, QStringLiteral("proxy.local"), 8080,
                                 true, QStringLiteral("   "), QStringLiteral("pw"), false));
        QVERIFY(view.validationError().contains(QStringLiteral("usuario")));
        QCOMPARE(applied_spy.size(), 0);
        QVERIFY(fake.credentials.isEmpty());

        // Save valid SOCKS5 + auth -> stores under isolated target and sets aria2Socks5Warning.
        QVERIFY(view.saveManual(ProxyView::Protocol::Socks5, QStringLiteral("127.0.0.1"), 1080,
                                true, QStringLiteral("alice"), QStringLiteral("pw-one"), false));
        QVERIFY(view.validationError().isEmpty());
        QVERIFY(view.aria2Socks5Warning());
        QVERIFY(view.hasStoredPassword());
        QVERIFY(fake.credentials.contains(isolated_key));
        QCOMPARE(applied_spy.size(), 1);

        // keepExistingPassword=true preserves stored password when editing port.
        const int stores_before = fake.storeCalls;
        QVERIFY(view.saveManual(ProxyView::Protocol::Socks5, QStringLiteral("127.0.0.1"), 1081,
                                true, QStringLiteral("alice"), QString(), true));
        QCOMPARE(view.port(), 1081);
        QVERIFY(view.hasStoredPassword());
        QCOMPARE(view.currentPassword(), QStringLiteral("pw-one"));
        QCOMPARE(fake.storeCalls, stores_before);

        // Failing OS credential store leaves previous valid config intact.
        fake.storeShouldFail = true;
        QVERIFY(!view.saveManual(ProxyView::Protocol::Http, QStringLiteral("other.proxy"), 3128,
                                 true, QStringLiteral("bob"), QStringLiteral("pw-two"), false));
        QVERIFY(!view.validationError().isEmpty());
        QCOMPARE(view.host(), QStringLiteral("127.0.0.1"));
        QCOMPARE(view.port(), 1081);
        QCOMPARE(view.currentPassword(), QStringLiteral("pw-one"));
        fake.storeShouldFail = false;

        // keepExistingPassword=false with empty password clears stored credential while keeping
        // auth.
        QVERIFY(view.saveManual(ProxyView::Protocol::Socks5, QStringLiteral("127.0.0.1"), 1081,
                                true, QStringLiteral("alice"), QString(), false));
        QVERIFY(view.authEnabled());
        QVERIFY(!view.hasStoredPassword());
        QVERIFY(view.currentPassword().isEmpty());
        QVERIFY(!fake.credentials.contains(isolated_key));

        // Re-store credential, then disable auth to verify credential cleanup on disable.
        QVERIFY(view.saveManual(ProxyView::Protocol::Socks5, QStringLiteral("127.0.0.1"), 1081,
                                true, QStringLiteral("alice"), QStringLiteral("pw-three"), false));
        QVERIFY(view.hasStoredPassword());
        QVERIFY(fake.credentials.contains(isolated_key));

        // Disabling auth clears stored password from the OS credential store.
        QVERIFY(view.saveManual(ProxyView::Protocol::Http, QStringLiteral("127.0.0.1"), 3128, false,
                                QStringLiteral("ignored"), QStringLiteral("ignored-pw"), false));
        QVERIFY(!view.authEnabled());
        QVERIFY(!view.hasStoredPassword());
        QVERIFY(view.currentPassword().isEmpty());
        QVERIFY(!view.aria2Socks5Warning());
        QVERIFY(!fake.credentials.contains(isolated_key));
        QVERIFY(fake.removeCalls >= 1);
    }

    void testsConnectionAgainstHttpTestServer() {
        QTemporaryDir root;
        app::AppSettings settings(QDir(root.path()).filePath(QStringLiteral("settings.ini")),
                                  root.path());
        QVERIFY(root.isValid());
        FakePlatform fake;

        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.json("/api/v1/health/ready", R"({"status":"ok"})", 200);

        ProxyView view(settings, root.path(), true, server.url(QStringLiteral("/api/v1")),
                       fake.makeDependencies());
        view.setMode(ProxyView::Mode::None);

        // 200 OK probe reports latency in Spanish.
        view.testConnection();
        QVERIFY(view.testing());
        QVERIFY(QTest::qWaitFor([&view] { return !view.testing(); }, 5000));
        QCOMPARE(view.testState(), QStringLiteral("ok"));
        QVERIFY2(view.testMessage().startsWith(QStringLiteral("Conectado · ")),
                 qPrintable(view.testMessage()));
        QVERIFY2(view.testMessage().endsWith(QStringLiteral(" ms")),
                 qPrintable(view.testMessage()));
        QCOMPARE(server.count("/api/v1/health/ready"), 1);

        // Non-2xx HTTP status on direct connection reports crisp Spanish HTTP error message.
        // (HTTP 407 requires an actual HTTP proxy in Qt 6 Debug and is verified in the next test.)
        server.route("GET", "/api/v1/health/ready", [](const testing::HttpTestServer::Request&) {
            return testing::HttpTestServer::Response{.status = 503};
        });
        view.testConnection();
        QVERIFY(QTest::qWaitFor([&view] { return !view.testing(); }, 5000));
        QCOMPARE(view.testState(), QStringLiteral("error"));
        QVERIFY2(view.testMessage().contains(QStringLiteral("HTTP 503")),
                 qPrintable(view.testMessage()));

        // Switching mode while a slow probe is in flight cancels cleanly without stale updates.
        server.route("GET", "/api/v1/health/ready", [](const testing::HttpTestServer::Request&) {
            return testing::HttpTestServer::Response{.status = 200, .body = "ok", .delayMs = 300};
        });
        view.testConnection();
        QVERIFY(view.testing());
        view.setMode(ProxyView::Mode::System);
        QVERIFY(!view.testing());
        QCOMPARE(view.testState(), QStringLiteral("idle"));
        QVERIFY(view.testMessage().isEmpty());
        QTest::qWait(400);
        QVERIFY(!view.testing());
        QCOMPARE(view.testState(), QStringLiteral("idle"));
    }

    void testsManualProxyAuth407AndSuccessWithoutLeakingPassword() {
        QTemporaryDir root;
        app::AppSettings settings(QDir(root.path()).filePath(QStringLiteral("settings.ini")),
                                  root.path());
        QVERIFY(root.isValid());
        FakePlatform fake;

        const QByteArray expected_auth =
            "Basic " + QByteArrayLiteral("alice:SecretProxyPass!").toBase64();
        LocalTestProxy proxy(expected_auth);
        QVERIFY(proxy.listen());

        ProxyView view(settings, root.path(), true,
                       QUrl(QStringLiteral("http://example.invalid/api/v1")),
                       fake.makeDependencies());
        view.setMode(ProxyView::Mode::None);

        // Draft test with wrong credentials fails cleanly with HTTP 407, does not leak password,
        // and does not alter the saved mode.
        view.testManualConnection(ProxyView::Protocol::Http, QStringLiteral("127.0.0.1"),
                                  proxy.port(), true, QStringLiteral("alice"),
                                  QStringLiteral("WrongSecretPass!"), false);
        QVERIFY(QTest::qWaitFor([&view] { return !view.testing(); }, 5000));
        QCOMPARE(view.testState(), QStringLiteral("error"));
        QVERIFY2(view.testMessage().contains(QStringLiteral("HTTP 407")),
                 qPrintable(view.testMessage()));
        QVERIFY(!view.testMessage().contains(QStringLiteral("WrongSecretPass!")));
        QCOMPARE(view.mode(), ProxyView::Mode::None);
        QVERIFY(proxy.requestCount() >= 1 && proxy.requestCount() <= 2);

        // Save valid credentials and verify live 200 OK probe through the proxy.
        QVERIFY(view.saveManual(ProxyView::Protocol::Http, QStringLiteral("127.0.0.1"),
                                proxy.port(), true, QStringLiteral("alice"),
                                QStringLiteral("SecretProxyPass!"), false));
        view.testConnection();
        QVERIFY(QTest::qWaitFor([&view] { return !view.testing(); }, 5000));
        QCOMPARE(view.testState(), QStringLiteral("ok"));
        QVERIFY2(view.testMessage().startsWith(QStringLiteral("Conectado · ")),
                 qPrintable(view.testMessage()));
        QVERIFY(!view.testMessage().contains(QStringLiteral("SecretProxyPass!")));
    }

    // settings.ini has one owner: the proxy's preferences go through AppSettings, beside the rest.
    void proxyPreferencesGoThroughTheAppSettings() {
        QTemporaryDir root;
        QTemporaryDir other;
        const auto ini_path = root.filePath(QStringLiteral("settings.ini"));
        app::AppSettings settings(ini_path, root.path());
        FakePlatform fake;
        ProxyView view(settings, other.path(), true, {}, fake.makeDependencies());
        view.setMode(ProxyView::Mode::None);
        settings.setDubbed(true);
        QVERIFY(view.saveManual(ProxyView::Protocol::Socks5, QStringLiteral("127.0.0.1"), 1080,
                                false, {}, {}, false));
        QCOMPARE(settings.proxyValue(QStringLiteral("mode")).toString(), QStringLiteral("manual"));
        QVERIFY(!QFileInfo::exists(QDir(other.path()).filePath(QStringLiteral("settings.ini"))));
        const QSettings disk(ini_path, QSettings::IniFormat);
        QCOMPARE(disk.value(QStringLiteral("proxy/mode")).toString(), QStringLiteral("manual"));
        QCOMPARE(disk.value(QStringLiteral("proxy/host")).toString(), QStringLiteral("127.0.0.1"));
        QVERIFY(disk.value(QStringLiteral("downloads/dubbed")).toBool());
    }
};

QTEST_GUILESS_MAIN(ProxyViewTest)
#include "proxy_view_test.moc"
