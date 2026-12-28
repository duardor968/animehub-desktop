#include "platform/graphics_adapter.h"
#include "playback/player.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

#include <atomic>
#include <future>
#include <utility>

using namespace animehub;
using namespace animehub::playback;

namespace {

QString spanishEpisode(double number) {
    return QStringLiteral("Episodio ") + QLocale(QLocale::Spanish, QLocale::Spain).toString(number);
}

QString native(const QString& path) {
    return QDir::toNativeSeparators(path);
}

// What QLocalSocket takes for the server mpv was told to open.
QString socketName(const QString& server) {
#ifdef Q_OS_WIN
    constexpr QLatin1StringView prefix("\\\\.\\pipe\\");
    return server.startsWith(prefix) ? server.mid(prefix.size()) : server;
#else
    return server;
#endif
}

// A second client on the IPC server of the mpv AnimeHub started: what a person does with the
// keys, and what mpv shows, without a window.
class MpvClient final {
public:
    bool connectTo(const QString& name) {
        if (socket_.state() == QLocalSocket::ConnectedState) {
            return true;
        }
        socket_.abort();
        socket_.connectToServer(name);
        if (!socket_.waitForConnected(200)) {
            return false;
        }
        QObject::connect(&socket_, &QLocalSocket::readyRead, &socket_, [this] {
            buffer_ += socket_.readAll();
            qsizetype newline = 0;
            while ((newline = buffer_.indexOf('\n')) >= 0) {
                const auto message = QJsonDocument::fromJson(buffer_.left(newline)).object();
                buffer_.remove(0, newline + 1);
                if (message.value(u"event").toString() == u"property-change" && onChange) {
                    onChange(message.value(u"name").toString(), message.value(u"data"));
                } else if (message.contains(u"request_id") && onReply) {
                    onReply(message.value(u"data"));
                }
            }
        });
        return true;
    }
    void send(const QJsonArray& command) {
        socket_.write(QJsonDocument(QJsonObject{{QStringLiteral("command"), command}})
                          .toJson(QJsonDocument::Compact) +
                      '\n');
        socket_.flush();
    }
    void observe(int id, const QString& property) {
        send({QStringLiteral("observe_property"), id, property});
    }

    std::function<void(const QString& name, const QJsonValue& value)> onChange;
    std::function<void(const QJsonValue& data)> onReply; // what a command sent gives back

private:
    QLocalSocket socket_;
    QByteArray buffer_;
};

} // namespace

class PlayerTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> dir_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;
    QString clip_;

    // mpv without a window or sound: the session is followed exactly as on screen.
    QString headlessConfig(const QString& extra = {}) {
        const auto path =
            dir_->filePath(QStringLiteral("mpv-%1").arg(QRandomGenerator::global()->generate()));
        QDir().mkpath(path);
        QFile conf(path + QStringLiteral("/mpv.conf"));
        if (!conf.open(QIODevice::WriteOnly)) {
            qFatal("cannot write mpv.conf");
        }
        conf.write("vo=null\nao=null\n" + extra.toUtf8());
        return path;
    }

    library::WatchState stateOf(double number) const {
        const auto episode = library_->episode(QStringLiteral("clip"), number);
        return episode && *episode ? (*episode)->state : library::WatchState::Unwatched;
    }

    qint64 positionOf(double number) const {
        const auto episode = library_->episode(QStringLiteral("clip"), number);
        return episode && *episode ? (*episode)->positionMs : -1;
    }

    // The history, oldest first: "3.5 finished", "4 left".
    QStringList viewings() const {
        QStringList rows;
        auto query = database_->run(QStringLiteral(
            "SELECT number, finished FROM viewing WHERE source = 'player' ORDER BY id"));
        while (query && query->next()) {
            rows.append(
                QString::number(query->value(0).toDouble()) +
                (query->value(1).toBool() ? QStringLiteral(" finished") : QStringLiteral(" left")));
        }
        return rows;
    }

    // Of all of them: how long it was played, and from the first to the last moment.
    std::pair<qint64, qint64> timed() const {
        auto query = database_->run(
            QStringLiteral("SELECT SUM(watched_ms), MAX(ended_at) - MIN(started_at) FROM viewing"));
        return query && query->next()
                   ? std::pair(query->value(0).toLongLong(), query->value(1).toLongLong())
                   : std::pair(-1LL, -1LL);
    }

    // The clip on disk as episode `number` of the library's "clip".
    QString addEpisode(double number) {
        const auto path = dir_->filePath(QStringLiteral("clip %1.mp4").arg(number));
        if (!QFile::copy(clip_, path) ||
            !library_->setEpisodeFile(QStringLiteral("clip"), number, path, QFile(path).size())) {
            qFatal("cannot add an episode");
        }
        return path;
    }

    // A copy of the profile the build stages, without a window or sound, and every file in it, in
    // the folder of a copy of AnimeHub when given.
    QString headlessProfile(const QString& extra = {}, const QString& folder = {}) {
        const QDir staged(QStringLiteral(ANIMEHUB_MPV_PROFILE));
        const QDir copy(
            QDir(dir_->filePath(folder))
                .filePath(
                    QStringLiteral("profile-%1").arg(QRandomGenerator::global()->generate())));
        for (const auto& file : profileFiles(staged.path())) {
            const auto target = copy.filePath(staged.relativeFilePath(file));
            if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !QFile::copy(file, target)) {
                qFatal("cannot copy the profile");
            }
        }
        QFile conf(copy.filePath(QStringLiteral("mpv.conf")));
        if (!conf.open(QIODevice::Append)) {
            qFatal("cannot write the profile's mpv.conf");
        }
        conf.write("\nvo=null\nao=null\n" + extra.toUtf8());
        return copy.path();
    }

    static QStringList profileFiles(const QString& folder) {
        QStringList files;
        QDirIterator it(folder, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            files.append(it.next());
        }
        files.sort();
        return files;
    }

    // Each way the app points mpv at the profile: over the data folder (the bundled mpv, 0.42)
    // and as mpv's own folder (Linux's system mpv, 0.37 on Ubuntu 24.04).
    static void profileModes() {
        QTest::addColumn<bool>("profileAsConfig");
        QTest::newRow("profile over the data folder") << false;
        QTest::newRow("profile as mpv's folder") << true;
    }

    // A profile with every file mpvLaunch looks for, all empty.
    QString fakeProfile() {
        const QDir profile(dir_->filePath(QStringLiteral("profile")));
        for (const auto* file :
             {"mpv.conf", "input.conf", "scripts/animehub/main.lua", "scripts/animehub/anime4k.lua",
              "scripts/animehub/thumbfast.lua", "scripts/animehub/modernz/main.lua",
              "scripts/animehub/modernz/modernz.lua",
              "scripts/animehub/modernz/modernz-locale.json", "fonts/modernz-icons.ttf"}) {
            const auto path = profile.filePath(QString::fromLatin1(file));
            if (!QDir().mkpath(QFileInfo(path).absolutePath()) ||
                !QFile(path).open(QIODevice::WriteOnly)) {
                qFatal("cannot write the profile");
            }
        }
        return profile.path();
    }

    // mpv without a window has no size to look at: in this copy of the profile, anime4k.lua gets
    // the one `resizeTo` says, and what mpv has loaded after each change is told back, also when
    // that script asks for nothing (Anime4kProbe).
    static void giveWindowSizes(const QString& profile) {
        QFile script(profile + QStringLiteral("/scripts/animehub/anime4k.lua"));
        if (!script.open(QIODevice::ReadOnly)) {
            qFatal("cannot read anime4k.lua");
        }
        const auto released = script.readAll();
        script.close();
        if (!script.open(QIODevice::WriteOnly)) {
            qFatal("cannot write anime4k.lua");
        }
        script.write(R"(local observe, seen, changed = mp.observe_property, {}, {}
local names = { ["osd-dimensions"] = "window", ["video-out-params"] = "video" }
function mp.observe_property(name, kind, handler)
    if names[name] then
        changed[names[name]] = handler
    else
        observe(name, kind, handler)
    end
end
local function tell(what, value)
    if changed[what] then
        changed[what](nil, value)
    end
    seen[what] = value
    seen.shaders = mp.get_property_native("glsl-shaders")
    mp.set_property_native("user-data/test/seen", seen)
end
observe("video-out-params", "native", function(_, value) tell("video", value) end)
mp.register_script_message("window", function(size)
    tell("window", require("mp.utils").parse_json(size))
end)
)" + released);
    }

    struct Anime4kProbe {
        MpvClient client;
        QJsonObject reply;  // to the last question
        QJsonArray shaders; // mpv's option, as it is now
        int videoWidth = 0;
        int windowWidth = 0;

        // Once it answers.
        void watch() {
            client.onReply = [this](const QJsonValue& data) {
                if (data.isObject()) {
                    reply = data.toObject();
                }
            };
            client.onChange = [this](const QString& name, const QJsonValue& value) {
                if (name == u"glsl-shaders") {
                    shaders = value.toArray();
                } else if (name == u"video-out-params/dw") {
                    videoWidth = value.toInt();
                } else if (name == u"osd-dimensions/w") {
                    windowWidth = value.toInt();
                }
            };
            client.observe(1, QStringLiteral("glsl-shaders"));
            client.observe(2, QStringLiteral("video-out-params/dw"));
            client.observe(3, QStringLiteral("osd-dimensions/w"));
        }
        // The window's size, with black at each side of the video.
        void resizeTo(int width, int height, int sides = 0) {
            const QJsonObject size{{QStringLiteral("w"), width},  {QStringLiteral("h"), height},
                                   {QStringLiteral("ml"), sides}, {QStringLiteral("mr"), sides},
                                   {QStringLiteral("mt"), 0},     {QStringLiteral("mb"), 0}};
            client.send({QStringLiteral("script-message"), QStringLiteral("window"),
                         QString::fromUtf8(QJsonDocument(size).toJson(QJsonDocument::Compact))});
        }
        void fullScreen(bool on) {
            client.send({QStringLiteral("set_property"), QStringLiteral("fullscreen"), on});
        }
        // Whether anime4k.lua has decided for a window this wide and a video this wide.
        bool decided(int window, int video) {
            client.send({QStringLiteral("get_property"), QStringLiteral("user-data/test/seen")});
            return reply.value(u"window").toObject().value(u"w").toInt() == window &&
                   reply.value(u"video").toObject().value(u"dw").toInt() == video;
        }
    };

    // The names of `shaders`, all of them in `profile`: "Clamp_Highlights Restore_CNN_M ...".
    static QString anime4kOf(const QJsonArray& shaders, const QString& profile) {
        const auto folder = QDir::fromNativeSeparators(profile) +
                            QStringLiteral("/scripts/animehub/anime4k/Anime4K_");
        QStringList names;
        for (const auto& shader : shaders) {
            auto path = QDir::fromNativeSeparators(shader.toString());
            if (!QFileInfo(path).isFile() || !path.startsWith(folder)) {
                return QStringLiteral("not of the profile: ") + path;
            }
            names.append(path.mid(folder.size()).chopped(5)); // ".glsl"
        }
        return names.join(u' ');
    }

    // The real mpv started detached, as the app does, and the server it was told to open.
    std::function<bool(const QString&, const QStringList&)> launcher(QString& server,
                                                                     QStringList& arguments) {
        return [&server, &arguments](const QString& program, const QStringList& given) {
            arguments = given;
            for (const auto& argument : given) {
                if (argument.startsWith(QStringLiteral("--input-ipc-server="))) {
                    server = argument.mid(QStringLiteral("--input-ipc-server=").size());
                }
            }
            QProcess mpv;
            mpv.setProgram(program);
            mpv.setArguments(given);
            mpv.setStandardInputFile(QProcess::nullDevice());
            mpv.setStandardOutputFile(QProcess::nullDevice());
            mpv.setStandardErrorFile(QProcess::nullDevice());
            return mpv.startDetached();
        };
    }

private slots:
    void init() {
        dir_ = std::make_unique<QTemporaryDir>();
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
        library::AnimeRecord anime;
        anime.slug = QStringLiteral("clip");
        anime.title = QStringLiteral("Clip");
        QVERIFY(library_->saveSnapshot(anime));
        clip_ = dir_->filePath(QStringLiteral("clip.mp4"));
        QVERIFY(QFile::copy(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/media/clip.mp4"), clip_));
    }

    void cleanup() {
        library_.reset();
        database_.reset();
        dir_.reset();
    }

    void decidesWhenAnEpisodeCountsAsWatched() {
        QVERIFY(!countsAsWatched(0, 1'440'000));
        QVERIFY(!countsAsWatched(600'000, 1'440'000));
        QVERIFY(countsAsWatched(1'300'000, 1'440'000)); // the last two minutes
        QVERIFY(countsAsWatched(95'000, 100'000));      // the last 10 % of a short clip
        QVERIFY(!countsAsWatched(80'000, 100'000));
        QVERIFY(!countsAsWatched(500, 0));
    }

    void marksTheEpisodeWatchedWhenMpvReachesTheEnd() {
        const auto config = headlessConfig();
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config};
                      },
                      {});
        QSignalSpy progress(&player, &Player::progressChanged);
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = clip_,
                             .title = QStringLiteral("Clip · Episodio 1")}));
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(1), library::WatchState::Watched, 20'000);
        QVERIFY(progress.size() >= 1);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isTracking(), 5000); // mpv quit at the end
        QCOMPARE(viewings(), QStringList{QStringLiteral("1 finished")});
        const auto [watched, lasted] = timed(); // four seconds of clip
        QVERIFY2(watched >= 3000 && watched <= 4500, qPrintable(QString::number(watched)));
        QVERIFY2(lasted >= 3000 && lasted <= 6000, qPrintable(QString::number(lasted)));
    }

    void marksTheEpisodeWatchedWhenMpvEmitsEofBeforeTimePos() {
        QLocalServer ipc_server;
        QString pipe_arg;
        QObject::connect(&ipc_server, &QLocalServer::newConnection, &ipc_server, [&] {
            if (auto* peer = ipc_server.nextPendingConnection()) {
                QObject::connect(peer, &QLocalSocket::disconnected, peer, &QObject::deleteLater);
                QObject::connect(peer, &QLocalSocket::readyRead, peer, [peer] {
                    // Drain observe_property commands so closing on Linux AF_UNIX never resets.
                    (void)peer->readAll();
                });
                // Emit EOF immediately without ever reporting a numeric time-pos.
                peer->write("{\"event\":\"end-file\",\"reason\":\"eof\"}\n");
                peer->flush();
                QTimer::singleShot(30, peer, [peer] {
                    (void)peer->readAll();
                    peer->disconnectFromServer();
                });
            }
        });
        const auto config = headlessConfig();
        Player player(*library_,
                      [&] {
                          return PlayerSettings{
                              .kind = PlayerKind::Bundled,
                              .mpvExecutable = QStringLiteral("fake-mpv"),
                              .configDirectory = config,
                              .startMpv = [&](const QString&, const QStringList& args) {
                                  for (const auto& arg : args) {
                                      if (arg.startsWith(QStringLiteral("--input-ipc-server="))) {
                                          pipe_arg =
                                              arg.mid(QStringLiteral("--input-ipc-server=").size());
                                          break;
                                      }
                                  }
                                  QString listen_name = pipe_arg;
#ifdef Q_OS_WIN
                                  constexpr QLatin1StringView prefix("\\\\.\\pipe\\");
                                  if (listen_name.startsWith(prefix)) {
                                      listen_name = listen_name.mid(prefix.size());
                                  }
#endif
                                  return !listen_name.isEmpty() && ipc_server.listen(listen_name);
                              }};
                      },
                      {});
        QSignalSpy progress(&player, &Player::progressChanged);
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 2,
                             .filePath = clip_,
                             .title = QStringLiteral("Clip · Episodio 2")}));
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(2), library::WatchState::Watched, 5000);
        QVERIFY(progress.size() >= 1);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isTracking(), 5000);
        QCOMPARE(viewings(), QStringList{QStringLiteral("2 finished")});
        QCOMPARE(timed().first, 0); // nothing was seen to play
    }

    // Marked as watched while it plays, it stays so, at the next position and when mpv closes.
    void aMarkWhileItPlaysStays() {
        QLocalServer mpv;
        QLocalSocket* peer = nullptr;
        connect(&mpv, &QLocalServer::newConnection, &mpv, [&] {
            peer = mpv.nextPendingConnection();
            connect(peer, &QLocalSocket::readyRead, peer, [peer] { (void)peer->readAll(); });
        });
        const auto tell = [&](const char* name, double seconds) {
            peer->write(QStringLiteral("{\"event\":\"property-change\",\"name\":\"%1\",\"data\":%2}"
                                       "\n")
                            .arg(QLatin1StringView(name))
                            .arg(seconds)
                            .toUtf8());
            peer->flush();
        };
        const auto config = headlessConfig();
        Player player(*library_,
                      [&] {
                          return PlayerSettings{
                              .kind = PlayerKind::Bundled,
                              .mpvExecutable = QStringLiteral("fake-mpv"),
                              .configDirectory = config,
                              .startMpv = [&](const QString&, const QStringList& args) {
                                  for (const auto& arg : args) {
                                      const auto option = QStringLiteral("--input-ipc-server=");
                                      if (arg.startsWith(option)) {
                                          return mpv.listen(socketName(arg.mid(option.size())));
                                      }
                                  }
                                  return false;
                              }};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"), .number = 1, .filePath = clip_}));
        QTRY_VERIFY_WITH_TIMEOUT(peer, 5000);
        tell("duration", 1440);
        tell("time-pos", 130);
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(1), library::WatchState::Watching, 5000);
        QVERIFY(library_->markEpisodes(QStringLiteral("clip"), {1}, true));
        QTest::qWait(5200); // the next time it saves
        QSignalSpy saved(&player, &Player::progressChanged);
        tell("time-pos", 135);
        QTest::qWait(200);
        QCOMPARE(stateOf(1), library::WatchState::Watched);
        QCOMPARE(saved.size(), 0);
        // Taken back, it is being watched, as it was.
        QVERIFY(library_->markEpisodes(QStringLiteral("clip"), {1}, false));
        tell("time-pos", 136);
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(1), library::WatchState::Watching, 5000);
        QVERIFY(library_->markEpisodes(QStringLiteral("clip"), {1}, true));
        peer->disconnectFromServer();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isTracking(), 5000);
        QCOMPARE(stateOf(1), library::WatchState::Watched);
    }

    // What counts is what was played: not a pause, nor what a jump skips, and at ×2 half of it.
    void aPlaybackLeavesOneViewingWithWhatWasPlayed_data() {
        QTest::addColumn<QJsonArray>("command");
        QTest::addColumn<int>("resumeAfter");
        QTest::addColumn<qint64>("least");
        QTest::addColumn<qint64>("most");
        QTest::newRow("a pause of three seconds")
            << QJsonArray{QStringLiteral("set_property"), QStringLiteral("pause"), true} << 3000
            << 3000LL << 4600LL;
        QTest::newRow("a jump to the last second")
            << QJsonArray{QStringLiteral("seek"), 3, QStringLiteral("absolute+exact")} << 0
            << 1200LL << 2700LL;
        QTest::newRow("twice as fast")
            << QJsonArray{QStringLiteral("set_property"), QStringLiteral("speed"), 2.0} << 0
            << 1700LL << 3200LL;
    }

    void aPlaybackLeavesOneViewingWithWhatWasPlayed() {
        QFETCH(QJsonArray, command);
        QFETCH(int, resumeAfter);
        QFETCH(qint64, least);
        QFETCH(qint64, most);
        const auto config = headlessConfig();
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = clip_,
                             .title = QStringLiteral("Clip")}));
        MpvClient client;
        bool sent = false;
        client.onChange = [&](const QString& name, const QJsonValue& value) {
            if (!sent && name == u"time-pos" && value.toDouble() >= 1) {
                sent = true;
                client.send(command);
                if (resumeAfter > 0) {
                    QTimer::singleShot(resumeAfter, &player, [&client] {
                        client.send(
                            {QStringLiteral("set_property"), QStringLiteral("pause"), false});
                    });
                }
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        client.observe(1, QStringLiteral("time-pos"));
        QTRY_VERIFY_WITH_TIMEOUT(sent && !player.isTracking(), 20'000);
        QCOMPARE(viewings(), QStringList{QStringLiteral("1 finished")});
        const auto [watched, lasted] = timed();
        QVERIFY2(watched >= least && watched <= most, qPrintable(QString::number(watched)));
        QVERIFY2(lasted >= watched + (resumeAfter > 0 ? 2000 : -200),
                 qPrintable(QString::number(lasted)));
    }

    void savesTheMinuteWhenPlaybackStopsEarly() {
        // A few loops, then mpv ends by itself (it is detached: the test cannot close it).
        const auto config = headlessConfig(QStringLiteral("loop-file=2\n"));
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = clip_,
                             .title = QStringLiteral("Clip"),
                             .startMs = 1000}));
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(1), library::WatchState::Watching, 20'000);
        QTest::qWait(700);
        // Playing another episode closes the first one with its progress saved.
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 2,
                             .filePath = clip_,
                             .title = QStringLiteral("Clip")}));
        const auto first = library_->episode(QStringLiteral("clip"), 1);
        QCOMPARE((*first)->state, library::WatchState::Watching);
        QVERIFY2((*first)->positionMs >= 1000, qPrintable(QString::number((*first)->positionMs)));
        QVERIFY((*first)->durationMs >= 3900);
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(2), library::WatchState::Watching, 20'000);
        QCOMPARE(viewings(), QStringList{QStringLiteral("1 left")}); // the other, only opened yet
    }

    void theSystemPlayerMarksTheEpisodeWatchedWhenItOpens() {
        QString opened;
        Player player(
            *library_, [] { return PlayerSettings{.kind = PlayerKind::System}; },
            [&](const QString& path) {
                opened = path;
                return true;
            });
        QVERIFY(player.play({.slug = QStringLiteral("clip"), .number = 3, .filePath = clip_}));
        QCOMPARE(opened, clip_);
        QCOMPARE(stateOf(3), library::WatchState::Watched);
        // Seen on that day, and nobody knows for how long.
        QCOMPARE(viewings(), QStringList{QStringLiteral("3 finished")});
        QCOMPARE(timed().first, 0);

        Player refusing(
            *library_, [] { return PlayerSettings{.kind = PlayerKind::System}; },
            [](const QString&) { return false; });
        QVERIFY(!refusing.play({.slug = QStringLiteral("clip"), .number = 4, .filePath = clip_}));
        QCOMPARE(stateOf(4), library::WatchState::Unwatched);
        QCOMPARE(viewings().size(), 1);
    }

    void refusesAMissingFile() {
        Player player(
            *library_, [] { return PlayerSettings{.kind = PlayerKind::System}; },
            [](const QString&) { return true; });
        const auto result = player.play({.slug = QStringLiteral("clip"),
                                         .number = 1,
                                         .filePath = dir_->filePath(QStringLiteral("gone.mp4"))});
        QVERIFY(!result);
        QCOMPARE(result.error(), QStringLiteral("El archivo ya no está en el disco."));
    }

    void missingMpvUsesPlatformSpecificWording() {
        Player player(*library_,
                      [this] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    dir_->filePath(QStringLiteral("no-mpv")),
                                                .configDirectory = dir_->path()};
                      },
                      {});
        const auto result = player.play({.slug = QStringLiteral("clip"),
                                         .number = 1,
                                         .filePath = clip_,
                                         .title = QStringLiteral("Clip")});
        QVERIFY(!result);
#ifdef Q_OS_WIN
        QVERIFY(result.error().contains(QStringLiteral("reproductor incluido (mpv)")));
#else
        QVERIFY(!result.error().contains(QStringLiteral("reproductor incluido")));
        QVERIFY(result.error().contains(QStringLiteral("mpv")));
#endif
    }

    // What mpv is started with: the episode and the later ones on disk not watched yet, each with
    // its title, the first at the minute left; AnimeHub's profile from the app's folder, its keys
    // unless the user has their own; on Linux's own setup, nothing but the IPC and the list.
    void startsMpvWithTheEpisodesStillToWatch() {
        const auto first = addEpisode(1);
        const auto watched = addEpisode(2);
        const auto half = addEpisode(3.5);
        const auto last = addEpisode(4);
        QVERIFY(library_->setWatchState(QStringLiteral("clip"), 2, library::WatchState::Watched));
        const auto profile = fakeProfile();
        const auto user = dir_->filePath(QStringLiteral("user"));
        QVERIFY(QDir().mkpath(user));
        PlayerSettings settings{.kind = PlayerKind::Bundled,
                                .mpvExecutable = dir_->filePath(QStringLiteral("mpv.exe")),
                                .configDirectory = user,
                                .profileDirectory = profile,
                                .episodeLabel = spanishEpisode,
                                .screenshotDirectory = QStringLiteral("/shots")};
        const PlayRequest request{.slug = QStringLiteral("clip"),
                                  .number = 1,
                                  .filePath = first,
                                  .title = QStringLiteral("Clip · Episodio 1"),
                                  .startMs = 83'400};
        const QStringList list{
            QStringLiteral("--{"),
            QStringLiteral("--start=83.4"),
            QStringLiteral("--force-media-title=Clip · Episodio 1"),
            QStringLiteral("--script-opts-append=animehub-next=Episodio 3,5"),
            native(first),
            QStringLiteral("--}"),
            QStringLiteral("--{"),
            QStringLiteral("--force-media-title=Clip · Episodio 3,5"),
            QStringLiteral("--script-opts-append=animehub-next=Episodio 4"),
            native(half),
            QStringLiteral("--}"),
            QStringLiteral("--{"),
            QStringLiteral("--force-media-title=Clip · Episodio 4"),
            native(last),
            QStringLiteral("--}"),
        };
        const QStringList screenshots{
            QStringLiteral("--screenshot-dir=/shots"),
            QStringLiteral("--screenshot-template=%{media-title} · %wm min %wS s (%#01n)"),
        };
        const QStringList base =
            QStringList{
                QStringLiteral("--input-ipc-server=pipe"),
                QStringLiteral("--config-dir=") + native(user),
                QStringLiteral("--force-window=immediate"),
                QStringLiteral("--keep-open=no"),
            } +
            screenshots;
        const QStringList withProfile{
            QStringLiteral("--include=") + native(profile + QStringLiteral("/mpv.conf")),
            QStringLiteral("--input-conf=") + native(profile + QStringLiteral("/input.conf")),
            QStringLiteral("--scripts-append=") +
                native(profile + QStringLiteral("/scripts/animehub")),
            QStringLiteral("--osd-fonts-dir=") + native(profile + QStringLiteral("/fonts")),
            QStringLiteral("--script-opts-append=thumbfast-mpv_path=") +
                native(settings.mpvExecutable),
        };

        auto launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"));
        QCOMPARE(launch.arguments, base + withProfile + list);
        QCOMPARE(launch.items.size(), 3);
        QCOMPARE(launch.items.at(1).number, 3.5);
        QCOMPARE(launch.items.at(2).filePath, native(last));
        QVERIFY(!launch.arguments.contains(native(watched)));

        // An input.conf of the user's in the data folder does not take AnimeHub's keys away.
        QVERIFY(QFile(user + QStringLiteral("/input.conf")).open(QIODevice::WriteOnly));
        launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"));
        QCOMPARE(launch.arguments, base + withProfile + list);

        // Linux's system mpv: the profile is mpv's own folder, fonts and scripts included; what
        // mpv writes goes to the data folder.
        settings.profileAsConfigDirectory = true;
        launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"));
        const QStringList asConfig = QStringList{
            QStringLiteral("--input-ipc-server=pipe"),
            QStringLiteral("--config-dir=") + native(profile),
            QStringLiteral("--force-window=immediate"),
            QStringLiteral("--keep-open=no"),
            screenshots.at(0),
            screenshots.at(1),
            QStringLiteral("--watch-later-dir=") + native(user + QStringLiteral("/watch_later")),
            QStringLiteral("--gpu-shader-cache-dir=") + native(user + QStringLiteral("/cache")),
            QStringLiteral("--icc-cache-dir=") + native(user + QStringLiteral("/cache")),
            QStringLiteral("--script-opts-append=thumbfast-mpv_path=") +
                native(settings.mpvExecutable),
        };
        QCOMPARE(launch.arguments, asConfig + list);
        settings.profileAsConfigDirectory = false;
        auto expected = list;

        settings.anime4k = QStringLiteral("fast");
        QStringList improved{QStringLiteral("--script-opts-append=animehub-anime4k=fast")};
        launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"));
        QCOMPARE(launch.arguments, base + withProfile + improved + list);
        improved.append(QStringLiteral("--d3d11-adapter=Graphics Card 2"));
        launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"),
                           QStringLiteral("Graphics Card 2"));
        QCOMPARE(launch.arguments, base + withProfile + improved + list);

        // The user's own mpv setup (Linux): only the IPC server, the start, the titles and the
        // list; no next-episode notice nor Anime4K, as AnimeHub's script is not there.
        settings.userMpvConfig = true;
        launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"),
                           QStringLiteral("Graphics Card 2"));
        expected = QStringList{QStringLiteral("--input-ipc-server=pipe")} + list;
        expected.removeAll(QStringLiteral("--script-opts-append=animehub-next=Episodio 3,5"));
        expected.removeAll(QStringLiteral("--script-opts-append=animehub-next=Episodio 4"));
        QCOMPARE(launch.arguments, expected);
        QCOMPARE(launch.items.size(), 3);

        // A profile missing a file is left out whole: mpv still plays and is followed.
        settings.userMpvConfig = false;
        QVERIFY(QFile::remove(profile + QStringLiteral("/scripts/animehub/thumbfast.lua")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral(
                                               "lacks scripts/animehub/thumbfast\\.lua")));
        launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"));
        QCOMPARE(launch.arguments, base + expected.mid(1));
        settings.profileAsConfigDirectory = true;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral(
                                               "lacks scripts/animehub/thumbfast\\.lua")));
        launch = mpvLaunch(*library_, request, settings, QStringLiteral("pipe"));
        QCOMPARE(launch.arguments, base + expected.mid(1));
    }

    void followsMpvThroughTheEpisodesItGoesOnTo_data() {
        profileModes();
    }

    // The real mpv with AnimeHub's profile, headless, through the whole list: the first episode
    // from the minute left and the next ones from the start, each one followed and marked
    // watched when it ends, and the next-episode notice once on each but the last.
    void followsMpvThroughTheEpisodesItGoesOnTo() {
        const auto first = addEpisode(1);
        addEpisode(2);
        const auto half = addEpisode(3.5);
        const auto last = addEpisode(4);
        QVERIFY(library_->setWatchState(QStringLiteral("clip"), 2, library::WatchState::Watched));
        QFETCH(bool, profileAsConfig);
        const auto log = dir_->filePath(QStringLiteral("mpv.log"));
        const auto config = headlessConfig();
        const auto profile = headlessProfile(QStringLiteral("log-file=") + log + u'\n');
        const auto before = profileFiles(profile);
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .profileDirectory = profile,
                                                .profileAsConfigDirectory = profileAsConfig,
                                                .episodeLabel = spanishEpisode,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = first,
                             .title = QStringLiteral("Clip · Episodio 1"),
                             .startMs = 1000}));
        QVERIFY(arguments.contains(profileAsConfig
                                       ? QStringLiteral("--config-dir=") + native(profile)
                                       : QStringLiteral("--include=") +
                                             native(profile + QStringLiteral("/mpv.conf"))));

        MpvClient client;
        QString path;
        QHash<QString, double> firstPosition; // the first position seen on each file
        QStringList notices;
        QJsonObject scriptOptions;
        QJsonArray bindings;
        QString mpvVersion;
        client.onChange = [&](const QString& name, const QJsonValue& value) {
            if (name == u"path" && value.isString()) {
                path = value.toString();
            } else if (name == u"script-opts" && value.isObject()) {
                scriptOptions = value.toObject();
            } else if (name == u"input-bindings" && value.isArray()) {
                bindings = value.toArray();
            } else if (name == u"mpv-version" && value.isString()) {
                mpvVersion = value.toString();
            } else if (name == u"time-pos" && value.isDouble() && !path.isEmpty() &&
                       !firstPosition.contains(path)) {
                firstPosition.insert(path, value.toDouble());
            } else if (name == u"user-data/animehub/next-notice" && value.isString() &&
                       !value.toString().isEmpty()) {
                notices.append(value.toString());
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        client.observe(1, QStringLiteral("path"));
        client.observe(2, QStringLiteral("time-pos"));
        client.observe(3, QStringLiteral("user-data/animehub/next-notice"));
        client.observe(4, QStringLiteral("script-opts"));
        client.observe(5, QStringLiteral("input-bindings"));
        client.observe(6, QStringLiteral("mpv-version"));

        QTRY_COMPARE_WITH_TIMEOUT(stateOf(4), library::WatchState::Watched, 40'000);
        QCOMPARE(stateOf(1), library::WatchState::Watched);
        QCOMPARE(stateOf(3.5), library::WatchState::Watched);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isTracking(), 5000); // mpv quit after the last one
        QCOMPARE(viewings(),
                 (QStringList{QStringLiteral("1 finished"), QStringLiteral("3.5 finished"),
                              QStringLiteral("4 finished")}));
        QVERIFY2(firstPosition.value(native(first)) >= 0.9,
                 qPrintable(QString::number(firstPosition.value(native(first)))));
        QVERIFY2(firstPosition.contains(native(half)) && firstPosition.value(native(half)) < 0.9,
                 qPrintable(QString::number(firstPosition.value(native(half), -1))));
        QCOMPARE(notices, (QStringList{QStringLiteral("Siguiente: Episodio 3,5 · Av Pág"),
                                       QStringLiteral("Siguiente: Episodio 4 · Av Pág")}));

        // The profile's options reach mpv whole: the accent, quoted for its "#", and thumbfast's
        // mpv, a path with a colon.
        QCOMPARE(scriptOptions.value(u"modernz-seekbarfg_color").toString(),
                 QStringLiteral("#2f81f7"));
        QCOMPARE(scriptOptions.value(u"thumbfast-mpv_path").toString(),
                 native(QStringLiteral(ANIMEHUB_MPV_EXECUTABLE)));

        // PotPlayer's keys, from the profile's input.conf over mpv's defaults.
        const auto boundTo = [&bindings](const QString& key) {
            for (const auto& entry : std::as_const(bindings)) {
                const auto binding = entry.toObject();
                if (binding.value(u"key").toString() == key &&
                    binding.value(u"section").toString() == u"default" &&
                    !binding.value(u"is_weak").toBool()) {
                    return binding.value(u"cmd").toString();
                }
            }
            return QString();
        };
        const QList<std::pair<QString, QString>> keys{
            {QStringLiteral("ENTER"), QStringLiteral("cycle fullscreen")},
            {QStringLiteral("MBTN_LEFT_DBL"), QStringLiteral("cycle fullscreen")},
            {QStringLiteral("ESC"), QStringLiteral("set fullscreen no")},
            {QStringLiteral("SPACE"), QStringLiteral("cycle pause")},
            {QStringLiteral("LEFT"), QStringLiteral("seek -5")},
            {QStringLiteral("RIGHT"), QStringLiteral("seek 5")},
            {QStringLiteral("Ctrl+LEFT"), QStringLiteral("seek -30")},
            {QStringLiteral("Ctrl+RIGHT"), QStringLiteral("seek 30")},
            {QStringLiteral("UP"), QStringLiteral("add volume 5")},
            {QStringLiteral("DOWN"), QStringLiteral("add volume -5")},
            {QStringLiteral("WHEEL_UP"), QStringLiteral("add volume 5")},
            {QStringLiteral("WHEEL_DOWN"), QStringLiteral("add volume -5")},
            {QStringLiteral("PGUP"), QStringLiteral("playlist-prev")},
            {QStringLiteral("PGDWN"), QStringLiteral("playlist-next")},
            {QStringLiteral("m"), QStringLiteral("cycle mute")},
            {QStringLiteral("M"), QStringLiteral("cycle mute")},
        };
        for (const auto& [key, command] : keys) {
            QCOMPARE(boundTo(key), command);
        }

        // The controls this mpv can run, without an error: ModernZ, in Spanish, and thumbfast from
        // 0.40 on; before, mpv's own.
        static const QRegularExpression kVersion(QStringLiteral(R"((\d+)\.(\d+))"));
        const auto version = kVersion.match(mpvVersion);
        QVERIFY2(version.hasMatch(), qPrintable(mpvVersion));
        const bool modern = version.captured(1).toInt() > 0 || version.captured(2).toInt() >= 40;
        QFile file(log);
        QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
        const auto text = QString::fromUtf8(file.readAll());
        QCOMPARE(text.contains(QStringLiteral("modernz.lua")) ||
                     text.contains(QStringLiteral("modernz/main.lua")),
                 modern);
        QCOMPARE(text.contains(QStringLiteral("thumbfast.lua")), modern);
        QCOMPARE(text.contains(QStringLiteral("@osc.lua")), !modern);
        static const QRegularExpression kError(
            QStringLiteral(R"(\]\[([ef]\]\[(modernz|thumbfast|animehub|osc|cplayer|input)|)"
                           R"(w\]\[modernz)\][^\n]*)"));
        const auto error = kError.match(text);
        QVERIFY2(!error.hasMatch(), qPrintable(error.captured()));
        // mpv wrote nothing in the profile, even when it is its settings folder.
        QCOMPARE(profileFiles(profile), before);
    }

    // The person's playlist with the real mpv: episodes of three works one after another, each at
    // its minute and with its title, progress and "watched" to its own work, and the notice that
    // names the next one's work when it is another. What is watched leaves the playlist; the one
    // left halfway stays, first of those that have their file.
    void playsThePersonsPlaylistAcrossWorks() {
        const auto add = [this](const QString& slug, const QString& title, double number) {
            library::AnimeRecord anime;
            anime.slug = slug;
            anime.title = title;
            const auto path = dir_->filePath(slug + QStringLiteral(" %1.mp4").arg(number));
            if (!library_->saveSnapshot(anime) || !QFile::copy(clip_, path) ||
                !library_->setEpisodeFile(slug, number, path, QFile(path).size())) {
                qFatal("cannot add an episode");
            }
            return path;
        };
        const auto other = QStringLiteral("other");
        const auto film = QStringLiteral("film");
        const auto first = addEpisode(1);
        const auto second = addEpisode(2);
        add(other, QStringLiteral("Otra, «la 2ª» = $1"), 1); // nobody plays this one
        const auto four = add(other, QStringLiteral("Otra, «la 2ª» = $1"), 4);
        const auto movie = add(film, QStringLiteral("La película"), 1);
        QVERIFY(library_->setWatchState(other, 4, library::WatchState::Watching, 1000, 4000));
        const QList<library::EpisodeKey> keys{{.slug = QStringLiteral("clip"), .number = 1},
                                              {.slug = other, .number = 4},
                                              {.slug = other, .number = 5}, // not on disk
                                              {.slug = film, .number = 1},
                                              {.slug = QStringLiteral("clip"), .number = 2}};
        for (const auto& key : keys) {
            QVERIFY(library_->upNext().put(key, library::UpNext::Place::Last));
        }
        const auto config = headlessConfig();
        const auto profile = headlessProfile();
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .profileDirectory = profile,
                                                .episodeLabel = spanishEpisode,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QStringList changed;
        connect(&player, &Player::progressChanged, this, [&](const QString& slug, double number) {
            const auto said = slug + u' ' + QString::number(number);
            if (!changed.contains(said)) {
                changed.append(said);
            }
        });
        QVERIFY(player.play(
            {.slug = QStringLiteral("clip"),
             .number = 1,
             .filePath = first,
             .title = QStringLiteral("Clip · Episodio 1"),
             .then = QList<PlaylistItem>{
                 {.slug = other,
                  .number = 4,
                  .filePath = four,
                  .title = QStringLiteral("Otra, «la 2ª» = $1 · Episodio 4"),
                  .startMs = 1000,
                  .notice = QStringLiteral("Otra, «la 2ª» = $1 · Ep. 4")},
                 {.slug = other, .number = 5, .filePath = dir_->filePath(QStringLiteral("5.mp4"))},
                 {.slug = film,
                  .number = 1,
                  .filePath = movie,
                  .title = QStringLiteral("La película"),
                  .notice = QStringLiteral("La película")},
                 {.slug = QStringLiteral("clip"),
                  .number = 2,
                  .filePath = second,
                  .title = QStringLiteral("Clip · Episodio 2"),
                  .notice = QStringLiteral("Clip · Ep. 2")}}}));

        MpvClient client;
        QString path;
        QStringList titles;
        QStringList notices;
        QHash<QString, double> firstPosition;
        client.onChange = [&](const QString& name, const QJsonValue& value) {
            if (name == u"path" && value.isString()) {
                path = value.toString();
            } else if (name == u"time-pos" && value.isDouble() && !path.isEmpty()) {
                if (!firstPosition.contains(path)) {
                    firstPosition.insert(path, value.toDouble());
                }
                if (path == native(second) && value.toDouble() >= 1.5) {
                    client.send({QStringLiteral("quit")});
                }
            } else if (name == u"force-media-title" && !value.toString().isEmpty() &&
                       !titles.contains(value.toString())) {
                titles.append(value.toString());
            } else if (name == u"user-data/animehub/next-notice" && !value.toString().isEmpty()) {
                notices.append(value.toString());
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        client.observe(1, QStringLiteral("path"));
        client.observe(2, QStringLiteral("time-pos"));
        client.observe(3, QStringLiteral("force-media-title"));
        client.observe(4, QStringLiteral("user-data/animehub/next-notice"));
        QTRY_VERIFY_WITH_TIMEOUT(firstPosition.contains(native(second)) && !player.isTracking(),
                                 40'000);

        QCOMPARE(viewings(),
                 (QStringList{QStringLiteral("1 finished"), QStringLiteral("4 finished"),
                              QStringLiteral("1 finished"), QStringLiteral("2 left")}));
        QCOMPARE(changed, (QStringList{QStringLiteral("clip 1"), QStringLiteral("other 4"),
                                       QStringLiteral("film 1"), QStringLiteral("clip 2")}));
        QCOMPARE(stateOf(1), library::WatchState::Watched);
        QCOMPARE(stateOf(2), library::WatchState::Watching);
        QVERIFY(positionOf(2) >= 1000);
        QCOMPARE((**library_->episode(other, 4)).state, library::WatchState::Watched);
        QCOMPARE((**library_->episode(other, 1)).state, library::WatchState::Unwatched);
        QCOMPARE((**library_->episode(film, 1)).state, library::WatchState::Watched);
        QVERIFY2(firstPosition.value(native(four)) >= 0.9 &&
                     firstPosition.value(native(movie)) < 0.9,
                 qPrintable(QString::number(firstPosition.value(native(four)))));
        QCOMPARE(titles,
                 (QStringList{QStringLiteral("Clip · Episodio 1"),
                              QStringLiteral("Otra, «la 2ª» = $1 · Episodio 4"),
                              QStringLiteral("La película"), QStringLiteral("Clip · Episodio 2")}));
        QCOMPARE(notices,
                 (QStringList{QStringLiteral("Siguiente: Otra, «la 2ª» = $1 · Ep. 4 · Av Pág"),
                              QStringLiteral("Siguiente: La película · Av Pág"),
                              QStringLiteral("Siguiente: Clip · Ep. 2 · Av Pág")}));
        QList<library::EpisodeKey> left;
        const auto stored = library_->upNext().episodes();
        for (const auto& episode : *stored) {
            left.append(episode.key);
        }
        QCOMPARE(left, (QList<library::EpisodeKey>{keys.at(2), keys.at(4)}));
    }

    // Anime4K's own mode A presets, in the order of its instructions, while the video (64x48) is
    // shown larger than it is, and in full screen at its own size too, wherever AnimeHub's folder
    // is.
    void improvesTheImageWhileItIsShownLarger_data() {
        QTest::addColumn<bool>("profileAsConfig");
        QTest::addColumn<QString>("preset");
        QTest::addColumn<QString>("names");
        const auto fast = QStringLiteral("Clamp_Highlights Restore_CNN_M Upscale_CNN_x2_M "
                                         "AutoDownscalePre_x2 AutoDownscalePre_x4 "
                                         "Upscale_CNN_x2_S");
        const auto quality = QStringLiteral("Clamp_Highlights Restore_CNN_VL Upscale_CNN_x2_VL "
                                            "AutoDownscalePre_x2 AutoDownscalePre_x4 "
                                            "Upscale_CNN_x2_M");
        for (const bool as_config : {false, true}) {
            const auto* mode = as_config ? "as mpv's folder" : "over the data folder";
            QTest::addRow("fast, %s", mode) << as_config << QStringLiteral("fast") << fast;
            QTest::addRow("quality, %s", mode) << as_config << QStringLiteral("quality") << quality;
        }
    }
    void improvesTheImageWhileItIsShownLarger() {
        QFETCH(bool, profileAsConfig);
        QFETCH(QString, preset);
        QFETCH(QString, names);
        // What mpv separates lists by, on each system.
#ifdef Q_OS_WIN
        const auto folder = QStringLiteral("Año; nuevo, AnimeHub");
#else
        const auto folder = QStringLiteral("Año: nuevo; de, AnimeHub");
#endif
        const auto profile = headlessProfile(QStringLiteral("loop-file=inf\n"), folder);
        giveWindowSizes(profile);
        const auto config = headlessConfig();
        const auto first = addEpisode(1);
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .profileDirectory = profile,
                                                .profileAsConfigDirectory = profileAsConfig,
                                                .anime4k = preset,
                                                .graphicsAdapter = platform::fastestGraphicsAdapter,
                                                .episodeLabel = spanishEpisode,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = first,
                             .title = QStringLiteral("Clip · Episodio 1")}));
        Anime4kProbe mpv;
        QTRY_VERIFY_WITH_TIMEOUT(mpv.client.connectTo(socketName(server)), 15'000);
        const auto quit = qScopeGuard([&] { mpv.client.send({QStringLiteral("quit")}); });
        mpv.watch();
        QTRY_COMPARE_WITH_TIMEOUT(mpv.videoWidth, 64, 15'000);

        const auto shown = [&](int width, int height, int sides = 0) -> QString {
            mpv.resizeTo(width, height, sides);
            if (!QTest::qWaitFor([&] { return mpv.decided(width, 64); }, 15'000)) {
                return QStringLiteral("no answer");
            }
            return anime4kOf(mpv.reply.value(u"shaders").toArray(), profile);
        };
        QCOMPARE(shown(64, 48), QString());      // its own size
        QCOMPARE(shown(32, 24), QString());      // smaller
        QCOMPARE(shown(192, 48, 64), QString()); // a wide window that shows it at its size
        QCOMPARE(shown(76, 57), QString());      // less than Anime4K's upscalers ask for
        QCOMPARE(shown(1920, 1200, 160), names); // much larger
        QCOMPARE(shown(0, 0), names);            // no window for a moment
        QTRY_COMPARE_WITH_TIMEOUT(anime4kOf(mpv.shaders, profile), names, 5000);
        QCOMPARE(shown(65, 48), QString()); // back in its window
        QCOMPARE(shown(78, 59), names);
        QTRY_COMPARE_WITH_TIMEOUT(anime4kOf(mpv.shaders, profile), names, 5000);

        mpv.fullScreen(true);
        QCOMPARE(shown(64, 60), names);      // a screen as wide as the video
        QCOMPARE(shown(76, 57), names);      // a little larger
        QCOMPARE(shown(63, 47), QString());  // smaller than the video
        QCOMPARE(shown(192, 48, 64), names); // a wide one, as high as the video
        mpv.fullScreen(false);
        QCOMPARE(shown(76, 57), QString());
    }

    // Without a preset, mpv has no shader but those of whoever set it up; with one's own setup,
    // whatever AnimeHub's setting says.
    void leavesTheImageAlone_data() {
        QTest::addColumn<bool>("userMpvConfig");
        QTest::addColumn<QString>("preset");
        QTest::newRow("off") << false << QStringLiteral("off");
        QTest::newRow("one's own setup") << true << QStringLiteral("quality");
    }
    void leavesTheImageAlone() {
        QFETCH(bool, userMpvConfig);
        QFETCH(QString, preset);
        const auto own = QStringLiteral("glsl-shaders-append=own.glsl\nloop-file=inf\n");
        const auto profile = headlessProfile(own);
        giveWindowSizes(profile);
        const auto user = headlessConfig(own);
        const auto before = qgetenv("MPV_HOME");
        const auto restore = qScopeGuard(
            [&] { before.isNull() ? qunsetenv("MPV_HOME") : qputenv("MPV_HOME", before); });
        qputenv("MPV_HOME", QFile::encodeName(user));
        const auto first = addEpisode(1);
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{
                              .kind = PlayerKind::Bundled,
                              .mpvExecutable = QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                              .configDirectory = dir_->filePath(QStringLiteral("data")),
                              .profileDirectory = profile,
                              .userMpvConfig = userMpvConfig,
                              .anime4k = preset,
                              .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play(
            {.slug = QStringLiteral("clip"), .number = 1, .filePath = first, .title = {}}));
        Anime4kProbe mpv;
        QTRY_VERIFY_WITH_TIMEOUT(mpv.client.connectTo(socketName(server)), 15'000);
        const auto quit = qScopeGuard([&] { mpv.client.send({QStringLiteral("quit")}); });
        mpv.watch();
        QTRY_COMPARE_WITH_TIMEOUT(mpv.videoWidth, 64, 15'000);
        QTRY_COMPARE_WITH_TIMEOUT(mpv.shaders, QJsonArray{QStringLiteral("own.glsl")}, 5000);
        // Nor when the video is enlarged; with one's own setup, AnimeHub's script is not there.
        const bool scripted = arguments.join(u' ').contains(native(profile));
        QCOMPARE(scripted, !userMpvConfig);
        if (scripted) {
            mpv.fullScreen(true);
            mpv.resizeTo(1920, 1200, 160);
            QTRY_VERIFY_WITH_TIMEOUT(mpv.decided(1920, 64), 15'000);
            QCOMPARE(mpv.reply.value(u"shaders").toArray(), QJsonArray{QStringLiteral("own.glsl")});
        }
    }

    // The graphics card is asked for off this thread, and only for the playback that uses it:
    // AnimeHub's mpv with Anime4K, the last one the person asked for.
    void asksForTheGraphicsCardOnlyToImproveTheImage() {
        const auto episode = addEpisode(1);
        const PlayRequest request{
            .slug = QStringLiteral("clip"), .number = 1, .filePath = episode, .title = {}};
        QList<QStringList> started;
        std::atomic<int> asked = 0;
        std::atomic<bool> here = false;
        std::promise<void> answer;
        const auto start = [&started](const QString&, const QStringList& arguments) {
            started.append(arguments);
            return true;
        };
        PlayerSettings settings{
            .kind = PlayerKind::Bundled,
            .mpvExecutable = QStringLiteral("mpv"),
            .configDirectory = dir_->filePath(QStringLiteral("data")),
            .profileDirectory = fakeProfile(),
            .anime4k = QStringLiteral("fast"),
            .graphicsAdapter =
                [&, answered = answer.get_future().share(), gui = QThread::currentThread()] {
                    here = here || QThread::currentThread() == gui;
                    if (++asked == 1) {
                        answered.wait();
                    }
                    return QStringLiteral("Graphics Card 2");
                },
            .startMpv = start};
        const auto card = QStringLiteral("--d3d11-adapter=Graphics Card 2");
        Player player(*library_, [&settings] { return settings; }, {});

        QVERIFY(player.play(request)); // Windows takes its time, and the person plays it again
        QTRY_COMPARE(asked.load(), 1);
        QVERIFY(started.isEmpty());
        QVERIFY(player.play(request));
        QTRY_COMPARE(started.size(), 1);
        QVERIFY(started.at(0).contains(card));
        QVERIFY(player.isTracking());
        answer.set_value();
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(started.size(), 1);
        QCOMPARE(asked.load(), 2);
        QVERIFY(!here);

        settings.userMpvConfig = true; // one's own setup
        QVERIFY(player.play(request));
        QCOMPARE(started.size(), 2);
        QVERIFY(!started.at(1).contains(card));
        settings.userMpvConfig = false;
        settings.kind = PlayerKind::App; // another player
        settings.app =
            platform::PlayerApp{.id = platform::PlayerId::Vlc, .program = QStringLiteral("vlc")};
        settings.startPlayer = [&start](const QString& program, const QStringList& arguments) {
            return start(program, arguments) ? std::optional<qint64>(0) : std::nullopt;
        };
        QVERIFY(player.play(request));
        QCOMPARE(started.size(), 3);
        QCOMPARE(asked.load(), 2);
    }

#ifdef Q_OS_LINUX
    // On a screen of its own (Xvfb), mpv's real window: it gets the shaders when it goes to full
    // screen and leaves them after, also on a screen of the video's size (64x48), where the window
    // does not change. With one that does not compile the episode is played to its end all the
    // same.
    void followsTheWindowToFullScreen_data() {
        QTest::addColumn<QString>("size");
        QTest::addColumn<bool>("broken");
        QTest::newRow("as released") << QStringLiteral("160x120") << false;
        QTest::newRow("the video's size") << QStringLiteral("64x48") << false;
        QTest::newRow("one does not compile") << QStringLiteral("160x120") << true;
    }
    void followsTheWindowToFullScreen() {
        QFETCH(QString, size);
        QFETCH(bool, broken);
        QProcess screen;
        screen.start(QStringLiteral("Xvfb"),
                     {QStringLiteral("-displayfd"), QStringLiteral("1"), QStringLiteral("-screen"),
                      QStringLiteral("0"), size + QStringLiteral("x24")});
        QVERIFY2(screen.waitForReadyRead(30'000), "Xvfb gives the screen for this test");
        const auto before = qgetenv("DISPLAY");
        const auto restore = qScopeGuard([&] {
            before.isNull() ? qunsetenv("DISPLAY") : qputenv("DISPLAY", before);
            screen.terminate();
            screen.waitForFinished();
        });
        qputenv("DISPLAY", ':' + screen.readAllStandardOutput().trimmed());

        const auto log = dir_->filePath(QStringLiteral("mpv.log"));
        const auto profile = headlessProfile(
            QStringLiteral("vo=gpu\ngpu-context=x11egl\ngpu-sw=yes\nloop-file=inf\nlog-file=") +
            log + u'\n');
        if (broken) {
            QFile shader(profile +
                         QStringLiteral("/scripts/animehub/anime4k/Anime4K_Restore_CNN_M.glsl"));
            QVERIFY(shader.open(QIODevice::WriteOnly | QIODevice::Truncate));
            shader.write("//!DESC broken\n//!HOOK MAIN\n//!BIND HOOKED\n"
                         "vec4 hook() { return not_a_name; }\n");
        }
        const auto first = addEpisode(1);
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{
                              .kind = PlayerKind::Bundled,
                              .mpvExecutable = QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                              .configDirectory = dir_->filePath(QStringLiteral("data")),
                              .profileDirectory = profile,
                              .anime4k = QStringLiteral("fast"),
                              .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play(
            {.slug = QStringLiteral("clip"), .number = 1, .filePath = first, .title = {}}));
        Anime4kProbe mpv;
        QTRY_VERIFY_WITH_TIMEOUT(mpv.client.connectTo(socketName(server)), 15'000);
        const auto quit = qScopeGuard([&] { mpv.client.send({QStringLiteral("quit")}); });
        mpv.watch();
        QTRY_COMPARE_WITH_TIMEOUT(mpv.windowWidth, 64, 30'000); // the window is the video's size
        QTRY_COMPARE_WITH_TIMEOUT(mpv.shaders, QJsonArray(), 30'000);
        mpv.fullScreen(true);
        QTRY_COMPARE_WITH_TIMEOUT(mpv.shaders.size(), 6, 30'000);
        QTRY_COMPARE_WITH_TIMEOUT(mpv.windowWidth, size.section(u'x', 0, 0).toInt(), 30'000);

        // They run: the renderer says each step it takes, or what does not compile.
        const auto runs = [&] {
            if (broken) {
                QFile file(log);
                return file.open(QIODevice::ReadOnly) && file.readAll().contains("not_a_name");
            }
            mpv.client.send({QStringLiteral("get_property"), QStringLiteral("vo-passes")});
            const auto steps = QJsonDocument(mpv.reply).toJson();
            // At its own size there is nothing to enlarge.
            return steps.contains("Anime4K-v4.0-Restore-CNN-(M)") &&
                   steps.contains("Anime4K-v3.2-Upscale-CNN-x2-(M)-Depth-to-Space") ==
                       (size == u"160x120");
        };
        QTRY_VERIFY_WITH_TIMEOUT(runs(), 60'000);
        mpv.fullScreen(false);
        QTRY_COMPARE_WITH_TIMEOUT(mpv.shaders, QJsonArray(), 30'000);
        mpv.fullScreen(true);
        mpv.client.send(
            {QStringLiteral("set_property"), QStringLiteral("loop-file"), QStringLiteral("no")});
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(1), library::WatchState::Watched, 60'000);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isTracking(), 15'000);
    }
#endif

    // Skipping to the next episode (Av Pág) and closing mpv halfway: each episode is saved where
    // it was left (the library then has only the last one in progress), and the one never
    // reached stays as it was.
    void savesEachEpisodeWhereMpvLeftIt_data() {
        profileModes();
    }

    void savesEachEpisodeWhereMpvLeftIt() {
        QFETCH(bool, profileAsConfig);
        const auto first = addEpisode(1);
        const auto second = addEpisode(2);
        addEpisode(3);
        const auto config = headlessConfig();
        const auto profile = headlessProfile();
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .profileDirectory = profile,
                                                .profileAsConfigDirectory = profileAsConfig,
                                                .episodeLabel = spanishEpisode,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = first,
                             .title = QStringLiteral("Clip · Episodio 1")}));
        // Between two saves of the first episode five seconds go by: only leaving it saves it
        // past its first second.
        qint64 firstLeftAt = -1;
        QObject::connect(&player, &Player::progressChanged, &player,
                         [&](const QString&, double number) {
                             if (number == 1 && stateOf(1) == library::WatchState::Watching) {
                                 firstLeftAt = positionOf(1);
                             }
                         });
        MpvClient client;
        QString path;
        bool skipped = false;
        bool closed = false;
        client.onChange = [&](const QString& name, const QJsonValue& value) {
            if (name == u"path" && value.isString()) {
                path = value.toString();
            } else if (name == u"time-pos" && value.toDouble() >= 1.5) {
                if (!skipped && path == native(first)) {
                    skipped = true;
                    client.send({QStringLiteral("playlist-next")});
                } else if (!closed && path == native(second)) {
                    closed = true;
                    client.send({QStringLiteral("quit")});
                }
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        client.observe(1, QStringLiteral("path"));
        client.observe(2, QStringLiteral("time-pos"));

        QTRY_VERIFY_WITH_TIMEOUT(closed && !player.isTracking(), 20'000);
        QVERIFY2(firstLeftAt >= 1000 && firstLeftAt < 3000,
                 qPrintable(QString::number(firstLeftAt)));
        QCOMPARE(stateOf(1), library::WatchState::Unwatched);
        QCOMPARE(positionOf(1), firstLeftAt); // kept for when it is played again
        QCOMPARE(stateOf(2), library::WatchState::Watching);
        QVERIFY2(positionOf(2) >= 1000 && positionOf(2) < 3000,
                 qPrintable(QString::number(positionOf(2))));
        QCOMPARE(stateOf(3), library::WatchState::Unwatched);
        QCOMPARE(viewings(), (QStringList{QStringLiteral("1 left"), QStringLiteral("2 left")}));
    }

    // What mpv tells while paused counts as when it plays: a jump is kept, the next one on the list
    // is another episode, and both stay where they were.
    void keepsWhereAPausedEpisodeIs() {
        const auto first = addEpisode(1);
        const auto second = addEpisode(2);
        const auto config = headlessConfig(QStringLiteral("pause=yes\n"));
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = first,
                             .title = QStringLiteral("Clip · Episodio 1")}));
        MpvClient client;
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        // It never ends by itself: a check that fails must not leave it running.
        const auto quit = qScopeGuard([&client] { client.send({QStringLiteral("quit")}); });
        QString path; // the file open, once it has a position
        QString opening;
        client.onChange = [&](const QString& name, const QJsonValue& value) {
            if (name == u"path") {
                opening = value.toString();
                path.clear();
            } else if (name == u"time-pos" && value.isDouble()) {
                path = opening;
            }
        };
        client.observe(1, QStringLiteral("path"));
        client.observe(2, QStringLiteral("time-pos"));
        // A tenth to and fro: mpv tells nothing of a jump to where it is, and AnimeHub may not be
        // listening yet at the first.
        bool forth = false;
        const auto jump = [&](double seconds) {
            forth = !forth;
            client.send({QStringLiteral("seek"), forth ? seconds : seconds + 0.1,
                         QStringLiteral("absolute+exact")});
        };
        const auto isAt = [this](double number, qint64 ms) {
            return positionOf(number) >= ms - 50 && positionOf(number) <= ms + 150;
        };

        QTRY_COMPARE_WITH_TIMEOUT(path, native(first), 10'000);
        QCOMPARE(stateOf(1), library::WatchState::Unwatched);
        QTRY_VERIFY_WITH_TIMEOUT((jump(2), isAt(1, 2000)), 10'000);
        QCOMPARE(stateOf(1), library::WatchState::Watching);
        client.send({QStringLiteral("playlist-next")});
        QTRY_COMPARE_WITH_TIMEOUT(path, native(second), 10'000);
        QTRY_VERIFY_WITH_TIMEOUT((jump(1), isAt(2, 1000)), 10'000);
        client.send({QStringLiteral("quit")});
        QTRY_VERIFY_WITH_TIMEOUT(!player.isTracking(), 10'000);
        QVERIFY2(isAt(1, 2000), qPrintable(QString::number(positionOf(1))));
        QVERIFY2(isAt(2, 1000), qPrintable(QString::number(positionOf(2))));
        QCOMPARE(stateOf(2), library::WatchState::Watching);
    }

    // Going back to an episode goes on where it was left, not at the minute the player was opened
    // with; one that ended starts over.
    void goesBackToWhereAnEpisodeWasLeft() {
        const auto first = addEpisode(1);
        const auto second = addEpisode(2);
        const auto config = headlessConfig();
        const auto profile = headlessProfile();
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .profileDirectory = profile,
                                                .episodeLabel = spanishEpisode,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 1,
                             .filePath = first,
                             .title = QStringLiteral("Clip · Episodio 1"),
                             .startMs = 500}));
        MpvClient client;
        QString path;
        QList<std::pair<QString, double>> opened; // each file and its first position
        bool fresh = false;
        double left = -1;
        const auto press = [&client](const QString& key) {
            client.send({QStringLiteral("keypress"), key});
        };
        client.onChange = [&](const QString& name, const QJsonValue& value) {
            if (name == u"path" && value.isString()) {
                path = value.toString();
                fresh = true;
            } else if (name == u"time-pos" && value.isDouble()) {
                const double position = value.toDouble();
                if (fresh) {
                    fresh = false;
                    opened.append({path, position});
                    if (path == native(second)) {
                        press(QStringLiteral("PGUP")); // twice: off by mistake, then the end
                    } else if (opened.size() == 5) {
                        client.send({QStringLiteral("quit")});
                    }
                } else if (left < 0 && path == native(first) && position >= 2) {
                    left = position;
                    press(QStringLiteral("PGDWN"));
                }
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        client.observe(1, QStringLiteral("path"));
        client.observe(2, QStringLiteral("time-pos"));

        QTRY_VERIFY_WITH_TIMEOUT(opened.size() == 5 && !player.isTracking(), 20'000);
        const QStringList order{opened.at(0).first, opened.at(1).first, opened.at(2).first,
                                opened.at(3).first, opened.at(4).first};
        QCOMPARE(order, (QStringList{native(first), native(second), native(first), native(second),
                                     native(first)}));
        QVERIFY2(opened.at(2).second >= left - 0.2,
                 qPrintable(QStringLiteral("%1 < %2").arg(opened.at(2).second).arg(left)));
        QVERIFY2(opened.at(4).second < 0.4, qPrintable(QString::number(opened.at(4).second)));
        QCOMPARE(stateOf(1), library::WatchState::Watched);
    }

    // The screenshot of the on-screen button and of mpv's keys: in the folder of the user's
    // pictures, with the anime, the episode and the minute.
    void savesScreenshotsWithTheEpisodeAndTheMinute() {
        const auto first = addEpisode(3.5);
        const auto shots = dir_->filePath(QStringLiteral("Imágenes de mí/AnimeHub"));
        const auto config = headlessConfig();
        const auto profile = headlessProfile();
        QString server;
        QStringList arguments;
        Player player(*library_,
                      [&] {
                          return PlayerSettings{.kind = PlayerKind::Bundled,
                                                .mpvExecutable =
                                                    QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                                .configDirectory = config,
                                                .profileDirectory = profile,
                                                .episodeLabel = spanishEpisode,
                                                .screenshotDirectory = shots,
                                                .startMpv = launcher(server, arguments)};
                      },
                      {});
        QVERIFY(player.play({.slug = QStringLiteral("clip"),
                             .number = 3.5,
                             .filePath = first,
                             .title = QStringLiteral("Clip/2 · Episodio 3,5")}));
        MpvClient client;
        bool taken = false;
        client.onChange = [&](const QString&, const QJsonValue& value) {
            if (!taken && value.toDouble() >= 1.1) {
                taken = true;
                client.send({QStringLiteral("set_property"), QStringLiteral("pause"), true});
                client.send({QStringLiteral("screenshot"), QStringLiteral("video")});
                client.send({QStringLiteral("screenshot"), QStringLiteral("video")});
                client.send({QStringLiteral("quit")});
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        client.observe(1, QStringLiteral("time-pos"));
        QTRY_VERIFY_WITH_TIMEOUT(taken && !player.isTracking(), 20'000);
        QCOMPARE(QDir(shots).entryList(QDir::Files, QDir::Name),
                 (QStringList{QStringLiteral("Clip_2 · Episodio 3,5 · 0 min 01 s (1).jpg"),
                              QStringLiteral("Clip_2 · Episodio 3,5 · 0 min 01 s (2).jpg")}));
    }

    // 500 episodes with long paths: mpv starts with the ones its command line takes and gets the
    // rest once it answers, in order, each with its title, its next episode and its progress.
    void playsALongSeriesWhole() {
        const auto folder =
            dir_->filePath(QStringLiteral("Año «100%» #1 & Co 'x' ") + QString(100, u'n'));
        QVERIFY(QDir().mkpath(folder));
        QStringList paths;
        for (int number = 1; number <= 500; ++number) {
            const auto path = QStringLiteral("%1/Episodio %2.mp4")
                                  .arg(folder)
                                  .arg(number, 4, 10, QLatin1Char('0'));
            QVERIFY(QFile::copy(clip_, path));
            QVERIFY(
                library_->setEpisodeFile(QStringLiteral("clip"), number, path, QFile(path).size()));
            paths.append(native(path));
        }
        // The first episode waits, repeating.
        const auto config = headlessConfig(QStringLiteral("loop-file=inf\n"));
        const auto profile = headlessProfile();
        const PlayRequest request{.slug = QStringLiteral("clip"),
                                  .number = 1,
                                  .filePath = paths.first(),
                                  .title = QStringLiteral("Clip · Episodio 1"),
                                  .startMs = 1000};
        QString server;
        QStringList arguments;
        PlayerSettings settings{.kind = PlayerKind::Bundled,
                                .mpvExecutable = QStringLiteral(ANIMEHUB_MPV_EXECUTABLE),
                                .configDirectory = config,
                                .profileDirectory = profile,
                                .episodeLabel = spanishEpisode,
                                .startMpv = launcher(server, arguments)};
        Player player(*library_, [&] { return settings; }, {});
        QVERIFY(player.play(request));
        QVERIFY(arguments.contains(paths.first()));
        QVERIFY(!arguments.contains(paths.last()));
        QVERIFY(arguments.join(QStringLiteral("\" \"")).size() < 32'000);
        QCOMPARE(arguments.filter(QStringLiteral("--start=")).size(), 1);

        MpvClient client;
        int count = 0;
        QString title;
        QStringList notices;
        QString path;
        double position = -1;
        QStringList playlist;
        client.onChange = [&](const QString& name, const QJsonValue& value) {
            if (name == u"playlist-count") {
                count = value.toInt();
            } else if (name == u"path" && value.isString()) {
                path = value.toString();
                position = -1;
            } else if (name == u"time-pos" && value.isDouble() && position < 0) {
                position = value.toDouble();
            } else if (name == u"media-title" && !value.toString().isEmpty()) {
                title = value.toString();
            } else if (name == u"user-data/animehub/next-notice" && !value.toString().isEmpty()) {
                notices.append(value.toString());
            } else if (name == u"playlist") {
                playlist.clear();
                for (const auto& entry : value.toArray()) {
                    playlist.append(entry.toObject().value(u"filename").toString());
                }
            }
        };
        QTRY_VERIFY_WITH_TIMEOUT(client.connectTo(socketName(server)), 15'000);
        // It repeats: a check that fails must not leave it running.
        const auto quit = qScopeGuard([&client] { client.send({QStringLiteral("quit")}); });
        client.observe(1, QStringLiteral("playlist-count"));
        client.observe(2, QStringLiteral("path"));
        client.observe(3, QStringLiteral("time-pos"));
        client.observe(4, QStringLiteral("media-title"));
        client.observe(5, QStringLiteral("user-data/animehub/next-notice"));
        QTRY_COMPARE_WITH_TIMEOUT(count, 500, 20'000);
        client.observe(6, QStringLiteral("playlist"));
        QTRY_COMPARE_WITH_TIMEOUT(playlist, paths, 10'000);
        QCOMPARE(path, paths.first());
        QCOMPARE(title, QStringLiteral("Clip · Episodio 1"));

        // One that came by IPC, from its start and followed.
        client.send({QStringLiteral("playlist-play-index"), 399});
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(400), library::WatchState::Watching, 10'000);
        QTRY_COMPARE(path, paths.at(399));
        QTRY_VERIFY(position >= 0);
        QVERIFY2(position < 0.5, qPrintable(QString::number(position)));
        QTRY_COMPARE(title, QStringLiteral("Clip · Episodio 400"));
        QTRY_VERIFY_WITH_TIMEOUT(
            notices.contains(QStringLiteral("Siguiente: Episodio 401 · Av Pág")), 10'000);
        notices.clear();

        // The last one, to its end: nothing comes next.
        client.send({QStringLiteral("set_property"), QStringLiteral("loop-file"), false});
        client.send({QStringLiteral("playlist-play-index"), 499});
        QTRY_COMPARE_WITH_TIMEOUT(stateOf(500), library::WatchState::Watched, 20'000);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isTracking(), 5000);
        QCOMPARE(title, QStringLiteral("Clip · Episodio 500"));
        QCOMPARE(notices, QStringList());

        // An mpv that never answers still got the episode asked for, at its minute.
        settings.startMpv = [&](const QString&, const QStringList& given) {
            arguments = given;
            return true;
        };
        QVERIFY(player.play(request));
        QVERIFY(player.isTracking());
        const auto at = arguments.indexOf(paths.first());
        QCOMPARE(arguments.mid(at - 4, 2),
                 (QStringList{QStringLiteral("--{"), QStringLiteral("--start=1.0")}));
    }
};

QTEST_GUILESS_MAIN(PlayerTest)
#include "player_test.moc"
