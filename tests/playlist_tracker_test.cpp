#include "playback/player.h"
#include "playback/playlist_tracker.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <memory>
#include <mutex>

using namespace animehub;

namespace {

const auto kSlug = QStringLiteral("black-clover-2nd-season");

QString fileName(int number) {
    return QStringLiteral("Black Clover 2nd Season - %1.mp4").arg(number, 2, 10, QLatin1Char('0'));
}

// What PotPlayer's window shows, one sample per look; nothing once the list is over. Whoever looks
// owns it too: the tracker does not wait for a look in flight, which may end after the test.
class FakeWindow {
public:
    void push(std::optional<platform::PlayerWindowSample> sample) {
        const std::scoped_lock lock(mutex_);
        samples_.append(std::move(sample));
    }
    std::optional<platform::PlayerWindowSample> next() {
        const std::scoped_lock lock(mutex_);
        ++looks_;
        return samples_.isEmpty() ? std::nullopt : samples_.takeFirst();
    }
    int looks() {
        const std::scoped_lock lock(mutex_);
        return looks_;
    }
    bool drained() {
        const std::scoped_lock lock(mutex_);
        return samples_.isEmpty();
    }

private:
    std::mutex mutex_;
    QList<std::optional<platform::PlayerWindowSample>> samples_;
    int looks_ = 0;
};

platform::PlayerWindowSample at(int number, qint64 position, qint64 duration = 1'430'000) {
    return {.fileName = fileName(number), .positionMs = position, .durationMs = duration};
}

} // namespace

class PlaylistTrackerTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;
    QString folder_;

    library::EpisodeRecord episode(double number) const {
        return **library_->episode(kSlug, number);
    }

    // The history, oldest first: "1 finished", "2 left".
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

private slots:
    void init() {
        root_ = std::make_unique<QTemporaryDir>();
        auto opened = storage::Database::open(root_->filePath(QStringLiteral("library.sqlite3")));
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
        library::AnimeRecord anime;
        anime.slug = kSlug;
        anime.title = QStringLiteral("Black Clover 2nd Season");
        QVERIFY(library_->saveSnapshot(anime));
        folder_ = root_->filePath(kSlug);
        QVERIFY(QDir().mkpath(folder_));
        for (const int number : {1, 2, 3}) {
            const auto path = QDir(folder_).filePath(fileName(number));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("video");
            file.close();
            QVERIFY(library_->setEpisodeFile(kSlug, number, path, 5));
        }
        // In the folder, not in the library: the player may list it, AnimeHub ignores it.
        QFile other(QDir(folder_).filePath(QStringLiteral("extra.mp4")));
        QVERIFY(other.open(QIODevice::WriteOnly));
    }

    void cleanup() {
        library_.reset();
        database_.reset();
        root_.reset();
    }

    // The probe's case: PotPlayer goes from episode 1 to 2 by itself. Episode 1 is watched once
    // it reaches its end, episode 2 keeps where it was left, and what is not in the library or
    // not playing (the switch, a dialog) changes nothing.
    void followsTheListAsThePlayerGoesThroughIt() {
        const auto window = std::make_shared<FakeWindow>();
        window->push(at(1, 1'418'000));
        window->push(std::nullopt); // stopped while switching
        window->push(at(1, 1'429'818));
        window->push(at(2, 333));
        window->push(at(1, 1'000)); // back to episode 1: already watched, it stays so
        window->push(at(2, 20'000));
        window->push(platform::PlayerWindowSample{
            .fileName = QStringLiteral("extra.mp4"), .positionMs = 5'000, .durationMs = 60'000});
        window->push(at(2, 121'000));
        playback::PlaylistTracker tracker(*library_, {folder_}, {},
                                          {.sample = [window] { return window->next(); }},
                                          std::chrono::milliseconds(10));
        QSignalSpy changed(&tracker, &playback::PlaylistTracker::progressChanged);
        QTRY_VERIFY_WITH_TIMEOUT(window->drained(), 5000);
        const int looks = window->looks();
        QTRY_VERIFY(window->looks() > looks); // the last sample was applied
        tracker.finish();

        QCOMPARE(episode(1).state, library::WatchState::Watched);
        QCOMPARE(episode(2).state, library::WatchState::Watching);
        QCOMPARE(episode(2).positionMs, 121'000); // the last position seen, on finishing
        QCOMPARE(episode(2).durationMs, 1'430'000);
        QCOMPARE(episode(3).state, library::WatchState::Unwatched);
        for (const auto& signal : changed) {
            QCOMPARE(signal.at(0).toString(), kSlug);
        }
        // Of these milliseconds, only the one that got to the end is history.
        QCOMPARE(viewings(), QStringList{QStringLiteral("1 finished")});

        // Finished, it no longer looks at the window.
        const int after = window->looks();
        QTest::qWait(100);
        QVERIFY(window->looks() <= after + 1);
    }

    // Marked as watched while it plays, it stays so, at the next position and when the player
    // closes; the position of an episode nobody marked is still kept.
    void aMarkWhileItPlaysStays() {
        const auto window = std::make_shared<FakeWindow>();
        window->push(at(1, 130'000));
        playback::PlaylistTracker tracker(*library_, {folder_}, {},
                                          {.sample = [window] { return window->next(); }},
                                          std::chrono::milliseconds(10));
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).state, library::WatchState::Watching, 5000);
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        QTest::qWait(5200); // the next time it saves
        window->push(at(1, 135'000));
        QTRY_VERIFY_WITH_TIMEOUT(window->drained(), 5000);
        const int looks = window->looks();
        QTRY_VERIFY(window->looks() > looks);
        QCOMPARE(episode(1).state, library::WatchState::Watched);
        window->push(at(2, 130'000));
        QTRY_COMPARE_WITH_TIMEOUT(episode(2).state, library::WatchState::Watching, 5000);
        QCOMPARE(episode(1).state, library::WatchState::Watched);
        tracker.finish();
        QCOMPARE(episode(2).positionMs, 130'000);
        QCOMPARE(episode(1).state, library::WatchState::Watched);
    }

    // Opened to look at it, or by mistake, and closed: not started, and where it was, if it had
    // been, stays.
    void aMomentOfAnEpisodeDoesNotStartIt() {
        QVERIFY(
            library_->setWatchState(kSlug, 2, library::WatchState::Watching, 600'000, 1'430'000));
        const auto window = std::make_shared<FakeWindow>();
        window->push(at(1, 1'000));
        window->push(at(1, 71'000)); // under two minutes and under a twentieth
        window->push(at(2, 30'000));
        playback::PlaylistTracker tracker(*library_, {folder_}, {},
                                          {.sample = [window] { return window->next(); }},
                                          std::chrono::milliseconds(10));
        QSignalSpy changed(&tracker, &playback::PlaylistTracker::progressChanged);
        QTRY_VERIFY_WITH_TIMEOUT(window->drained(), 5000);
        const int looks = window->looks();
        QTRY_VERIFY(window->looks() > looks);
        tracker.finish();
        QCOMPARE(changed.size(), 0);
        QCOMPARE(episode(1).state, library::WatchState::Unwatched);
        QCOMPARE(episode(1).positionMs, 0);
        QCOMPARE(episode(2).state, library::WatchState::Watching);
        QCOMPARE(episode(2).positionMs, 600'000);
    }

    // A window that never shows a library file leaves the library as it was.
    void ignoresFilesOutsideTheLibrary() {
        const auto window = std::make_shared<FakeWindow>();
        window->push(platform::PlayerWindowSample{
            .fileName = QStringLiteral("extra.mp4"), .positionMs = 59'000, .durationMs = 60'000});
        playback::PlaylistTracker tracker(*library_, {folder_}, {},
                                          {.sample = [window] { return window->next(); }},
                                          std::chrono::milliseconds(10));
        QSignalSpy changed(&tracker, &playback::PlaylistTracker::progressChanged);
        QTRY_VERIFY_WITH_TIMEOUT(window->drained(), 5000);
        tracker.finish();
        QCOMPARE(changed.size(), 0);
        for (const int number : {1, 2, 3}) {
            QCOMPARE(episode(number).state, library::WatchState::Unwatched);
        }
        QVERIFY(viewings().isEmpty());
    }

    // A jump into the ending and back is not watching it; staying there is.
    void aGlimpseOfTheEndingIsNotWatchingIt() {
        const auto position = std::make_shared<std::atomic<qint64>>(1'350'000);
        const auto looks = std::make_shared<std::atomic<int>>(0);
        playback::PlaylistTracker tracker(*library_, {folder_}, {},
                                          {.sample =
                                               [position, looks] {
                                                   ++*looks;
                                                   return std::optional(at(1, *position));
                                               }},
                                          std::chrono::milliseconds(10));
        const auto looked = [&looks] {
            const int before = *looks;
            return QTest::qWaitFor([&] { return *looks >= before + 3; }, 5000);
        };
        QVERIFY(looked());
        QCOMPARE(episode(1).state, library::WatchState::Watching);
        *position = 700'000;
        QVERIFY(looked());
        tracker.finish();
        QCOMPARE(episode(1).state, library::WatchState::Watching);
        QCOMPARE(episode(1).positionMs, 700'000);

        *position = 1'350'000;
        playback::PlaylistTracker staying(
            *library_, {folder_}, {},
            {.sample = [position] { return std::optional(at(1, *position)); }},
            std::chrono::milliseconds(10));
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).state, library::WatchState::Watched, 15'000);
    }

    // The window tells a name: of two episodes that have it, neither; of one with two copies, it.
    void aNameOfTwoEpisodesIsNeither() {
        const auto other = root_->filePath(QStringLiteral("other"));
        QVERIFY(QDir().mkpath(other));
        const auto copy = [&](const QString& name, double number) {
            for (const auto& folder : {folder_, other}) {
                const auto path = QDir(folder).filePath(name);
                QFile file(path);
                const bool written = file.open(QIODevice::WriteOnly) && file.write("video") == 5;
                file.close();
                if (!written || !library_->setEpisodeFile(kSlug, number, path, 5)) {
                    return false;
                }
                number += name == u"Cap.mp4" ? 1 : 0;
            }
            return true;
        };
        QVERIFY(copy(QStringLiteral("Cap.mp4"), 10)); // 10 and 11
        QVERIFY(copy(QStringLiteral("Copia.mp4"), 12));
        const auto window = std::make_shared<FakeWindow>();
        window->push(platform::PlayerWindowSample{.fileName = QStringLiteral("Cap.mp4"),
                                                  .positionMs = 1'429'900,
                                                  .durationMs = 1'430'000});
        window->push(platform::PlayerWindowSample{.fileName = QStringLiteral("Copia.mp4"),
                                                  .positionMs = 150'000,
                                                  .durationMs = 1'430'000,
                                                  .paused = true});
        playback::PlaylistTracker tracker(*library_, {folder_, other}, {},
                                          {.sample = [window] { return window->next(); }},
                                          std::chrono::milliseconds(10));
        QSignalSpy playing(&tracker, &playback::PlaylistTracker::playbackChanged);
        QTRY_VERIFY_WITH_TIMEOUT(window->drained(), 5000);
        QTRY_COMPARE(playing.size(), 1);
        QCOMPARE(playing.first(), (QVariantList{kSlug, 12.0, true}));
        tracker.finish();
        QCOMPARE(playing.size(), 2);
        QCOMPARE(playing.last(), (QVariantList{QString(), 0.0, false}));
        QCOMPARE(episode(10).state, library::WatchState::Unwatched);
        QCOMPARE(episode(11).state, library::WatchState::Unwatched);
        QCOMPARE(episode(12).positionMs, 150'000);
    }

    // The person's playlist, of two works whose files are in different folders: each episode keeps
    // its own progress, one left halfway goes on at its minute, and a name that is not one of the
    // library's is nobody's, though it ends like one.
    void aPlaylistOfSeveralWorksGivesEachItsOwn() {
        const auto other = QStringLiteral("dandadan");
        library::AnimeRecord anime;
        anime.slug = other;
        anime.title = QStringLiteral("Dandadan");
        QVERIFY(library_->saveSnapshot(anime));
        const auto theirs = root_->filePath(other);
        QVERIFY(QDir().mkpath(theirs));
        const auto write = [](const QString& path) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write("video") == 5;
        };
        const auto four = QDir(theirs).filePath(QStringLiteral("04.mkv"));
        const auto five = QDir(theirs).filePath(QStringLiteral("Dandadan - 05.mkv"));
        QVERIFY(write(four) && write(five));
        QVERIFY(write(QDir(theirs).filePath(QStringLiteral("Tráiler - 04.mkv"))));
        QVERIFY(library_->setEpisodeFile(other, 4, four, 5));
        QVERIFY(library_->setEpisodeFile(other, 5, five, 5));
        // One file with an episode of each, both in the list.
        QVERIFY(library_->importEpisodeFile(kSlug, 20, five, 5, false));
        QVERIFY(
            library_->setWatchState(other, 4, library::WatchState::Watching, 700'000, 1'430'000));

        const playback::PlayRequest request{
            .slug = kSlug,
            .number = 1,
            .filePath = episode(1).filePath,
            .then = QList<playback::PlaylistItem>{
                {.slug = other, .number = 4, .filePath = four, .startMs = 700'000},
                {.slug = kSlug, .number = 9, .filePath = QDir(folder_).filePath(fileName(9))},
                {.slug = other, .number = 5, .filePath = five},
                {.slug = kSlug, .number = 20, .filePath = five}}};
        const auto launch = playback::potPlayerLaunch(*library_, request);
        // One that is not on disk is skipped, and a file goes once.
        QCOMPARE(launch.arguments,
                 (QStringList{QStringLiteral("/new"), QDir::toNativeSeparators(episode(1).filePath),
                              QDir::toNativeSeparators(four), QDir::toNativeSeparators(five)}));
        QCOMPARE(launch.folders, (QStringList{folder_, theirs}));

        const auto window = std::make_shared<FakeWindow>();
        const auto shows = [&window](const QString& name, qint64 position) {
            window->push(platform::PlayerWindowSample{
                .fileName = name, .positionMs = position, .durationMs = 1'430'000});
        };
        QList<qint64> asked;
        window->push(at(1, 1'429'900));
        shows(QStringLiteral("[2/3] 04.mkv"), 300); // it opens at the beginning
        shows(QStringLiteral("[2/3] 04.mkv"), 701'000);
        shows(QStringLiteral("[2/3] 04.mkv"), 850'000);
        shows(QStringLiteral("[2/3] Tráiler - 04.mkv"), 1'429'900);
        shows(QStringLiteral("Dandadan - 05.mkv"), 1'429'900);
        playback::PlaylistTracker tracker(*library_, launch.folders, launch.items,
                                          {.sample = [window] { return window->next(); },
                                           .goTo = [&asked](qint64 ms) { asked.append(ms); }},
                                          std::chrono::milliseconds(10));
        QTRY_VERIFY_WITH_TIMEOUT(window->drained(), 5000);
        const int looks = window->looks();
        QTRY_VERIFY(window->looks() > looks);
        tracker.finish();
        QCOMPARE(asked, QList<qint64>{700'000});
        QCOMPARE(episode(1).state, library::WatchState::Watched);
        const auto left = **library_->episode(other, 4);
        QCOMPARE(left.state, library::WatchState::Watching);
        QCOMPARE(left.positionMs, 850'000);
        QCOMPARE((**library_->episode(other, 5)).state, library::WatchState::Watched);
        QCOMPARE(episode(20).state, library::WatchState::Watched);
        for (const double number : {2.0, 3.0}) {
            QCOMPARE(episode(number).state, library::WatchState::Unwatched);
        }
    }

    // Three of the list in one file, of two works, and a fourth in it that is not in the list: none
    // while it is halfway; at its end the three are watched, once each, and leave the list. The
    // time it played is of the one it plays for.
    void aFileOfSeveralEpisodesOfTheListWatchesThemAll() {
        const auto other = QStringLiteral("dandadan");
        library::AnimeRecord anime;
        anime.slug = other;
        anime.title = QStringLiteral("Dandadan");
        QVERIFY(library_->saveSnapshot(anime));
        const auto path = QDir(folder_).filePath(QStringLiteral("Doble.mkv"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("video") == 5);
        file.close();
        for (const double number : {20.0, 21.0, 22.0}) {
            QVERIFY(library_->importEpisodeFile(kSlug, number, path, 5, false));
        }
        QVERIFY(library_->importEpisodeFile(other, 7, path, 5, false));
        const QList<library::EpisodeKey> listed{{kSlug, 20}, {other, 7}, {kSlug, 21}, {kSlug, 3}};
        for (const auto& key : listed) {
            QVERIFY(library_->upNext().put(key, library::UpNext::Place::Last));
        }
        const playback::PlayRequest request{
            .slug = kSlug,
            .number = 20,
            .filePath = path,
            .then = QList<playback::PlaylistItem>{
                {.slug = other, .number = 7, .filePath = path},
                {.slug = kSlug, .number = 21, .filePath = path},
                {.slug = kSlug, .number = 3, .filePath = episode(3).filePath}}};
        const auto launch = playback::potPlayerLaunch(*library_, request);
        QCOMPARE(launch.items.size(), 2);

        const auto window = std::make_shared<FakeWindow>();
        const auto shows = [&window](qint64 position) {
            window->push(platform::PlayerWindowSample{.fileName = QStringLiteral("Doble.mkv"),
                                                      .positionMs = position,
                                                      .durationMs = 1'430'000});
            const bool seen = QTest::qWaitFor([&] { return window->drained(); }, 5000);
            const int looks = window->looks();
            return seen && QTest::qWaitFor([&] { return window->looks() > looks + 1; }, 5000);
        };
        QStringList changed;
        playback::PlaylistTracker tracker(*library_, launch.folders, launch.items,
                                          {.sample = [window] { return window->next(); }},
                                          std::chrono::milliseconds(10));
        connect(&tracker, &playback::PlaybackSession::progressChanged, this,
                [&](const QString& slug, double number) {
                    changed.append(slug + u' ' + QString::number(number));
                });
        const auto state = [&](const library::EpisodeKey& key) {
            return (**library_->episode(key.slug, key.number)).state;
        };
        QVERIFY(shows(700'000));
        QCOMPARE(state(listed.at(1)), library::WatchState::Unwatched);
        QCOMPARE(state(listed.at(2)), library::WatchState::Unwatched);
        changed.clear();
        QVERIFY(shows(1'429'900));
        QVERIFY(shows(1'429'950));
        tracker.finish();
        for (const auto& key : listed.first(3)) {
            QCOMPARE(state(key), library::WatchState::Watched);
            QCOMPARE(changed.count(key.slug + u' ' + QString::number(key.number)), 1);
        }
        QCOMPARE(episode(22).state, library::WatchState::Unwatched);
        QCOMPARE(episode(3).state, library::WatchState::Unwatched);
        const auto left = library_->upNext().episodes();
        QVERIFY(left);
        QCOMPARE(left->size(), 1);
        QCOMPARE(left->first().key, listed.last());
        auto played = viewings();
        played.sort();
        QCOMPARE(played, (QStringList{QStringLiteral("20 finished"), QStringLiteral("21 finished"),
                                      QStringLiteral("7 finished")}));
    }

    // One the person marked watched while it played is no reason to leave the others out.
    void theOthersOfAFileAreWatchedThoughItsOwnWasMarked() {
        const auto path = QDir(folder_).filePath(QStringLiteral("Doble.mkv"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("video") == 5);
        file.close();
        QVERIFY(library_->importEpisodeFile(kSlug, 20, path, 5, false));
        QVERIFY(library_->importEpisodeFile(kSlug, 21, path, 5, false));
        const auto items = playback::playlistFor(
            *library_, {.slug = kSlug,
                        .number = 20,
                        .filePath = path,
                        .then = QList<playback::PlaylistItem>{
                            {.slug = kSlug, .number = 21, .filePath = path}}});
        const auto window = std::make_shared<FakeWindow>();
        const auto shows = [&window](qint64 position) {
            window->push(platform::PlayerWindowSample{.fileName = QStringLiteral("Doble.mkv"),
                                                      .positionMs = position,
                                                      .durationMs = 1'430'000});
        };
        shows(700'000);
        playback::PlaylistTracker tracker(*library_, {folder_}, items,
                                          {.sample = [window] { return window->next(); }},
                                          std::chrono::milliseconds(10));
        QTRY_COMPARE_WITH_TIMEOUT(episode(20).state, library::WatchState::Watching, 5000);
        QVERIFY(library_->markEpisodes(kSlug, {20}, true));
        shows(1'429'900);
        QTRY_COMPARE_WITH_TIMEOUT(episode(21).state, library::WatchState::Watched, 5000);
    }

    // The system's player says nothing: what opens there counts as watched, and all its file holds
    // of the list with it.
    void theSystemPlayerWatchesAllOfTheListInItsFile() {
        const auto path = QDir(folder_).filePath(QStringLiteral("Doble.mkv"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("video") == 5);
        file.close();
        QVERIFY(library_->importEpisodeFile(kSlug, 20, path, 5, false));
        QVERIFY(library_->importEpisodeFile(kSlug, 21, path, 5, false));
        playback::Player player(
            *library_,
            [] { return playback::PlayerSettings{.kind = playback::PlayerKind::System}; },
            [](const QString&) { return true; });
        QVERIFY(player.play({.slug = kSlug,
                             .number = 20,
                             .filePath = path,
                             .then = QList<playback::PlaylistItem>{
                                 {.slug = kSlug, .number = 21, .filePath = path},
                                 {.slug = kSlug, .number = 3, .filePath = episode(3).filePath}}}));
        QTRY_COMPARE_WITH_TIMEOUT(episode(20).state, library::WatchState::Watched, 5000);
        QCOMPARE(episode(21).state, library::WatchState::Watched);
        QCOMPARE(episode(3).state, library::WatchState::Unwatched);
    }

    // Gone past before it gets to its minute, or left halfway: gone back to, it goes on there, and
    // what was saved of it is never lost to a beginning. Watched to its end, it begins again.
    void goingBackAndForthKeepsTheMinute() {
        QVERIFY(
            library_->setWatchState(kSlug, 2, library::WatchState::Watching, 700'000, 1'430'000));
        const auto window = std::make_shared<FakeWindow>();
        QList<qint64> asked;
        playback::PlaylistTracker tracker(
            *library_, {folder_},
            {{.slug = kSlug, .number = 1, .filePath = episode(1).filePath, .startMs = 200'000},
             {.slug = kSlug, .number = 2, .filePath = episode(2).filePath, .startMs = 700'000},
             {.slug = kSlug, .number = 3, .filePath = episode(3).filePath}},
            {.sample = [window] { return window->next(); },
             .goTo = [&asked](qint64 ms) { asked.append(ms); }},
            std::chrono::milliseconds(10));
        const auto shows = [&](const QList<platform::PlayerWindowSample>& samples) {
            for (const auto& sample : samples) {
                window->push(sample);
            }
            const auto seen = [&] { return window->drained(); };
            if (!QTest::qWaitFor(seen, 5000)) {
                return false;
            }
            const int looks = window->looks();
            return QTest::qWaitFor([&] { return window->looks() > looks + 1; }, 5000);
        };
        QVERIFY(shows({at(1, 200'000), at(1, 300'000), at(2, 0), at(3, 0)})); // past the second
        QCOMPARE(asked, QList<qint64>{700'000});
        QVERIFY(shows({at(2, 0)}));
        QCOMPARE(asked, (QList<qint64>{700'000, 700'000}));
        QVERIFY(shows({at(2, 701'000), at(2, 800'000), at(1, 0)}));
        QCOMPARE(asked, (QList<qint64>{700'000, 700'000, 300'000}));
        QCOMPARE(episode(1).positionMs, 300'000);
        QCOMPARE(episode(2).positionMs, 800'000);
        QVERIFY(shows({at(1, 300'000), at(2, 0)}));
        QCOMPARE(asked.last(), 800'000);
        QVERIFY(shows({at(2, 1'429'900), at(3, 0), at(2, 0)}));
        QCOMPARE(asked.size(), 4);
        QCOMPARE(episode(2).state, library::WatchState::Watched);
        tracker.finish();
    }

    // One file with two episodes, of which the list has the second: it plays for that one, also by
    // a title that carries more than its name.
    void aFileOfTwoEpisodesIsTheOneInTheList() {
        const auto path = QDir(folder_).filePath(QStringLiteral("Doble.mkv"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("video") == 5);
        file.close();
        QVERIFY(library_->setEpisodeFile(kSlug, 20, path, 5));
        QVERIFY(library_->importEpisodeFile(kSlug, 21, path, 5, false));
        const auto window = std::make_shared<FakeWindow>();
        window->push(platform::PlayerWindowSample{.fileName = QStringLiteral("[1/2] Doble.mkv"),
                                                  .positionMs = 1'429'900,
                                                  .durationMs = 1'430'000});
        playback::PlaylistTracker tracker(
            *library_, {folder_}, {{.slug = kSlug, .number = 21, .filePath = path}},
            {.sample = [window] { return window->next(); }}, std::chrono::milliseconds(10));
        QTRY_COMPARE_WITH_TIMEOUT(episode(21).state, library::WatchState::Watched, 5000);
        QCOMPARE(episode(20).state, library::WatchState::Unwatched);
    }

    // A new playback replaces the PotPlayer AnimeHub started: where it was is saved first, then
    // that process, and only that one, is asked to close. One that already ended is left alone.
    void playingAnotherEpisodeClosesThePotPlayerItStarted() {
        const auto window = std::make_shared<FakeWindow>();
        window->push(at(1, 600'000));
        QList<qint64> started;
        QList<qint64> closed;
        qint64 saved_when_closed = -1;
        std::function<void()> last_exit;
        const playback::PotPlayerControl control{
            .start = [&](const QString&, const QStringList&) -> std::optional<qint64> {
                started.append(4000 + started.size());
                return started.last();
            },
            .sample = [window](qint64) { return window->next(); },
            .watchExit =
                [&](qint64, std::function<void()> exited) {
                    last_exit = std::move(exited);
                    return std::make_unique<QObject>();
                },
            .close =
                [&](qint64 pid) {
                    saved_when_closed = episode(1).positionMs;
                    closed.append(pid);
                }};
        playback::Player player(
            *library_,
            [&] {
                return playback::PlayerSettings{
                    .kind = playback::PlayerKind::App,
                    .app = platform::PlayerApp{.id = platform::PlayerId::PotPlayer,
                                               .program = QStringLiteral("PotPlayerMini64.exe")},
                    .potPlayer = control};
            },
            [](const QString&) { return false; });

        QVERIFY(player.play({.slug = kSlug, .number = 1, .filePath = episode(1).filePath}));
        QTRY_VERIFY_WITH_TIMEOUT(window->drained(), 5000);
        const int looks = window->looks();
        QTRY_VERIFY_WITH_TIMEOUT(window->looks() > looks, 5000); // the sample was applied
        QVERIFY(player.play({.slug = kSlug, .number = 2, .filePath = episode(2).filePath}));
        QCOMPARE(closed, QList<qint64>{4000});
        QCOMPARE(saved_when_closed, 600'000);
        QCOMPARE(episode(1).state, library::WatchState::Watching);
        QCOMPARE(started, (QList<qint64>{4000, 4001}));

        // The second one is closed by the person: nothing is left to close.
        last_exit();
        QVERIFY(!player.isTracking());
        QVERIFY(player.play({.slug = kSlug, .number = 3, .filePath = episode(3).filePath}));
        QCOMPARE(closed, QList<qint64>{4000});
    }

    // What PotPlayer is started with: its own process at the minute left, the episode and then
    // the later ones on disk not watched yet. Nothing is started: the launch is only data.
    void startsPotPlayerWithTheEpisodesStillToWatch() {
        QVERIFY(library_->setWatchState(kSlug, 2, library::WatchState::Watched));
        const auto launch = playback::potPlayerLaunch(
            *library_,
            {.slug = kSlug, .number = 1, .filePath = episode(1).filePath, .startMs = 1'418'000});
        QCOMPARE(launch.arguments,
                 (QStringList{QStringLiteral("/new"), QStringLiteral("/seek=00:23:38"),
                              QDir::toNativeSeparators(episode(1).filePath),
                              QDir::toNativeSeparators(episode(3).filePath)}));
        QCOMPARE(launch.folders, QStringList{folder_});
    }
};

QTEST_GUILESS_MAIN(PlaylistTrackerTest)
#include "playlist_tracker_test.moc"
