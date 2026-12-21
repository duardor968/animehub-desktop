#include "downloads/download_manager.h"
#include "http_test_server.h"
#include "util/file_names.h"

#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <list>

using namespace animehub;
using namespace animehub::downloads;
using namespace Qt::StringLiterals;
using animehub::testing::HttpTestServer;

namespace {

constexpr int kTimeout = 30'000;
const auto kFrieren = QStringLiteral("sousou-no-frieren");
const auto kBebop = QStringLiteral("cowboy-bebop");
const auto kDandadan = QStringLiteral("dandadan");

using Episode = std::pair<QString, double>;

QJsonObject vectors() {
    QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/mega/vectors.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("missing MEGA vectors");
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}

QByteArray plaintext() {
    QByteArray plain(vectors().value(u"size").toInteger(), Qt::Uninitialized);
    for (qsizetype i = 0; i < plain.size(); ++i) {
        plain[i] = static_cast<char>((i * 31 + 7) & 0xff);
    }
    return plain;
}

QByteArray encrypted() {
    auto data = plaintext();
    const auto link = mega::parseFileLink(QUrl(QStringLiteral("https://mega.nz/file/STRBjZya#") +
                                               vectors().value(u"linkKey").toString()));
    const platform::Aes128 aes(link->key);
    mega::applyKeystream(
        {reinterpret_cast<std::uint8_t*>(data.data()), static_cast<std::size_t>(data.size())}, 0,
        aes, link->nonce);
    return data;
}

QString sha256File(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&file);
    return QString::fromLatin1(hash.result().toHex());
}

QByteArray resolution(const QList<std::pair<const char*, QString>>& links) {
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

QString titleOf(const QString& slug) {
    if (slug == kBebop) {
        return QStringLiteral("Cowboy Bebop");
    }
    return slug == kDandadan ? QStringLiteral("Dandadan") : QStringLiteral("Sousou no Frieren");
}

QStringList leftovers(const QString& directory) {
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
    QStringList renamed;
    QByteArray owned() const {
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
            scoped = scoped && QUrl::fromPercentEncoding(r.query).contains(
                                   QStringLiteral("\"jobUUIDs\":[77]"));
            QJsonArray links;
            if (moved)
                links.append(QJsonObject{
                    {QStringLiteral("uuid"), 88},
                    {QStringLiteral("name"), QStringLiteral("a.mp4")},
                    {QStringLiteral("finished"), finished},
                    {QStringLiteral("running"), !finished},
                    {QStringLiteral("bytesLoaded"), finished ? 8 : 2},
                    {QStringLiteral("bytesTotal"), 8},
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

} // namespace

class DownloadManagerTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;
    // The server's routes refer to them, and the manager still calls JDownloader while
    // cleanup() shuts it down: they go after the server.
    std::list<FakeJd> jds_;
    std::unique_ptr<HttpTestServer> server_;
    std::unique_ptr<QNetworkAccessManager> network_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;
    std::unique_ptr<DownloadRepository> repository_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<mega::Api> mega_;
    std::unique_ptr<pixeldrain::Api> pixeldrain_;
    std::unique_ptr<Aria2> aria2_;
    std::unique_ptr<DownloadManager> manager_;
    QString downloads_;
    int mega_calls_ = 0;
    int transfer_calls_ = 0;
    int max_concurrent_ = 2;
    bool enqueue_starts_queue_ = true;
    int max_extra_forced_ = kDefaultMaxExtraForced;
    DownloadSchedule schedule_;
    std::function<QDateTime()> now_local_;
    DownloadEngine engine_ = DownloadEngine::Native;
    DownloadEngine other_servers_ = DownloadEngine::Native;
    QUrl jd_endpoint_;
    QString jd_device_;
    QList<api::Provider> providers_{api::Provider::Mega, api::Provider::Pixeldrain,
                                    api::Provider::Mp4Upload};
    std::function<bool()> launch_jd_;
    int jd_launches_ = 0;
    QList<QDateTime> jd_launched_at_;
    std::chrono::milliseconds jd_launch_wait_{500};
    std::chrono::milliseconds poll_interval_{50};
    std::chrono::milliseconds jd_poll_interval_{50};

    void serveMega(int bytes_per_tick = 0, int status = 200) {
        server_->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++mega_calls_;
            const QJsonObject file{
                {QStringLiteral("s"), vectors().value(u"size")},
                {QStringLiteral("at"), vectors().value(u"attributes")},
                {QStringLiteral("g"), server_->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact)};
        });
        if (status == 200) {
            server_->file("/files/episode", encrypted(), bytes_per_tick);
        } else {
            server_->route("GET", "/files/episode", [status](const HttpTestServer::Request&) {
                return HttpTestServer::Response{.status = status};
            });
        }
    }

    // A transfer.it transfer holding the MEGA vectors' file: its listing, then its download URL.
    void serveTransfer() {
        server_->route("POST", "/cs", [this](const HttpTestServer::Request& request) {
            const auto body = QJsonDocument::fromJson(request.body).array().first().toObject();
            if (!request.query.contains("x=HJGrbGh1nZzI") || request.query.contains("p=")) {
                return HttpTestServer::Response{.body = "[-9]"};
            }
            ++transfer_calls_;
            if (body.value(u"a").toString() == u"f") {
                const QJsonArray nodes{
                    QJsonObject{{QStringLiteral("h"), QStringLiteral("folder01")},
                                {QStringLiteral("t"), 1}},
                    QJsonObject{{QStringLiteral("h"), QStringLiteral("filenode")},
                                {QStringLiteral("t"), 0},
                                {QStringLiteral("s"), vectors().value(u"size")},
                                {QStringLiteral("a"), vectors().value(u"attributes")},
                                {QStringLiteral("k"), vectors().value(u"linkKey")}}};
                return HttpTestServer::Response{
                    .body = QJsonDocument(QJsonArray{QJsonObject{{QStringLiteral("f"), nodes}}})
                                .toJson(QJsonDocument::Compact)};
            }
            const QJsonObject file{
                {QStringLiteral("s"), vectors().value(u"size")},
                {QStringLiteral("g"), server_->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact)};
        });
        server_->file("/files/episode", encrypted());
    }

    static QString transferUrl() {
        return QStringLiteral("https://transfer.it/t/HJGrbGh1nZzI");
    }

    void resolveTo(const QByteArray& body, const QString& slug = kFrieren) {
        server_->route("POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
                       [body](const HttpTestServer::Request&) {
                           return HttpTestServer::Response{.body = body};
                       });
    }

    // The servers the last request for a source asked for.
    QStringList askedProviders() const {
        QStringList providers;
        for (const auto& request : server_->requests()) {
            if (request.path.endsWith("/downloads/resolve")) {
                providers.clear();
                for (const auto& provider :
                     QJsonDocument::fromJson(request.body).object().value(u"providers").toArray()) {
                    providers.append(provider.toString());
                }
            }
        }
        return providers;
    }

    // A loopback port nothing listens on.
    static QUrl closedPort() {
        QTcpServer probe;
        probe.setProxy(QNetworkProxy::NoProxy);
        if (!probe.listen(QHostAddress::LocalHost)) {
            return {};
        }
        const auto port = probe.serverPort();
        probe.close();
        return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port));
    }

    // Whether each request for a source asked the API to look again, in order.
    QList<bool> refreshes() const {
        QList<bool> asked;
        for (const auto& request : server_->requests()) {
            if (request.path.endsWith("/downloads/resolve")) {
                asked.append(
                    QJsonDocument::fromJson(request.body).object().value(u"refresh").toBool());
            }
        }
        return asked;
    }

    QStringList stagingFolders() const {
        return QDir(QDir(downloads_).filePath(kFrieren))
            .entryList({QStringLiteral(".jd-*")}, QDir::Dirs | QDir::Hidden);
    }

    // Episodes in the order the manager asked the API for their sources.
    QList<Episode> resolved() const {
        QList<Episode> episodes;
        for (const auto& request : server_->requests()) {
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

    QList<Episode> listed() const {
        QList<Episode> episodes;
        for (const auto& task : manager_->tasks()) {
            episodes.append({task.slug, task.number});
        }
        return episodes;
    }

    std::optional<Task> taskFor(const QString& slug, double number) const {
        for (const auto& task : manager_->tasks()) {
            if (task.slug == slug && task.number == number) {
                return task;
            }
        }
        return std::nullopt;
    }

    std::expected<Enqueued, QString> enqueueMany(const QString& slug,
                                                 const QList<double>& numbers) {
        return manager_->enqueueMany(slug, numbers, titleOf(slug), TaskOrigin::Manual);
    }

    void restart() {
        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
        manager_.reset();
        aria2_.reset();
        makeManager();
    }

    // Resumed transfers continue past the bytes already on disk: the latest range start asked
    // for `path` since request `since` (aria2 first probes the size with a plain GET).
    qint64 resumedAt(const QByteArray& path, qsizetype since) const {
        qint64 resumed_at = -1;
        for (auto it = server_->requests().begin() + since; it != server_->requests().end(); ++it) {
            const auto range = it->headers.value("range");
            if (it->path == path && !range.isEmpty()) {
                resumed_at = std::max(resumed_at, range.mid(6).split('-').first().toLongLong());
            }
        }
        return resumed_at;
    }

    static QString megaUrl() {
        return QStringLiteral("https://mega.nz/file/STRBjZya#") +
               vectors().value(u"linkKey").toString();
    }

    void makeManager(bool transfers = true) {
        aria2_ = std::make_unique<Aria2>(*network_, QStringLiteral(ANIMEHUB_ARIA2_EXECUTABLE),
                                         "AnimeHub-Desktop-Test");
        manager_ = std::make_unique<DownloadManager>(
            DownloadManager::Services{
                *api_, *aria2_, *mega_, *pixeldrain_, *repository_, *library_, nullptr,
                [this] {
                    ++jd_launches_;
                    jd_launched_at_.append(QDateTime::currentDateTimeUtc());
                    return launch_jd_ && launch_jd_();
                },
                jd_launch_wait_, poll_interval_, jd_poll_interval_, now_local_},
            [this] {
                return DownloadSettings{.directory = downloads_,
                                        .providers = providers_,
                                        .maxConcurrent = max_concurrent_,
                                        .engine = engine_,
                                        .otherServers = other_servers_,
                                        .jdEndpoint = jd_endpoint_,
                                        .jdDeviceId = jd_device_,
                                        .enqueueStartsQueue = enqueue_starts_queue_,
                                        .maxExtraForced = max_extra_forced_,
                                        .schedule = schedule_};
            });
        manager_->start(transfers);
    }

    std::optional<Task> taskOf(qint64 id) const {
        return manager_->task(id);
    }

    // Where a work with no earlier folder gets an episode: a folder named by its title.
    QString episodePath(const QString& slug, double number) const {
        return util::downloadBasePath(QDir(downloads_).filePath(titleOf(slug)), titleOf(slug),
                                      number);
    }

private slots:
    void defaultPathsKeepWorkIdentityAndReadableEpisodeNames() {
        const auto root = QStringLiteral("D:/Multimedia/Anime");
        const auto title = QStringLiteral("Kaguya-sama wa Kokurasetai: Ultra Romantic");
        const auto folder = root + u'/' + util::workFolderName(title, 2022, u"kaguya"_s, 0);
        QCOMPARE(folder, root + QStringLiteral("/Kaguya-sama wa Kokurasetai Ultra Romantic"));
        const auto first = util::downloadBasePath(folder, title, 1);
        QCOMPARE(first, folder + QStringLiteral("/Kaguya-sama wa Kokurasetai Ultra Romantic - 01"));
        QVERIFY(util::downloadBasePath(folder, title, 1.5).endsWith(QStringLiteral(" - 01.5")));
        QCOMPARE(util::workFolderName(title, 2022, u"kaguya"_s, 1),
                 QStringLiteral("Kaguya-sama wa Kokurasetai Ultra Romantic (2022)"));
        const auto suffixed = util::workFolderName(title, 2022, u"kaguya"_s, 2);
        QVERIFY(suffixed.startsWith(QStringLiteral("Kaguya-sama wa Kokurasetai Ultra Romantic "
                                                   "(2022) [")));
        QVERIFY(suffixed != util::workFolderName(title, 2022, u"kaguya-2"_s, 2));
        QCOMPARE(suffixed, util::workFolderName(title, 2022, u"kaguya"_s, 2)); // stable
        QVERIFY(util::workFolderName(title, std::nullopt, u"kaguya"_s, 1).endsWith(u']'));
        const auto long_title = QString(240, u'B');
        for (int attempt = 0; attempt < 3; ++attempt)
            QVERIFY(util::workFolderName(long_title, 2024, u"b"_s, attempt).size() <= 80);
        const auto long_path = util::downloadBasePath(
            root + u'/' + util::workFolderName(long_title, 2024, u"b"_s, 2), long_title, 123.5);
        QVERIFY(long_path.size() + QStringLiteral(".webm.mega.aria2").size() < 260);
        QVERIFY(QFileInfo(long_path).fileName().size() <= 120);
        QCOMPARE(util::workFolderName(QStringLiteral("con"), std::nullopt, u"con"_s, 0),
                 QStringLiteral("_con"));
        QCOMPARE(util::workFolderName(QStringLiteral(" ?. "), std::nullopt, u"x"_s, 0),
                 QStringLiteral("Anime"));
        QCOMPARE(util::workFolderName(QStringLiteral("Muri Muri! (※Muri ja Nakatta!?)"),
                                      std::nullopt, u"m"_s, 0),
                 QStringLiteral("Muri Muri! (※Muri ja Nakatta!)"));
        QCOMPARE(util::workFolderName(QStringLiteral("Kyouran Reijou Nia Liston Byoujaku Reijou "
                                                     "ni Tensei shita Kamigoroshi no Bujin no "
                                                     "Karei naru Musouroku"),
                                      std::nullopt, u"k"_s, 0),
                 QStringLiteral("Kyouran Reijou Nia Liston Byoujaku Reijou ni Tensei shita "
                                "Kamigoroshi no Bujin"));
        // What earlier versions named the folders, as the migration recognizes them.
        QCOMPARE(util::legacyWorkFolderName(u"kaguya-sama"_s), u"kaguya-sama"_s);
        QVERIFY(util::legacyWorkFolderName(u"con"_s).startsWith(QStringLiteral("_con~")));
        QVERIFY(util::legacyWorkFolderName(u"a:b"_s) != util::legacyWorkFolderName(u"a?b"_s));
    }

    void init() {
        root_ = std::make_unique<QTemporaryDir>();
        downloads_ = root_->filePath(QStringLiteral("Anime"));
        server_ = std::make_unique<HttpTestServer>();
        QVERIFY(server_->listen());
        network_ = std::make_unique<QNetworkAccessManager>();
        auto opened = storage::Database::open(root_->filePath(QStringLiteral("library.sqlite3")));
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
        repository_ = std::make_unique<DownloadRepository>(*database_);
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = titleOf(slug);
            QVERIFY(library_->saveSnapshot(anime));
        }
        api_ = std::make_unique<api::ApiClient>(
            *network_,
            api::ApiClient::Options{.baseUrl = server_->url(QStringLiteral("/api/v1/"))});
        mega_ =
            std::make_unique<mega::Api>(*network_, nullptr, server_->url(QStringLiteral("/cs")));
        pixeldrain_ = std::make_unique<pixeldrain::Api>(*network_, nullptr, server_->url());
        mega_calls_ = 0;
        transfer_calls_ = 0;
        max_concurrent_ = 2;
        enqueue_starts_queue_ = true;
        max_extra_forced_ = kDefaultMaxExtraForced;
        schedule_ = {};
        now_local_ = {};
        engine_ = DownloadEngine::Native;
        other_servers_ = DownloadEngine::Native;
        jd_endpoint_ = server_->url();
        jd_device_.clear();
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::Mp4Upload};
        launch_jd_ = {};
        jd_launches_ = 0;
        jd_launched_at_.clear();
        jd_launch_wait_ = std::chrono::milliseconds(500);
        poll_interval_ = std::chrono::milliseconds(50);
        jd_poll_interval_ = std::chrono::milliseconds(50);
        makeManager();
    }

    void cleanup() {
        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
        manager_.reset();
        aria2_.reset();
        api_.reset();
        mega_.reset();
        pixeldrain_.reset();
        repository_.reset();
        library_.reset();
        database_.reset();
        network_.reset();
        server_.reset();
        jds_.clear();
        root_.reset();
    }

    void readOnlyStartupLoadsQueueWithoutWorkersOrFileMutations() {
        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
        manager_.reset();
        aria2_.reset();
        auto seed =
            repository_->create(kFrieren, 1, titleOf(kFrieren), api::Audio::Sub, TaskOrigin::Manual,
                                root_->filePath(QStringLiteral("keep")));
        QVERIFY(seed);
        seed->state = TaskState::Failed;
        QVERIFY(repository_->save(*seed));
        QFile partial(seed->targetPath + QStringLiteral(".part"));
        QVERIFY(partial.open(QIODevice::WriteOnly));
        partial.write("keep");
        partial.close();
        makeManager(false);
        QCOMPARE(taskOf(seed->id)->state, TaskState::Failed);
        manager_->retry(seed->id);
        manager_->forget(seed->id);
        manager_->cancel(seed->id);
        manager_->prioritize(kFrieren);
        QVERIFY(!manager_->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual));
        QCoreApplication::processEvents();
        QVERIFY(!aria2_->isReady());
        QVERIFY(QFileInfo::exists(partial.fileName()));
        QCOMPARE(taskOf(seed->id)->state, TaskState::Failed);
        QCOMPARE(server_->requests().size(), 0);
        QCOMPARE((**repository_->task(seed->id)).state, TaskState::Failed);
    }

    void remoteReplaySurvivesCancellationAndQueueCleanup() {
        const auto request = QStringLiteral("remote-fixture-request");
        DownloadSettings pinned{.directory = root_->filePath(QStringLiteral("Pinned")),
                                .jdEndpoint = server_->url()};
        const auto first = manager_->enqueueMany(kFrieren, {1, 2}, titleOf(kFrieren),
                                                 TaskOrigin::Manual, request, pinned);
        QVERIFY(first);
        QCOMPARE(first->added, 2);
        QCOMPARE(first->taskIds.size(), 2);
        for (const auto id : first->taskIds)
            manager_->cancel(id);
        manager_->clearFinished();
        QVERIFY(manager_->tasks().isEmpty());
        pinned.directory = root_->filePath(QStringLiteral("Changed"));
        pinned.engine = DownloadEngine::JDownloaderLocal;
        pinned.audio = api::Audio::Dub; // replay after restart must retain the accepted SUB job
        const auto replay = manager_->enqueueMany(kFrieren, {1, 2}, titleOf(kFrieren),
                                                  TaskOrigin::Manual, request, pinned);
        QVERIFY(replay);
        QCOMPARE(replay->added, 0);
        QCOMPARE(replay->restarted, 0);
        QCOMPARE(replay->taskIds, first->taskIds);
        QVERIFY(manager_->tasks().isEmpty());
    }

    void remoteCompletionReplayKeepsPinnedNativeDestination() {
        serveMega();
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        const auto request = QStringLiteral("remote-completed-fixture");
        DownloadSettings pinned{.directory = root_->filePath(QStringLiteral("RemotePinned")),
                                .jdEndpoint = server_->url()};
        const auto first = manager_->enqueueMany(kFrieren, {1}, titleOf(kFrieren),
                                                 TaskOrigin::Manual, request, pinned);
        QVERIFY(first);
        QCOMPARE(first->taskIds.size(), 1);
        const auto id = first->taskIds.first();
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->state, TaskState::Completed, kTimeout);
        const auto original = taskOf(id)->targetPath;
        QVERIFY(original.startsWith(pinned.directory));
        QCOMPARE(taskOf(id)->remoteRequestId, request);
        pinned.engine = DownloadEngine::JDownloaderLocal;
        pinned.directory = root_->filePath(QStringLiteral("Changed"));
        const auto replay = manager_->enqueueMany(kFrieren, {1}, titleOf(kFrieren),
                                                  TaskOrigin::Manual, request, pinned);
        QVERIFY(replay);
        QCOMPARE(replay->added, 0);
        QCOMPARE(replay->taskIds, first->taskIds);
        QCOMPARE(taskOf(id)->state, TaskState::Completed);
        QCOMPARE(taskOf(id)->targetPath, original);
        QCOMPARE(taskOf(id)->engine, DownloadEngine::Native);
        QCOMPARE(mega_calls_, 1);
    }

    void jdReconcilesAfterRestartAndWaitsForExtraction() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        auto created = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        QCOMPARE(taskOf(id)->engineJobId, 77);
        QCOMPARE(taskOf(id)->engineLinkIds, QList<qint64>{88});
        const auto destination = taskOf(id)->engineDestination;
        QCOMPARE(taskOf(id)->targetPath, episodePath(kFrieren, 1));
        QVERIFY(destination.startsWith(QDir(downloads_).filePath(titleOf(kFrieren))));
        engine_ = DownloadEngine::Native; // settings changes cannot reroute the persisted task
        restart();
        QCOMPARE(taskOf(id)->engine, DownloadEngine::JDownloaderLocal);
        QCOMPARE(taskOf(id)->engineDestination, destination);
        QCOMPARE(jd.submissions, 1);
        jd.finished = true;
        jd.extracting = true;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->enginePhase, QStringLiteral("extracting"), kTimeout);
        QVERIFY(taskOf(id)->state != TaskState::Completed);
        // The video lands in a folder of its own, which empties with it.
        QVERIFY(QDir(destination).mkpath(QStringLiteral("Extracted/Season 1")));
        QFile media(QDir(destination).filePath(QStringLiteral("Extracted/episode.mkv")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        jd.extracting = false;
        jd.extracted = true;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->state, TaskState::Completed, kTimeout);
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
        QVERIFY(library_->episodeLocations(kFrieren, 1)->size() == 1);
        QCOMPARE(taskOf(id)->targetPath, episodePath(kFrieren, 1) + QStringLiteral(".mkv"));
        QCOMPARE(sha256File(taskOf(id)->targetPath),
                 QString::fromLatin1(
                     QCryptographicHash::hash("12345678", QCryptographicHash::Sha256).toHex()));
        QVERIFY(!QFileInfo::exists(media.fileName()));
        QVERIFY(!QFileInfo::exists(destination)); // nothing else was in it
        for (const auto& r : server_->requests()) {
            QVERIFY(r.path != "/downloadcontroller/start" && r.path != "/downloadcontroller/stop" &&
                    r.path != "/downloadcontroller/pause");
        }
    }

    void jdCanonicalDestinationNeverOverwritesExistingCopy() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto created = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        const auto base = taskOf(id)->targetPath;
        QFile existing(base + QStringLiteral(".mkv"));
        QVERIFY(existing.open(QIODevice::WriteOnly));
        QCOMPARE(existing.write("old-copy"), 8);
        existing.close();
        const auto oldHash = sha256File(existing.fileName());
        const auto stage = taskOf(id)->engineDestination;
        QFile media(QDir(stage).filePath(QStringLiteral("provider.mkv")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("new-copy"), 8);
        media.close();
        const auto newHash = sha256File(media.fileName());
        // What is not a video stays where JDownloader left it, and so does its folder.
        QVERIFY(QDir(stage).mkpath(QStringLiteral("Sample")));
        QFile notes(QDir(stage).filePath(QStringLiteral("provider.nfo")));
        QVERIFY(notes.open(QIODevice::WriteOnly));
        QCOMPARE(notes.write("notes"), 5);
        notes.close();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->state, TaskState::Completed, kTimeout);
        QCOMPARE(taskOf(id)->targetPath, base + QStringLiteral(" (2).mkv"));
        QCOMPARE(sha256File(taskOf(id)->targetPath), newHash);
        QCOMPARE(sha256File(existing.fileName()), oldHash);
        QVERIFY(!QFileInfo::exists(media.fileName()));
        QVERIFY(QFileInfo::exists(notes.fileName()));
        QVERIFY(QFileInfo(QDir(stage).filePath(QStringLiteral("Sample"))).isDir());
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    void jdTasksLeaveTheNativeSlotsFree() {
        const DownloadManager::Services defaults{*api_,        *aria2_,      *mega_,
                                                 *pixeldrain_, *repository_, *library_};
        QCOMPARE(defaults.jdPollInterval, std::chrono::seconds(5));
        QVERIFY(defaults.jdPollInterval > defaults.pollInterval);
        jd_poll_interval_ = std::chrono::milliseconds(1000);
        restart();
        max_concurrent_ = 1;
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto handed = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(handed);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        engine_ = DownloadEngine::Native;
        resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        serveMega();
        const auto native = manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(native);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*native)->state, TaskState::Completed, kTimeout);
        QCOMPARE(taskOf(*handed)->state, TaskState::Downloading); // still JDownloader's
        // JDownloader is asked on its own slower cadence, not at aria2's pace.
        const auto before = server_->count("/downloadsV2/queryLinks");
        QTest::qWait(2200);
        QVERIFY(server_->count("/downloadsV2/queryLinks") - before <= 3);
    }

    void jdJobWithoutFilesFailsAndARetryHandsItOverAgain() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        // The link grabber ends without anything from the link.
        server_->route("GET", "/linkgrabberv2/queryLinks", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":[]}"};
        });
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::SourceRemoved);
        QCOMPARE(taskOf(*id)->issueDetail,
                 QStringLiteral("JDownloader no encontró ningún archivo en el enlace."));
        QVERIFY(!taskOf(*id)->handedOver());
        QCOMPARE(jd.submissions, 1);

        jd.install(*server_); // the link gives its file now
        manager_->retry(*id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        QCOMPARE(jd.submissions, 2);
        QCOMPARE(taskOf(*id)->state, TaskState::Downloading);
    }

    void jdOrganizationFailurePreservesSourceAndRetriesSameJob() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto created = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        const auto base = taskOf(id)->targetPath;
        const auto stage = taskOf(id)->engineDestination;
        QFile media(QDir(stage).filePath(QStringLiteral("provider.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("verified"), 8);
        media.close();
        const auto hash = sha256File(media.fileName());
        // Persist an unusable target directory, keeping the owned job and source intact.
        QFile blocker(root_->filePath(QStringLiteral("blocked-directory")));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.write("file");
        blocker.close();
        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
        auto pinned = *taskOf(id);
        pinned.targetPath = blocker.fileName() + QStringLiteral("/episode");
        QVERIFY(repository_->save(pinned));
        manager_.reset();
        aria2_.reset();
        makeManager();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(id)->issue, TaskIssue::Storage);
        QCOMPARE(sha256File(media.fileName()), hash);
        QVERIFY(library_->episodeLocations(kFrieren, 1)->isEmpty());
        QCOMPARE(jd.submissions, 1);
        pinned = *taskOf(id);
        pinned.targetPath = base;
        QVERIFY(repository_->save(pinned));
        restart();
        manager_->retry(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->state, TaskState::Completed, kTimeout);
        QCOMPARE(taskOf(id)->targetPath, base + QStringLiteral(".mp4"));
        QCOMPARE(sha256File(taskOf(id)->targetPath), hash);
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    void jdCancellationDuringSubmissionWaitsForOwnedIds() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.submitDelay = 300;
        jd.install(*server_);
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE(jd.submissions, 1);
        manager_->cancel(*id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Cancelled, kTimeout);
        QVERIFY(jd.scoped);
        QCOMPARE(jd.removed, 1);
        QVERIFY(!jd.moved);
    }

    void jdFinishedWithoutLocalMediaDoesNotComplete() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        jd.finished = true;
        QFile outside(root_->filePath(QStringLiteral("outside-owned.mp4")));
        QVERIFY(outside.open(QIODevice::WriteOnly));
        QCOMPARE(outside.write("outside!"), 8);
        outside.close();
        const auto outsideHash = sha256File(outside.fileName());
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Storage);
        QVERIFY(library_->episodeLocations(kFrieren, 1)->isEmpty());
        QCOMPARE(jd.submissions, 1);
        QCOMPARE(sha256File(outside.fileName()), outsideHash);
    }

    void jdUncertainSubmissionNeverResubmitsOnRestart() {
        engine_ = DownloadEngine::JDownloaderLocal;
        server_->route("GET", "/linkgrabberv2/addLinks", [](const auto&) {
            return HttpTestServer::Response{.body = "{\"data\":null}"};
        });
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QVERIFY(!taskOf(*id)->engineSubmission.isEmpty());
        restart();
        manager_->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(server_->count("/linkgrabberv2/addLinks"), 1);
        QCOMPARE(server_->count("/api/v1/anime/sousou-no-frieren/downloads/resolve"), 1);
    }

    void episodeOnlyOnOtherServersGoesOnWithJDownloaderIntoTheLibrary() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        FakeJd jd;
        jd.install(*server_);
        const auto mp4upload = QStringLiteral("https://www.mp4upload.com/abc123");
        resolveTo(resolution({{"MP4UPLOAD", mp4upload},
                              {"ONE_FICHIER", QStringLiteral("https://1fichier.com/?x")}}));
        const auto created = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(created);
        const auto id = *created;
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        // The same task, from one request that asks MEGA and Pixeldrain first, then every other
        // server; JDownloader gets only the ones the user enabled: 1Fichier is off by default.
        QCOMPARE(manager_->tasks().size(), 1);
        QCOMPARE(server_->count("/api/v1/anime/sousou-no-frieren/downloads/resolve"), 1);
        QCOMPARE(askedProviders(),
                 (QStringList{QStringLiteral("MEGA"), QStringLiteral("PIXELDRAIN"),
                              QStringLiteral("MP4UPLOAD"), QStringLiteral("TRANSFERIT"),
                              QStringLiteral("ONE_FICHIER")}));
        QCOMPARE(jd.links, mp4upload);
        const auto handed = *taskOf(id);
        QCOMPARE(handed.engine, DownloadEngine::JDownloaderLocal);
        QCOMPARE(handed.engineEndpoint, server_->url().toString());
        QCOMPARE(handed.provider, api::Provider::Mp4Upload);
        QCOMPARE(handed.state, TaskState::Downloading);
        QVERIFY(handed.engineDestination.startsWith(QDir(downloads_).filePath(titleOf(kFrieren)) +
                                                    QStringLiteral("/.jd-")));
        QCOMPARE(QDir::fromNativeSeparators(jd.destination), handed.engineDestination);
        // JDownloader's progress, as for any of its tasks.
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->bytesTotal, 8, kTimeout);
        QFile media(QDir(handed.engineDestination).filePath(QStringLiteral("abc123.mp4")));
        QVERIFY(media.open(QIODevice::WriteOnly));
        QCOMPARE(media.write("12345678"), 8);
        media.close();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(id)->state, TaskState::Completed, kTimeout);
        const auto path = episodePath(kFrieren, 1) + QStringLiteral(".mp4");
        QCOMPARE(taskOf(id)->targetPath, path);
        const auto episode = library_->episode(kFrieren, 1);
        QVERIFY(episode && *episode);
        QCOMPARE((*episode)->filePath, path);
        QVERIFY(!QFileInfo::exists(handed.engineDestination));
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    void withoutJDownloaderAnEpisodeOnlyOnOtherServersFails() {
        FakeJd jd;
        jd.install(*server_);
        resolveTo(resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::NoSource);
        QCOMPARE(taskOf(*id)->engine, DownloadEngine::Native);
        // Every server is asked for, so the episode says where it is.
        QCOMPARE(askedProviders(),
                 (QStringList{QStringLiteral("MEGA"), QStringLiteral("PIXELDRAIN"),
                              QStringLiteral("TRANSFERIT"), QStringLiteral("MP4UPLOAD"),
                              QStringLiteral("ONE_FICHIER")}));
        QCOMPARE(taskOf(*id)->excludedServers, QList<api::Provider>{api::Provider::Mp4Upload});
        QCOMPARE(jd.submissions, 0);
    }

    // With JDownloader, an episode only on servers the user turned off names them.
    void anEpisodeOnlyOnServersTurnedOffNamesThem() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain};
        FakeJd jd;
        jd.install(*server_);
        resolveTo(resolution({{"ONE_FICHIER", QStringLiteral("https://1fichier.com/?x")},
                              {"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::NoSource);
        QCOMPARE(taskOf(*id)->excludedServers,
                 (QList<api::Provider>{api::Provider::OneFichier, api::Provider::Mp4Upload}));
        QCOMPARE(jd.submissions, 0);
        // Looked for again, it names only what it finds then.
        resolveTo(resolution({}));
        manager_->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(
            server_->count("/api/v1/anime/sousou-no-frieren/downloads/resolve"), 2, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QVERIFY(taskOf(*id)->excludedServers.isEmpty());
    }

    // A retry by the user asks the API to look for the episode again; the retries the queue
    // makes by itself do not.
    void onlyARetryByTheUserAsksTheApiToLookAgain() {
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        server_->json("/api/file/abc123/info", "{\"name\":\"a.mp4\",\"size\":8}");
        server_->route("GET", "/api/file/abc123", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 404};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        // The file's server lost it: the queue looks for it again twice, by itself.
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::SourceRemoved);
        QCOMPARE(refreshes(), (QList<bool>{false, false, false}));

        manager_->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(refreshes().size(), 6, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(refreshes(), (QList<bool>{false, false, false, true, false, false}));

        // "Reintentar fallidos" on the series, too.
        manager_->retryFailed(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(refreshes().size(), 9, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(refreshes().mid(6), (QList<bool>{true, false, false}));
    }

    void otherServersStopWithTheReasonWhenJDownloaderDoesNotAnswer() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        jd_endpoint_ = closedPort();
        QVERIFY(jd_endpoint_.isValid());
        QVERIFY(jd_endpoint_.port() != 3128); // never the JDownloader of this computer
        resolveTo(resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Engine);
        QCOMPARE(
            taskOf(*id)->issueDetail,
            QStringLiteral(
                "JDownloader no responde en este PC. Activa su API local o usa MyJDownloader."));
        QVERIFY(!taskOf(*id)->handedOver()); // nothing to reconcile in JDownloader

        // With its API on, a retry hands the episode over.
        FakeJd jd;
        jd.install(*server_);
        jd_endpoint_ = server_->url();
        manager_->retry(*id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        QCOMPARE(jd.submissions, 1);
        QCOMPARE(taskOf(*id)->engineEndpoint, server_->url().toString());
        QCOMPARE(jd_launches_, 1); // asked to start it once; this test has no JDownloader to start
    }

    void otherServersThroughMyJDownloaderStopWithoutTheAccount() {
        other_servers_ = DownloadEngine::JDownloaderCloud;
        jd_device_ = QStringLiteral("dev1");
        resolveTo(resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*id)->engine, DownloadEngine::JDownloaderCloud);
        QCOMPARE(taskOf(*id)->issueDetail,
                 QStringLiteral("Conecta tu cuenta de MyJDownloader en Ajustes."));
        QVERIFY(!taskOf(*id)->handedOver());
    }

    void downloadsAndVerifiesAMegaEpisode() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                          QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        const auto task = taskOf(*id);
        QCOMPARE(task->state, TaskState::Completed);
        QCOMPARE(task->provider, api::Provider::Mega);
        const auto expected_path =
            downloads_ + QStringLiteral("/Sousou no Frieren/Sousou no Frieren - 01.mp4");
        QCOMPARE(task->targetPath, expected_path);
        QCOMPARE(sha256File(expected_path), vectors().value(u"plainSha256").toString());
        const auto episode = library_->episode(QStringLiteral("sousou-no-frieren"), 1);
        QVERIFY(episode && *episode);
        QCOMPARE((*episode)->filePath, expected_path);
        QTRY_VERIFY(leftovers(downloads_).isEmpty());
    }

    // transfer.it goes through the same transfer, decryption and MAC check as MEGA.
    void downloadsAndVerifiesATransferItEpisode() {
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        serveTransfer();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        const auto task = taskOf(*id);
        QCOMPARE(task->provider, api::Provider::TransferIt);
        QCOMPARE(task->sourceId, QStringLiteral("HJGrbGh1nZzI/filenode"));
        QCOMPARE(sha256File(task->targetPath), vectors().value(u"plainSha256").toString());
        QVERIFY(askedProviders().contains(QStringLiteral("TRANSFERIT")));
        QTRY_VERIFY(leftovers(downloads_).isEmpty());
    }

    // transfer.it comes after MEGA and Pixeldrain: it is asked only when they have nothing.
    void triesTransferItAfterMegaAndPixeldrain() {
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        const auto data = plaintext();
        resolveTo(resolution({{"TRANSFERIT", transferUrl()},
                              {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        serveTransfer();
        server_->json("/api/file/abc123/info", QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                                                   QByteArray::number(data.size()) + '}');
        server_->file("/api/file/abc123", data);
        const auto first = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*first)->state, TaskState::Completed, kTimeout);
        QCOMPARE(taskOf(*first)->provider, api::Provider::Pixeldrain);
        QCOMPARE(transfer_calls_, 0);

        // Pixeldrain no longer has it: transfer.it does.
        server_->route("GET", "/api/file/abc123/info", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 404};
        });
        resolveTo(resolution({{"TRANSFERIT", transferUrl()},
                              {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}),
                  kBebop);
        const auto second = manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(second);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*second)->state, TaskState::Completed, kTimeout);
        QCOMPARE(taskOf(*second)->provider, api::Provider::TransferIt);
    }

    // transfer.it's quota is its own until it says otherwise: MEGA blocked, transfer.it is asked.
    void asksTransferItWhileMegaIsBlocked() {
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        resolveTo(resolution({{"MEGA", megaUrl()}, {"TRANSFERIT", transferUrl()}}));
        server_->route("POST", "/cs", [this](const HttpTestServer::Request& request) {
            if (request.query.contains("x=")) {
                ++transfer_calls_;
            } else {
                ++mega_calls_;
            }
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":1200}]"};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(mega_calls_, 1);
        QCOMPARE(transfer_calls_, 1);
        // Both said they ran out: the episode waits until the first one frees.
        const auto left = QDateTime::currentDateTimeUtc().secsTo(taskOf(*id)->retryAt);
        QVERIFY2(left > 1180 && left <= 1200, qPrintable(QString::number(left)));
    }

    // An over-quota answer from transfer.it leaves MEGA's quota alone.
    void transferItOverQuotaLeavesMegasAlone() {
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        server_->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++transfer_calls_;
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Quota);
        QVERIFY(!manager_->megaQuota());
        const auto left = QDateTime::currentDateTimeUtc().secsTo(taskOf(*id)->retryAt);
        QVERIFY2(left > 880 && left <= 900, qPrintable(QString::number(left)));
        QCOMPARE(transfer_calls_, 1);
    }

    void downloadsFromPixeldrainAndKeepsTheExtension() {
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        const auto data = plaintext();
        server_->json("/api/file/abc123/info",
                      QByteArrayLiteral("{\"name\":\"[Sub] Frieren 01.mkv\",\"size\":") +
                          QByteArray::number(data.size()) + '}');
        server_->file("/api/file/abc123", data);
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                          QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        const auto task = taskOf(*id);
        QVERIFY(task->targetPath.endsWith(u" - 01.mkv"));
        QCOMPARE(sha256File(task->targetPath), vectors().value(u"plainSha256").toString());
    }

    void fallsBackToTheNextProvider() {
        resolveTo(resolution({{"MEGA", megaUrl()},
                              {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        server_->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[-9]"};
        });
        const auto data = plaintext();
        server_->json("/api/file/abc123/info", QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                                                   QByteArray::number(data.size()) + '}');
        server_->file("/api/file/abc123", data);
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                          QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        QCOMPARE(taskOf(*id)->provider, api::Provider::Pixeldrain);
    }

    void failsWhenNoNativeProviderHasTheEpisode() {
        resolveTo(resolution({}));
        QSignalSpy failed(manager_.get(), &DownloadManager::taskFailed);
        const auto id = manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                          QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::NoSource);
    }

    // Without another server, an episode MEGA's quota stops waits for it; without MEGA's time,
    // it tries again in half an hour.
    void waitsWhenTheMegaQuotaRunsOut() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega(0, 509);
        const auto id = manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                          QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Quota);
        const auto wait = QDateTime::currentDateTimeUtc().secsTo(taskOf(*id)->retryAt);
        QVERIFY2(wait > 25 * 60 && wait <= 30 * 60, qPrintable(QString::number(wait)));
        QVERIFY(manager_->megaQuota());
        QVERIFY(!manager_->megaQuota()->known);
    }

    // The storage server's 509 says when the quota frees: the episode waits until then.
    void waitsUntilTheTimeMegaStates() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        server_->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            const QJsonObject file{
                {QStringLiteral("s"), vectors().value(u"size")},
                {QStringLiteral("at"), vectors().value(u"attributes")},
                {QStringLiteral("g"), server_->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact)};
        });
        server_->route("GET", "/files/episode", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 509,
                                            .headers = {{"X-MEGA-Time-Left", "600"}}};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(manager_->megaQuota() && manager_->megaQuota()->known, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Quota);
        const auto wait = QDateTime::currentDateTimeUtc().secsTo(taskOf(*id)->retryAt);
        QVERIFY2(wait > 590 && wait <= 600, qPrintable(QString::number(wait)));
        QCOMPARE(taskOf(*id)->retryAt, manager_->megaQuota()->until);
    }

    // MEGA over its quota (its API's -17 with the time left): the episode goes on with the next
    // server the user enabled, and MEGA is skipped for the next ones until it frees.
    void megaQuotaMovesTheEpisodeToTheNextServer() {
        resolveTo(resolution({{"MEGA", megaUrl()},
                              {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        server_->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++mega_calls_;
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":1200}]"};
        });
        const auto data = plaintext();
        server_->json("/api/file/abc123/info", QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                                                   QByteArray::number(data.size()) + '}');
        server_->file("/api/file/abc123", data);
        QSignalSpy quota(manager_.get(), &DownloadManager::megaQuotaChanged);
        const auto first = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(first);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*first)->state, TaskState::Completed, kTimeout);
        QCOMPARE(taskOf(*first)->provider, api::Provider::Pixeldrain);
        QVERIFY(quota.size() >= 1);
        const auto state = manager_->megaQuota();
        QVERIFY(state && state->known);
        const auto left = QDateTime::currentDateTimeUtc().secsTo(state->until);
        QVERIFY2(left > 1180 && left <= 1200, qPrintable(QString::number(left)));

        // The next episode never asks MEGA while the quota lasts.
        const auto calls = mega_calls_;
        const auto second = manager_->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(second);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*second)->state, TaskState::Completed, kTimeout);
        QCOMPARE(mega_calls_, calls);
        QCOMPARE(taskOf(*second)->provider, api::Provider::Pixeldrain);
    }

    // With JDownloader for the other servers, MEGA's quota sends the episode to it with every
    // enabled server's link at once, MEGA's included (JDownloader may leave through another
    // IP), and never a server the user turned off.
    void megaQuotaHandsTheEpisodeToJDownloaderWithEveryServer() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        FakeJd jd;
        jd.install(*server_);
        const auto pixeldrain = QStringLiteral("https://pixeldrain.com/u/abc123");
        const auto mp4upload = QStringLiteral("https://www.mp4upload.com/abc123");
        resolveTo(resolution({{"MEGA", megaUrl()},
                              {"PIXELDRAIN", pixeldrain},
                              {"MP4UPLOAD", mp4upload},
                              {"ONE_FICHIER", QStringLiteral("https://1fichier.com/?x")}}));
        server_->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[{\"e\":-17}]"};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        QCOMPARE(jd.links, QStringList({megaUrl(), pixeldrain, mp4upload}).join(u'\n'));
        QCOMPARE(taskOf(*id)->engine, DownloadEngine::JDownloaderLocal);
        QCOMPARE(taskOf(*id)->detour, TaskIssue::Quota);
        QVERIFY(manager_->megaQuota() && !manager_->megaQuota()->known);
        QCOMPARE(jd.submissions, 1);
        QVERIFY(jd.scoped);
    }

    // JDownloader takes links of one package with the same name as mirrors: AnimeHub gives them
    // the first one's name, drops what is offline, and counts the file once.
    // "Reintentar ahora" while MEGA still refuses: the episode asks MEGA again and waits anew,
    // until the time MEGA gives this time.
    void retryingNowWhileMegaRefusesWaitsForItsNewTime() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        int time_left = 1200;
        server_->route("POST", "/cs", [this, &time_left](const HttpTestServer::Request&) {
            ++mega_calls_;
            return HttpTestServer::Response{
                .body = QStringLiteral("[{\"e\":-17,\"tl\":%1}]").arg(time_left).toLatin1()};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(mega_calls_, 1);

        time_left = 600;
        QSignalSpy quota(manager_.get(), &DownloadManager::megaQuotaChanged);
        manager_->retryMegaQuota();
        QVERIFY(taskOf(*id)->state != TaskState::Waiting);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(mega_calls_, 2);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Quota);
        QCOMPARE(taskOf(*id)->issueDetail, kMegaStatedTime);
        const auto state = manager_->megaQuota();
        QVERIFY(state && state->known);
        QCOMPARE(taskOf(*id)->retryAt, state->until);
        const auto wait = QDateTime::currentDateTimeUtc().secsTo(state->until);
        QVERIFY2(wait > 590 && wait <= 600, qPrintable(QString::number(wait)));
        QVERIFY(quota.size() >= 2); // lifted, then back
    }

    // Once MEGA answers again (another IP), retrying one waiting episode lifts the quota for
    // every episode waiting for it, whatever its series.
    void retryingNowAfterTheQuotaClearsDownloads() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        server_->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":1200}]"};
        });
        const auto first = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto second = manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(first && second);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*first)->state, TaskState::Waiting, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*second)->state, TaskState::Waiting, kTimeout);
        QVERIFY(manager_->megaQuota());

        serveMega();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        manager_->retry(*first);
        QVERIFY(!manager_->megaQuota());
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 2, kTimeout);
        QCOMPARE(taskOf(*first)->state, TaskState::Completed);
        QCOMPARE(taskOf(*second)->state, TaskState::Completed);
        QCOMPARE(taskOf(*first)->provider, api::Provider::Mega);
    }

    // An episode waiting for the network tries again at once, without waiting for its time.
    void retryingNowANetworkWaitRetriesAtOnce() {
        server_->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request&) { return HttpTestServer::Response{.status = 503}; });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Network);
        QVERIFY(QDateTime::currentDateTimeUtc().secsTo(taskOf(*id)->retryAt) > 20);
        QVERIFY(!manager_->megaQuota());

        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        manager_->retryWaiting(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        QCOMPARE(taskOf(*id)->state, TaskState::Completed);
    }

    void mirrorsShareOneNameAndCountOnce() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        FakeJd jd;
        jd.mirrors = true;
        jd.install(*server_);
        resolveTo(resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        QCOMPARE(jd.renamed, QStringList{QStringLiteral("89&\"a.mp4\"")});
        QCOMPARE(jd.removed, 1); // the offline one
        QCOMPARE(taskOf(*id)->engineLinkIds, (QList<qint64>{88, 89}));
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->bytesTotal, 8, kTimeout);
        QCOMPARE(taskOf(*id)->bytesDone, 2);
        QVERIFY(jd.scoped);
    }

    // A closed JDownloader is started (in the tray) when a hand-over needs it, and gets the
    // episode once its API answers.
    void startsJDownloaderWhenAHandOverFindsItClosed() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        jd_endpoint_ = closedPort();
        QVERIFY(jd_endpoint_.isValid());
        QVERIFY(jd_endpoint_.port() != 3128); // never the JDownloader of this computer
        HttpTestServer started;
        FakeJd jd;
        launch_jd_ = [&] {
            jd.install(started);
            return started.listen(static_cast<quint16>(jd_endpoint_.port()));
        };
        resolveTo(resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        started.json("/jd/version", "{\"data\":1}");
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        QCOMPARE(jd_launches_, 1);
        QCOMPARE(jd.submissions, 1);
        QCOMPARE(taskOf(*id)->state, TaskState::Downloading);
        QVERIFY(jd.scoped);
        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
        manager_.reset(); // before `started` and `jd` go
        makeManager();
    }

    // A JDownloader that does not answer once started (updating itself) is started again, three
    // times in all, each given its wait; then the episode stops, and its empty folder goes. A
    // retry by the user starts it three more times; a folder with something in it stays.
    void startsJDownloaderThreeTimesThenStops() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        jd_endpoint_ = closedPort();
        QVERIFY(jd_endpoint_.isValid());
        QVERIFY(jd_endpoint_.port() != 3128); // never the JDownloader of this computer
        launch_jd_ = [] { return true; };     // started, but its API never opens
        resolveTo(resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->enginePhase, QStringLiteral("launching"), kTimeout);
        QCOMPARE(taskOf(*id)->state, TaskState::Resolving);
        const auto staging = taskOf(*id)->engineDestination;
        QVERIFY(QFileInfo(staging).isDir());
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(jd_launches_, 3);
        for (qsizetype i = 1; i < jd_launched_at_.size(); ++i) {
            QVERIFY(jd_launched_at_[i - 1].msecsTo(jd_launched_at_[i]) >= 450);
        }
        QVERIFY(jd_launched_at_.last().msecsTo(QDateTime::currentDateTimeUtc()) >= 450);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Engine);
        QCOMPARE(
            taskOf(*id)->issueDetail,
            QStringLiteral(
                "JDownloader no responde en este PC. Activa su API local o usa MyJDownloader."));
        QVERIFY(!QFileInfo::exists(staging));
        QVERIFY(stagingFolders().isEmpty());

        manager_->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->enginePhase, QStringLiteral("launching"), kTimeout);
        QVERIFY(QFileInfo(staging).isDir());
        QFile left(QDir(staging).filePath(QStringLiteral("not-animehubs.txt")));
        QVERIFY(left.open(QIODevice::WriteOnly));
        left.close();
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Failed, kTimeout);
        QCOMPARE(jd_launches_, 6);
        QVERIFY(QFileInfo::exists(left.fileName()));
    }

    // Cancelled while it waits for JDownloader: nothing reached it, and its empty folder goes.
    void cancellingWhileJDownloaderOpensRemovesItsEmptyFolder() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        jd_endpoint_ = closedPort();
        QVERIFY(jd_endpoint_.isValid());
        QVERIFY(jd_endpoint_.port() != 3128);
        launch_jd_ = [] { return true; };
        jd_launch_wait_ = std::chrono::seconds(20);
        restart();
        resolveTo(resolution({{"MP4UPLOAD", QStringLiteral("https://www.mp4upload.com/abc123")}}));
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->enginePhase, QStringLiteral("launching"), kTimeout);
        const auto staging = taskOf(*id)->engineDestination;
        QVERIFY(QFileInfo(staging).isDir());
        manager_->cancel(*id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Cancelled, kTimeout);
        QCOMPARE(jd_launches_, 1);
        QVERIFY(!QFileInfo::exists(staging));
    }

    // MEGA's quota would send it to JDownloader, which does not answer and cannot be started:
    // the episode goes on natively with Pixeldrain, and says so.
    void withoutJDownloaderTheQuotaEpisodeGoesOnNatively() {
        other_servers_ = DownloadEngine::JDownloaderLocal;
        jd_endpoint_ = closedPort();
        QVERIFY(jd_endpoint_.isValid());
        QVERIFY(jd_endpoint_.port() != 3128);
        resolveTo(resolution({{"MEGA", megaUrl()},
                              {"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        server_->route("POST", "/cs", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
        });
        const auto data = plaintext();
        server_->json("/api/file/abc123/info", QByteArrayLiteral("{\"name\":\"a.mp4\",\"size\":") +
                                                   QByteArray::number(data.size()) + '}');
        server_->file("/api/file/abc123", data, 64 * 1024);
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Downloading, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->provider, api::Provider::Pixeldrain, kTimeout);
        QCOMPARE(taskOf(*id)->engine, DownloadEngine::Native);
        QVERIFY(taskOf(*id)->jdUnreachable);
        QCOMPARE(taskOf(*id)->detour, TaskIssue::Quota);
        QCOMPARE(jd_launches_, 1);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Completed, kTimeout);
        QVERIFY(leftovers(downloads_).isEmpty());
        QVERIFY(!QDir(QDir(downloads_).filePath(titleOf(kFrieren)))
                     .entryList({QStringLiteral(".jd-*")}, QDir::Dirs | QDir::Hidden)
                     .size());
    }

    // A transfer cut midway is the file server's doing: it says so, never that AnimeHub has no
    // connection.
    void aCutTransferBlamesTheFileServer() {
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        server_->json("/api/file/abc123/info", "{\"name\":\"a.mp4\",\"size\":5000000}");
        server_->route("GET", "/api/file/abc123", [](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.drop = true};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        // aria2 tries five times, five seconds apart, before it gives up.
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, 2 * kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Connection);
        QCOMPARE(taskOf(*id)->issueProvider, api::Provider::Pixeldrain);
    }

    void pausesAndResumes() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega(32 * 1024); // ~3.2 MB/s: long enough to pause mid-transfer
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = *manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                           QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(id)->bytesDone > 0, kTimeout);
        manager_->pause(id);
        QCOMPARE(taskOf(id)->state, TaskState::Paused);
        QTest::qWait(300);
        const auto paused_at = taskOf(id)->bytesDone;
        QTest::qWait(300);
        QCOMPARE(taskOf(id)->bytesDone, paused_at);
        // Asking for the episode again resumes the same task.
        QCOMPARE(*manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                    QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual),
                 id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        QCOMPARE(sha256File(taskOf(id)->targetPath), vectors().value(u"plainSha256").toString());
    }

    void cancellingRemovesThePartialFiles() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega(8 * 1024);
        const auto id = *manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                           QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(id)->bytesDone > 0, kTimeout);
        QVERIFY(!leftovers(downloads_).isEmpty());
        manager_->cancel(id);
        QCOMPARE(taskOf(id)->state, TaskState::Cancelled);
        // aria2 lets go of the files once it has stopped, later on a slow machine.
        QTRY_VERIFY_WITH_TIMEOUT(leftovers(downloads_).isEmpty(), kTimeout);
        // A cancelled episode can be queued again.
        QVERIFY(manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                  QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual));
    }

    void resumesAfterARestart() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        // The first run stalls after 1 MiB, so it is surely unfinished when AnimeHub closes.
        server_->file("/files/episode", encrypted(), 64 * 1024, 1024 * 1024);
        const auto id = *manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                           QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(id)->bytesDone >= 1024 * 1024, kTimeout);
        QTest::qWait(1500); // aria2 saves its progress every second
        const auto resumed_from = taskOf(id)->bytesDone;
        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
        manager_.reset();
        aria2_.reset();
        QCOMPARE(leftovers(downloads_).size(), 2); // the partial file and aria2's control file

        server_->file("/files/episode", encrypted());
        const auto before = server_->requests().size();
        makeManager();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        QCOMPARE(sha256File(taskOf(id)->targetPath), vectors().value(u"plainSha256").toString());
        // aria2 first probes the size with a plain GET it drops at once; the transfer itself
        // continues past the bytes already on disk and never starts over.
        qint64 resumed_at = -1;
        for (auto it = server_->requests().begin() + before; it != server_->requests().end();
             ++it) {
            const auto range = it->headers.value("range");
            if (it->path != "/files/episode" || range.isEmpty()) {
                continue;
            }
            const auto first = range.mid(6).split('-').first().toLongLong();
            QVERIFY2(first > 0, range.constData());
            resumed_at = std::max(resumed_at, first);
        }
        QVERIFY2(resumed_at >= resumed_from,
                 qPrintable(QStringLiteral("resumed at %1, %2 bytes were on disk")
                                .arg(resumed_at)
                                .arg(resumed_from)));
    }

    void finishesATransferThatCompletedWhileClosed() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        // A whole encrypted file without aria2's control file: the transfer ended while
        // AnimeHub was not looking. Nothing needs to be downloaded again.
        const auto folder = downloads_ + QStringLiteral("/Sousou no Frieren");
        QVERIFY(QDir().mkpath(folder));
        auto created = repository_->create(QStringLiteral("sousou-no-frieren"), 1,
                                           QStringLiteral("Sousou no Frieren"), api::Audio::Sub,
                                           TaskOrigin::Manual,
                                           folder + QStringLiteral("/Sousou no Frieren - 01.mp4"));
        QVERIFY(created);
        created->provider = api::Provider::Mega;
        created->sourceId = QStringLiteral("STRBjZya");
        QVERIFY(repository_->save(*created));
        QFile partial(created->targetPath + QStringLiteral(".mega"));
        QVERIFY(partial.open(QIODevice::WriteOnly));
        partial.write(encrypted());
        partial.close();

        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
        manager_.reset();
        aria2_.reset();
        makeManager();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        QCOMPARE(server_->count("/files/episode"), 0);
        QCOMPARE(sha256File(created->targetPath), vectors().value(u"plainSha256").toString());
    }

    void downloadsAgainWhenTheFileIsCorrupt() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        auto broken = encrypted();
        broken[1000] = static_cast<char>(broken[1000] ^ 0x5a);
        server_->file("/files/episode", broken);
        QSignalSpy failed(manager_.get(), &DownloadManager::taskFailed);
        const auto id = *manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                                           QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, kTimeout * 2);
        QCOMPARE(taskOf(id)->issue, TaskIssue::Integrity);
        QCOMPARE(mega_calls_, 3);
        QVERIFY(!QFileInfo::exists(taskOf(id)->targetPath));
    }

    void refusesADuplicateAndKeepsTheQueueAcrossRestarts() {
        resolveTo(resolution({}));
        const auto first =
            manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                              QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        const auto second =
            manager_->enqueue(QStringLiteral("sousou-no-frieren"), 1,
                              QStringLiteral("Sousou no Frieren"), TaskOrigin::Manual);
        QCOMPARE(*first, *second);
        QCOMPARE(repository_->all()->size(), 1);
    }

    void runsTheQueueSeriesBySeriesInEpisodeOrder() {
        max_concurrent_ = 1;
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        serveMega();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto frieren = enqueueMany(kFrieren, {3, 1, 2, 1});
        QVERIFY(frieren);
        QCOMPARE(frieren->added, 3);
        QCOMPARE(frieren->restarted, 0);
        QVERIFY(manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual));
        // A later episode joins its series, ahead of the series that arrived after it.
        QCOMPARE(enqueueMany(kFrieren, {4})->added, 1);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 5, kTimeout * 2);
        QCOMPARE(resolved(),
                 (QList<Episode>{
                     {kFrieren, 1}, {kFrieren, 2}, {kFrieren, 3}, {kFrieren, 4}, {kBebop, 1}}));
        for (const auto& task : manager_->tasks()) {
            QCOMPARE(sha256File(task.targetPath), vectors().value(u"plainSha256").toString());
        }
    }

    void queueingNeverStopsARunningTransfer() {
        max_concurrent_ = 1;
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        server_->file("/files/episode", encrypted(), 64 * 1024, 1024 * 1024); // never ends
        const auto running = *manager_->enqueue(kFrieren, 5, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(running)->bytesDone > 0, kTimeout);
        QCOMPARE(enqueueMany(kFrieren, {1, 2})->added, 2);
        QCOMPARE(enqueueMany(kBebop, {1})->added, 1);
        QTest::qWait(300);
        QCOMPARE(taskOf(running)->state, TaskState::Downloading);
        QCOMPARE(taskFor(kFrieren, 1)->state, TaskState::Queued);
        QCOMPARE(listed(),
                 (QList<Episode>{{kFrieren, 1}, {kFrieren, 2}, {kFrieren, 5}, {kBebop, 1}}));
    }

    void reordersTheSeriesAndKeepsTheOrderAcrossRestarts() {
        QVERIFY(enqueueMany(kFrieren, {1, 2}));
        QVERIFY(enqueueMany(kBebop, {1}));
        QVERIFY(enqueueMany(kDandadan, {2, 1}));
        manager_->pauseAll(); // nothing needs to run here
        QCOMPARE(listed(),
                 (QList<Episode>{
                     {kFrieren, 1}, {kFrieren, 2}, {kBebop, 1}, {kDandadan, 1}, {kDandadan, 2}}));
        // Unknown series are ignored; the ones left out follow in their order.
        manager_->reorder({kDandadan, QStringLiteral("unknown"), kFrieren});
        const QList<Episode> reordered{
            {kDandadan, 1}, {kDandadan, 2}, {kFrieren, 1}, {kFrieren, 2}, {kBebop, 1}};
        QCOMPARE(listed(), reordered);
        restart();
        QCOMPARE(listed(), reordered);
        // A new series goes last; a new episode joins its series.
        QVERIFY(manager_->enqueueMany(QStringLiteral("another"), {1}, QStringLiteral("Another"),
                                      TaskOrigin::Manual));
        QVERIFY(enqueueMany(kFrieren, {3}));
        manager_->pauseAll();
        QCOMPARE(listed(), (QList<Episode>{{kDandadan, 1},
                                           {kDandadan, 2},
                                           {kFrieren, 1},
                                           {kFrieren, 2},
                                           {kFrieren, 3},
                                           {kBebop, 1},
                                           {QStringLiteral("another"), 1}}));
    }

    void keepsTheSeriesTogetherInAQueueFromAnEarlierVersion() {
        // Earlier versions numbered each task on its own: Frieren 1, Cowboy Bebop 1, Frieren 5.
        qint64 order = 0;
        for (const auto& [slug, number] :
             QList<Episode>{{kFrieren, 1}, {kBebop, 1}, {kFrieren, 5}}) {
            auto task = repository_->create(
                slug, number, titleOf(slug), api::Audio::Sub, TaskOrigin::Manual,
                downloads_ + QStringLiteral("/%1 - %2").arg(slug).arg(number));
            QVERIFY(task);
            task->state = TaskState::Paused;
            task->queueOrder = ++order;
            QVERIFY(repository_->save(*task));
        }
        restart();
        // Frieren keeps its place when its first episode leaves the queue.
        manager_->cancel(taskFor(kFrieren, 1)->id);
        QCOMPARE(listed(), (QList<Episode>{{kFrieren, 5}, {kBebop, 1}, {kFrieren, 1}}));
    }

    void prioritizingTakesTheSlotAndTheOthersKeepTheirBytes() {
        max_concurrent_ = 1;
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        // Frieren stalls after 1 MiB, so it is surely unfinished when it gives way.
        server_->file("/files/episode", encrypted(), 64 * 1024, 1024 * 1024);
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/bebop1")}}),
                  kBebop);
        const auto data = plaintext();
        server_->json("/api/file/bebop1/info", QByteArrayLiteral("{\"name\":\"b.mp4\",\"size\":") +
                                                   QByteArray::number(data.size()) + '}');
        server_->file("/api/file/bebop1", data);
        const auto frieren = *manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto bebop = *manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(frieren)->bytesDone >= 1024 * 1024, kTimeout);
        QTest::qWait(1500); // aria2 saves its progress every second
        QCOMPARE(taskOf(bebop)->state, TaskState::Queued);
        const auto kept = taskOf(frieren)->bytesDone;
        const auto before = server_->requests().size();

        manager_->prioritize(kBebop);
        QCOMPARE(taskOf(frieren)->state, TaskState::Queued);
        QCOMPARE(listed().first(), (Episode{kBebop, 1}));
        server_->file("/files/episode", encrypted());
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(bebop)->state, TaskState::Completed, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(frieren)->state, TaskState::Completed, kTimeout);
        QCOMPARE(sha256File(taskOf(frieren)->targetPath),
                 vectors().value(u"plainSha256").toString());
        const auto resumed_at = resumedAt("/files/episode", before);
        QVERIFY2(
            resumed_at >= kept,
            qPrintable(
                QStringLiteral("resumed at %1, %2 bytes were kept").arg(resumed_at).arg(kept)));
    }

    void pausesAndResumesASeries() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        server_->file("/files/episode", encrypted(), 64 * 1024, 1024 * 1024);
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        QCOMPARE(enqueueMany(kFrieren, {1, 2, 3})->added, 3);
        QTRY_VERIFY_WITH_TIMEOUT(
            taskFor(kFrieren, 1)->bytesDone > 0 && taskFor(kFrieren, 2)->bytesDone > 0, kTimeout);
        manager_->pauseSeries(kFrieren);
        for (const auto& task : manager_->tasks()) {
            QCOMPARE(task.state, TaskState::Paused);
        }
        QTest::qWait(300);
        QCOMPARE(taskFor(kFrieren, 3)->state, TaskState::Paused); // its slot stayed free
        QVERIFY(!resolved().contains(Episode{kFrieren, 3}));

        server_->file("/files/episode", encrypted());
        manager_->resumeSeries(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, kTimeout * 2);
        for (const auto& task : manager_->tasks()) {
            QCOMPARE(sha256File(task.targetPath), vectors().value(u"plainSha256").toString());
        }
    }

    void resumingAllLeavesWhatWasPausedOnItsOwn() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        serveMega();
        server_->file("/files/episode", encrypted(), 64 * 1024, 1024 * 1024);
        QVERIFY(enqueueMany(kFrieren, {1}));
        QVERIFY(enqueueMany(kBebop, {1}));
        manager_->pauseSeries(kBebop);
        manager_->pauseAll();
        QCOMPARE(taskFor(kFrieren, 1)->state, TaskState::Paused);

        // Also after a restart: Frieren goes on, Cowboy Bebop waits to be resumed on its own.
        restart();
        manager_->resumeAll();
        QVERIFY(taskFor(kFrieren, 1)->state != TaskState::Paused);
        QCOMPARE(taskFor(kBebop, 1)->state, TaskState::Paused);

        // With nothing paused all together, resuming all resumes the rest.
        manager_->resumeAll();
        QVERIFY(taskFor(kBebop, 1)->state != TaskState::Paused);
    }

    void retriesTheFailedEpisodesOfASeries() {
        resolveTo(resolution({}));
        resolveTo(resolution({}), kBebop);
        QSignalSpy failed(manager_.get(), &DownloadManager::taskFailed);
        QVERIFY(enqueueMany(kFrieren, {1, 2}));
        QVERIFY(enqueueMany(kBebop, {1}));
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 3, kTimeout);

        resolveTo(resolution({{"MEGA", megaUrl()}}));
        resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        serveMega();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        manager_->retryFailed(kFrieren);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 2, kTimeout);
        QCOMPARE(taskFor(kFrieren, 1)->state, TaskState::Completed);
        QCOMPARE(taskFor(kFrieren, 2)->state, TaskState::Completed);
        QCOMPARE(taskFor(kBebop, 1)->state, TaskState::Failed);

        // Asking for the series again restarts its failed episode and adds the new one.
        const auto again = enqueueMany(kBebop, {1, 2});
        QCOMPARE(again->added, 1);
        QCOMPARE(again->restarted, 1);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 4, kTimeout);
    }

    void cancellingASeriesRemovesItsPartialFilesOnly() {
        max_concurrent_ = 1;
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        resolveTo(resolution({{"MEGA", megaUrl()}}), kBebop);
        serveMega();
        server_->file("/files/episode", encrypted(), 64 * 1024, 1024 * 1024);
        QVERIFY(enqueueMany(kFrieren, {1, 2}));
        QVERIFY(enqueueMany(kBebop, {1}));
        QTRY_VERIFY_WITH_TIMEOUT(taskFor(kFrieren, 1)->bytesDone > 0, kTimeout);
        // Frieren 1 gives way and waits in line with its partial file, without a transfer.
        manager_->prioritize(kBebop);
        QTRY_VERIFY_WITH_TIMEOUT(taskFor(kBebop, 1)->bytesDone > 0, kTimeout);
        const auto frieren_folder = QDir(downloads_).filePath(titleOf(kFrieren));
        QVERIFY(!leftovers(frieren_folder).isEmpty());

        manager_->cancelSeries(kFrieren);
        QCOMPARE(taskFor(kFrieren, 1)->state, TaskState::Cancelled);
        QCOMPARE(taskFor(kFrieren, 2)->state, TaskState::Cancelled);
        QTRY_VERIFY_WITH_TIMEOUT(leftovers(frieren_folder).isEmpty(), kTimeout);
        QCOMPARE(taskFor(kBebop, 1)->state, TaskState::Downloading);
        QVERIFY(!leftovers(QDir(downloads_).filePath(titleOf(kBebop))).isEmpty());
    }

    void forgetsTheFinishedRowsOfASeries() {
        const auto folder = downloads_ + QStringLiteral("/Sousou no Frieren");
        QVERIFY(QDir().mkpath(folder));
        const auto seed = [&](const QString& slug, double number, TaskState state) {
            auto task = repository_->create(
                slug, number, titleOf(slug), api::Audio::Sub, TaskOrigin::Manual,
                folder + QStringLiteral("/%1 - %2.mp4").arg(slug).arg(number));
            task->state = state;
            task->finishedAt = QDateTime::currentDateTimeUtc();
            QVERIFY(repository_->save(*task));
        };
        seed(kFrieren, 1, TaskState::Completed);
        seed(kFrieren, 2, TaskState::Cancelled);
        seed(kFrieren, 3, TaskState::Failed);
        seed(kFrieren, 4, TaskState::Paused);
        seed(kBebop, 1, TaskState::Completed);
        const auto completed_file = folder + QStringLiteral("/sousou-no-frieren - 1.mp4");
        const auto failed_partial = folder + QStringLiteral("/sousou-no-frieren - 3.mp4.mega");
        for (const auto& path : {completed_file, failed_partial}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
        }
        restart();

        manager_->forgetSeries(kFrieren);
        QCOMPARE(listed(), (QList<Episode>{{kFrieren, 4}, {kBebop, 1}}));
        QCOMPARE(repository_->all()->size(), 2);
        QTRY_VERIFY(!QFileInfo::exists(failed_partial));
        QVERIFY(QFileInfo::exists(completed_file)); // the list only; never the episode itself
    }

    void aria2RpcBypassesApplicationProxy() {
        const auto dead = closedPort();
        QVERIFY(dead.isValid());
        const auto previous = QNetworkProxy::applicationProxy();
        const auto restore = qScopeGuard([&] { QNetworkProxy::setApplicationProxy(previous); });
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy,
                                                         QStringLiteral("127.0.0.1"),
                                                         static_cast<quint16>(dead.port())));

        Aria2 isolated(QStringLiteral(ANIMEHUB_ARIA2_EXECUTABLE), "AnimeHub-Desktop-Test");
        QSignalSpy ready(&isolated, &Aria2::ready);
        QSignalSpy failed(&isolated, &Aria2::failed);
        isolated.start();
        QTRY_VERIFY2_WITH_TIMEOUT(ready.size() == 1 || failed.size() == 1, "no aria2 answer",
                                  kTimeout);
        QVERIFY2(failed.isEmpty(),
                 failed.isEmpty() ? "" : qPrintable(failed.first().first().toString()));
        QVERIFY(isolated.isReady());

        bool stopped = false;
        isolated.shutdown([&] { stopped = true; }, false);
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 8000);
    }

    void resumingMultiplePausedTasksRespectsMaxConcurrent() {
        max_concurrent_ = 1;
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        // Stall at 512 KiB so each transfer stays active while we pause it and keep its aria2 gid.
        server_->file("/files/episode", encrypted(), 64 * 1024, 512 * 1024);
        const auto enqueued = enqueueMany(kFrieren, {1, 2, 3});
        QVERIFY(enqueued);
        QCOMPARE(enqueued->added, 3);

        for (const double number : {1.0, 2.0, 3.0}) {
            QTRY_VERIFY_WITH_TIMEOUT(taskFor(kFrieren, number)->state == TaskState::Downloading &&
                                         taskFor(kFrieren, number)->bytesDone > 0,
                                     kTimeout);
            manager_->pause(taskFor(kFrieren, number)->id);
            QCOMPARE(taskFor(kFrieren, number)->state, TaskState::Paused);
        }
        QTest::qWait(300); // let aria2 finish pausing the last transfer before unpausing

        int peak_running = 0;
        const auto count_running = [this] {
            int active = 0;
            for (const auto& task : manager_->tasks()) {
                if (task.state == TaskState::Resolving || task.state == TaskState::Downloading ||
                    task.state == TaskState::Verifying) {
                    ++active;
                }
            }
            return active;
        };
        QObject guard;
        connect(manager_.get(), &DownloadManager::taskChanged, &guard,
                [&] { peak_running = std::max(peak_running, count_running()); });

        server_->file("/files/episode", encrypted());
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        manager_->resumeSeries(kFrieren);
        peak_running = std::max(peak_running, count_running());
        QCOMPARE(taskFor(kFrieren, 1)->state, TaskState::Downloading);
        QCOMPARE(taskFor(kFrieren, 2)->state, TaskState::Queued);
        QCOMPARE(taskFor(kFrieren, 3)->state, TaskState::Queued);

        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, kTimeout * 2);
        QCOMPARE(peak_running, 1);
        // Existing paused aria2 gids were unpaused in place without re-resolving or duplicating.
        QCOMPARE(resolved().size(), 3);
        for (const auto& task : manager_->tasks()) {
            QCOMPARE(task.state, TaskState::Completed);
            QCOMPARE(sha256File(task.targetPath), vectors().value(u"plainSha256").toString());
        }
    }

    void raisingMaxConcurrentStartsWaitingTaskWithoutStoppingRunningOnLower() {
        max_concurrent_ = 1;
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        server_->file("/files/episode", encrypted(), 64 * 1024, 512 * 1024);
        const auto enqueued = enqueueMany(kFrieren, {1, 2});
        QVERIFY(enqueued);
        QCOMPARE(enqueued->added, 2);

        QTRY_VERIFY_WITH_TIMEOUT(taskFor(kFrieren, 1)->state == TaskState::Downloading &&
                                     taskFor(kFrieren, 1)->bytesDone > 0,
                                 kTimeout);
        QCOMPARE(taskFor(kFrieren, 2)->state, TaskState::Queued);

        max_concurrent_ = 2;
        manager_->reconcileConcurrency();
        QTRY_VERIFY_WITH_TIMEOUT(taskFor(kFrieren, 2)->state == TaskState::Downloading &&
                                     taskFor(kFrieren, 2)->bytesDone > 0,
                                 kTimeout);
        QCOMPARE(taskFor(kFrieren, 1)->state, TaskState::Downloading);

        // Lowering maxConcurrent must never stop already-running transfers.
        max_concurrent_ = 1;
        manager_->reconcileConcurrency();
        QTest::qWait(250);
        QCOMPARE(taskFor(kFrieren, 1)->state, TaskState::Downloading);
        QCOMPARE(taskFor(kFrieren, 2)->state, TaskState::Downloading);
    }

    void reEnqueuingCompletedEpisodeReplacesStaleCompletedRow() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        const auto first = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(first);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*first)->state, TaskState::Completed, kTimeout);
        QVERIFY(QFile::remove(taskOf(*first)->targetPath));

        // Re-downloading via enqueueMany (AnimePage flow) removes the stale Completed row.
        const auto second_batch = enqueueMany(kFrieren, {1});
        QVERIFY(second_batch);
        QCOMPARE(second_batch->added, 1);
        QVERIFY(!taskOf(*first));
        QCOMPARE(manager_->tasks().size(), 1);
        QCOMPARE(repository_->all()->size(), 1);
        const auto second_id = manager_->tasks().first().id;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(second_id)->state, TaskState::Completed, kTimeout);
        QCOMPARE(manager_->tasks().size(), 1);
        QCOMPARE(repository_->all()->size(), 1);
        QCOMPARE(sha256File(taskOf(second_id)->targetPath),
                 vectors().value(u"plainSha256").toString());

        // Re-downloading via single enqueue() also replaces the prior Completed row.
        QVERIFY(QFile::remove(taskOf(second_id)->targetPath));
        const auto third = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(third);
        QVERIFY(*third != second_id);
        QVERIFY(!taskOf(second_id));
        QCOMPARE(manager_->tasks().size(), 1);
        QCOMPARE(repository_->all()->size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*third)->state, TaskState::Completed, kTimeout);
        QCOMPARE(manager_->tasks().size(), 1);
        QCOMPARE(repository_->all()->size(), 1);
    }

    void retryingTransferItQuotaWaitClearsCooldownImmediately() {
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        server_->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            ++transfer_calls_;
            return HttpTestServer::Response{.body = "[{\"e\":-17,\"tl\":900}]"};
        });
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*id)->state, TaskState::Waiting, kTimeout);
        QCOMPARE(taskOf(*id)->issue, TaskIssue::Quota);
        QVERIFY(!manager_->megaQuota());
        QCOMPARE(transfer_calls_, 1);

        serveTransfer();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        manager_->retry(*id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kTimeout);
        QVERIFY(transfer_calls_ >= 2);
        QCOMPARE(taskOf(*id)->state, TaskState::Completed);
        QCOMPARE(taskOf(*id)->provider, api::Provider::TransferIt);
        QCOMPARE(sha256File(taskOf(*id)->targetPath), vectors().value(u"plainSha256").toString());
    }

    void jdMultiFileCompletionRegistersCleanlyAndDbFailureFailsComplete() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto handed = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(handed);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        const auto stage = taskOf(*handed)->engineDestination;
        for (const auto* name : {"part1.mp4", "part2.mkv"}) {
            QFile media(QDir(stage).filePath(QString::fromLatin1(name)));
            QVERIFY(media.open(QIODevice::WriteOnly));
            QCOMPARE(media.write("12345678"), 8);
            media.close();
        }
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*handed)->state, TaskState::Completed, kTimeout);
        const auto locations = library_->episodeLocations(kFrieren, 1);
        QVERIFY(locations);
        QCOMPARE(locations->size(), 2);
        QVERIFY(!QFileInfo::exists(stage));

        // When setEpisodeFile fails during native complete(), the task must fail with Storage
        // rather than falsely completing, while preserving the downloaded file on disk.
        engine_ = DownloadEngine::Native;
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/bebop1")}}),
                  kBebop);
        server_->json("/api/file/bebop1/info", "{\"name\":\"b.mp4\",\"size\":8}");
        server_->route("GET", "/api/file/bebop1", [this](const HttpTestServer::Request&) {
            (void)database_->run(QStringLiteral("DELETE FROM anime WHERE slug = ?"), {kBebop});
            return HttpTestServer::Response{.body = "video123"};
        });
        const auto native = manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(native);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*native)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*native)->issue, TaskIssue::Storage);
        QVERIFY(taskOf(*native)->issueDetail.contains(
            QStringLiteral("No se pudo guardar el vídeo en la biblioteca")));
        QVERIFY(QFileInfo::exists(episodePath(kBebop, 1) + QStringLiteral(".mp4")));
    }

    void jdMultiFileDbFailureRollsBackMovedFilesToStaging() {
        engine_ = DownloadEngine::JDownloaderLocal;
        auto& jd = jds_.emplace_back();
        jd.install(*server_);
        resolveTo(
            resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/test1234")}}));
        const auto handed = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(handed);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kTimeout);
        const auto stage = taskOf(*handed)->engineDestination;
        QStringList staged_files;
        for (const auto* name : {"part1.mp4", "part2.mkv"}) {
            const auto path = QDir(stage).filePath(QString::fromLatin1(name));
            QFile media(path);
            QVERIFY(media.open(QIODevice::WriteOnly));
            QCOMPARE(media.write("12345678"), 8);
            media.close();
            staged_files.append(path);
        }
        QVERIFY(database_->run(QStringLiteral("DELETE FROM anime WHERE slug = ?"), {kFrieren}));
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*handed)->state, TaskState::Failed, kTimeout);
        QCOMPARE(taskOf(*handed)->issue, TaskIssue::Storage);
        QCOMPARE(taskOf(*handed)->issueDetail,
                 QStringLiteral("No se pudo guardar el vídeo en la biblioteca."));
        // Both files must have been rolled back into staging, with nothing orphaned in target dir.
        for (const auto& path : staged_files) {
            QVERIFY(QFileInfo::exists(path));
        }
        QVERIFY(!QFileInfo::exists(episodePath(kFrieren, 1) + QStringLiteral(".mp4")));
        QVERIFY(!QFileInfo::exists(episodePath(kFrieren, 1) + QStringLiteral(".mkv")));
    }

    void enqueueOnlyAndAutostartOffLeaveItemsQueuedWithZeroActive() {
        const QByteArray payload(16 * 1024, 'A');
        const auto expected_sha = QString::fromLatin1(
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
        const auto serve_pixeldrain = [&](const QByteArray& id) {
            server_->json("/api/file/" + id + "/info",
                          QByteArrayLiteral("{\"name\":\"ep.mp4\",\"size\":") +
                              QByteArray::number(payload.size()) + '}');
            server_->file("/api/file/" + id, payload);
        };
        serve_pixeldrain("pd1");
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/pd1")}}));
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/pd1")}}),
                  kBebop);

        // EnqueuePolicy::EnqueueOnly leaves tasks Queued with zero active transfers.
        const auto ep1 = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual,
                                           EnqueuePolicy::EnqueueOnly);
        QVERIFY(ep1);
        const auto batch =
            manager_->enqueueMany(kFrieren, {2, 3}, titleOf(kFrieren), TaskOrigin::Manual, {},
                                  std::nullopt, EnqueuePolicy::EnqueueOnly);
        QVERIFY(batch);
        QCOMPARE(batch->added, 2);
        QVERIFY(!batch->started);
        QVERIFY(!manager_->queueRunning());
        QTest::qWait(250);
        for (const double number : {1.0, 2.0, 3.0}) {
            QCOMPARE(taskFor(kFrieren, number)->state, TaskState::Queued);
            QVERIFY(!taskFor(kFrieren, number)->forced);
        }
        QCOMPARE(resolved().size(), 0);

        // Explicitly starting the queue downloads and completes all queued tasks.
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        manager_->setQueueRunning(true);
        QVERIFY(manager_->queueRunning());
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, kTimeout);
        for (const double number : {1.0, 2.0, 3.0}) {
            QCOMPARE(sha256File(taskFor(kFrieren, number)->targetPath), expected_sha);
        }

        // With enqueueStartsQueue = false, FollowSettings enqueues without starting.
        enqueue_starts_queue_ = false;
        const auto b1 = manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual,
                                          EnqueuePolicy::FollowSettings);
        const auto b2 = manager_->enqueue(kBebop, 2, titleOf(kBebop), TaskOrigin::Manual,
                                          EnqueuePolicy::FollowSettings);
        QVERIFY(b1 && b2);
        QVERIFY(!manager_->queueRunning());
        QTest::qWait(250);
        QCOMPARE(taskOf(*b1)->state, TaskState::Queued);
        QCOMPARE(taskOf(*b2)->state, TaskState::Queued);
        QCOMPARE(resolved().size(), 3); // no new API resolves

        // Forcing one task runs ONLY that forced task while the other stays Queued.
        manager_->forceTask(*b1);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*b1)->state, TaskState::Completed, kTimeout);
        QVERIFY(!taskOf(*b1)->forced); // cleared on completion
        QTest::qWait(200);
        QCOMPARE(taskOf(*b2)->state, TaskState::Queued);

        // Starting the queue completes the remaining queued task.
        manager_->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*b2)->state, TaskState::Completed, kTimeout);
    }

    void globalQueuePauseHoldsNormalTasksWhileForcedRunsInForcedOnlyMode() {
        const QByteArray payload(64 * 1024, 'B');
        const auto expected_sha = QString::fromLatin1(
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
        const auto serve_held = [&](const QByteArray& id, const std::shared_ptr<bool>& release) {
            server_->json("/api/file/" + id + "/info", QByteArrayLiteral("{\"name\":\"") + id +
                                                           QByteArrayLiteral(".mp4\",\"size\":") +
                                                           QByteArray::number(payload.size()) +
                                                           '}');
            server_->route(
                "GET", "/api/file/" + id, [payload, release](const HttpTestServer::Request& req) {
                    const auto range = req.headers.value("range");
                    if (*release) {
                        if (!range.isEmpty() && range.startsWith("bytes=")) {
                            const qint64 first = range.mid(6).split('-').first().toLongLong();
                            return HttpTestServer::Response{
                                .status = 206,
                                .body = payload.mid(first),
                                .headers = {{"Content-Type", "application/octet-stream"},
                                            {"Accept-Ranges", "bytes"},
                                            {"Content-Range",
                                             "bytes " + QByteArray::number(first) + '-' +
                                                 QByteArray::number(payload.size() - 1) + '/' +
                                                 QByteArray::number(payload.size())}}};
                        }
                        return HttpTestServer::Response{
                            .status = 200,
                            .body = payload,
                            .headers = {{"Content-Type", "application/octet-stream"},
                                        {"Accept-Ranges", "bytes"}}};
                    }
                    // Send >= 32 KiB (> aria2's 16 KiB block size) so tellStatus reports bytesDone.
                    return HttpTestServer::Response{
                        .status = 200,
                        .body = payload.left(32 * 1024),
                        .headers = {{"Content-Type", "application/octet-stream"},
                                    {"Accept-Ranges", "bytes"},
                                    {"Content-Length", QByteArray::number(payload.size())}},
                        .hold = true};
                });
        };

        auto release_ep1 = std::make_shared<bool>(false);
        auto release_epf = std::make_shared<bool>(false);
        auto release_fast = std::make_shared<bool>(true);
        serve_held("ep1", release_ep1);
        serve_held("epf", release_epf);
        serve_held("ep2", release_fast);
        serve_held("ep3", release_fast);

        server_->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request& req) {
                const auto number = QJsonDocument::fromJson(req.body)
                                        .object()
                                        .value(u"episodeNumbers")
                                        .toArray()
                                        .first()
                                        .toInt();
                const QString file_id = number == 1   ? QStringLiteral("ep1")
                                        : number == 2 ? QStringLiteral("ep2")
                                        : number == 3 ? QStringLiteral("ep3")
                                                      : QStringLiteral("epf");
                return HttpTestServer::Response{
                    .body = resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/") + file_id}})};
            });

        const auto ep1 = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto epf = manager_->enqueue(kFrieren, 4, titleOf(kFrieren), TaskOrigin::Manual,
                                           EnqueuePolicy::Force);
        QVERIFY(ep1 && epf);
        QTRY_VERIFY_WITH_TIMEOUT(
            taskOf(*ep1)->state == TaskState::Downloading && taskOf(*ep1)->bytesDone > 0 &&
                taskOf(*epf)->state == TaskState::Downloading && taskOf(*epf)->bytesDone > 0,
            kTimeout);
        QCOMPARE(manager_->forcedActiveCount(), 1);

        // Pausing the global queue pauses active normal transfers while keeping forced running.
        QSignalSpy queue_spy(manager_.get(), &DownloadManager::queueStateChanged);
        manager_->setQueueRunning(false);
        QVERIFY(!manager_->queueRunning());
        QVERIFY(queue_spy.size() >= 1);
        QCOMPARE(taskOf(*ep1)->state, TaskState::Paused);
        QVERIFY(taskOf(*ep1)->pausedWithAll);
        QCOMPARE(taskOf(*epf)->state, TaskState::Downloading);
        QVERIFY(taskOf(*epf)->forced);

        // Newly enqueued normal items stay Queued even though enqueueStartsQueue == true.
        const auto ep2 = manager_->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual,
                                           EnqueuePolicy::FollowSettings);
        QVERIFY(ep2);
        QTest::qWait(250);
        QCOMPARE(taskOf(*ep2)->state, TaskState::Queued);

        // Enqueuing with Force runs in forcedOnly mode without starting normal queued items.
        const auto ep3 = manager_->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual,
                                           EnqueuePolicy::Force);
        QVERIFY(ep3);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*ep3)->state, TaskState::Completed, kTimeout);
        QVERIFY(!taskOf(*ep3)->forced);
        QCOMPARE(taskOf(*ep1)->state, TaskState::Paused);
        QCOMPARE(taskOf(*ep2)->state, TaskState::Queued);

        // Complete the held forced transfer while the global queue is still paused.
        server_->push("/api/file/epf", payload.mid(32 * 1024));
        server_->release("/api/file/epf");
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*epf)->state, TaskState::Completed, kTimeout);
        QCOMPARE(manager_->forcedActiveCount(), 0);
        QCOMPARE(taskOf(*ep1)->state, TaskState::Paused);
        QCOMPARE(taskOf(*ep2)->state, TaskState::Queued);

        // Manually pausing a forced task clears its forced flag (in memory and SQLite).
        const auto ep_manual = manager_->enqueue(kFrieren, 5, titleOf(kFrieren), TaskOrigin::Manual,
                                                 EnqueuePolicy::Force);
        QVERIFY(ep_manual);
        QVERIFY(taskOf(*ep_manual)->forced);
        manager_->pause(*ep_manual);
        QCOMPARE(taskOf(*ep_manual)->state, TaskState::Paused);
        QVERIFY(!taskOf(*ep_manual)->forced);
        QVERIFY(!(**repository_->task(*ep_manual)).forced);

        // forceSeries forces all unfinished tasks of one series while leaving other series Queued.
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/ep2")}}),
                  kBebop);
        const auto bebop_batch =
            manager_->enqueueMany(kBebop, {1, 2}, titleOf(kBebop), TaskOrigin::Manual);
        QVERIFY(bebop_batch);
        QVERIFY(!bebop_batch->started);
        QCOMPARE(taskFor(kBebop, 1)->state, TaskState::Queued);
        QCOMPARE(taskFor(kBebop, 2)->state, TaskState::Queued);
        manager_->forceSeries(kBebop);
        QTRY_COMPARE_WITH_TIMEOUT(taskFor(kBebop, 1)->state, TaskState::Completed, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskFor(kBebop, 2)->state, TaskState::Completed, kTimeout);
        QVERIFY(!taskFor(kBebop, 1)->forced);
        QVERIFY(!taskFor(kBebop, 2)->forced);
        QCOMPARE(taskOf(*ep2)->state, TaskState::Queued);

        // Resuming the global queue resumes paused-with-all normal tasks and queued normal tasks,
        // leaving manually paused ep_manual paused.
        *release_ep1 = true;
        server_->release("/api/file/ep1");
        manager_->setQueueRunning(true);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*ep1)->state, TaskState::Completed, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*ep2)->state, TaskState::Completed, kTimeout);
        QCOMPARE(sha256File(taskOf(*ep1)->targetPath), expected_sha);
        QCOMPARE(taskOf(*ep_manual)->state, TaskState::Paused);
    }

    void forcedDownloadsRespectJd2SlotMathAndPersistence() {
        max_concurrent_ = 2;
        max_extra_forced_ = 5;
        const QByteArray payload(64 * 1024, 'C');
        const auto serve_held = [&](const QByteArray& id) {
            server_->json("/api/file/" + id + "/info", QByteArrayLiteral("{\"name\":\"") + id +
                                                           QByteArrayLiteral(".mp4\",\"size\":") +
                                                           QByteArray::number(payload.size()) +
                                                           '}');
            server_->route("GET", "/api/file/" + id, [payload](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .status = 200,
                    .body = payload.left(32 * 1024),
                    .headers = {{"Content-Type", "application/octet-stream"},
                                {"Accept-Ranges", "bytes"},
                                {"Content-Length", QByteArray::number(payload.size())}},
                    .hold = true};
            });
        };
        serve_held("f1");
        serve_held("f2");
        serve_held("f3");
        serve_held("n4");

        server_->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request& req) {
                const auto number = QJsonDocument::fromJson(req.body)
                                        .object()
                                        .value(u"episodeNumbers")
                                        .toArray()
                                        .first()
                                        .toInt();
                const QString file_id = number == 1   ? QStringLiteral("f1")
                                        : number == 2 ? QStringLiteral("f2")
                                        : number == 3 ? QStringLiteral("f3")
                                                      : QStringLiteral("n4");
                return HttpTestServer::Response{
                    .body = resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/") + file_id}})};
            });

        // Force 3 tasks while maxConcurrent = 2, plus 1 normal queued task (#4).
        const auto f1 = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual,
                                          EnqueuePolicy::Force);
        const auto f2 = manager_->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual,
                                          EnqueuePolicy::Force);
        const auto f3 = manager_->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual,
                                          EnqueuePolicy::Force);
        const auto n4 = manager_->enqueue(kFrieren, 4, titleOf(kFrieren), TaskOrigin::Manual,
                                          EnqueuePolicy::FollowSettings);
        QVERIFY(f1 && f2 && f3 && n4);

        // Verify forced flag persisted in SQLite.
        QVERIFY((**repository_->task(*f1)).forced);
        QVERIFY(!(**repository_->task(*n4)).forced);

        // All 3 forced tasks run simultaneously (3 <= 2 + 5), while normal #4 stays Queued (3 >=
        // 2).
        QTRY_VERIFY_WITH_TIMEOUT(
            taskOf(*f1)->state == TaskState::Downloading && taskOf(*f1)->bytesDone > 0 &&
                taskOf(*f2)->state == TaskState::Downloading && taskOf(*f2)->bytesDone > 0 &&
                taskOf(*f3)->state == TaskState::Downloading && taskOf(*f3)->bytesDone > 0,
            kTimeout);
        QCOMPARE(manager_->forcedActiveCount(), 3);
        QTest::qWait(250);
        QCOMPARE(taskOf(*n4)->state, TaskState::Queued);

        // Finish forced #1 -> 2 forced still active (running == 2 >= 2) -> #4 STILL stays Queued!
        server_->push("/api/file/f1", payload.mid(32 * 1024));
        server_->release("/api/file/f1");
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*f1)->state, TaskState::Completed, kTimeout);
        QVERIFY(!taskOf(*f1)->forced);
        QCOMPARE(manager_->forcedActiveCount(), 2);
        QTest::qWait(300);
        QCOMPARE(taskOf(*n4)->state, TaskState::Queued);

        // Finish forced #2 -> 1 forced still active (running == 1 < 2) -> #4 starts immediately!
        server_->push("/api/file/f2", payload.mid(32 * 1024));
        server_->release("/api/file/f2");
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*f2)->state, TaskState::Completed, kTimeout);
        QCOMPARE(manager_->forcedActiveCount(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(
            taskOf(*n4)->state == TaskState::Downloading && taskOf(*n4)->bytesDone > 0, kTimeout);

        // Finish remaining tasks cleanly.
        server_->push("/api/file/f3", payload.mid(32 * 1024));
        server_->release("/api/file/f3");
        server_->push("/api/file/n4", payload.mid(32 * 1024));
        server_->release("/api/file/n4");
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*f3)->state, TaskState::Completed, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*n4)->state, TaskState::Completed, kTimeout);
        QCOMPARE(manager_->forcedActiveCount(), 0);
    }

    void scheduleWindowClosePausesNormalWhileForcedFinishesAndReopenResumes() {
        const auto tz = QTimeZone::fromSecondsAheadOfUtc(2 * 3600);
        auto mock_now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(6, 58, 0),
                                                    tz); // inside 23:00-07:00
        now_local_ = [mock_now] { return *mock_now; };
        schedule_.mode = ScheduleMode::Window;
        schedule_.startMinute = 23 * 60;
        schedule_.endMinute = 7 * 60;
        schedule_.daysMask = kAllDaysMask;
        restart();

        QVERIFY(!manager_->scheduleBlocked());
        QVERIFY(!manager_->nextScheduleStart().isValid());

        const QByteArray payload(64 * 1024, 'D');
        const auto expected_sha = QString::fromLatin1(
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
        auto release_normal = std::make_shared<bool>(false);
        const auto serve_resumable = [&](const QByteArray& id,
                                         const std::shared_ptr<bool>& release) {
            server_->json("/api/file/" + id + "/info", QByteArrayLiteral("{\"name\":\"") + id +
                                                           QByteArrayLiteral(".mp4\",\"size\":") +
                                                           QByteArray::number(payload.size()) +
                                                           '}');
            server_->route(
                "GET", "/api/file/" + id, [payload, release](const HttpTestServer::Request& req) {
                    const auto range = req.headers.value("range");
                    if (*release) {
                        if (!range.isEmpty() && range.startsWith("bytes=")) {
                            const qint64 first = range.mid(6).split('-').first().toLongLong();
                            return HttpTestServer::Response{
                                .status = 206,
                                .body = payload.mid(first),
                                .headers = {{"Content-Type", "application/octet-stream"},
                                            {"Accept-Ranges", "bytes"},
                                            {"Content-Range",
                                             "bytes " + QByteArray::number(first) + '-' +
                                                 QByteArray::number(payload.size() - 1) + '/' +
                                                 QByteArray::number(payload.size())}}};
                        }
                        return HttpTestServer::Response{
                            .status = 200,
                            .body = payload,
                            .headers = {{"Content-Type", "application/octet-stream"},
                                        {"Accept-Ranges", "bytes"}}};
                    }
                    return HttpTestServer::Response{
                        .status = 200,
                        .body = payload.left(32 * 1024),
                        .headers = {{"Content-Type", "application/octet-stream"},
                                    {"Accept-Ranges", "bytes"},
                                    {"Content-Length", QByteArray::number(payload.size())}},
                        .hold = true};
                });
        };
        auto hold_forced = std::make_shared<bool>(false);
        auto instant = std::make_shared<bool>(true);
        serve_resumable("norm1", release_normal);
        serve_resumable("forc1", hold_forced);
        serve_resumable("norm2", instant);

        server_->route(
            "POST", "/api/v1/anime/" + kFrieren.toLatin1() + "/downloads/resolve",
            [](const HttpTestServer::Request& req) {
                const auto number = QJsonDocument::fromJson(req.body)
                                        .object()
                                        .value(u"episodeNumbers")
                                        .toArray()
                                        .first()
                                        .toInt();
                const QString file_id = number == 1   ? QStringLiteral("norm1")
                                        : number == 2 ? QStringLiteral("forc1")
                                                      : QStringLiteral("norm2");
                return HttpTestServer::Response{
                    .body = resolution(
                        {{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/") + file_id}})};
            });

        const auto normal1 = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto forced1 = manager_->enqueue(kFrieren, 2, titleOf(kFrieren), TaskOrigin::Manual,
                                               EnqueuePolicy::Force);
        QVERIFY(normal1 && forced1);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(*normal1)->state == TaskState::Downloading &&
                                     taskOf(*normal1)->bytesDone > 0 &&
                                     taskOf(*forced1)->state == TaskState::Downloading &&
                                     taskOf(*forced1)->bytesDone > 0,
                                 kTimeout);
        const auto resolves_before_close = resolved().size();

        // Window closes at 07:00: normal transfer pauses immediately to Queued while forced keeps
        // running to completion.
        QSignalSpy sched_spy(manager_.get(), &DownloadManager::scheduleStateChanged);
        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(7, 0, 0), tz);
        manager_->evaluateSchedule();
        QVERIFY(manager_->scheduleBlocked());
        QCOMPARE(manager_->nextScheduleStart(), QDateTime(QDate(2026, 5, 1), QTime(23, 0, 0), tz));
        QVERIFY(sched_spy.size() >= 1);
        QCOMPARE(taskOf(*normal1)->state, TaskState::Queued);
        QCOMPARE(taskOf(*normal1)->bytesPerSecond, 0);
        QCOMPARE(taskOf(*forced1)->state, TaskState::Downloading);

        // Forced transfer completes even while outside the window.
        server_->push("/api/file/forc1", payload.mid(32 * 1024));
        server_->release("/api/file/forc1");
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*forced1)->state, TaskState::Completed, kTimeout);
        QCOMPARE(sha256File(taskOf(*forced1)->targetPath), expected_sha);

        // Enqueuing a new normal task outside the window holds it in Queued.
        const auto normal2 = manager_->enqueue(kFrieren, 3, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(normal2);
        QTest::qWait(250);
        QCOMPARE(taskOf(*normal1)->state, TaskState::Queued);
        QCOMPARE(taskOf(*normal2)->state, TaskState::Queued);

        // Reopen window at 23:00: paused normal1 resumes cleanly from its paused aria2 gid without
        // re-resolving, and normal2 downloads to completion.
        *release_normal = true;
        server_->release("/api/file/norm1");
        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(23, 0, 0), tz);
        manager_->evaluateSchedule();
        QVERIFY(!manager_->scheduleBlocked());
        QVERIFY(!manager_->nextScheduleStart().isValid());
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*normal1)->state, TaskState::Completed, kTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(*normal2)->state, TaskState::Completed, kTimeout);
        QCOMPARE(sha256File(taskOf(*normal1)->targetPath), expected_sha);
        QCOMPARE(sha256File(taskOf(*normal2)->targetPath), expected_sha);
        // Only norm2 resolved after reopen; norm1 resumed its existing aria2 gid cleanly.
        QCOMPARE(resolved().size(), resolves_before_close + 1);
    }

    void scheduleOverridePersistsUntilNextBoundaryAndOneShotExpiresOnce() {
        const auto tz = QTimeZone::fromSecondsAheadOfUtc(2 * 3600);
        auto mock_now = std::make_shared<QDateTime>(QDate(2026, 5, 1), QTime(14, 0, 0),
                                                    tz); // outside 23:00-07:00
        now_local_ = [mock_now] { return *mock_now; };
        schedule_.mode = ScheduleMode::Window;
        schedule_.startMinute = 23 * 60;
        schedule_.endMinute = 7 * 60;
        schedule_.daysMask = kAllDaysMask;
        restart();

        QVERIFY(manager_->scheduleBlocked());
        QVERIFY(!manager_->scheduleOverridden());

        const QByteArray payload(64 * 1024, 'E');
        server_->json("/api/file/ov1/info", QByteArrayLiteral("{\"name\":\"ov1.mp4\",\"size\":") +
                                                QByteArray::number(payload.size()) + '}');
        server_->route("GET", "/api/file/ov1", [payload](const HttpTestServer::Request&) {
            return HttpTestServer::Response{
                .status = 200,
                .body = payload.left(32 * 1024),
                .headers = {{"Content-Type", "application/octet-stream"},
                            {"Accept-Ranges", "bytes"},
                            {"Content-Length", QByteArray::number(payload.size())}},
                .hold = true};
        });
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/ov1")}}));

        const auto ep1 = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(ep1);
        QTest::qWait(200);
        QCOMPARE(taskOf(*ep1)->state, TaskState::Queued);

        // Explicit "Iniciar cola" outside schedule overrides until next boundary (23:00).
        manager_->setQueueRunning(true, /*override_schedule=*/true);
        QVERIFY(manager_->scheduleOverridden());
        QVERIFY(!manager_->scheduleBlocked());
        QTRY_VERIFY_WITH_TIMEOUT(
            taskOf(*ep1)->state == TaskState::Downloading && taskOf(*ep1)->bytesDone > 0, kTimeout);

        // Subsequent timer evaluations before 23:00 must NOT undo the override.
        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(14, 5, 0), tz);
        manager_->evaluateSchedule();
        QVERIFY(manager_->scheduleOverridden());
        QVERIFY(!manager_->scheduleBlocked());
        QCOMPARE(taskOf(*ep1)->state, TaskState::Downloading);

        // Crossing into the real 23:00 window clears the temporary override.
        *mock_now = QDateTime(QDate(2026, 5, 1), QTime(23, 0, 0), tz);
        manager_->evaluateSchedule();
        QVERIFY(!manager_->scheduleOverridden());
        QVERIFY(!manager_->scheduleBlocked());
        QCOMPARE(taskOf(*ep1)->state, TaskState::Downloading);

        // Next morning 07:00 closes the window cleanly now that the override was cleared.
        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(7, 0, 0), tz);
        manager_->evaluateSchedule();
        QVERIFY(manager_->scheduleBlocked());
        QCOMPARE(taskOf(*ep1)->state, TaskState::Queued);

        // One-shot StartAt emits oneShotScheduleExpired() exactly once when crossed.
        schedule_.mode = ScheduleMode::StartAt;
        schedule_.startAtUtc = QDateTime(QDate(2026, 5, 2), QTime(21, 0, 0), QTimeZone::UTC);
        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(22, 55, 0), tz); // 20:55 UTC
        QSignalSpy expired(manager_.get(), &DownloadManager::oneShotScheduleExpired);
        manager_->evaluateSchedule();
        QVERIFY(manager_->scheduleBlocked());
        QCOMPARE(expired.size(), 0);

        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(23, 0, 0), tz); // 21:00 UTC
        manager_->evaluateSchedule();
        QVERIFY(!manager_->scheduleBlocked());
        QCOMPARE(expired.size(), 1);

        *mock_now = QDateTime(QDate(2026, 5, 2), QTime(23, 5, 0), tz);
        manager_->evaluateSchedule();
        QCOMPARE(expired.size(), 1);
    }
};

QTEST_GUILESS_MAIN(DownloadManagerTest)
#include "download_manager_test.moc"
