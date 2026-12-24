#include "proxy_view.h"

#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

#include <algorithm>

namespace animehub::app {
namespace {

const auto kModeKey = QStringLiteral("mode");
const auto kProtocolKey = QStringLiteral("protocol");
const auto kHostKey = QStringLiteral("host");
const auto kPortKey = QStringLiteral("port");
const auto kAuthEnabledKey = QStringLiteral("authEnabled");
const auto kUsernameKey = QStringLiteral("username");

const auto kDefaultApiBase = QStringLiteral("https://animehub-api.duardo.dev/api/v1/");
constexpr int kDefaultPort = 8080;
constexpr int kMinPort = 1;
constexpr int kMaxPort = 65535;
constexpr int kMinTimeoutMs = 100;

network::ProxyMode toCoreMode(ProxyView::Mode mode) {
    switch (mode) {
    case ProxyView::Mode::None:
        return network::ProxyMode::None;
    case ProxyView::Mode::System:
        return network::ProxyMode::System;
    case ProxyView::Mode::Manual:
        return network::ProxyMode::Manual;
    }
    return network::ProxyMode::System;
}

ProxyView::Mode fromCoreMode(network::ProxyMode mode) {
    switch (mode) {
    case network::ProxyMode::None:
        return ProxyView::Mode::None;
    case network::ProxyMode::System:
        return ProxyView::Mode::System;
    case network::ProxyMode::Manual:
        return ProxyView::Mode::Manual;
    }
    return ProxyView::Mode::System;
}

network::ProxyProtocol toCoreProtocol(ProxyView::Protocol protocol) {
    switch (protocol) {
    case ProxyView::Protocol::Http:
        return network::ProxyProtocol::Http;
    case ProxyView::Protocol::Socks5:
        return network::ProxyProtocol::Socks5;
    }
    return network::ProxyProtocol::Http;
}

ProxyView::Protocol fromCoreProtocol(network::ProxyProtocol protocol) {
    switch (protocol) {
    case network::ProxyProtocol::Http:
        return ProxyView::Protocol::Http;
    case network::ProxyProtocol::Socks5:
        return ProxyView::Protocol::Socks5;
    }
    return ProxyView::Protocol::Http;
}

QString serializeMode(network::ProxyMode mode) {
    switch (mode) {
    case network::ProxyMode::None:
        return QStringLiteral("none");
    case network::ProxyMode::System:
        return QStringLiteral("system");
    case network::ProxyMode::Manual:
        return QStringLiteral("manual");
    }
    return QStringLiteral("system");
}

network::ProxyMode parseMode(const QString& raw) {
    const auto lower = raw.trimmed().toLower();
    if (lower == u"none") {
        return network::ProxyMode::None;
    }
    if (lower == u"manual") {
        return network::ProxyMode::Manual;
    }
    return network::ProxyMode::System;
}

QString serializeProtocol(network::ProxyProtocol protocol) {
    switch (protocol) {
    case network::ProxyProtocol::Http:
        return QStringLiteral("http");
    case network::ProxyProtocol::Socks5:
        return QStringLiteral("socks5");
    }
    return QStringLiteral("http");
}

network::ProxyProtocol parseProtocol(const QString& raw) {
    return raw.trimmed().toLower() == u"socks5" ? network::ProxyProtocol::Socks5
                                                : network::ProxyProtocol::Http;
}

QString classifyProbeError(QNetworkReply::NetworkError error, int http_status,
                           network::ProxyMode mode) {
    if (error == QNetworkReply::ProxyAuthenticationRequiredError || http_status == 407) {
        return QStringLiteral("Error de autenticación del proxy (HTTP 407)");
    }
    switch (error) {
    case QNetworkReply::ProxyConnectionRefusedError:
        return QStringLiteral("No se pudo conectar con el proxy (conexión rechazada)");
    case QNetworkReply::ProxyConnectionClosedError:
        return QStringLiteral("El proxy cerró la conexión inesperadamente");
    case QNetworkReply::ProxyNotFoundError:
        return QStringLiteral("No se encontró el servidor proxy");
    case QNetworkReply::ProxyTimeoutError:
        return QStringLiteral("El proxy no respondió a tiempo");
    case QNetworkReply::TimeoutError:
    case QNetworkReply::OperationCanceledError:
        return QStringLiteral("Tiempo de espera agotado al probar la conexión");
    case QNetworkReply::SslHandshakeFailedError:
        return QStringLiteral("Error de certificado TLS al conectar con el servidor");
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::RemoteHostClosedError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::TemporaryNetworkFailureError:
        return mode == network::ProxyMode::Manual
                   ? QStringLiteral("No se pudo conectar a través del proxy")
                   : QStringLiteral("No se pudo conectar con el servidor de AnimeHub");
    default:
        break;
    }
    if (http_status > 0) {
        return QStringLiteral("Respuesta inesperada del servidor (HTTP %1)").arg(http_status);
    }
    return mode == network::ProxyMode::Manual
               ? QStringLiteral("No se pudo conectar con el proxy")
               : QStringLiteral("No se pudo completar la prueba de conexión");
}

} // namespace

ProxyView::ProxyView(AppSettings& settings, QString data_dir, bool isolated, QUrl api_base_url,
                     Dependencies deps, QObject* parent, const QString& account)
    : QObject(parent),
      credential_target_(account.isEmpty() ? network::proxyCredentialTarget(data_dir, isolated)
                                           : QStringLiteral("AnimeHub/Proxy/") + account),
      probe_url_(buildProbeUrl(api_base_url)), deps_(std::move(deps)), settings_(settings) {
    if (!deps_.storeCredential) {
        deps_.storeCredential = [](const QString& target, const platform::Credential& credential) {
            return platform::storeCredential(target, credential);
        };
    }
    if (!deps_.readCredential) {
        deps_.readCredential = [](const QString& target) {
            return platform::readCredential(target);
        };
    }
    if (!deps_.removeCredential) {
        deps_.removeCredential = [](const QString& target) { platform::removeCredential(target); };
    }
    if (!deps_.resolveSystemProxy) {
        deps_.resolveSystemProxy = [](const QUrl& target_url) {
            return platform::resolveSystemProxy(target_url);
        };
    }

    load();
    updateAria2Socks5Warning();
    refreshSystemProxy();
}

ProxyView::~ProxyView() {
    cancelActiveTest();
}

ProxyView::Mode ProxyView::mode() const {
    return fromCoreMode(config_.mode);
}

ProxyView::Protocol ProxyView::protocol() const {
    return fromCoreProtocol(config_.protocol);
}

bool ProxyView::hasSavedManualConfig() const {
    network::ProxyConfig candidate = config_;
    candidate.mode = network::ProxyMode::Manual;
    return network::validateProxyConfig(candidate).has_value();
}

QString ProxyView::systemProxySummary() const {
    if (!system_proxy_) {
        return QStringLiteral("Buscando…");
    }
    if (systemProxyActive()) {
        return system_proxy_->displaySummary;
    }
    return QStringLiteral("Sin proxy configurado en el sistema");
}

bool ProxyView::systemProxyActive() const {
    return system_proxy_ && system_proxy_->active &&
           !system_proxy_->displaySummary.trimmed().isEmpty();
}

void ProxyView::setProbeUrl(const QUrl& url) {
    if (!url.isValid() || url.host().isEmpty()) {
        return;
    }
    probe_url_ = url;
}

void ProxyView::setTestTimeoutMs(int timeout_ms) {
    test_timeout_ms_ = std::max(kMinTimeoutMs, timeout_ms);
}

void ProxyView::setMode(Mode mode) {
    const auto next_mode = toCoreMode(mode);
    if (config_.mode == next_mode) {
        return;
    }
    cancelActiveTest();
    resetTestState();
    setValidationError({});

    config_.mode = next_mode;
    persistNonSecretSettings();
    updateAria2Socks5Warning();

    emit configChanged();
    emit proxyApplied(currentConfig(), currentPassword());
}

bool ProxyView::saveManual(Protocol protocol, const QString& host, int port, bool authEnabled,
                           const QString& username, const QString& password,
                           bool keepExistingPassword) {
    network::ProxyConfig candidate;
    candidate.mode = network::ProxyMode::Manual;
    candidate.protocol = toCoreProtocol(protocol);
    candidate.host = host.trimmed();
    candidate.port = port;
    candidate.authEnabled = authEnabled;
    candidate.username = authEnabled ? username.trimmed() : QString();

    if (const auto valid = network::validateProxyConfig(candidate); !valid) {
        setValidationError(translateValidationError(valid.error()));
        return false;
    }

    QString next_password;
    bool next_has_stored = false;
    if (!candidate.authEnabled) {
        deps_.removeCredential(credential_target_);
    } else if (!password.isEmpty()) {
        const platform::Credential cred{.user = candidate.username, .secret = password.toUtf8()};
        if (!deps_.storeCredential(credential_target_, cred)) {
            setValidationError(QStringLiteral(
                "No se pudo guardar la contraseña en el almacén de credenciales del sistema."));
            return false;
        }
        next_password = password;
        next_has_stored = true;
    } else if (keepExistingPassword && has_stored_password_) {
        next_password = password_;
        next_has_stored = true;
        if (candidate.username != config_.username) {
            const platform::Credential cred{.user = candidate.username,
                                            .secret = next_password.toUtf8()};
            if (!deps_.storeCredential(credential_target_, cred)) {
                setValidationError(QStringLiteral(
                    "No se pudo actualizar la credencial en el almacén del sistema."));
                return false;
            }
        }
    } else {
        deps_.removeCredential(credential_target_);
    }

    cancelActiveTest();
    resetTestState();
    setValidationError({});

    config_ = std::move(candidate);
    password_ = std::move(next_password);
    has_stored_password_ = next_has_stored;
    persistNonSecretSettings();
    updateAria2Socks5Warning();

    emit configChanged();
    emit proxyApplied(currentConfig(), currentPassword());
    return true;
}

void ProxyView::refreshSystemProxy() {
    platform::lookUpSystemProxy(probe_url_, deps_.resolveSystemProxy)
        .then(this,
              [this, lookup = ++system_proxy_lookup_](const platform::SystemProxyInfo& resolved) {
                  if (lookup != system_proxy_lookup_ || resolved == system_proxy_) {
                      return;
                  }
                  // The first answer is the proxy everything already goes through.
                  const bool changed = system_proxy_.has_value();
                  system_proxy_ = resolved;
                  updateAria2Socks5Warning();
                  emit systemProxyChanged();
                  if (changed && config_.mode == network::ProxyMode::System) {
                      emit proxyApplied(currentConfig(), currentPassword());
                  }
              });
}

void ProxyView::testConnection() {
    if (config_.mode == network::ProxyMode::Manual) {
        if (const auto valid = network::validateProxyConfig(config_); !valid) {
            cancelActiveTest();
            resetTestState();
            setValidationError(translateValidationError(valid.error()));
            return;
        }
    }
    setValidationError({});
    startProbe(config_, currentPassword());
}

void ProxyView::testManualConnection(Protocol protocol, const QString& host, int port,
                                     bool authEnabled, const QString& username,
                                     const QString& password, bool keepExistingPassword) {
    network::ProxyConfig candidate;
    candidate.mode = network::ProxyMode::Manual;
    candidate.protocol = toCoreProtocol(protocol);
    candidate.host = host.trimmed();
    candidate.port = port;
    candidate.authEnabled = authEnabled;
    candidate.username = authEnabled ? username.trimmed() : QString();

    if (const auto valid = network::validateProxyConfig(candidate); !valid) {
        cancelActiveTest();
        resetTestState();
        setValidationError(translateValidationError(valid.error()));
        return;
    }

    QString effective_password;
    if (candidate.authEnabled) {
        if (!password.isEmpty()) {
            effective_password = password;
        } else if (keepExistingPassword && has_stored_password_) {
            effective_password = password_;
        }
    }

    setValidationError({});
    startProbe(candidate, effective_password);
}

void ProxyView::clearFeedback() {
    setValidationError({});
    if (!testing_) {
        resetTestState();
    }
}

void ProxyView::load() {
    config_.mode = parseMode(settings_.proxyValue(kModeKey, QStringLiteral("system")).toString());
    config_.protocol =
        parseProtocol(settings_.proxyValue(kProtocolKey, QStringLiteral("http")).toString());
    config_.host = settings_.proxyValue(kHostKey).toString().trimmed();
    bool port_ok = false;
    const int stored_port = settings_.proxyValue(kPortKey, kDefaultPort).toInt(&port_ok);
    config_.port = (port_ok && stored_port >= kMinPort && stored_port <= kMaxPort) ? stored_port
                                                                                   : kDefaultPort;
    config_.authEnabled = settings_.proxyValue(kAuthEnabledKey, false).toBool();
    config_.username = settings_.proxyValue(kUsernameKey).toString().trimmed();

    password_.clear();
    has_stored_password_ = false;
    if (config_.authEnabled) {
        if (const auto cred = deps_.readCredential(credential_target_);
            cred && !cred->secret.isEmpty()) {
            password_ = QString::fromUtf8(cred->secret);
            has_stored_password_ = true;
            if (config_.username.isEmpty() && !cred->user.trimmed().isEmpty()) {
                config_.username = cred->user.trimmed();
            }
        }
    }
}

void ProxyView::persistNonSecretSettings() {
    settings_.setProxyValues({{kModeKey, serializeMode(config_.mode)},
                              {kProtocolKey, serializeProtocol(config_.protocol)},
                              {kHostKey, config_.host},
                              {kPortKey, config_.port},
                              {kAuthEnabledKey, config_.authEnabled},
                              {kUsernameKey, config_.username}});
}

void ProxyView::updateAria2Socks5Warning() {
    bool next = false;
    if (config_.mode == network::ProxyMode::Manual) {
        next = config_.protocol == network::ProxyProtocol::Socks5;
    } else if (config_.mode == network::ProxyMode::System) {
        next = network::resolveAria2Proxy(config_, currentPassword(),
                                          system_proxy_.value_or(platform::SystemProxyInfo{}))
                   .aria2UnsupportedSocks5;
    }
    if (next != aria2_socks5_warning_) {
        aria2_socks5_warning_ = next;
        emit aria2Socks5WarningChanged();
    }
}

void ProxyView::setValidationError(const QString& message) {
    if (validation_error_ == message) {
        return;
    }
    validation_error_ = message;
    emit validationErrorChanged();
}

void ProxyView::resetTestState() {
    if (!testing_ && test_state_ == u"idle" && test_message_.isEmpty()) {
        return;
    }
    testing_ = false;
    test_state_ = QStringLiteral("idle");
    test_message_.clear();
    emit testStateChanged();
}

void ProxyView::cancelActiveTest() {
    ++test_generation_;
    auto reply = active_test_reply_;
    auto manager = active_test_network_;
    active_test_reply_.clear();
    active_test_network_.clear();
    if (reply) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (manager) {
        manager->deleteLater();
    }
}

void ProxyView::startProbe(const network::ProxyConfig& config, const QString& password) {
    cancelActiveTest();
    const quint64 generation = test_generation_;

    auto* manager = new QNetworkAccessManager(this);
    network::applyProxy(*manager, config, password);

    QNetworkRequest request(probe_url_);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                         QNetworkRequest::AlwaysNetwork);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("AnimeHub-Desktop"));
    request.setTransferTimeout(test_timeout_ms_);

    testing_ = true;
    test_state_ = QStringLiteral("idle");
    test_message_.clear();
    emit testStateChanged();

    QElapsedTimer timer;
    timer.start();

    auto* reply = manager->get(request);
    active_test_network_ = manager;
    active_test_reply_ = reply;

    connect(reply, &QNetworkReply::finished, this,
            [this, generation, reply, manager, timer, mode = config.mode]() {
                reply->deleteLater();
                manager->deleteLater();
                if (generation != test_generation_) {
                    return;
                }
                active_test_reply_.clear();
                active_test_network_.clear();

                const auto err = reply->error();
                const int http_status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const qint64 elapsed_ms = std::max<qint64>(0, timer.elapsed());

                testing_ = false;
                if (err == QNetworkReply::NoError &&
                    (http_status == 0 || (http_status >= 200 && http_status < 400))) {
                    test_state_ = QStringLiteral("ok");
                    test_message_ = QStringLiteral("Conectado · %1 ms").arg(elapsed_ms);
                } else {
                    test_state_ = QStringLiteral("error");
                    test_message_ = classifyProbeError(err, http_status, mode);
                }
                emit testStateChanged();
            });
}

QUrl ProxyView::buildProbeUrl(const QUrl& api_base_url) {
    QUrl base = api_base_url.isValid() && !api_base_url.host().isEmpty() ? api_base_url
                                                                         : QUrl(kDefaultApiBase);
    QString path = base.path();
    if (path.endsWith(u"/health/ready")) {
        return base;
    }
    if (!path.endsWith(QLatin1Char('/'))) {
        path += QLatin1Char('/');
    }
    base.setPath(path);
    return base.resolved(QUrl(QStringLiteral("health/ready")));
}

QString ProxyView::translateValidationError(const QString& raw) {
    if (raw.contains(u"host cannot be empty")) {
        return QStringLiteral("Introduce la dirección del servidor proxy.");
    }
    if (raw.contains(u"must not include a port")) {
        return QStringLiteral("Escribe el puerto en su campo, sin incluirlo en el servidor.");
    }
    if (raw.contains(u"bracketed proxy host")) {
        return QStringLiteral("La dirección entre corchetes debe ser una IPv6 válida.");
    }
    if (raw.contains(u"host contains invalid") || raw.contains(u"not a valid hostname")) {
        return QStringLiteral("La dirección del servidor proxy no es válida.");
    }
    if (raw.contains(u"port must be between")) {
        return QStringLiteral("El puerto debe estar entre 1 y 65535.");
    }
    if (raw.contains(u"username cannot be empty")) {
        return QStringLiteral("Introduce un usuario para la autenticación del proxy.");
    }
    if (raw.contains(u"username contains invalid")) {
        return QStringLiteral("El usuario contiene caracteres no válidos.");
    }
    return QStringLiteral("Revisa los datos del proxy manual.");
}

} // namespace animehub::app
