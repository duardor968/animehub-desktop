#include "jdownloader.h"

#include "util/file_names.h"
#include <QDirIterator>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QTimer>

namespace animehub::downloads::jd {
namespace {

void deferFailure(QObject* context, myjd::Client::Callback<QJsonValue> done,
                  myjd::Failure failure) {
    auto invoke = [done = std::move(done), failure] { done(std::unexpected(failure)); };
    if (context) {
        QTimer::singleShot(0, context, std::move(invoke));
    } else {
        QTimer::singleShot(0, std::move(invoke));
    }
}

} // namespace

bool isLocalEndpoint(const QUrl& endpoint) {
    return endpoint.isValid() && endpoint.scheme() == u"http" &&
           QHostAddress(endpoint.host()).isLoopback() && endpoint.userInfo().isEmpty() &&
           !endpoint.hasQuery() && !endpoint.hasFragment() &&
           (endpoint.path().isEmpty() || endpoint.path() == u"/");
}

QJsonArray ids(const QList<qint64>& values) {
    QJsonArray result;
    for (const auto id : values)
        if (id > 0)
            result.append(id);
    return result;
}

void request(QNetworkAccessManager& network, myjd::Client* cloud, DownloadEngine engine,
             const QString& endpoint_text, const QString& device, const QString& path,
             const QJsonArray& params, QObject* context, myjd::Client::Callback<QJsonValue> done) {
    if (engine == DownloadEngine::JDownloaderCloud) {
        if (!cloud) {
            deferFailure(context, std::move(done), myjd::Failure::WrongCredentials);
            return;
        }
        cloud->request(device, path, params, context, std::move(done));
        return;
    }
    QUrl endpoint(endpoint_text);
    if (engine != DownloadEngine::JDownloaderLocal || !isLocalEndpoint(endpoint)) {
        deferFailure(context, std::move(done), myjd::Failure::Protocol);
        return;
    }
    QByteArray query;
    for (const auto& parameter : params) {
        auto json = QJsonDocument(QJsonArray{parameter}).toJson(QJsonDocument::Compact);
        if (!query.isEmpty())
            query += '&';
        query += QUrl::toPercentEncoding(QString::fromUtf8(json.mid(1, json.size() - 2)));
    }
    endpoint.setPath(path);
    endpoint.setQuery(QString::fromLatin1(query), QUrl::StrictMode);
    QNetworkRequest request(endpoint);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(15000);
    auto* reply = network.get(request);
    QObject::connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, done = std::move(done)] {
        // Nothing listens: JDownloader is closed or its local API is off, so nothing reached it.
        if (reply->error() == QNetworkReply::ConnectionRefusedError) {
            done(std::unexpected(myjd::Failure::DeviceOffline));
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0) {
            done(std::unexpected(myjd::Failure::Network));
            return;
        }
        if (status == 429 || status == 503) {
            done(std::unexpected(myjd::Failure::Busy));
            return;
        }
        if (status != 200) {
            done(std::unexpected(myjd::Failure::Protocol));
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            done(std::unexpected(myjd::Failure::Network));
            return;
        }
        const auto object = QJsonDocument::fromJson(reply->read(4 * 1024 * 1024)).object();
        if (!object.contains(u"data")) {
            done(std::unexpected(myjd::Failure::Protocol));
            return;
        }
        done(object.value(u"data"));
    });
}

void request(QNetworkAccessManager& network, myjd::Client* cloud, const Task& task,
             const QString& path, const QJsonArray& params, QObject* context,
             myjd::Client::Callback<QJsonValue> done) {
    request(network, cloud, task.engine, task.engineEndpoint, task.engineDevice, path, params,
            context, std::move(done));
}

QStringList verifiedMedia(const QString& directory) {
    const auto root = QFileInfo(directory).canonicalFilePath();
    const auto real_root = util::realPath(directory);
    if (root.isEmpty() || real_root.isEmpty())
        return {};
    QStringList result;
    QDirIterator it(root, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const auto info = it.fileInfo();
        const auto canonical = info.canonicalFilePath();
        if (info.size() <= 0 || !info.isReadable() ||
            !util::isInside(util::realPath(it.filePath()), real_root)) // a link out of it
            continue;
        const auto suffix = info.suffix().toLower();
        if (suffix == u"mkv" || suffix == u"mp4" || suffix == u"avi" || suffix == u"webm" ||
            suffix == u"m4v" || suffix == u"ts")
            result.append(canonical);
    }
    result.sort();
    return result;
}
} // namespace animehub::downloads::jd
