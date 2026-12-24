#ifndef ANIMEHUB_APP_PROXY_VIEW_H
#define ANIMEHUB_APP_PROXY_VIEW_H

#include "app_settings.h"
#include "network/proxy_config.h"
#include "platform/credentials.h"
#include "platform/system_proxy.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QtQmlIntegration>

#include <functional>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;

namespace animehub::app {

// Network proxy preferences and live connection probe for Ajustes -> Red.
// Non-secret settings live under `[proxy]` in settings.ini, through AppSettings; the optional
// password is kept exclusively in the OS credential store under
// `network::proxyCredentialTarget(...)`.
class ProxyView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(Mode mode READ mode WRITE setMode NOTIFY configChanged FINAL)
    Q_PROPERTY(Protocol protocol READ protocol NOTIFY configChanged FINAL)
    Q_PROPERTY(QString host READ host NOTIFY configChanged FINAL)
    Q_PROPERTY(int port READ port NOTIFY configChanged FINAL)
    Q_PROPERTY(bool authEnabled READ authEnabled NOTIFY configChanged FINAL)
    Q_PROPERTY(QString username READ username NOTIFY configChanged FINAL)
    Q_PROPERTY(bool hasStoredPassword READ hasStoredPassword NOTIFY configChanged FINAL)
    Q_PROPERTY(bool hasSavedManualConfig READ hasSavedManualConfig NOTIFY configChanged FINAL)
    Q_PROPERTY(QString systemProxySummary READ systemProxySummary NOTIFY systemProxyChanged FINAL)
    Q_PROPERTY(bool systemProxyActive READ systemProxyActive NOTIFY systemProxyChanged FINAL)
    Q_PROPERTY(
        bool aria2Socks5Warning READ aria2Socks5Warning NOTIFY aria2Socks5WarningChanged FINAL)
    Q_PROPERTY(QString validationError READ validationError NOTIFY validationErrorChanged FINAL)
    Q_PROPERTY(bool testing READ testing NOTIFY testStateChanged FINAL)
    Q_PROPERTY(QString testState READ testState NOTIFY testStateChanged FINAL)
    Q_PROPERTY(QString testMessage READ testMessage NOTIFY testStateChanged FINAL)

public:
    enum class Mode { None, System, Manual };
    Q_ENUM(Mode)

    enum class Protocol { Http, Socks5 };
    Q_ENUM(Protocol)

    // Platform hooks replaced in unit tests so tests never touch the OS keyring or live OS proxy.
    struct Dependencies {
        std::function<bool(const QString& target, const platform::Credential& credential)>
            storeCredential;
        std::function<std::optional<platform::Credential>(const QString& target)> readCredential;
        std::function<void(const QString& target)> removeCredential;
        std::function<platform::SystemProxyInfo(const QUrl& target_url)> resolveSystemProxy;
    };

    ProxyView(AppSettings& settings, QString data_dir, bool isolated, QUrl api_base_url = {},
              Dependencies deps = {}, QObject* parent = nullptr, const QString& account = {});
    ~ProxyView() override;

    [[nodiscard]] Mode mode() const;
    [[nodiscard]] Protocol protocol() const;
    [[nodiscard]] QString host() const {
        return config_.host;
    }
    [[nodiscard]] int port() const {
        return config_.port;
    }
    [[nodiscard]] bool authEnabled() const {
        return config_.authEnabled;
    }
    [[nodiscard]] QString username() const {
        return config_.username;
    }
    [[nodiscard]] bool hasStoredPassword() const {
        return has_stored_password_;
    }
    [[nodiscard]] bool hasSavedManualConfig() const;
    // Looked up on another thread, from the start on and with each refreshSystemProxy().
    [[nodiscard]] QString systemProxySummary() const;
    [[nodiscard]] bool systemProxyActive() const;
    [[nodiscard]] bool aria2Socks5Warning() const {
        return aria2_socks5_warning_;
    }
    [[nodiscard]] QString validationError() const {
        return validation_error_;
    }
    [[nodiscard]] bool testing() const {
        return testing_;
    }
    [[nodiscard]] QString testState() const {
        return test_state_;
    }
    [[nodiscard]] QString testMessage() const {
        return test_message_;
    }

    // Non-QML C++ accessors for AppController, ImageCacheFactory, and Aria2.
    [[nodiscard]] network::ProxyConfig currentConfig() const {
        return config_;
    }
    [[nodiscard]] QString currentPassword() const {
        return config_.authEnabled ? password_ : QString();
    }
    [[nodiscard]] QUrl probeUrl() const {
        return probe_url_;
    }
    void setProbeUrl(const QUrl& url);
    void setTestTimeoutMs(int timeout_ms);

    Q_INVOKABLE void setMode(Mode mode);
    Q_INVOKABLE bool saveManual(Protocol protocol, const QString& host, int port, bool authEnabled,
                                const QString& username, const QString& password,
                                bool keepExistingPassword);
    Q_INVOKABLE void refreshSystemProxy();
    Q_INVOKABLE void testConnection();
    // Tests an unsaved manual configuration in-memory without modifying settings.ini or keyring.
    Q_INVOKABLE void testManualConnection(Protocol protocol, const QString& host, int port,
                                          bool authEnabled, const QString& username,
                                          const QString& password, bool keepExistingPassword);
    Q_INVOKABLE void clearFeedback();

signals:
    void configChanged();
    void systemProxyChanged();
    void aria2Socks5WarningChanged();
    void validationErrorChanged();
    void testStateChanged();
    void proxyApplied(const animehub::network::ProxyConfig& config, const QString& password);

private:
    void load();
    void persistNonSecretSettings();
    void updateAria2Socks5Warning();
    void setValidationError(const QString& message);
    void resetTestState();
    void cancelActiveTest();
    void startProbe(const network::ProxyConfig& config, const QString& password);

    [[nodiscard]] static QUrl buildProbeUrl(const QUrl& api_base_url);
    [[nodiscard]] static QString translateValidationError(const QString& raw);

    QString credential_target_;
    QUrl probe_url_;
    int test_timeout_ms_ = 8'000;
    Dependencies deps_;
    AppSettings& settings_;

    network::ProxyConfig config_;
    QString password_;
    bool has_stored_password_ = false;
    std::optional<platform::SystemProxyInfo> system_proxy_; // none until first looked up
    quint64 system_proxy_lookup_ = 0; // the last one asked for; an older answer is ignored
    bool aria2_socks5_warning_ = false;

    QString validation_error_;
    bool testing_ = false;
    QString test_state_ = QStringLiteral("idle");
    QString test_message_;
    quint64 test_generation_ = 0;
    QPointer<QNetworkReply> active_test_reply_;
    QPointer<QNetworkAccessManager> active_test_network_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_PROXY_VIEW_H
