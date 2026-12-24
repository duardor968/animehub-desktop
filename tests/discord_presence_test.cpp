#include "http_test_server.h"
#include "integrations/discord_presence.h"
#include "library/library_repository.h"
#include "playback/player.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <QtEndian>

using namespace animehub;
using namespace animehub::integrations;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;
using animehub::testing::HttpTestServer;
using library::WatchState;

namespace {

// Discord's end of its local RPC, as topics/rpc describes it.
class FakeDiscord final {
public:
    explicit FakeDiscord(QString name = u"animehub-discord-"_s +
                                        QUuid::createUuid().toString(QUuid::Id128))
        : name_(std::move(name)) {
        QObject::connect(&server_, &QLocalServer::newConnection, &server_, [this] {
            while (auto* socket = server_.nextPendingConnection()) {
                ++connections;
                client = socket;
                auto buffer = std::make_shared<QByteArray>();
                QObject::connect(socket, &QLocalSocket::readyRead, socket, [this, socket, buffer] {
                    *buffer += socket->readAll();
                    while (buffer->size() >= 8) {
                        const auto opcode = qFromLittleEndian<quint32>(buffer->constData());
                        const auto length = qFromLittleEndian<quint32>(buffer->constData() + 4);
                        if (buffer->size() < 8 + static_cast<qsizetype>(length)) {
                            return;
                        }
                        const auto payload = buffer->mid(8, length);
                        buffer->remove(0, 8 + static_cast<qsizetype>(length));
                        take(socket, opcode, payload);
                    }
                });
            }
        });
    }

    [[nodiscard]] bool open() {
        QLocalServer::removeServer(name_);
        return server_.listen(name_);
    }
    // As when Discord is closed: its connections go with it.
    void close() {
        server_.close();
        if (client) {
            client->abort();
        }
    }
    [[nodiscard]] QString name() const {
        return name_;
    }
    void reply(QLocalSocket* socket, DiscordIpc::Opcode opcode, const QByteArray& payload) {
        socket->write(DiscordIpc::encode(opcode, payload));
        socket->flush();
    }

    int connections = 0;
    QPointer<QLocalSocket> client;
    QList<QJsonObject> handshakes;
    QList<QJsonValue> activities; // null: taken back
    QList<QByteArray> pongs;
    bool silent = false;
    int refuseWith = 0; // the code it closes with

private:
    void take(QLocalSocket* socket, quint32 opcode, const QByteArray& payload) {
        const auto message = QJsonDocument::fromJson(payload).object();
        if (opcode == 0) {
            handshakes.append(message);
            if (refuseWith > 0) {
                reply(socket, DiscordIpc::Opcode::Close,
                      "{\"code\":" + QByteArray::number(refuseWith) +
                          ",\"message\":\"Invalid Client ID\"}");
                socket->disconnectFromServer();
            } else if (!silent) {
                // In two pieces: a frame may come cut anywhere.
                const auto ready = DiscordIpc::encode(
                    DiscordIpc::Opcode::Frame,
                    R"({"cmd":"DISPATCH","data":{"v":1,"user":{"id":"1"}},"evt":"READY","nonce":null})");
                socket->write(ready.left(5));
                socket->flush();
                socket->write(ready.mid(5));
                socket->flush();
            }
        } else if (opcode == 1 && message.value(u"cmd").toString() == u"SET_ACTIVITY") {
            activities.append(message.value(u"args").toObject().value(u"activity"));
        } else if (opcode == 4) {
            pongs.append(payload);
        }
    }

    QString name_;
    QLocalServer server_;
};

} // namespace

class DiscordPresenceTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;
    std::unique_ptr<HttpTestServer> server_;
    std::unique_ptr<QNetworkAccessManager> network_;
    std::unique_ptr<api::ApiClient> api_;
    std::unique_ptr<FakeDiscord> discord_;
    std::unique_ptr<DiscordPresence> presence_;
    QStringList servers_;
    int looks_ = 0;
    bool following_ = true;

    void addAnime(const QString& slug, const QString& title, int episodes, bool mature = false) {
        library::AnimeRecord record;
        record.slug = slug;
        record.title = title;
        record.episodeCount = episodes;
        record.status = api::AnimeStatus::Finished;
        record.posterUrl = QUrl(u"https://media.example/%1.webp"_s.arg(slug));
        QVERIFY(library_->saveSnapshot(record));
        QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/anime.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto root = QJsonDocument::fromJson(file.readAll()).object();
        auto detail = root.value(u"data").toObject();
        detail.insert(u"slug"_s, slug);
        detail.insert(u"title"_s, title);
        detail.insert(u"mature"_s, mature);
        root.insert(u"data"_s, detail);
        const auto body = QJsonDocument(root).toJson();
        server_->json("/api/v1/anime/" + slug.toUtf8(), body);
    }

    // The player stored a position, as it does every five seconds.
    void played(const QString& slug, double number, qint64 position, qint64 duration = 1'440'000,
                WatchState state = WatchState::Watching) {
        QVERIFY(library_->setWatchState(slug, number, state, position, duration));
        presence_->heard(slug, number);
    }

    void make(std::chrono::milliseconds silence = 60s) {
        presence_ = std::make_unique<DiscordPresence>(
            *library_, *api_, [this] { return following_; },
            DiscordPresence::Options{.applicationId = u"1234567890"_s,
                                     .servers =
                                         [this] {
                                             ++looks_;
                                             return servers_;
                                         },
                                     .answerTime = 2s,
                                     .retry = 50ms,
                                     .spacing = 0ms,
                                     .timing = {.check = 20ms, .silence = silence, .drift = 5s}});
    }

    [[nodiscard]] QJsonObject shown() const {
        return discord_->activities.isEmpty() ? QJsonObject()
                                              : discord_->activities.last().toObject();
    }

private slots:
    void init() {
        auto opened = storage::Database::open(u":memory:"_s);
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
        server_ = std::make_unique<HttpTestServer>();
        QVERIFY(server_->listen());
        network_ = std::make_unique<QNetworkAccessManager>();
        api::ApiClient::Options options;
        options.baseUrl = server_->url(u"/api/v1/"_s);
        api_ = std::make_unique<api::ApiClient>(*network_, options);
        discord_ = std::make_unique<FakeDiscord>();
        QVERIFY(discord_->open());
        servers_ = {discord_->name()};
        looks_ = 0;
        following_ = true;
        addAnime(u"frieren"_s, u"Sousou no Frieren"_s, 28);
        make();
    }

    void cleanup() {
        presence_.reset();
        discord_.reset();
        api_.reset();
        network_.reset();
        server_.reset();
        library_.reset();
        database_.reset();
    }

    void offItDoesNothing() {
        QCOMPARE(presence_->state(), DiscordPresence::State::Off);
        const auto before = database_->statementCount();
        presence_->heard(u"frieren"_s, 5);
        QTest::qWait(100);
        QCOMPARE(database_->statementCount(), before);
        QCOMPARE(looks_, 0);
        QCOMPARE(discord_->connections, 0);
        QVERIFY(server_->requests().isEmpty());
        // On, with nothing on the player: neither.
        presence_->setEnabled(true);
        QCOMPARE(presence_->state(), DiscordPresence::State::Idle);
        QTest::qWait(100);
        QCOMPARE(looks_, 0);
    }

    void tellsTheEpisode() {
        presence_->setEnabled(true);
        const auto before = QDateTime::currentMSecsSinceEpoch();
        played(u"frieren"_s, 5, 240'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        QCOMPARE(presence_->state(), DiscordPresence::State::Shown);
        QCOMPARE(discord_->handshakes,
                 (QList<QJsonObject>{{{u"v"_s, 1}, {u"client_id"_s, u"1234567890"_s}}}));
        const auto activity = shown();
        QCOMPARE(activity.value(u"type").toInt(), 3);
        QCOMPARE(activity.value(u"details").toString(), u"Sousou no Frieren"_s);
        QCOMPARE(activity.value(u"state").toString(), u"Episodio 5 de 28"_s);
        const auto times = activity.value(u"timestamps").toObject();
        const auto start = times.value(u"start").toInteger();
        QVERIFY(std::abs(start - (before - 240'000)) < 2000);
        QCOMPARE(times.value(u"end").toInteger() - start, 1'440'000);
        QCOMPARE(activity.value(u"assets").toObject().value(u"large_image").toString(),
                 u"https://media.example/frieren.webp"_s);
        const auto button = activity.value(u"buttons").toArray().first().toObject();
        QCOMPARE(button.value(u"url").toString(), u"https://animehub.duardo.dev/anime/frieren"_s);
        const auto label = button.value(u"label").toString();
        QVERIFY(!label.isEmpty() && label.size() <= 32);
        // It goes on: the same end, nothing new to say.
        played(u"frieren"_s, 5, 240'100);
        // A jump ahead moves the end.
        played(u"frieren"_s, 5, 700'000);
        QTRY_COMPARE(discord_->activities.size(), 2);
        // The next episode of the list.
        played(u"frieren"_s, 6, 0);
        QTRY_COMPARE(discord_->activities.size(), 3);
        QCOMPARE(shown().value(u"state").toString(), u"Episodio 6 de 28"_s);
        QCOMPARE(discord_->connections, 1);
        QCOMPARE(server_->count("/api/v1/anime/frieren"), 1);
    }

    void neverTellsMature() {
        addAnime(u"mature"_s, u"Título adulto"_s, 12, true);
        presence_->setEnabled(true);
        played(u"mature"_s, 1, 60'000);
        QTRY_COMPARE(server_->count("/api/v1/anime/mature"), 1);
        QTest::qWait(150);
        QCOMPARE(looks_, 0);
        QCOMPARE(discord_->connections, 0);
        // Coming from another one, what that one told is taken back.
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        played(u"mature"_s, 1, 120'000);
        QTRY_COMPARE(discord_->activities.size(), 2);
        QVERIFY(discord_->activities.last().isNull());
        QTRY_VERIFY(!discord_->client ||
                    discord_->client->state() == QLocalSocket::UnconnectedState);
    }

    // Nobody can say whether it is: not told, until someone can.
    void unknownMaturityIsNotTold() {
        server_->json("/api/v1/anime/frieren", "{}", 500);
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_VERIFY(server_->count("/api/v1/anime/frieren") >= 2);
        QCOMPARE(discord_->connections, 0);
        addAnime(u"frieren"_s, u"Sousou no Frieren"_s, 28);
        QTRY_COMPARE(discord_->activities.size(), 1);
        QCOMPARE(presence_->state(), DiscordPresence::State::Shown);
        // The next one, unknown too: nothing is shown, and nothing says it is.
        addAnime(u"unknown"_s, u"Desconocido"_s, 12);
        server_->json("/api/v1/anime/unknown", "{}", 500);
        played(u"unknown"_s, 1, 60'000);
        QCOMPARE(presence_->state(), DiscordPresence::State::Idle);
    }

    void pausedAndResumed() {
        make(1500ms); // ample for a busy computer to tell it before the silence
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        // mpv says nothing while paused.
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Idle);
        QTRY_COMPARE(discord_->activities.size(), 2);
        QVERIFY(discord_->activities.last().isNull());
        const int looks = looks_;
        QTest::qWait(200);
        QCOMPARE(looks_, looks);
        played(u"frieren"_s, 5, 65'000);
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Shown);
        // PotPlayer goes on saying the same position.
        played(u"frieren"_s, 5, 65'000);
        QCOMPARE(presence_->state(), DiscordPresence::State::Idle);
    }

    // A player that says it pauses: at once, however long its last minutes are.
    void pausedByItsWord() {
        presence_->setEnabled(true);
        presence_->playbackChanged(u"frieren"_s, 5, true); // before anything is known of it
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        presence_->playbackChanged(u"other"_s, 1, true);
        QCOMPARE(presence_->state(), DiscordPresence::State::Shown);
        for (const auto watched : {false, true}) {
            if (watched) {
                played(u"frieren"_s, 5, 0, 1'440'000, WatchState::Watched);
            }
            const auto times = shown().value(u"timestamps").toObject();
            presence_->playbackChanged(u"frieren"_s, 5, true);
            QCOMPARE(presence_->state(), DiscordPresence::State::Idle);
            QTRY_VERIFY(discord_->activities.last().isNull());
            presence_->heard(u"frieren"_s, 5); // the position it is left at
            QTest::qWait(50);
            QCOMPARE(presence_->state(), DiscordPresence::State::Idle);
            presence_->playbackChanged(u"frieren"_s, 5, false);
            QTRY_COMPARE(presence_->state(), DiscordPresence::State::Shown);
            QTRY_VERIFY(!shown().isEmpty());
            // As much is left as when it stopped.
            const auto after = shown().value(u"timestamps").toObject();
            QVERIFY(after.value(u"end").toInteger() >= times.value(u"end").toInteger() + 50);
            QCOMPARE(after.value(u"end").toInteger() - after.value(u"start").toInteger(),
                     1'440'000);
        }
    }

    // Stopped with the player still open: at once, also in the minutes after counting as watched.
    void stoppedByItsWord() {
        presence_->setEnabled(true);
        for (const auto state : {WatchState::Watching, WatchState::Watched}) {
            played(u"frieren"_s, 5, 60'000);
            QTRY_COMPARE(presence_->state(), DiscordPresence::State::Shown);
            if (state == WatchState::Watched) {
                played(u"frieren"_s, 5, 0, 1'440'000, state);
            }
            presence_->playbackChanged({}, 0, false);
            QCOMPARE(presence_->state(), DiscordPresence::State::Idle);
            QTRY_VERIFY(!discord_->activities.isEmpty() && discord_->activities.last().isNull());
        }
    }

    void closedPlayer() {
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        // The last position, stored right before the player is gone.
        played(u"frieren"_s, 5, 90'000);
        following_ = false;
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Idle);
        QTRY_VERIFY(discord_->activities.last().isNull());
        // A player that is only opened, never followed.
        const auto told = discord_->activities.size();
        played(u"frieren"_s, 6, 0, 0, WatchState::Watched);
        QTest::qWait(100);
        QCOMPARE(discord_->activities.size(), told);
    }

    void finishedEpisode() {
        presence_->setEnabled(true);
        // Half a second to go when it counts as watched: told until its end, and no longer.
        played(u"frieren"_s, 5, 1'439'500);
        QTRY_COMPARE(discord_->activities.size(), 1);
        played(u"frieren"_s, 5, 0, 1'440'000, WatchState::Watched);
        QCOMPARE(presence_->state(), DiscordPresence::State::Shown);
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Idle);
        QTRY_VERIFY(discord_->activities.last().isNull());
    }

    void discordOpenedLaterAndRestarted() {
        discord_->close();
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Unreachable);
        QVERIFY(discord_->open());
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Shown);
        QTRY_COMPARE(discord_->activities.size(), 1);
        discord_->close();
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Unreachable);
        QVERIFY(discord_->open());
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Shown);
        QTRY_COMPARE(discord_->activities.size(), 2);
        // Nothing on the player any more: nobody looks for Discord.
        discord_->close();
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Unreachable);
        following_ = false;
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Idle);
        const int looks = looks_;
        QTest::qWait(200);
        QCOMPARE(looks_, looks);
    }

    // The stable one closed, another program with its name that never answers, and a third.
    void severalCopies() {
        FakeDiscord mute;
        mute.silent = true;
        QVERIFY(mute.open());
        servers_ = {u"animehub-discord-nobody"_s, mute.name(), discord_->name()};
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        QCOMPARE(mute.connections, 1);
        QVERIFY(mute.activities.isEmpty());
    }

    void unknownApplication() {
        discord_->refuseWith = 4000;
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Refused);
        QTest::qWait(200);
        played(u"frieren"_s, 5, 300'000);
        QTest::qWait(100);
        QCOMPARE(discord_->connections, 1);
        QCOMPARE(presence_->state(), DiscordPresence::State::Refused);
        // Turned off and on, it tries again.
        presence_->setEnabled(false);
        discord_->refuseWith = 0;
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 400'000);
        QTRY_COMPARE(presence_->state(), DiscordPresence::State::Shown);
    }

#ifdef ANIMEHUB_MPV_EXECUTABLE
    // What it takes for playing, paused and closed is what the player really tells: the real mpv,
    // without a window or sound, and so slowly that it does not reach the end.
    void realPlayer() {
        const QTemporaryDir folder;
        const auto clip = folder.filePath(u"clip.mp4"_s);
        QVERIFY(QFile::copy(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/media/clip.mp4"), clip));
        QFile conf(folder.filePath(u"mpv.conf"_s));
        QVERIFY(conf.open(QIODevice::WriteOnly));
        conf.write("vo=null\nao=null\nspeed=0.05\n");
        conf.close();
        QString mpv_server;
        playback::Player player(
            *library_,
            [&] {
                return playback::PlayerSettings{
                    .kind = playback::PlayerKind::Bundled,
                    .mpvExecutable = QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                    .configDirectory = folder.path(),
                    .startMpv = [&](const QString& program, const QStringList& arguments) {
                        for (const auto& argument : arguments) {
                            if (argument.startsWith(u"--input-ipc-server="_s)) {
                                mpv_server = argument.section(u'=', 1);
                            }
                        }
                        QProcess mpv;
                        mpv.setProgram(program);
                        mpv.setArguments(arguments);
                        mpv.setStandardInputFile(QProcess::nullDevice());
                        mpv.setStandardOutputFile(QProcess::nullDevice());
                        mpv.setStandardErrorFile(QProcess::nullDevice());
                        return mpv.startDetached();
                    }};
            },
            {});
        // Longer than what the player takes to store the next position, five seconds.
        DiscordPresence presence(*library_, *api_, [&] { return player.isTracking(); },
                                 {.applicationId = u"1234567890"_s,
                                  .servers = [this] { return servers_; },
                                  .spacing = 0ms,
                                  .timing = {.check = 100ms, .silence = 8s}});
        connect(&player, &playback::Player::progressChanged, &presence, &DiscordPresence::heard);
        presence.setEnabled(true);
        QVERIFY(
            player.play({.slug = u"frieren"_s, .number = 5, .filePath = clip, .title = u"Clip"_s}));
        QTRY_COMPARE_WITH_TIMEOUT(presence.state(), DiscordPresence::State::Shown, 20'000);
        QTRY_COMPARE(shown().value(u"state").toString(), u"Episodio 5 de 28"_s);
        // mpv may say how long it is after the first position: with the next one, then.
        const auto times = [this] { return shown().value(u"timestamps").toObject(); };
        QTRY_VERIFY_WITH_TIMEOUT(times().contains(u"end"), 20'000);
        const auto length = times().value(u"end").toInteger() - times().value(u"start").toInteger();
        QVERIFY2(length > 3900 && length < 4100, qPrintable(QString::number(length)));

        // The person's keys, as mpv takes them from any client.
        QLocalSocket keys;
#ifdef Q_OS_WIN
        mpv_server.remove(uR"(\\.\pipe\)"_s);
#endif
        keys.connectToServer(mpv_server);
        QVERIFY(keys.waitForConnected(5000));
        keys.write("{\"command\":[\"set_property\",\"pause\",true]}\n");
        QTRY_COMPARE_WITH_TIMEOUT(presence.state(), DiscordPresence::State::Idle, 20'000);
        QTRY_VERIFY(discord_->activities.last().isNull());
        QVERIFY(player.isTracking());
        keys.write("{\"command\":[\"set_property\",\"pause\",false]}\n");
        QTRY_COMPARE_WITH_TIMEOUT(presence.state(), DiscordPresence::State::Shown, 20'000);
        QTRY_COMPARE(shown().value(u"state").toString(), u"Episodio 5 de 28"_s);
        keys.write("{\"command\":[\"quit\"]}\n");
        QTRY_COMPARE_WITH_TIMEOUT(presence.state(), DiscordPresence::State::Idle, 20'000);
        QTRY_VERIFY(discord_->activities.last().isNull());
        QVERIFY(!player.isTracking());
    }
#endif

    void turnedOffWhilePlaying() {
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        presence_->setEnabled(false);
        QTRY_COMPARE(discord_->activities.size(), 2);
        QVERIFY(discord_->activities.last().isNull());
        played(u"frieren"_s, 5, 400'000);
        QTest::qWait(100);
        QCOMPARE(discord_->activities.size(), 2);
        QCOMPARE(presence_->state(), DiscordPresence::State::Off);
    }

    void answersPings() {
        presence_->setEnabled(true);
        played(u"frieren"_s, 5, 60'000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        discord_->reply(discord_->client, DiscordIpc::Opcode::Ping, "{\"n\":1}");
        QTRY_COMPARE(discord_->pongs, QList<QByteArray>{"{\"n\":1}"});
        // A frame too long to be Discord's ends the connection.
        QByteArray absurd(8, '\0');
        qToLittleEndian(quint32{1}, absurd.data());
        qToLittleEndian(quint32{0x7fffffff}, absurd.data() + 4);
        discord_->client->write(absurd);
        QTRY_VERIFY(discord_->connections >= 2);
    }

    void titles_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("category");
        QTest::addColumn<int>("episodes");
        QTest::addColumn<QString>("state");
        QTest::newRow("one letter") << u"K"_s << u"TV Anime"_s << 13 << u"Episodio 1 de 13"_s;
        QTest::newRow("very long")
            << QString(300, u'x') << u"TV Anime"_s << 12 << u"Episodio 1 de 12"_s;
        QTest::newRow("film") << u"Akira"_s << u"Película"_s << 1 << u"Película"_s;
    }

    void titles() {
        QFETCH(QString, title);
        QFETCH(QString, category);
        QFETCH(int, episodes);
        QFETCH(QString, state);
        addAnime(u"one"_s, title, episodes);
        library::AnimeRecord record;
        record.slug = u"one"_s;
        record.title = title;
        record.category = category;
        record.episodeCount = episodes;
        record.status = api::AnimeStatus::Finished;
        QVERIFY(library_->saveSnapshot(record));
        presence_->setEnabled(true);
        played(u"one"_s, 1, 1000);
        QTRY_COMPARE(discord_->activities.size(), 1);
        const auto details = shown().value(u"details").toString();
        QVERIFY(details.size() >= 2 && details.size() <= 128);
        QVERIFY(details.startsWith(title.left(100)));
        QCOMPARE(shown().value(u"state").toString(), state);
    }

#ifndef Q_OS_WIN
    // Where the clients of a Linux desktop listen, sandboxed ones included.
    void linuxServers() {
        const QTemporaryDir runtime;
        const auto before = qgetenv("XDG_RUNTIME_DIR");
        qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
        const QStringList places{u"discord-ipc-0"_s, u"app/com.discordapp.Discord/discord-ipc-0"_s,
                                 u".flatpak/dev.vencord.Vesktop/xdg-run/discord-ipc-0"_s,
                                 u"snap.discord/discord-ipc-1"_s};
        for (const auto& place : places) {
            const auto path = runtime.filePath(place);
            QVERIFY(QDir().mkpath(QFileInfo(path).path()));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QStringList found;
        for (const auto& server : DiscordIpc::platformServers()) {
            if (server.startsWith(runtime.path())) {
                found.append(server.mid(runtime.path().size() + 1));
            }
        }
        qputenv("XDG_RUNTIME_DIR", before);
        QCOMPARE(found, places);
    }
#endif
};

QTEST_GUILESS_MAIN(DiscordPresenceTest)
#include "discord_presence_test.moc"
