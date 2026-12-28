#include "download_test_support.h"
#include "downloads/aria2.h"
#include "network/proxy_config.h"

#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

namespace {

constexpr int kAria2Timeout = 30'000;

// Checks aria2's binary control file (version 1) for at least one completed 1 MiB piece in its
// bitfield (header = 34 bytes before bitfield when infoHashLength == 0).
bool aria2ControlHasCompletedPiece(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray raw = file.read(64);
    if (raw.size() <= 34) {
        return false;
    }
    const quint32 bitfield_len =
        qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(raw.constData() + 30));
    if (bitfield_len == 0 || raw.size() < 34 + static_cast<qsizetype>(bitfield_len)) {
        return false;
    }
    return (static_cast<uchar>(raw[34]) & 0x80u) != 0;
}

// Thin pass-through over real Aria2 that records the latest gid for status inspection in tests.
class Aria2Spy final : public ITransferEngine {
public:
    explicit Aria2Spy(Aria2& inner, QObject* parent = nullptr)
        : ITransferEngine(parent), inner_(inner) {
        connect(&inner_, &ITransferEngine::ready, this, &ITransferEngine::ready);
        connect(&inner_, &ITransferEngine::failed, this, &ITransferEngine::failed);
    }

    void start() override {
        inner_.start();
    }
    [[nodiscard]] bool isReady() const override {
        return inner_.isReady();
    }
    [[nodiscard]] bool isActive() const override {
        return inner_.isActive();
    }
    void add(const Request& request, QObject* context, AddDone done) override {
        inner_.add(request, context,
                   [this, done = std::move(done)](const std::expected<QString, QString>& gid) {
                       if (gid) {
                           last_gid_ = *gid;
                       }
                       done(gid);
                   });
    }
    void pause(const QString& gid) override {
        inner_.pause(gid);
    }
    void resume(const QString& gid) override {
        inner_.resume(gid);
    }
    void remove(const QString& gid, QObject* context = nullptr,
                std::function<void()> stopped = {}) override {
        inner_.remove(gid, context, std::move(stopped));
    }
    void status(const QStringList& gids, QObject* context, StatusDone done) override {
        inner_.status(gids, context, std::move(done));
    }
    void shutdown(std::function<void()> done, bool save_session = true) override {
        last_save_session_ = save_session;
        inner_.shutdown(std::move(done), save_session);
    }

    [[nodiscard]] QString lastGid() const {
        return last_gid_;
    }
    [[nodiscard]] bool lastSaveSession() const {
        return last_save_session_;
    }

private:
    Aria2& inner_;
    QString last_gid_;
    bool last_save_session_ = false;
};

} // namespace

// Real-aria2 integration suite against the local HTTP test server (proxy mode none).
// Queue, force, schedule, provider/quota and JDownloader logic run in memory in
// download-manager-{queue,providers,jd}-test using FakeTransferEngine.
class DownloadManagerAria2Test final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;
    std::unique_ptr<HttpTestServer> server_;
    std::unique_ptr<QNetworkAccessManager> network_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;
    std::unique_ptr<DownloadRepository> repository_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<mega::Api> mega_;
    std::unique_ptr<pixeldrain::Api> pixeldrain_;
    std::unique_ptr<Aria2> aria2_;
    std::unique_ptr<Aria2Spy> spy_;
    std::unique_ptr<DownloadManager> manager_;
    QString downloads_;
    int max_concurrent_ = 2;
    QList<api::Provider> providers_{api::Provider::Mega, api::Provider::Pixeldrain,
                                    api::Provider::Mp4Upload};

    void serveMega() {
        server_->route("POST", "/cs", [this](const HttpTestServer::Request&) {
            const QJsonObject file{
                {QStringLiteral("s"), megaVectors().value(u"size")},
                {QStringLiteral("at"), megaVectors().value(u"attributes")},
                {QStringLiteral("g"), server_->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact)};
        });
        server_->file("/files/episode", megaEncrypted());
    }

    void serveTransfer() {
        server_->route("POST", "/cs", [this](const HttpTestServer::Request& request) {
            const auto body = QJsonDocument::fromJson(request.body).array().first().toObject();
            if (!request.query.contains("x=HJGrbGh1nZzI") || request.query.contains("p=")) {
                return HttpTestServer::Response{.body = "[-9]"};
            }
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
                {QStringLiteral("g"), server_->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{
                .body = QJsonDocument(QJsonArray{file}).toJson(QJsonDocument::Compact)};
        });
        server_->file("/files/episode", megaEncrypted());
    }

    void resolveTo(const QByteArray& body, const QString& slug = kFrieren) {
        server_->route("POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
                       [body](const HttpTestServer::Request&) {
                           return HttpTestServer::Response{.body = body};
                       });
    }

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

    QList<Episode> listed() const {
        QList<Episode> episodes;
        for (const auto& task : manager_->tasks()) {
            episodes.append({task.slug, task.number});
        }
        return episodes;
    }

    std::optional<Task> taskOf(qint64 id) const {
        return manager_->task(id);
    }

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

    void makeManager() {
        aria2_ = std::make_unique<Aria2>(*network_, QStringLiteral(ANIMEHUB_ARIA2_EXECUTABLE),
                                         "AnimeHub-Desktop-Test");
        aria2_->setProxy(network::ProxyConfig{.mode = network::ProxyMode::None});
        spy_ = std::make_unique<Aria2Spy>(*aria2_);
        manager_ = std::make_unique<DownloadManager>(
            DownloadManager::Services{*api_,
                                      *spy_,
                                      *mega_,
                                      *pixeldrain_,
                                      *repository_,
                                      *library_,
                                      nullptr,
                                      {},
                                      std::chrono::milliseconds(500),
                                      std::chrono::milliseconds(50),
                                      std::chrono::milliseconds(50)},
            [this] {
                return DownloadSettings{.directory = downloads_,
                                        .providers = providers_,
                                        .maxConcurrent = max_concurrent_};
            });
        manager_->start(true);
    }

private slots:
    void init() {
        root_ = std::make_unique<QTemporaryDir>();
        downloads_ = root_->filePath(QStringLiteral("Anime"));
        server_ = std::make_unique<HttpTestServer>();
        QVERIFY(server_->listen());
        network_ = std::make_unique<QNetworkAccessManager>();
        network_->setProxy(QNetworkProxy::NoProxy);
        auto opened = storage::Database::open(root_->filePath(QStringLiteral("library.sqlite3")));
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
        repository_ = std::make_unique<DownloadRepository>(*database_);
        for (const auto& slug : {kFrieren, kBebop}) {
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
        max_concurrent_ = 2;
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::Mp4Upload};
        makeManager();
    }

    void cleanup() {
        bool stopped = false;
        // Teardown skips aria2's 3 s forceShutdown sleep; production quit keeps save_session=true.
        manager_->shutdown([&] { stopped = true; }, false);
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 5000);
        manager_.reset();
        spy_.reset();
        aria2_.reset();
        api_.reset();
        mega_.reset();
        pixeldrain_.reset();
        repository_.reset();
        library_.reset();
        database_.reset();
        network_.reset();
        server_.reset();
        root_.reset();
    }

    void downloadsAndVerifiesAMegaEpisode() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kAria2Timeout);
        const auto task = taskOf(*id);
        QCOMPARE(task->state, TaskState::Completed);
        QCOMPARE(task->provider, api::Provider::Mega);
        const auto expected_path =
            downloads_ + QStringLiteral("/Sousou no Frieren/Sousou no Frieren - 01.mp4");
        QCOMPARE(task->targetPath, expected_path);
        QCOMPARE(sha256File(expected_path), megaVectors().value(u"plainSha256").toString());
        const auto episode = library_->episode(kFrieren, 1);
        QVERIFY(episode && *episode);
        QCOMPARE((*episode)->filePath, expected_path);
        QTRY_VERIFY(leftovers(downloads_).isEmpty());
    }

    void downloadsAndVerifiesATransferItEpisode() {
        providers_ = {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt};
        resolveTo(resolution({{"TRANSFERIT", transferUrl()}}));
        serveTransfer();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QVERIFY(id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kAria2Timeout);
        const auto task = taskOf(*id);
        QCOMPARE(task->provider, api::Provider::TransferIt);
        QCOMPARE(task->sourceId, QStringLiteral("HJGrbGh1nZzI/filenode"));
        QCOMPARE(sha256File(task->targetPath), megaVectors().value(u"plainSha256").toString());
        QVERIFY(askedProviders().contains(QStringLiteral("TRANSFERIT")));
        QTRY_VERIFY(leftovers(downloads_).isEmpty());
    }

    void downloadsFromPixeldrainAndKeepsTheExtension() {
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/abc123")}}));
        const auto data = megaPlaintext();
        server_->json("/api/file/abc123/info",
                      QByteArrayLiteral("{\"name\":\"[Sub] Frieren 01.mkv\",\"size\":") +
                          QByteArray::number(data.size()) + '}');
        server_->file("/api/file/abc123", data);
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kAria2Timeout);
        const auto task = taskOf(*id);
        QVERIFY(task->targetPath.endsWith(u" - 01.mkv"));
        QCOMPARE(sha256File(task->targetPath), megaVectors().value(u"plainSha256").toString());
    }

    void pausesAndResumes() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        // It stops part way: a machine under load would have it whole before the pause.
        server_->file("/files/episode", megaEncrypted(), 32 * 1024, 256 * 1024);
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        const auto id = *manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(id)->bytesDone > 0, kAria2Timeout);
        const auto gid = spy_->lastGid();
        QVERIFY(!gid.isEmpty());
        manager_->pause(id);
        QCOMPARE(taskOf(id)->state, TaskState::Paused);
        // Wait for aria2 itself to report Paused before checking bytes and resuming.
        const auto queryAria2 = [&]() -> std::optional<Aria2::Transfer> {
            QObject receiver;
            std::optional<Aria2::Transfer> result;
            bool answered = false;
            aria2_->status({gid}, &receiver, [&](const auto& transfers) {
                answered = true;
                if (transfers && !transfers->isEmpty()) {
                    result = transfers->first();
                }
            });
            if (!QTest::qWaitFor([&] { return answered; }, 2000)) {
                return std::nullopt;
            }
            return result;
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const auto st = queryAria2();
                return st && st->status == Aria2::Transfer::Status::Paused;
            }(),
            kAria2Timeout);
        const auto paused_status = queryAria2();
        QVERIFY(paused_status && paused_status->status == Aria2::Transfer::Status::Paused);
        const auto paused_at = paused_status->completedBytes;
        QCOMPARE(queryAria2()->completedBytes, paused_at);
        serveMega();
        // Asking for the episode again resumes the same task.
        QCOMPARE(*manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual), id);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kAria2Timeout);
        QCOMPARE(sha256File(taskOf(id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
    }

    void cancellingRemovesThePartialFiles() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        server_->file("/files/episode", megaEncrypted(), 8 * 1024, 256 * 1024);
        const auto id = *manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(id)->bytesDone > 0, kAria2Timeout);
        QVERIFY(!leftovers(downloads_).isEmpty());
        manager_->cancel(id);
        QCOMPARE(taskOf(id)->state, TaskState::Cancelled);
        QTRY_VERIFY_WITH_TIMEOUT(leftovers(downloads_).isEmpty(), kAria2Timeout);
        QVERIFY(manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual));
    }

    void resumesAfterARestart() {
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        // Stall after 1 MiB so the transfer is unfinished when AnimeHub closes.
        server_->file("/files/episode", megaEncrypted(), 64 * 1024, 1024 * 1024);
        const auto id = *manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(id)->bytesDone >= 1024 * 1024, kAria2Timeout);
        // Wait for aria2's auto-save-interval=1 to flush the 1 MiB piece into `.mega.aria2` so
        // restart resumes past 1 MiB without waiting for forceShutdown's 3 s sleep. On a machine
        // whose disk is behind it has taken a minute.
        const auto control = taskOf(id)->targetPath + QStringLiteral(".mega.aria2");
        QTRY_VERIFY_WITH_TIMEOUT(aria2ControlHasCompletedPiece(control), 4 * kAria2Timeout);
        const auto resumed_from = taskOf(id)->bytesDone;
        // Quit as AnimeHub does: aria2 is asked to save its session before it exits.
        bool stopped = false;
        manager_->shutdown([&] { stopped = true; });
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 10'000);
        QVERIFY(spy_->lastSaveSession());
        manager_.reset();
        spy_.reset();
        aria2_.reset();
        QCOMPARE(leftovers(downloads_).size(), 2);

        server_->file("/files/episode", megaEncrypted());
        const auto before = server_->requests().size();
        makeManager();
        QSignalSpy completed(manager_.get(), &DownloadManager::taskCompleted);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, kAria2Timeout);
        QCOMPARE(sha256File(taskOf(id)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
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

    void anotherTakesTheSlotOfAPausedOneThatKeepsItsBytes() {
        max_concurrent_ = 1;
        resolveTo(resolution({{"MEGA", megaUrl()}}));
        serveMega();
        server_->file("/files/episode", megaEncrypted(), 64 * 1024, 1024 * 1024);
        resolveTo(resolution({{"PIXELDRAIN", QStringLiteral("https://pixeldrain.com/u/bebop1")}}),
                  kBebop);
        const auto data = megaPlaintext();
        server_->json("/api/file/bebop1/info", QByteArrayLiteral("{\"name\":\"b.mp4\",\"size\":") +
                                                   QByteArray::number(data.size()) + '}');
        server_->file("/api/file/bebop1", data);
        const auto frieren = *manager_->enqueue(kFrieren, 1, titleOf(kFrieren), TaskOrigin::Manual);
        const auto bebop = *manager_->enqueue(kBebop, 1, titleOf(kBebop), TaskOrigin::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(taskOf(frieren)->bytesDone >= 1024 * 1024, kAria2Timeout);
        const auto control = taskOf(frieren)->targetPath + QStringLiteral(".mega.aria2");
        QTRY_VERIFY_WITH_TIMEOUT(aria2ControlHasCompletedPiece(control), kAria2Timeout);
        QCOMPARE(taskOf(bebop)->state, TaskState::Queued);
        const auto kept = taskOf(frieren)->bytesDone;
        const auto before = server_->requests().size();

        // A new order alone stops nothing.
        manager_->reorder({kBebop, kFrieren});
        QCOMPARE(listed().first(), (Episode{kBebop, 1}));
        QCOMPARE(taskOf(frieren)->state, TaskState::Downloading);
        QCOMPARE(taskOf(bebop)->state, TaskState::Queued);
        manager_->pause(frieren);
        server_->file("/files/episode", megaEncrypted());
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(bebop)->state, TaskState::Completed, kAria2Timeout);
        manager_->resume(frieren);
        QTRY_COMPARE_WITH_TIMEOUT(taskOf(frieren)->state, TaskState::Completed, kAria2Timeout);
        QCOMPARE(sha256File(taskOf(frieren)->targetPath),
                 megaVectors().value(u"plainSha256").toString());
        const auto resumed_at = resumedAt("/files/episode", before);
        QVERIFY2(
            resumed_at >= kept,
            qPrintable(
                QStringLiteral("resumed at %1, %2 bytes were kept").arg(resumed_at).arg(kept)));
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
        isolated.setProxy(network::ProxyConfig{.mode = network::ProxyMode::None});
        QSignalSpy ready(&isolated, &Aria2::ready);
        QSignalSpy failed(&isolated, &Aria2::failed);
        isolated.start();
        QTRY_VERIFY2_WITH_TIMEOUT(ready.size() == 1 || failed.size() == 1, "no aria2 answer",
                                  kAria2Timeout);
        QVERIFY2(failed.isEmpty(),
                 failed.isEmpty() ? "" : qPrintable(failed.first().first().toString()));
        QVERIFY(isolated.isReady());

        bool stopped = false;
        isolated.shutdown([&] { stopped = true; }, false);
        QTRY_VERIFY_WITH_TIMEOUT(stopped, 5000);
    }

    // The system's proxy is looked up on another thread: starting waits for the answer, and a
    // proxy chosen meanwhile goes first.
    void aria2StartsOnceItsProxyIsKnown() {
        for (const auto chosen : {network::ProxyMode::System, network::ProxyMode::None}) {
            Aria2 engine(QStringLiteral(ANIMEHUB_ARIA2_EXECUTABLE), "AnimeHub-Desktop-Test");
            engine.setProxy(network::ProxyConfig{.mode = network::ProxyMode::System});
            QSignalSpy ready(&engine, &Aria2::ready);
            QSignalSpy failed(&engine, &Aria2::failed);
            engine.start();
            QVERIFY(engine.isStarting());
            engine.setProxy(network::ProxyConfig{.mode = chosen});
            QTRY_VERIFY2_WITH_TIMEOUT(ready.size() == 1 || failed.size() == 1, "no aria2 answer",
                                      kAria2Timeout);
            QVERIFY(failed.isEmpty());
            QCOMPARE(engine.resolvedProxy().clear, chosen == network::ProxyMode::None);
            bool stopped = false;
            engine.shutdown([&] { stopped = true; }, false);
            QTRY_VERIFY_WITH_TIMEOUT(stopped, 5000);
        }
    }
};

QTEST_GUILESS_MAIN(DownloadManagerAria2Test)
#include "download_manager_test.moc"
