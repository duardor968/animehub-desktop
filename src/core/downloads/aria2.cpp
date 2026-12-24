#include "aria2.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QTcpServer>

#include <algorithm>

namespace animehub::downloads {
namespace {

constexpr int kReadyAttempts = 100; // 10 s
constexpr qint64 kMaxRpcBody = 4 * 1024 * 1024;

QByteArray randomSecret() {
    QByteArray bytes(24, Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32*>(bytes.data()),
                                          bytes.size() / 4);
    return bytes.toHex();
}

quint16 freeLocalPort() {
    QTcpServer probe;
    probe.setProxy(QNetworkProxy::NoProxy);
    if (!probe.listen(QHostAddress::LocalHost, 0)) {
        return 0;
    }
    return probe.serverPort();
}

Aria2::Transfer::Status statusFrom(const QString& text) {
    using S = Aria2::Transfer::Status;
    if (text == u"active") {
        return S::Active;
    }
    if (text == u"waiting") {
        return S::Waiting;
    }
    if (text == u"paused") {
        return S::Paused;
    }
    if (text == u"error") {
        return S::Error;
    }
    if (text == u"complete") {
        return S::Complete;
    }
    if (text == u"removed") {
        return S::Removed;
    }
    return S::Unknown;
}

QString sanitizeOptionValue(const QString& value) {
    QString clean = value;
    clean.remove(QLatin1Char('\r'));
    clean.remove(QLatin1Char('\n'));
    return clean;
}

void stripProxyEnvironment(QProcessEnvironment& env) {
    static constexpr const char* kProxyVars[] = {
        "http_proxy", "https_proxy", "ftp_proxy", "all_proxy", "no_proxy",
        "HTTP_PROXY", "HTTPS_PROXY", "FTP_PROXY", "ALL_PROXY", "NO_PROXY",
    };
    for (const char* name : kProxyVars) {
        env.remove(QString::fromLatin1(name));
    }
}

} // namespace

Aria2::Aria2(QString executable, QByteArray user_agent, QObject* parent)
    : ITransferEngine(parent), executable_(std::move(executable)),
      user_agent_(std::move(user_agent)) {
    // JSON-RPC talks only to 127.0.0.1; never route loopback through a system or manual proxy.
    rpc_network_.setProxy(QNetworkProxy::NoProxy);
    platform::prepareHelperProcess(process_);
    process_.setProcessChannelMode(QProcess::MergedChannels);
    process_.setStandardOutputFile(QProcess::nullDevice());
    connect(&process_, &QProcess::started, this, [this] {
        if (stopping_) {
            return;
        }
        job_.assign(process_.processId());
        waitUntilReady(0);
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!stopping_ && error == QProcess::FailedToStart) {
            ready_ = false;
            starting_ = false;
            changing_limit_ = false;
            changing_proxy_ = false;
            config_dir_.reset();
            emit failed(QStringLiteral("aria2 could not start: %1").arg(process_.errorString()));
        }
    });
    connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
        starting_ = false;
        changing_limit_ = false;
        changing_proxy_ = false;
        config_dir_.reset();
        if (!stopping_) {
            ready_ = false;
            emit failed(QStringLiteral("aria2 stopped (exit code %1)").arg(code));
        }
    });
}

Aria2::Aria2(QNetworkAccessManager&, QString executable, QByteArray user_agent, QObject* parent)
    : Aria2(std::move(executable), std::move(user_agent), parent) {}

Aria2::~Aria2() {
    stopping_ = true;
    starting_ = false;
    ready_ = false;
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(500);
    }
}

QUrl Aria2::endpoint() const {
    QUrl url;
    url.setScheme(QStringLiteral("http"));
    url.setHost(QStringLiteral("127.0.0.1"));
    url.setPort(port_);
    url.setPath(QStringLiteral("/jsonrpc"));
    return url;
}

void Aria2::start() {
    if (process_.state() != QProcess::NotRunning || starting_) {
        return;
    }
    stopping_ = false;
    ready_ = false;
    starting_ = true;
    changing_limit_ = false;
    changing_proxy_ = false;
    if (proxy_config_.mode == network::ProxyMode::System) {
        lookUpProxy();
    } else {
        launch();
    }
}

void Aria2::launch() {
    applied_limit_ = speed_limit_;
    applied_proxy_ = pending_proxy_;
    proxy_dirty_ = false;
    port_ = freeLocalPort();
    secret_ = randomSecret();
    config_dir_ = std::make_unique<QTemporaryDir>();
    if (port_ == 0 || !config_dir_->isValid()) {
        starting_ = false;
        config_dir_.reset();
        emit failed(QStringLiteral("no local port or temporary folder for aria2"));
        return;
    }
    // Options go through a private file instead of the command line, so the RPC secret is not
    // visible in the process list; the file is deleted once aria2 has read it.
    const auto config_path = config_dir_->filePath(QStringLiteral("aria2.conf"));
    QFile config(config_path);
    if (!config.open(QIODevice::WriteOnly | QIODevice::Text)) {
        starting_ = false;
        config_dir_.reset();
        emit failed(QStringLiteral("cannot write the aria2 configuration"));
        return;
    }
    QStringList options = {
        QStringLiteral("enable-rpc=true"),
        QStringLiteral("rpc-listen-all=false"),
        QStringLiteral("rpc-listen-port=%1").arg(port_),
        QStringLiteral("rpc-secret=%1").arg(QString::fromLatin1(secret_)),
        QStringLiteral("rpc-max-request-size=4M"),
        QStringLiteral("stop-with-process=%1").arg(QCoreApplication::applicationPid()),
        QStringLiteral("max-concurrent-downloads=16"),
        QStringLiteral("max-overall-download-limit=%1").arg(applied_limit_),
        QStringLiteral("continue=true"),
        QStringLiteral("auto-file-renaming=false"),
        QStringLiteral("allow-overwrite=false"),
        QStringLiteral("file-allocation=none"),
        QStringLiteral("auto-save-interval=1"), // a crash or forced stop loses one second
        QStringLiteral("min-split-size=4M"),
        QStringLiteral("max-tries=5"),
        QStringLiteral("retry-wait=5"),
        QStringLiteral("connect-timeout=30"),
        QStringLiteral("timeout=60"),
        QStringLiteral("remote-time=false"),
        QStringLiteral("check-certificate=true"),
        QStringLiteral("console-log-level=warn"),
        QStringLiteral("summary-interval=0"),
        QStringLiteral("show-console-readout=false"),
        QStringLiteral("user-agent=%1").arg(QString::fromLatin1(user_agent_)),
    };
    if (!applied_proxy_.allProxy.isEmpty()) {
        options << QStringLiteral("all-proxy=%1").arg(sanitizeOptionValue(applied_proxy_.allProxy));
        if (!applied_proxy_.user.isEmpty()) {
            options << QStringLiteral("all-proxy-user=%1")
                           .arg(sanitizeOptionValue(applied_proxy_.user));
        }
        if (!applied_proxy_.password.isEmpty()) {
            options << QStringLiteral("all-proxy-passwd=%1")
                           .arg(sanitizeOptionValue(applied_proxy_.password));
        }
        if (!applied_proxy_.noProxy.isEmpty()) {
            options
                << QStringLiteral("no-proxy=%1").arg(sanitizeOptionValue(applied_proxy_.noProxy));
        }
    } else if (applied_proxy_.clear) {
        options << QStringLiteral("all-proxy=");
    }
    // Troubleshooting: ANIMEHUB_ARIA2_LOG=<file> keeps aria2's own log.
    if (const auto log = qEnvironmentVariable("ANIMEHUB_ARIA2_LOG"); !log.isEmpty()) {
        options << QStringLiteral("log=%1").arg(log) << QStringLiteral("log-level=info");
    }
    config.write(options.join(QLatin1Char('\n')).toUtf8());
    config.close();

    auto env = QProcessEnvironment::systemEnvironment();
    if (applied_proxy_.clear || !applied_proxy_.allProxy.isEmpty()) {
        stripProxyEnvironment(env);
    }
    process_.setProcessEnvironment(env);
    process_.setProgram(executable_);
    process_.setArguments({QStringLiteral("--conf-path=%1").arg(config_path)});
    process_.start();
}

void Aria2::waitUntilReady(int attempt) {
    const auto session = secret_;
    call(QStringLiteral("aria2.getVersion"), {}, this,
         [this, attempt, session](const std::expected<QJsonValue, QString>& result) {
             if (stopping_ || session != secret_) {
                 return;
             }
             if (result) {
                 starting_ = false;
                 ready_ = true;
                 config_dir_.reset();
                 applySpeedLimit(); // settings may have changed while aria2 was starting
                 applyProxy();
                 emit ready();
                 return;
             }
             if (process_.state() != QProcess::Running) {
                 starting_ = false;
                 return;
             }
             if (attempt >= kReadyAttempts) {
                 starting_ = false;
                 stopping_ = true;
                 config_dir_.reset();
                 process_.kill();
                 emit failed(QStringLiteral("aria2 did not answer: %1").arg(result.error()));
                 return;
             }
             QTimer::singleShot(100, this, [this, attempt, session] {
                 if (!stopping_ && session == secret_) {
                     waitUntilReady(attempt + 1);
                 }
             });
         });
}

void Aria2::setSpeedLimit(qint64 bytes_per_second) {
    speed_limit_ = std::max<qint64>(0, bytes_per_second);
    applySpeedLimit();
}

void Aria2::applySpeedLimit() {
    if (!ready_ || changing_limit_ || speed_limit_ == applied_limit_) {
        return;
    }
    changing_limit_ = true;
    const auto limit = speed_limit_;
    const QJsonObject options{
        {QStringLiteral("max-overall-download-limit"), QString::number(limit)}};
    call(QStringLiteral("aria2.changeGlobalOption"), {options}, this,
         [this, limit, session = secret_](const auto& result) {
             if (!ready_ || session != secret_) {
                 return;
             }
             changing_limit_ = false;
             if (result) {
                 applied_limit_ = limit;
             } else {
                 // A lost response can leave the engine at either value.
                 applied_limit_ = -1;
                 emit speedLimitFailed(result.error());
             }
             if (speed_limit_ != limit) {
                 applySpeedLimit();
             }
         });
}

void Aria2::setProxy(const network::ProxyConfig& config, const QString& password) {
    proxy_config_ = config;
    proxy_password_ = password;
    if (config.mode == network::ProxyMode::System) {
        // Stopped, it looks for it on starting.
        if (starting_ || ready_) {
            lookUpProxy();
        }
        return;
    }
    ++proxy_lookup_;
    useProxy({});
}

void Aria2::lookUpProxy() {
    platform::lookUpSystemProxy().then(
        this, [this, lookup = ++proxy_lookup_](const platform::SystemProxyInfo& system) {
            if (lookup == proxy_lookup_) {
                useProxy(system);
            }
        });
}

void Aria2::useProxy(const platform::SystemProxyInfo& system) {
    pending_proxy_ = network::resolveAria2Proxy(proxy_config_, proxy_password_, system);
    proxy_dirty_ = true;
    if (starting_ && process_.state() == QProcess::NotRunning) {
        launch(); // it was waiting for this
    } else {
        applyProxy();
    }
}

void Aria2::applyProxy() {
    if (!ready_ || changing_proxy_ || !proxy_dirty_) {
        return;
    }
    if (pending_proxy_ == applied_proxy_) {
        proxy_dirty_ = false;
        return;
    }
    changing_proxy_ = true;
    const auto target = pending_proxy_;
    QJsonObject options{
        {QStringLiteral("all-proxy"), sanitizeOptionValue(target.allProxy)},
        {QStringLiteral("all-proxy-user"),
         target.allProxy.isEmpty() ? QString() : sanitizeOptionValue(target.user)},
        {QStringLiteral("all-proxy-passwd"),
         target.allProxy.isEmpty() ? QString() : sanitizeOptionValue(target.password)},
    };
    if (!target.noProxy.isEmpty() || !applied_proxy_.noProxy.isEmpty()) {
        options.insert(QStringLiteral("no-proxy"),
                       target.allProxy.isEmpty() ? QString() : sanitizeOptionValue(target.noProxy));
    }
    call(QStringLiteral("aria2.changeGlobalOption"), {options}, this,
         [this, target, session = secret_](const auto& result) {
             if (!ready_ || session != secret_) {
                 return;
             }
             changing_proxy_ = false;
             if (result) {
                 applied_proxy_ = target;
                 proxy_dirty_ = (pending_proxy_ != applied_proxy_);
             } else {
                 proxy_dirty_ = true;
                 emit proxyFailed(result.error());
                 return;
             }
             if (proxy_dirty_) {
                 applyProxy();
             }
         });
}

void Aria2::call(const QString& method, QJsonArray params, QObject* context, Done done) {
    params.prepend(QStringLiteral("token:") + QString::fromLatin1(secret_));
    const QJsonObject body{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                           {QStringLiteral("id"), QString::number(++next_id_)},
                           {QStringLiteral("method"), method},
                           {QStringLiteral("params"), params}};
    QNetworkRequest request(endpoint());
    request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    request.setTransferTimeout(10'000);
    auto* reply = rpc_network_.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    connect(reply, &QNetworkReply::finished, context, [reply, done = std::move(done)] {
        const auto document = QJsonDocument::fromJson(reply->read(kMaxRpcBody));
        const auto object = document.object();
        if (object.contains(u"result")) {
            done(object.value(u"result"));
            return;
        }
        const auto error = object.value(u"error").toObject().value(u"message").toString();
        done(std::unexpected(error.isEmpty() ? reply->errorString() : error));
    });
}

void Aria2::add(const Request& request, QObject* context,
                std::function<void(const std::expected<QString, QString>&)> done) {
    const QJsonObject options{
        {QStringLiteral("dir"), request.directory},
        {QStringLiteral("out"), request.fileName},
        {QStringLiteral("max-connection-per-server"), QString::number(request.connections)},
        {QStringLiteral("split"), QString::number(request.connections)},
    };
    call(QStringLiteral("aria2.addUri"),
         {QJsonArray{request.url.toString(QUrl::FullyEncoded)}, options}, context,
         [done = std::move(done)](const std::expected<QJsonValue, QString>& result) {
             if (!result) {
                 done(std::unexpected(result.error()));
                 return;
             }
             done(result->toString());
         });
}

void Aria2::pause(const QString& gid) {
    call(QStringLiteral("aria2.forcePause"), {gid}, this, [](const auto&) {});
}

void Aria2::resume(const QString& gid) {
    call(QStringLiteral("aria2.unpause"), {gid}, this, [](const auto&) {});
}

void Aria2::remove(const QString& gid, QObject* context, std::function<void()> stopped) {
    // The callback runs only while its context lives.
    auto guarded = [context = QPointer<QObject>(context), stopped = std::move(stopped)] {
        if (stopped && context) {
            stopped();
        }
    };
    call(QStringLiteral("aria2.forceRemove"), {gid}, this,
         [this, gid, guarded = std::move(guarded)](const auto&) mutable {
             waitStopped(gid, 50, std::move(guarded));
         });
}

// aria2 stops a removed transfer on a later turn of its loop and only then closes its files.
void Aria2::waitStopped(const QString& gid, int attempts_left, std::function<void()> stopped) {
    status({gid}, this,
           [this, gid, attempts_left, stopped = std::move(stopped)](const auto& result) mutable {
               using S = Transfer::Status;
               const bool running =
                   result && !result->isEmpty() &&
                   (result->first().status == S::Active || result->first().status == S::Waiting ||
                    result->first().status == S::Paused);
               if (running && attempts_left > 0) {
                   QTimer::singleShot(100, this,
                                      [this, gid, attempts_left, stopped = std::move(stopped)] {
                                          waitStopped(gid, attempts_left - 1, stopped);
                                      });
                   return;
               }
               call(QStringLiteral("aria2.removeDownloadResult"), {gid}, this, [](const auto&) {});
               stopped();
           });
}

void Aria2::shutdown(std::function<void()> done, bool save_session) {
    const bool was_ready = ready_;
    stopping_ = true;
    starting_ = false;
    ready_ = false;
    changing_limit_ = false;
    changing_proxy_ = false;
    config_dir_.reset();
    if (process_.state() == QProcess::NotRunning) {
        done();
        return;
    }
    auto finished = std::make_shared<bool>(false);
    auto finish = [this, finished, save_session, was_ready, done = std::move(done)] {
        if (*finished) {
            return;
        }
        *finished = true;
        if (process_.state() != QProcess::NotRunning) {
            if (save_session && was_ready) {
                qWarning("aria2 did not exit in time; its last progress may not be saved");
            }
            process_.kill();
            process_.waitForFinished(500);
        }
        done();
    };
    connect(&process_, &QProcess::finished, this, finish, Qt::SingleShotConnection);
    if (!was_ready || !save_session) {
        // Idle or still starting: no resume control files need aria2's 3 s flush delay.
#ifdef Q_OS_WIN
        process_.kill();
#else
        process_.terminate();
#endif
        QTimer::singleShot(500, this, finish);
        return;
    }
    // forceShutdown writes the control files that let transfers resume; aria2 then waits three
    // seconds on purpose before exiting.
    call(QStringLiteral("aria2.forceShutdown"), {}, this, [](const auto&) {});
    QTimer::singleShot(6000, this, finish);
}

void Aria2::status(const QStringList& gids, QObject* context, StatusDone done) {
    if (gids.isEmpty()) {
        done(QList<Transfer>());
        return;
    }
    static const QJsonArray kKeys{
        QStringLiteral("gid"),           QStringLiteral("status"),
        QStringLiteral("totalLength"),   QStringLiteral("completedLength"),
        QStringLiteral("downloadSpeed"), QStringLiteral("errorCode"),
        QStringLiteral("errorMessage")};
    QJsonArray calls;
    const auto token = QStringLiteral("token:") + QString::fromLatin1(secret_);
    for (const auto& gid : gids) {
        calls.append(QJsonObject{{QStringLiteral("methodName"), QStringLiteral("aria2.tellStatus")},
                                 {QStringLiteral("params"), QJsonArray{token, gid, kKeys}}});
    }
    // system.multicall takes no token of its own: each call carries it. (`QJsonArray{calls}`
    // would copy `calls` instead of nesting it.)
    QJsonArray params;
    params.append(calls);
    const QJsonObject body{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                           {QStringLiteral("id"), QString::number(++next_id_)},
                           {QStringLiteral("method"), QStringLiteral("system.multicall")},
                           {QStringLiteral("params"), params}};
    QNetworkRequest request(endpoint());
    request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    request.setTransferTimeout(10'000);
    auto* reply = rpc_network_.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    connect(reply, &QNetworkReply::finished, context, [reply, gids, done = std::move(done)] {
        const auto object = QJsonDocument::fromJson(reply->read(kMaxRpcBody)).object();
        if (reply->error() != QNetworkReply::NoError || !object.value(u"result").isArray()) {
            done(std::unexpected(reply->errorString()));
            return;
        }
        const auto results = object.value(u"result").toArray();
        QList<Transfer> transfers;
        for (qsizetype index = 0; index < gids.size(); ++index) {
            Transfer transfer;
            transfer.gid = gids[index];
            const auto entry = results.at(index);
            if (entry.isArray()) {
                const auto fields = entry.toArray().first().toObject();
                transfer.status = statusFrom(fields.value(u"status").toString());
                transfer.totalBytes = fields.value(u"totalLength").toString().toLongLong();
                transfer.completedBytes = fields.value(u"completedLength").toString().toLongLong();
                transfer.bytesPerSecond = fields.value(u"downloadSpeed").toString().toLongLong();
                transfer.errorCode = fields.value(u"errorCode").toString().toInt();
                transfer.errorMessage = fields.value(u"errorMessage").toString();
            } else {
                // "GID not found": aria2 restarted or the transfer was purged.
                transfer.status = Transfer::Status::Removed;
            }
            transfers.append(transfer);
        }
        done(transfers);
    });
}

} // namespace animehub::downloads
