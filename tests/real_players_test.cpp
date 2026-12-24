#include "playback/player.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <algorithm>

using namespace animehub;
using namespace animehub::playback;

// AnimeHub against the players themselves. They open windows, so it only runs where nobody looks
// (Xvfb, a private desktop), when ANIMEHUB_TEST_PLAYERS names them, separated by ";":
//   vlc=/usr/bin/vlc;haruna=flatpak:org.kde.haruna;mpc-hc=C:/tools/mpc-hc64.exe
class RealPlayersTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;
    QStringList problems_;

    [[nodiscard]] library::EpisodeRecord episode(double number) const {
        return **library_->episode(QStringLiteral("clip"), number);
    }
    [[nodiscard]] PlayRequest request(int number, qint64 start = 0) const {
        return {.slug = QStringLiteral("clip"),
                .number = static_cast<double>(number),
                .filePath = episode(number).filePath,
                .title = QStringLiteral("Clip · Episodio %1").arg(number),
                .startMs = start};
    }
    static bool alive(qint64 pid) {
#ifdef Q_OS_WIN
        // One that ended can still be opened while something holds a handle to it.
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
        const bool running = process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
        if (process) {
            CloseHandle(process);
        }
        return running;
#else
        return platform::watchExit(pid, [] {}) != nullptr;
#endif
    }
    static std::optional<platform::PlayerId> idOf(const QString& key) {
        for (int id = 0; id <= static_cast<int>(platform::PlayerId::Showtime); ++id) {
            if (platform::playerKey(static_cast<platform::PlayerId>(id)) == key) {
                return static_cast<platform::PlayerId>(id);
            }
        }
        return std::nullopt;
    }

private slots:
    void initTestCase() {
        if (qEnvironmentVariableIsEmpty("ANIMEHUB_TEST_PLAYERS")) {
            QSKIP("needs ANIMEHUB_TEST_PLAYERS and a screen nobody looks at");
        }
    }

    void init() {
        root_ = std::make_unique<QTemporaryDir>();
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
        library::AnimeRecord anime;
        anime.slug = QStringLiteral("clip");
        anime.title = QStringLiteral("Clip");
        QVERIFY(library_->saveSnapshot(anime));
        for (const int number : {1, 2, 3}) {
            const auto path = root_->filePath(
                QStringLiteral("Año #%1 100% & Co - 0%1.mp4").arg(QString::number(number)));
            QVERIFY(
                QFile::copy(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/media/silent-40s.mp4"), path));
            QVERIFY(library_->setEpisodeFile(anime.slug, number, path, QFile(path).size()));
        }
        problems_.clear();
    }

    void cleanup() {
        library_.reset();
        database_.reset();
        root_.reset();
    }

    // To compare with what is installed there; it only looks.
    void listsThePlayersOfThisComputer() {
        for (const auto& app : platform::installedPlayers()) {
            qInfo().noquote() << platform::playerName(app.id) << app.program << app.flatpakId;
        }
        for (const auto* suffix : {"mp4", "mkv"}) {
            const auto app = platform::defaultPlayer(QString::fromLatin1(suffix));
            qInfo().noquote() << suffix
                              << (app ? platform::playerName(app->id) + u' ' + app->program + u' ' +
                                            app->flatpakId
                                      : QStringLiteral("none"));
        }
    }

    void followsThePlayer_data() {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QString>("program");
        for (const auto& entry :
             qEnvironmentVariable("ANIMEHUB_TEST_PLAYERS").split(u';', Qt::SkipEmptyParts)) {
            const auto equals = entry.indexOf(u'=');
            QTest::newRow(qPrintable(entry)) << entry.first(equals) << entry.sliced(equals + 1);
        }
    }

    // 40 s episodes: the first from 31 s to its end, on to the second by itself; the first again,
    // twice in a row, which leaves one window; and AnimeHub closed, with the video going on.
    void followsThePlayer() {
        QFETCH(QString, key);
        QFETCH(QString, program);
        const auto id = idOf(key);
        QVERIFY(id.has_value());
        platform::PlayerApp app{.id = *id, .program = program, .flatpakId = {}};
        if (constexpr QLatin1StringView sandboxed("flatpak:"); program.startsWith(sandboxed)) {
            app.program = QStringLiteral("flatpak");
            app.flatpakId = program.sliced(sandboxed.size());
        }
        const bool playlist = *id != platform::PlayerId::Showtime;

        QList<qint64> processes;
        PlayerSettings settings{.kind = PlayerKind::App, .app = app};
        settings.startPlayer = [&](const QString& executable, const QStringList& arguments) {
            QProcess player;
            player.setProgram(executable);
            player.setArguments(arguments);
            player.setStandardOutputFile(QProcess::nullDevice());
            player.setStandardErrorFile(QProcess::nullDevice());
            qint64 pid = 0;
            if (!player.startDetached(&pid)) {
                return std::optional<qint64>();
            }
            processes.append(pid);
            return std::optional<qint64>(pid);
        };
        QStringList log;
        QElapsedTimer clock;
        clock.start();
        QStringList said; // what plays, as Player tells it
        const auto openAnimeHub = [&] {
            auto player = std::make_unique<Player>(
                *library_, [&] { return settings; }, [](const QString&) { return false; });
            connect(player.get(), &Player::problem, this,
                    [this](const QString& text) { problems_.append(text); });
            connect(player.get(), &Player::playbackChanged, this,
                    [&](const QString& slug, double number, bool paused) {
                        said.append(slug.isEmpty()
                                        ? QStringLiteral("-")
                                        : QString::number(number) +
                                              (paused ? QStringLiteral(" paused") : QString()));
                    });
            connect(player.get(), &Player::progressChanged, this,
                    [&](const QString&, double number) {
                        const auto now = episode(number);
                        log.append(QStringLiteral("%1 s: episode %2, state %3, %4 of %5 ms")
                                       .arg(clock.elapsed() / 1000)
                                       .arg(number)
                                       .arg(static_cast<int>(now.state))
                                       .arg(now.positionMs)
                                       .arg(now.durationMs));
                    });
            return player;
        };
        const auto report = qScopeGuard([&] {
            qInfo().noquote() << key << processes << said << '\n' << log.join(u'\n');
            for (const auto& problem : std::as_const(problems_)) {
                qInfo().noquote() << problem;
            }
        });

        const auto close = qScopeGuard([&] {
            // Only the processes started here.
            for (const auto pid : std::as_const(processes)) {
                if (alive(pid)) {
#ifdef Q_OS_WIN
                    QProcess::execute(
                        QStringLiteral("taskkill"),
                        {QStringLiteral("/F"), QStringLiteral("/PID"), QString::number(pid)});
#else
                    QProcess::execute(QStringLiteral("kill"), {QString::number(pid)});
#endif
                }
            }
            if (!app.flatpakId.isEmpty()) {
                QProcess::execute(QStringLiteral("flatpak"),
                                  {QStringLiteral("kill"), app.flatpakId});
            }
        });

        auto player = openAnimeHub();
        QVERIFY(player->play(request(1, 31'000)));
        QTRY_VERIFY_WITH_TIMEOUT(episode(1).positionMs >= 30'000, 60'000);
        QCOMPARE(episode(1).durationMs / 1000, 40);
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).state, library::WatchState::Watched, 20'000);
        if (playlist) {
            QTRY_COMPARE_WITH_TIMEOUT(episode(2).state, library::WatchState::Watching, 20'000);
            QVERIFY2(episode(2).positionMs < 15'000,
                     qPrintable(QString::number(episode(2).positionMs)));
            QCOMPARE(said, (QStringList{QStringLiteral("1"), QStringLiteral("2")}));
        }

        // Two starts in a row: only the last one stays.
        QVERIFY(player->play(request(3)));
        QVERIFY(player->play(request(3, 10'000)));
        QTRY_VERIFY_WITH_TIMEOUT(episode(3).positionMs >= 9'000, 60'000);
        QVERIFY(player->isTracking());
        QCOMPARE(said.last(), QStringLiteral("3"));
        if (app.flatpakId.isEmpty() && *id != platform::PlayerId::Clapper) {
            const auto last = processes.last();
            QTRY_VERIFY_WITH_TIMEOUT(
                std::ranges::none_of(processes,
                                     [&](qint64 pid) { return pid != last && alive(pid); }),
                20'000);
        }

        // AnimeHub closes; the video goes on, and AnimeHub, opened again, plays apart from it.
        player.reset();
        const auto left = episode(3).positionMs;
        // The next ones may open in the window of another process (Clapper; Celluloid with one of
        // the person's).
        const bool own = std::ranges::any_of(processes, alive);
        QTest::qWait(3000);
        QCOMPARE(std::ranges::any_of(processes, alive), own);
        QCOMPARE(episode(3).positionMs, left);
        QCOMPARE(problems_, QStringList());
    }
};

QTEST_GUILESS_MAIN(RealPlayersTest)
#include "real_players_test.moc"
