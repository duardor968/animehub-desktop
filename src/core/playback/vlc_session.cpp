#include "vlc_session.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QUrl>
#include <QUuid>

#include <utility>

namespace animehub::playback {
namespace {

using namespace std::chrono_literals;

constexpr auto kAskInterval = 1s;
constexpr auto kKnockInterval = 300ms;
constexpr auto kAnswerTimeout = 3s;
// The first run of a VLC builds its plugin cache before opening its interface.
constexpr qint64 kPatienceMs = 60'000;

// The files of VLC's playlist, a tree of folders and entries.
void collectFiles(const QJsonObject& node, QHash<int, QString>& files) {
    if (node.value(u"type").toString() == u"leaf") {
        const QUrl url(node.value(u"uri").toString());
        if (url.isLocalFile()) {
            files.insert(node.value(u"id").toVariant().toInt(), url.toLocalFile());
        }
    }
    for (const auto& child : node.value(u"children").toArray()) {
        collectFiles(child.toObject(), files);
    }
}

} // namespace

VlcInterface VlcInterface::create() {
    // A port nobody has now. If something takes it before VLC does, the password tells them
    // apart: that VLC plays, unfollowed.
    QTcpServer probe;
    probe.setProxy(QNetworkProxy::NoProxy);
    probe.listen(QHostAddress::LocalHost, 0);
    return {.port = probe.serverPort(),
            .password = QUuid::createUuid().toString(QUuid::Id128) +
                        QUuid::createUuid().toString(QUuid::Id128)};
}

CommandLine vlcCommandLine(const QString& program, const QList<PlaylistItem>& items,
                           const VlcInterface& control) {
    CommandLine line(program, {QStringLiteral("--no-one-instance"), QStringLiteral("--no-random"),
                               QStringLiteral("--no-repeat"), QStringLiteral("--extraintf=http"),
                               QStringLiteral("--http-host=127.0.0.1"),
                               QStringLiteral("--http-port=") + QString::number(control.port),
                               QStringLiteral("--http-password=") + control.password});
    for (const auto& item : items) {
        // An option after a file, with ":", is that file's alone.
        QStringList file{item.filePath, QStringLiteral(":meta-title=") + item.title};
        if (item.startMs > 0) {
            file << QStringLiteral(":start-time=") +
                        QString::number(static_cast<double>(item.startMs) / 1000.0, 'f', 1);
        }
        if (!line.addFile(file)) {
            break;
        }
    }
    return line;
}

VlcSession::VlcSession(library::LibraryRepository& library, const PlayRequest& request,
                       QList<PlaylistItem> items, qsizetype listed, VlcInterface control,
                       QObject* parent)
    : PlaybackSession(library, request, std::move(items), parent), control_(std::move(control)),
      listed_(listed) {
    network_.setProxy(QNetworkProxy::NoProxy);
    waiting_.start();
    connect(&timer_, &QTimer::timeout, this, &VlcSession::ask);
    timer_.start(kKnockInterval);
}

// One listed by HTTP has no minute of its own.
void VlcSession::seek(qint64 ms) {
    if (!busy_) {
        get(QStringLiteral("status"),
            QStringLiteral("command=seek&val=") + QString::number(ms / 1000),
            [](const QJsonObject&) {});
    }
}

void VlcSession::stopFollowing() {
    timer_.stop();
}

void VlcSession::closePlayer() {
    closing_ = true;
    if (connected_) {
        // Its "Quit" key. Not behind the request in flight: that one's answer changes nothing.
        busy_ = false;
        get(QStringLiteral("status"), QStringLiteral("command=key&val=quit"),
            [](const QJsonObject&) {});
    }
}

void VlcSession::ask() {
    if (busy_) {
        return;
    }
    if (closing_ && connected_) {
        closePlayer(); // again: one that is still opening loses the key
        return;
    }
    get(QStringLiteral("status"), {}, [this](const QJsonObject& status) { answered(status); });
}

void VlcSession::get(const QString& resource, const QString& query, Handler handler) {
    QUrl url;
    url.setScheme(QStringLiteral("http"));
    url.setHost(QStringLiteral("127.0.0.1"));
    url.setPort(control_.port);
    url.setPath(QStringLiteral("/requests/%1.json").arg(resource));
    url.setQuery(query, QUrl::StrictMode);
    QNetworkRequest request(url);
    request.setRawHeader("Authorization",
                         "Basic " + (u':' + control_.password).toUtf8().toBase64());
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(kAnswerTimeout);
    busy_ = true;
    auto* reply = network_.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, handler = std::move(handler)] {
        reply->deleteLater();
        busy_ = false;
        if (!timer_.isActive()) {
            return; // over
        }
        const auto answer = reply->error() == QNetworkReply::NoError
                                ? QJsonDocument::fromJson(reply->readAll())
                                : QJsonDocument();
        if (!answer.isObject()) {
            failed(*reply);
        } else {
            handler(answer.object());
        }
    });
}

void VlcSession::failed(QNetworkReply& reply) {
    const auto error = reply.error();
    if (connected_) {
        // Closed; one that only answers late (a disc waking up, a suspended computer) is not.
        if (error == QNetworkReply::ConnectionRefusedError ||
            error == QNetworkReply::RemoteHostClosedError) {
            timer_.stop();
            emit gone();
        }
        return;
    }
    // Whatever answers there with something else is not the VLC AnimeHub started. Its own says
    // "not found" for a moment: it opens the port before it has the pages.
    const bool somebody_else =
        reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid() &&
        error != QNetworkReply::OperationCanceledError &&
        error != QNetworkReply::ContentNotFoundError;
    if (somebody_else || waiting_.hasExpired(kPatienceMs)) {
        qWarning("playback: VLC cannot be followed: %s", qPrintable(reply.errorString()));
        timer_.stop();
        emit unreachable();
    }
}

void VlcSession::answered(const QJsonObject& status) {
    if (!connected_) {
        connected_ = true;
        if (closing_) {
            closePlayer();
            return;
        }
        timer_.start(kAskInterval);
    }
    followStatus(status);
    if (!busy_) {
        enqueueRest();
    }
}

void VlcSession::enqueueRest() {
    if (listed_ >= items().size() || !following()) {
        return;
    }
    const auto& item = items().at(listed_);
    const auto file = QUrl::fromLocalFile(item.filePath).toEncoded();
    get(QStringLiteral("status"),
        QStringLiteral("command=in_enqueue&input=") +
            QString::fromLatin1(file.toPercentEncoding()) + QStringLiteral("&name=") +
            QString::fromLatin1(QUrl::toPercentEncoding(item.title)),
        [this](const QJsonObject&) {
            ++listed_;
            enqueueRest();
        });
}

void VlcSession::followStatus(const QJsonObject& status) {
    const auto state = status.value(u"state").toString();
    if (!following()) {
        return;
    }
    if (state != u"playing" && state != u"paused") {
        nothingPlaying(); // stopped, or between two files: what was seen last stands
        return;
    }
    const int id = status.value(u"currentplid").toInt(-1);
    if (const auto file = files_.constFind(id); file != files_.cend()) {
        applyStatus(status, *file);
        return;
    }
    get(QStringLiteral("playlist"), {}, [this, status, id](const QJsonObject& playlist) {
        collectFiles(playlist, files_);
        // Without its entry, the name VLC shows.
        const auto name = status.value(u"information")
                              .toObject()
                              .value(u"category")
                              .toObject()
                              .value(u"meta")
                              .toObject()
                              .value(u"filename")
                              .toString();
        if (!files_.contains(id) && !name.isEmpty()) {
            files_.insert(id, name);
        }
        applyStatus(status, files_.value(id));
    });
}

void VlcSession::applyStatus(const QJsonObject& status, const QString& file) {
    const auto length = status.value(u"length").toInteger();
    if (length <= 0 || file.isEmpty()) {
        return; // still opening
    }
    playing(file);
    setPaused(status.value(u"state").toString() == u"paused");
    setDuration(length * 1000);
    setPosition(status.value(u"time").toInteger() * 1000);
}

} // namespace animehub::playback
