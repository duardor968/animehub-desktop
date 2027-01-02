#ifndef ANIMEHUB_TESTS_DOWNLOAD_TEST_SUPPORT_H
#define ANIMEHUB_TESTS_DOWNLOAD_TEST_SUPPORT_H

#include "downloads/download_manager.h"
#include "fake_transfer_engine.h"
#include "http_test_server.h"
#include "patient.h"
#include "util/file_names.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QSemaphore>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrlQuery>
#include <QWaitCondition>
#include <QtEndian>

#include <list>
#include <memory>

namespace animehub::testing {

inline constexpr int kDownloadTestTimeout = 10'000;
inline const auto kFrieren = QStringLiteral("sousou-no-frieren");
inline const auto kBebop = QStringLiteral("cowboy-bebop");
inline const auto kDandadan = QStringLiteral("dandadan");

using Episode = std::pair<QString, double>;

inline QJsonObject megaVectors() {
    static const QJsonObject cached = [] {
        QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/mega/vectors.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            qFatal("missing MEGA vectors");
        }
        return QJsonDocument::fromJson(file.readAll()).object();
    }();
    return cached;
}

inline QByteArray megaPlaintext() {
    static const QByteArray cached = [] {
        QByteArray plain(megaVectors().value(u"size").toInteger(), Qt::Uninitialized);
        for (qsizetype i = 0; i < plain.size(); ++i) {
            plain[i] = static_cast<char>((i * 31 + 7) & 0xff);
        }
        return plain;
    }();
    return cached;
}

inline QByteArray megaEncrypted() {
    static const QByteArray cached = [] {
        auto data = megaPlaintext();
        const auto link =
            downloads::mega::parseFileLink(QUrl(QStringLiteral("https://mega.nz/file/STRBjZya#") +
                                                megaVectors().value(u"linkKey").toString()));
        const platform::Aes128 aes(link->key);
        downloads::mega::applyKeystream(
            {reinterpret_cast<std::uint8_t*>(data.data()), static_cast<std::size_t>(data.size())},
            0, aes, link->nonce);
        return data;
    }();
    return cached;
}

inline QString megaUrl() {
    return QStringLiteral("https://mega.nz/file/STRBjZya#") +
           megaVectors().value(u"linkKey").toString();
}

inline QString transferUrl() {
    return QStringLiteral("https://transfer.it/t/HJGrbGh1nZzI");
}

inline QString sha256File(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&file);
    return QString::fromLatin1(hash.result().toHex());
}

inline QByteArray resolution(const QList<std::pair<const char*, QString>>& links) {
    QJsonArray array;
    for (const auto& [provider, url] : links) {
        array.append(QJsonObject{{QStringLiteral("provider"), QLatin1StringView(provider)},
                                 {QStringLiteral("url"), url}});
    }
    const QJsonObject episode{{QStringLiteral("episodeNumber"), 1},
                              {QStringLiteral("audio"), QStringLiteral("SUB")},
                              {QStringLiteral("errorCode"), QJsonValue::Null},
                              {QStringLiteral("links"), array}};
    const QJsonObject root{
        {QStringLiteral("data"),
         QJsonObject{{QStringLiteral("packageName"), QStringLiteral("Sousou no Frieren")},
                     {QStringLiteral("episodes"), QJsonArray{episode}}}}};
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

inline QString titleOf(const QString& slug) {
    if (slug == kBebop) {
        return QStringLiteral("Cowboy Bebop");
    }
    return slug == kDandadan ? QStringLiteral("Dandadan") : QStringLiteral("Sousou no Frieren");
}

inline QStringList leftovers(const QString& directory) {
    QStringList found;
    QDirIterator it(directory, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto path = it.next();
        if (path.endsWith(u".mega") || path.endsWith(u".part") || path.endsWith(u".aria2")) {
            found.append(path);
        }
    }
    return found;
}

inline QUrl closedPort() {
    QTcpServer probe;
    probe.setProxy(QNetworkProxy::NoProxy);
    if (!probe.listen(QHostAddress::LocalHost)) {
        return {};
    }
    const auto port = probe.serverPort();
    probe.close();
    return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port));
}

// Counts committed SQLite transactions currently recorded in `<db_path>-wal`.
// Each commit frame in SQLite's WAL format carries a non-zero `db_size` field matching the WAL
// header's salt pair.
inline int walCommitCount(const QString& db_path) {
    QFile wal(db_path + QStringLiteral("-wal"));
    if (!wal.open(QIODevice::ReadOnly)) {
        return 0;
    }
    const QByteArray bytes = wal.readAll();
    if (bytes.size() < 32) {
        return 0;
    }
    const auto* raw = reinterpret_cast<const uchar*>(bytes.constData());
    const quint32 page_size = qFromBigEndian<quint32>(raw + 8);
    const quint32 salt1 = qFromBigEndian<quint32>(raw + 16);
    const quint32 salt2 = qFromBigEndian<quint32>(raw + 20);
    if (page_size < 512) {
        return 0;
    }
    const qsizetype frame_size = 24 + static_cast<qsizetype>(page_size);
    int commits = 0;
    for (qsizetype offset = 32; offset + frame_size <= bytes.size(); offset += frame_size) {
        const auto* hdr = raw + offset;
        const quint32 frame_salt1 = qFromBigEndian<quint32>(hdr + 8);
        const quint32 frame_salt2 = qFromBigEndian<quint32>(hdr + 12);
        if (frame_salt1 != salt1 || frame_salt2 != salt2) {
            break;
        }
        const quint32 db_size = qFromBigEndian<quint32>(hdr + 4);
        if (db_size > 0) {
            ++commits;
        }
    }
    return commits;
}

class FakeJd {
public:
    bool moved = false;
    bool finished = false;
    bool extracting = false;
    bool extracted = false;
    QString destination;
    QString links;
    int submissions = 0;
    int removed = 0;
    int submitDelay = 0;
    bool scoped = true;
    // Two links of one file from two servers, named apart: JDownloader takes them as mirrors once
    // they share a name.
    bool mirrors = false;
    qint64 bytesLoaded = 2;
    qint64 speed = 0;
    QStringList renamed;
    int polls = 0;

    [[nodiscard]] QByteArray owned() const {
        return mirrors ? "[88,89]&[]" : "[88]&[]";
    }

    void install(HttpTestServer& server) {
        server.route("GET", "/linkgrabberv2/addLinks", [this](const auto& r) {
            ++submissions;
            const auto object =
                QJsonDocument::fromJson(QUrl::fromPercentEncoding(r.query).toUtf8()).object();
            destination = object.value(u"destinationFolder").toString();
            links = object.value(u"links").toString();
            scoped = scoped && object.value(u"assignJobID").toBool() &&
                     !object.value(u"autostart").toBool();
            return HttpTestServer::Response{.body = "{\"data\":{\"id\":77}}",
                                            .delayMs = submitDelay};
        });
        server.route("GET", "/downloadsV2/queryLinks", [this](const auto& r) {
            ++polls;
            scoped = scoped && QUrl::fromPercentEncoding(r.query).contains(
                                   QStringLiteral("\"jobUUIDs\":[77]"));
            QJsonArray links;
            if (moved)
                links.append(QJsonObject{
                    {QStringLiteral("uuid"), 88},
                    {QStringLiteral("name"), QStringLiteral("a.mp4")},
                    {QStringLiteral("finished"), finished},
                    {QStringLiteral("running"), !finished},
                    {QStringLiteral("bytesLoaded"), finished ? 8 : bytesLoaded},
                    {QStringLiteral("bytesTotal"), 8},
                    {QStringLiteral("speed"), speed},
                    {QStringLiteral("extractionStatus"), extracting  ? QStringLiteral("RUNNING")
                                                         : extracted ? QStringLiteral("SUCCESSFUL")
                                                                     : QString()}});
            // The mirror waits, and ends as "mirror finished" with the other.
            if (moved && mirrors)
                links.append(QJsonObject{{QStringLiteral("uuid"), 89},
                                         {QStringLiteral("name"), QStringLiteral("a.mp4")},
                                         {QStringLiteral("finished"), finished},
                                         {QStringLiteral("running"), false},
                                         {QStringLiteral("bytesLoaded"), 0},
                                         {QStringLiteral("bytesTotal"), 8}});
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonObject{{QStringLiteral("data"), links}}).toJson()};
        });
        server.json("/linkgrabberv2/queryLinkCrawlerJobs",
                    "{\"data\":[{\"jobId\":77,\"checking\":false,\"crawling\":false}]}");
        server.route("GET", "/linkgrabberv2/queryLinks", [this](const auto& r) {
            scoped = scoped && QUrl::fromPercentEncoding(r.query).contains(
                                   QStringLiteral("\"jobUUIDs\":[77]"));
            if (moved)
                return HttpTestServer::Response{.body = "{\"data\":[]}"};
            if (mirrors)
                return HttpTestServer::Response{
                    .body = "{\"data\":[{\"uuid\":88,\"name\":\"a.mp4\",\"availability\":"
                            "\"ONLINE\",\"bytesTotal\":8},{\"uuid\":89,\"name\":\"B 01.mp4\","
                            "\"availability\":\"ONLINE\",\"bytesTotal\":8},{\"uuid\":90,\"name\":"
                            "\"c.mp4\",\"availability\":\"OFFLINE\"}]}"};
            return HttpTestServer::Response{
                .body = "{\"data\":[{\"uuid\":88,\"availability\":\"ONLINE\"}]}"};
        });
        server.route("GET", "/linkgrabberv2/renameLink", [this](const auto& r) {
            renamed.append(QUrl::fromPercentEncoding(r.query));
            return HttpTestServer::Response{.body = "{\"data\":null}"};
        });
        server.route("GET", "/linkgrabberv2/moveToDownloadlist", [this](const auto& r) {
            scoped = scoped && QUrl::fromPercentEncoding(r.query).toLatin1() == owned();
            moved = true;
            return HttpTestServer::Response{.body = "{\"data\":null}"};
        });
        server.route("GET", "/downloadsV2/forceDownload", [this](const auto& r) {
            scoped = scoped && QUrl::fromPercentEncoding(r.query).toLatin1() == owned();
            return HttpTestServer::Response{.body = "{\"data\":null}"};
        });
        server.route("GET", "/linkgrabberv2/abort", [this](const auto& r) {
            scoped = scoped && QUrl::fromPercentEncoding(r.query) == QStringLiteral("77");
            return HttpTestServer::Response{.body = "{\"data\":true}"};
        });
        for (const auto& prefix : {QByteArray("/linkgrabberv2/"), QByteArray("/downloadsV2/")}) {
            server.route("GET", prefix + "removeLinks", [this, prefix](const auto& r) {
                // Offline mirrors leave the link grabber; a cancel takes the episode's own.
                const auto query = QUrl::fromPercentEncoding(r.query).toLatin1();
                scoped = scoped && (query == owned() || (mirrors && prefix == "/linkgrabberv2/" &&
                                                         !moved && query == "[90]&[]"));
                ++removed;
                return HttpTestServer::Response{.body = "{\"data\":null}"};
            });
        }
    }
};

// Encrypted MyJDownloader stand-in supporting /my/connect, /my/listdevices, /my/disconnect, and
// multi-job /t_<session>_<device>/* device RPCs for JDownloaderCloud testing.
class FakeMyJdServer {
public:
    downloads::myjd::Secrets secrets = downloads::myjd::Secrets::derive(
        QStringLiteral("duardo@example.test"), QStringLiteral("clave-prueba"));
    QString session = QStringLiteral("0011223344556677");
    QString deviceId = QStringLiteral("dev1");
    QString deviceName = QStringLiteral("PC de Duardo");
    bool deviceOffline = false;
    bool listEmpty = false;
    qint64 nextJob = 77;
    QHash<qint64, qint64> jobLinks;
    QHash<qint64, bool> jobMoved;
    QHash<qint64, bool> jobFinished;
    QHash<qint64, QString> jobDestination;
    QSet<qint64> abortedJobs;
    QSet<qint64> removedLinks;

    void install(HttpTestServer& server) {
        server.route("POST", "/my/connect", [this](const HttpTestServer::Request& r) {
            if (!signedWith(r, secrets.login)) {
                return HttpTestServer::Response{
                    .status = 403, .body = "{\"src\":\"MYJD\",\"type\":\"AUTH_FAILED\"}"};
            }
            return reply(secrets.login, rid(r),
                         {{QStringLiteral("sessiontoken"), session},
                          {QStringLiteral("regaintoken"), QStringLiteral("aa")}});
        });
        server.route("POST", "/my/disconnect", [this](const HttpTestServer::Request& r) {
            return reply(serverToken(), rid(r), {});
        });
        server.route("POST", "/my/listdevices", [this](const HttpTestServer::Request& r) {
            const auto key = serverToken();
            if (!signedWith(r, key)) {
                return HttpTestServer::Response{
                    .status = 403, .body = "{\"src\":\"MYJD\",\"type\":\"AUTH_FAILED\"}"};
            }
            QJsonArray list;
            if (!listEmpty) {
                list.append(QJsonObject{{QStringLiteral("id"), deviceId},
                                        {QStringLiteral("name"), deviceName}});
            }
            return reply(key, rid(r), {{QStringLiteral("list"), list}});
        });
        const auto prefix = "/t_" + session.toLatin1() + "_" + deviceId.toLatin1();
        const auto deviceRoute = [&](const QByteArray& path,
                                     std::function<QJsonValue(const QJsonArray&)> handle) {
            server.route(
                "POST", prefix + path,
                [this, handle = std::move(handle)](const HttpTestServer::Request& r) {
                    if (deviceOffline) {
                        return HttpTestServer::Response{
                            .status = 400, .body = "{\"src\":\"MYJD\",\"type\":\"OFFLINE\"}"};
                    }
                    const auto key = deviceToken();
                    const auto plain = downloads::myjd::decrypt(r.body, key);
                    const auto payload = QJsonDocument::fromJson(plain.value_or("")).object();
                    const QJsonObject out{
                        {QStringLiteral("rid"), payload.value(u"rid")},
                        {QStringLiteral("data"), handle(payload.value(u"params").toArray())}};
                    return HttpTestServer::Response{
                        .body = downloads::myjd::encrypt(
                            QJsonDocument(out).toJson(QJsonDocument::Compact), key)};
                });
        };
        deviceRoute("/linkgrabberv2/addLinks", [this](const QJsonArray& params) -> QJsonValue {
            const qint64 job = nextJob++;
            jobLinks.insert(job, job + 11);
            const auto arg = QJsonDocument::fromJson(params.first().toString().toUtf8()).object();
            jobDestination.insert(job, arg.value(u"destinationFolder").toString());
            return QJsonObject{{QStringLiteral("id"), job}};
        });
        deviceRoute("/linkgrabberv2/queryLinkCrawlerJobs",
                    [this](const QJsonArray& params) -> QJsonValue {
                        const auto arg = params.first().toString();
                        QJsonArray arr;
                        for (const auto job : jobLinks.keys()) {
                            if (arg.contains(QString::number(job))) {
                                arr.append(QJsonObject{{QStringLiteral("jobId"), job},
                                                       {QStringLiteral("checking"), false},
                                                       {QStringLiteral("crawling"), false}});
                            }
                        }
                        return arr;
                    });
        deviceRoute("/linkgrabberv2/queryLinks", [this](const QJsonArray& params) -> QJsonValue {
            const auto arg = params.first().toString();
            QJsonArray arr;
            for (auto it = jobLinks.cbegin(); it != jobLinks.cend(); ++it) {
                if (arg.contains(QString::number(it.key())) && !jobMoved.value(it.key()) &&
                    !removedLinks.contains(it.value())) {
                    arr.append(
                        QJsonObject{{QStringLiteral("uuid"), it.value()},
                                    {QStringLiteral("name"), QStringLiteral("ep.mp4")},
                                    {QStringLiteral("availability"), QStringLiteral("ONLINE")},
                                    {QStringLiteral("bytesTotal"), 8}});
                }
            }
            return arr;
        });
        deviceRoute("/linkgrabberv2/moveToDownloadlist",
                    [this](const QJsonArray& params) -> QJsonValue {
                        const auto arg = params.first().toString();
                        for (auto it = jobLinks.cbegin(); it != jobLinks.cend(); ++it) {
                            if (arg.contains(QString::number(it.value()))) {
                                jobMoved.insert(it.key(), true);
                            }
                        }
                        return QJsonValue::Null;
                    });
        deviceRoute("/downloadsV2/forceDownload",
                    [](const QJsonArray&) -> QJsonValue { return QJsonValue::Null; });
        deviceRoute("/downloadsV2/queryLinks", [this](const QJsonArray& params) -> QJsonValue {
            const auto arg = params.first().toString();
            QJsonArray arr;
            for (auto it = jobLinks.cbegin(); it != jobLinks.cend(); ++it) {
                if (arg.contains(QString::number(it.key())) && jobMoved.value(it.key()) &&
                    !removedLinks.contains(it.value())) {
                    const bool done = jobFinished.value(it.key());
                    arr.append(QJsonObject{{QStringLiteral("uuid"), it.value()},
                                           {QStringLiteral("name"), QStringLiteral("ep.mp4")},
                                           {QStringLiteral("finished"), done},
                                           {QStringLiteral("running"), !done},
                                           {QStringLiteral("bytesLoaded"), done ? 8 : 2},
                                           {QStringLiteral("bytesTotal"), 8},
                                           {QStringLiteral("speed"), 0}});
                }
            }
            return arr;
        });
        deviceRoute("/linkgrabberv2/abort", [this](const QJsonArray& params) -> QJsonValue {
            abortedJobs.insert(params.first().toString().toLongLong());
            return true;
        });
        for (const auto& path :
             {QByteArray("/linkgrabberv2/removeLinks"), QByteArray("/downloadsV2/removeLinks")}) {
            deviceRoute(path, [this](const QJsonArray& params) -> QJsonValue {
                const auto arg = params.first().toString();
                for (const auto uuid : jobLinks.values()) {
                    if (arg.contains(QString::number(uuid))) {
                        removedLinks.insert(uuid);
                    }
                }
                return QJsonValue::Null;
            });
        }
    }

private:
    [[nodiscard]] QByteArray serverToken() const {
        return downloads::myjd::updateToken(secrets.login, session);
    }
    [[nodiscard]] QByteArray deviceToken() const {
        return downloads::myjd::updateToken(secrets.device, session);
    }
    static qint64 rid(const HttpTestServer::Request& r) {
        return QUrlQuery(QString::fromLatin1(r.query))
            .queryItemValue(QStringLiteral("rid"))
            .toLongLong();
    }
    static bool signedWith(const HttpTestServer::Request& r, const QByteArray& key) {
        const auto at = r.query.lastIndexOf("&signature=");
        if (at < 0) {
            return false;
        }
        const auto signed_part = r.path + '?' + r.query.left(at);
        return downloads::myjd::sign(key, signed_part).toLatin1() == r.query.mid(at + 11);
    }
    static HttpTestServer::Response reply(const QByteArray& key, qint64 rid, QJsonObject object) {
        object.insert(QStringLiteral("rid"), rid);
        return {.body = downloads::myjd::encrypt(
                    QJsonDocument(object).toJson(QJsonDocument::Compact), key)};
    }
};

// A disk with the downloads at `<root>/disk`, by the folder it is mounted in: another may take its
// place, or none.
class FakeDisk {
public:
    explicit FakeDisk(const QString& root) : root_(root), now_(std::make_shared<Now>()) {
        QDir().mkpath(place());
        set(QStringLiteral("disk"));
    }

    [[nodiscard]] QString place() const {
        return root_ + QStringLiteral("/disk");
    }
    [[nodiscard]] QString downloads() const {
        return place() + QStringLiteral("/Anime");
    }

    // Which disk a path is on, asked from any thread. The system's is that of an empty mount point.
    [[nodiscard]] downloads::KnownDisks::VolumeOf volumeOf() const {
        return [now = now_, place = place()](const QString& path) -> platform::Volume {
            const QMutexLocker lock(&now->mutex);
            const auto hangs = [&] {
                return now->hangs && (now->only.isEmpty() || util::isInside(path, now->only));
            };
            if (QThread::currentThread() == qApp->thread()) {
                ++now->windowAll;
                if (hangs()) {
                    ++now->window;
                }
            } else {
                ++now->waiting;
                while (hangs()) {
                    now->answers.wait(&now->mutex);
                }
                --now->waiting;
            }
            if (!util::isInside(path, place) || now->volume == u"system") {
                return {.id = QStringLiteral("system"), .root = QDir::rootPath()};
            }
            return {.id = now->volume, .root = place, .temporary = now->volume == u"memory"};
        };
    }

    // The window waits for it while it is awake, however long this computer takes, and not at all
    // while it hangs.
    [[nodiscard]] library::DiskRequests::Patience patience() const {
        return [now = now_](QSemaphore& answered, std::chrono::nanoseconds) {
            while (!answered.tryAcquire(1, 1)) {
                const QMutexLocker lock(&now->mutex);
                if (now->hangs && now->waiting > 0) {
                    return false;
                }
            }
            return true;
        };
    }

    // With `instead` "another disk", it has an empty download folder; with "an empty mount point",
    // what is there is the system's disk; with "nothing", there is not even that until somebody
    // makes it.
    void unplug(const QString& instead) {
        move(place(), shelf());
        if (instead == u"another disk") {
            QVERIFY(QDir().mkpath(downloads()));
            set(QStringLiteral("other"));
        } else {
            QVERIFY(instead == u"nothing" || QDir().mkpath(place()));
            set(QStringLiteral("system"));
        }
    }
    void plug() {
        QVERIFY(QTest::qWaitFor(
            [this] { return !QFileInfo::exists(place()) || QDir(place()).removeRecursively(); },
            kDownloadTestTimeout));
        move(shelf(), place());
        set(QStringLiteral("disk"));
    }
    void set(const QString& volume) {
        const QMutexLocker lock(&now_->mutex);
        now_->volume = volume;
    }
    // Windows does not move nor remove a folder while a thread of the pool still reads in it.
    static void move(const QString& from, const QString& now) {
        QVERIFY(QTest::qWaitFor([&] { return QDir().rename(from, now); }, kDownloadTestTimeout));
    }
    // It does not answer, as a network folder may do, until answer(): how many times it was asked
    // meanwhile on the thread of the window, which would have stopped.
    // With `only`, what is out of that folder answers, as another disk would.
    void hang(const QString& only = {}) {
        const QMutexLocker lock(&now_->mutex);
        now_->hangs = true;
        now_->only = only;
        now_->window = 0;
    }
    // How many threads wait for it.
    [[nodiscard]] int waiting() const {
        const QMutexLocker lock(&now_->mutex);
        return now_->waiting;
    }
    int answer() {
        const QMutexLocker lock(&now_->mutex);
        now_->hangs = false;
        now_->answers.wakeAll();
        return now_->window;
    }
    int takeWindowCalls() {
        const QMutexLocker lock(&now_->mutex);
        return std::exchange(now_->windowAll, 0);
    }

    static void rows() {
        QTest::addColumn<QString>("instead");
        for (const auto* instead : {"another disk", "an empty mount point", "nothing"}) {
            QTest::newRow(instead) << QString::fromLatin1(instead);
        }
    }

private:
    struct Now {
        QMutex mutex;
        QString volume;
        bool hangs = false;
        QString only;
        int window = 0;
        int windowAll = 0;
        int waiting = 0;
        QWaitCondition answers;
    };
    [[nodiscard]] QString shelf() const {
        return root_ + QStringLiteral("/shelf");
    }

    QString root_;
    std::shared_ptr<Now> now_;
};

// Reusable fixture for fast in-memory DownloadManager suites backed by FakeTransferEngine.
struct FakeDownloadFixture {
    std::unique_ptr<QTemporaryDir> root;
    std::list<FakeJd> jds;
    std::unique_ptr<HttpTestServer> server;
    std::unique_ptr<QNetworkAccessManager> network;
    std::unique_ptr<storage::Database> database;
    std::unique_ptr<library::LibraryRepository> library;
    std::unique_ptr<downloads::DownloadRepository> repository;
    std::unique_ptr<api::ApiClient> api;
    std::unique_ptr<downloads::mega::Api> mega;
    std::unique_ptr<downloads::pixeldrain::Api> pixeldrain;
    std::unique_ptr<FakeTransferEngine> engine;
    std::unique_ptr<downloads::DownloadManager> manager;

    QString downloadsDir;
    QString dbPath;
    int megaCalls = 0;
    int transferCalls = 0;
    int maxConcurrent = 2;
    bool enqueueStartsQueue = true;
    int maxExtraForced = downloads::kDefaultMaxExtraForced;
    downloads::DownloadSchedule schedule;
    std::function<QDateTime()> nowLocal;
    std::function<QDateTime()> nowUtc;
    downloads::DownloadEngine downloadEngine = downloads::DownloadEngine::Native;
    downloads::DownloadEngine otherServers = downloads::DownloadEngine::Native;
    QUrl jdEndpoint;
    QString jdDevice;
    downloads::myjd::Client* myJDownloader = nullptr;
    QList<api::Provider> providers{api::Provider::Mega, api::Provider::Pixeldrain,
                                   api::Provider::Mp4Upload};
    std::function<bool()> launchJd;
    int jdLaunches = 0;
    QList<QDateTime> jdLaunchedAt;
    std::chrono::milliseconds jdLaunchWait{60};
    std::chrono::milliseconds jdStartPoll{10};
    std::chrono::milliseconds pollInterval{10};
    std::chrono::milliseconds jdPollInterval{15};
    std::chrono::milliseconds engineRestartDelay{20};
    std::chrono::milliseconds saveRetryInterval{20};
    std::chrono::milliseconds undoTime{20};
    std::function<qint64(const QString&)> freeSpace; // the disk's when empty
    std::function<void()> beforeStart;        // what the app makes on the queue before it is read
    downloads::KnownDisks::VolumeOf volumeOf; // the system's when empty
    library::DiskRequests::Patience diskPatience = untilAnswered();

    void init(bool start_manager = true) {
        root = std::make_unique<QTemporaryDir>();
        downloadsDir = root->filePath(QStringLiteral("Anime"));
        dbPath = root->filePath(QStringLiteral("library.sqlite3"));
        server = std::make_unique<HttpTestServer>();
        QVERIFY(server->listen());
        network = std::make_unique<QNetworkAccessManager>();
        network->setProxy(QNetworkProxy::NoProxy);
        auto opened = storage::Database::open(dbPath);
        QVERIFY(opened);
        database = std::move(*opened);
        library = std::make_unique<library::LibraryRepository>(*database);
        repository = std::make_unique<downloads::DownloadRepository>(*database);
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = titleOf(slug);
            QVERIFY(library->saveSnapshot(anime));
        }
        api = std::make_unique<api::ApiClient>(
            *network, api::ApiClient::Options{.baseUrl = server->url(QStringLiteral("/api/v1/"))});
        mega = std::make_unique<downloads::mega::Api>(*network, nullptr,
                                                      server->url(QStringLiteral("/cs")));
        pixeldrain = std::make_unique<downloads::pixeldrain::Api>(*network, nullptr, server->url());
        megaCalls = 0;
        transferCalls = 0;
        maxConcurrent = 2;
        enqueueStartsQueue = true;
        maxExtraForced = downloads::kDefaultMaxExtraForced;
        schedule = {};
        nowLocal = {};
        nowUtc = {};
        downloadEngine = downloads::DownloadEngine::Native;
        otherServers = downloads::DownloadEngine::Native;
        jdEndpoint = server->url();
        jdDevice.clear();
        myJDownloader = nullptr;
        providers = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::Mp4Upload};
        launchJd = {};
        jdLaunches = 0;
        jdLaunchedAt.clear();
        jdLaunchWait = std::chrono::milliseconds(60);
        jdStartPoll = std::chrono::milliseconds(10);
        pollInterval = std::chrono::milliseconds(10);
        jdPollInterval = std::chrono::milliseconds(15);
        engineRestartDelay = std::chrono::milliseconds(20);
        saveRetryInterval = std::chrono::milliseconds(20);
        undoTime = std::chrono::milliseconds(20);
        freeSpace = {};
        beforeStart = {};
        volumeOf = {};
        diskPatience = untilAnswered();
        if (start_manager) {
            makeManager();
        }
    }

    void cleanup() {
        if (manager) {
            bool stopped = false;
            manager->shutdown([&] { stopped = true; }, false);
            QVERIFY(stopped);
        }
        manager.reset();
        engine.reset();
        api.reset();
        mega.reset();
        pixeldrain.reset();
        repository.reset();
        library.reset();
        database.reset();
        network.reset();
        server.reset();
        jds.clear();
        root.reset();
    }

    void makeManager(bool transfers = true, FakeTransferEngine::AddHandler handler = {}) {
        engine = std::make_unique<FakeTransferEngine>();
        if (handler) {
            engine->setAddHandler(std::move(handler));
        } else {
            engine->setAutoComplete(megaEncrypted());
        }
        manager = std::make_unique<downloads::DownloadManager>(
            downloads::DownloadManager::Services{
                *api,
                *engine,
                *mega,
                *pixeldrain,
                *repository,
                *library,
                myJDownloader,
                [this] {
                    ++jdLaunches;
                    jdLaunchedAt.append(nowUtc ? nowUtc() : QDateTime::currentDateTimeUtc());
                    return launchJd && launchJd();
                },
                jdLaunchWait,
                pollInterval,
                jdPollInterval,
                [this] { return nowLocal ? nowLocal() : QDateTime::currentDateTime(); },
                nowUtc,
                jdStartPoll,
                engineRestartDelay,
                saveRetryInterval,
                undoTime,
                freeSpace,
                volumeOf,
                std::chrono::milliseconds(20),
                diskPatience},
            [this] {
                return downloads::DownloadSettings{.directory = downloadsDir,
                                                   .providers = providers,
                                                   .maxConcurrent = maxConcurrent,
                                                   .engine = downloadEngine,
                                                   .otherServers = otherServers,
                                                   .jdEndpoint = jdEndpoint,
                                                   .jdDeviceId = jdDevice,
                                                   .enqueueStartsQueue = enqueueStartsQueue,
                                                   .maxExtraForced = maxExtraForced,
                                                   .schedule = schedule};
            });
        if (beforeStart) {
            beforeStart();
        }
        manager->start(transfers);
    }

    void restart(bool transfers = true, FakeTransferEngine::AddHandler handler = {}) {
        bool stopped = false;
        manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        manager.reset();
        engine.reset();
        makeManager(transfers, std::move(handler));
    }

    void serveMegaApi(int status = 200,
                      const QList<std::pair<QByteArray, QByteArray>>& headers = {}) {
        server->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++megaCalls;
            const QJsonObject file{
                {QStringLiteral("s"), megaVectors().value(u"size")},
                {QStringLiteral("at"), megaVectors().value(u"attributes")},
                {QStringLiteral("g"), server->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact)};
        });
        if (status != 200) {
            server->route("GET", "/files/episode",
                          [status, headers](const HttpTestServer::Request&) {
                              return HttpTestServer::Response{.status = status, .headers = headers};
                          });
        }
    }

    void serveTransferApi() {
        server->route("POST", "/cs", [this](const HttpTestServer::Request& request) {
            const auto body = QJsonDocument::fromJson(request.body).array().first().toObject();
            if (!request.query.contains("x=HJGrbGh1nZzI") || request.query.contains("p=")) {
                return HttpTestServer::Response{.body = "[-9]"};
            }
            ++transferCalls;
            if (body.value(u"a").toString() == u"f") {
                const QJsonArray nodes{
                    QJsonObject{{QStringLiteral("h"), QStringLiteral("folder01")},
                                {QStringLiteral("t"), 1}},
                    QJsonObject{{QStringLiteral("h"), QStringLiteral("filenode")},
                                {QStringLiteral("t"), 0},
                                {QStringLiteral("s"), megaVectors().value(u"size")},
                                {QStringLiteral("a"), megaVectors().value(u"attributes")},
                                {QStringLiteral("k"), megaVectors().value(u"linkKey")}}};
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonArray{QJsonObject{{QStringLiteral("f"), nodes}}})
                                .toJson(QJsonDocument::Compact)};
            }
            const QJsonObject file{
                {QStringLiteral("s"), megaVectors().value(u"size")},
                {QStringLiteral("g"), server->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact)};
        });
    }

    void resolveTo(const QByteArray& body, const QString& slug = kFrieren) {
        server->route("POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
                      [body](const HttpTestServer::Request&) {
                          return HttpTestServer::Response{.body = body};
                      });
    }

    // How many times the servers were asked for the links of a work.
    [[nodiscard]] int askedFor(const QString& slug) const {
        return server->count("/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve");
    }

    [[nodiscard]] QStringList askedProviders() const {
        QStringList out;
        for (const auto& request : server->requests()) {
            if (request.path.endsWith("/downloads/resolve")) {
                out.clear();
                for (const auto& provider :
                     QJsonDocument::fromJson(request.body).object().value(u"providers").toArray()) {
                    out.append(provider.toString());
                }
            }
        }
        return out;
    }

    [[nodiscard]] QList<bool> refreshes() const {
        QList<bool> asked;
        for (const auto& request : server->requests()) {
            if (request.path.endsWith("/downloads/resolve")) {
                asked.append(
                    QJsonDocument::fromJson(request.body).object().value(u"refresh").toBool());
            }
        }
        return asked;
    }

    [[nodiscard]] QStringList stagingFolders() const {
        return QDir(QDir(downloadsDir).filePath(kFrieren))
            .entryList({QStringLiteral(".jd-*")}, QDir::Dirs | QDir::Hidden);
    }

    [[nodiscard]] QList<Episode> resolved() const {
        QList<Episode> episodes;
        for (const auto& request : server->requests()) {
            if (request.path.endsWith("/downloads/resolve")) {
                const auto numbers = QJsonDocument::fromJson(request.body)
                                         .object()
                                         .value(u"episodeNumbers")
                                         .toArray();
                episodes.append({QString::fromLatin1(request.path.split('/').value(4)),
                                 numbers.first().toDouble()});
            }
        }
        return episodes;
    }

    [[nodiscard]] QList<Episode> listed() const {
        QList<Episode> episodes;
        for (const auto& task : manager->tasks()) {
            episodes.append({task.slug, task.number});
        }
        return episodes;
    }

    [[nodiscard]] std::optional<downloads::Task> taskOf(qint64 id) const {
        return manager->task(id);
    }

    [[nodiscard]] std::optional<downloads::Task> taskFor(const QString& slug, double number) const {
        for (const auto& task : manager->tasks()) {
            if (task.slug == slug && task.number == number) {
                return task;
            }
        }
        return std::nullopt;
    }

    // What is done with: completed, cancelled or failed.
    [[nodiscard]] QList<qint64> finishedIds(const QString& slug = {}) const {
        QList<qint64> ids;
        for (const auto& task : manager->tasks()) {
            if (!task.active() && (slug.isEmpty() || task.slug == slug)) {
                ids.append(task.id);
            }
        }
        return ids;
    }

    std::expected<downloads::Enqueued, QString> enqueueMany(const QString& slug,
                                                            const QList<double>& numbers) {
        return manager->enqueueMany(slug, numbers, titleOf(slug), downloads::TaskOrigin::Manual);
    }

    [[nodiscard]] QString episodePath(const QString& slug, double number) const {
        return util::downloadBasePath(QDir(downloadsDir).filePath(titleOf(slug)), titleOf(slug),
                                      number);
    }
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_DOWNLOAD_TEST_SUPPORT_H
