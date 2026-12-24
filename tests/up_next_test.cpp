#include "library/library_repository.h"

#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <memory>
#include <thread>

using namespace animehub;
using library::EpisodeKey;
using library::UpNext;
using library::WatchState;
using storage::Stored;

namespace {

EpisodeKey at(const char* slug, double number) {
    return {.slug = QString::fromLatin1(slug), .number = number};
}

} // namespace

// The playlist's order: every episode once, whatever moves, at once or cut halfway.
class UpNextTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> dir_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;

    [[nodiscard]] QString path() const {
        return dir_->filePath(QStringLiteral("library.sqlite3"));
    }

    void open() {
        library_.reset();
        database_.reset();
        auto opened = storage::Database::open(path());
        if (!opened) {
            qFatal("no library");
        }
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
    }

    // "a1 b4 a2".
    static QString orderIn(library::LibraryRepository& library) {
        QStringList order;
        const auto stored = library.upNext().episodes();
        for (const auto& episode : *stored) {
            order.append(episode.key.slug + QString::number(episode.key.number));
        }
        return order.join(u' ');
    }
    [[nodiscard]] QString order() const {
        return orderIn(*library_);
    }

    bool fill(std::initializer_list<EpisodeKey> keys) {
        return std::ranges::all_of(keys, [this](const EpisodeKey& key) {
            return library_->upNext().put(key, UpNext::Place::Last).has_value();
        });
    }

private slots:
    void init() {
        dir_ = std::make_unique<QTemporaryDir>();
        open();
        for (const auto* slug : {"a", "b", "c"}) {
            library::AnimeRecord anime;
            anime.slug = QString::fromLatin1(slug);
            anime.title = anime.slug.toUpper();
            QVERIFY(library_->saveSnapshot(anime));
            QVERIFY(library_->setInLibrary(anime.slug, true));
            QList<api::Episode> episodes;
            for (int number = 1; number <= 5; ++number) {
                api::Episode episode;
                episode.id = anime.slug + QString::number(number);
                episode.number = number;
                episodes.append(episode);
            }
            QVERIFY(library_->syncEpisodes(anime.slug, episodes, false));
        }
    }

    void cleanup() {
        library_.reset();
        database_.reset();
        dir_.reset();
    }

    void putsAndMovesEachEpisodeOnce() {
        auto& list = library_->upNext();
        QVERIFY(fill({at("a", 1), at("b", 4), at("c", 2)}));
        QCOMPARE(order(), QStringLiteral("a1 b4 c2"));
        QVERIFY(list.put(at("b", 5), UpNext::Place::First));
        QCOMPARE(order(), QStringLiteral("b5 a1 b4 c2"));
        // There already: it moves.
        QVERIFY(list.put(at("a", 1), UpNext::Place::Last));
        QVERIFY(list.put(at("b", 4), UpNext::Place::First));
        QVERIFY(list.put(at("b", 4), UpNext::Place::First));
        QCOMPARE(order(), QStringLiteral("b4 b5 c2 a1"));
        QVERIFY(list.move(at("a", 1), at("b", 5)));
        QCOMPARE(order(), QStringLiteral("b4 a1 b5 c2"));
        QVERIFY(list.move(at("a", 1), at("b", 5))); // where it is
        QVERIFY(list.move(at("a", 1), at("a", 1)));
        QCOMPARE(order(), QStringLiteral("b4 a1 b5 c2"));
        QVERIFY(list.move(at("b", 4), std::nullopt));
        QCOMPARE(order(), QStringLiteral("a1 b5 c2 b4"));
        // Neither one that is not in it, nor before one that is not.
        QVERIFY(!list.move(at("a", 3), at("b", 5)));
        QVERIFY(!list.move(at("a", 1), at("a", 3)));
        QVERIFY(!list.put(at("nobody", 1), UpNext::Place::Last));
        QCOMPARE(order(), QStringLiteral("a1 b5 c2 b4"));
        QCOMPARE(*list.contains(at("c", 2)), true);
        QCOMPARE(*list.contains(at("c", 3)), false);
        open(); // AnimeHub, another day
        QCOMPARE(order(), QStringLiteral("a1 b5 c2 b4"));
    }

    // Whatever is moved where, as a plain list would say; hundreds of times into the same gap too,
    // where no position is left between two.
    void keepsTheOrderOfAnyMoves() {
        QList<EpisodeKey> expected;
        for (int number = 1; number <= 40; ++number) {
            expected.append(at("a", number));
            QVERIFY(library_->upNext().put(expected.last(), UpNext::Place::Last));
        }
        QRandomGenerator random(7);
        for (int i = 0; i < 1500; ++i) {
            const bool same_gap = i % 3 != 0;
            const auto from = same_gap ? expected.size() - 1 : random.bounded(expected.size());
            const auto to = same_gap ? 1 : random.bounded(expected.size());
            const auto key = expected.takeAt(from);
            const auto next = to < expected.size() ? std::optional(expected.at(to)) : std::nullopt;
            expected.insert(to, key);
            const auto moved = library_->upNext().move(key, next);
            QVERIFY2(moved, moved ? "" : qPrintable(moved.error().message));
            if (i % 50 == 0) {
                QList<EpisodeKey> now;
                const auto stored = library_->upNext().episodes();
                for (const auto& episode : *stored) {
                    now.append(episode.key);
                }
                QCOMPARE(now, expected);
            }
        }
    }

    // Two at once, from two connections: each waits for the other, none fails and nothing is
    // lost, twice in it or left without a place.
    void twoMovesAtOnceLeaveOneOrder() {
        constexpr int kEpisodes = 30;
        constexpr int kMoves = 150;
        for (int number = 1; number <= kEpisodes; ++number) {
            QVERIFY(library_->upNext().put(at("a", number), UpNext::Place::Last));
        }
        std::atomic<int> failures = 0;
        const auto work = [&](quint32 seed) {
            auto opened = storage::Database::open(path());
            if (!opened) {
                failures += kMoves;
                return;
            }
            library::LibraryRepository library(**opened);
            QRandomGenerator random(seed);
            for (int i = 0; i < kMoves; ++i) {
                const auto key = at("a", 1 + random.bounded(kEpisodes));
                const auto next = at("a", 1 + random.bounded(kEpisodes));
                const auto moved = i % 10 == 0 ? library.upNext().put(key, UpNext::Place::First)
                                               : library.upNext().move(key, next);
                if (!moved) {
                    qWarning("%s", qPrintable(moved.error().message));
                    ++failures;
                }
            }
        };
        std::thread one(work, 1);
        std::thread other(work, 2);
        one.join();
        other.join();
        QCOMPARE(failures.load(), 0);
        QSet<EpisodeKey> there;
        const auto episodes = *library_->upNext().episodes();
        for (const auto& episode : episodes) {
            there.insert(episode.key);
        }
        QCOMPARE(episodes.size(), kEpisodes);
        QCOMPARE(there.size(), kEpisodes);
    }

    // A change that breaks off, by an error or with AnimeHub gone, leaves the order it found.
    void aCutLeavesTheOrderAsItWas() {
        QVERIFY(fill({at("a", 1), at("b", 1), at("c", 1), at("a", 2)}));
        const auto before = order();
        // No room between the first two: moving there spreads them all out, and that fails halfway.
        QVERIFY(database_->run(QStringLiteral(
            "UPDATE up_next SET position = (SELECT MIN(position) + 1 FROM up_next) WHERE slug = "
            "'b'")));
        QCOMPARE(order(), before);
        QVERIFY(database_->run(QStringLiteral(
            "CREATE TEMP TRIGGER cut BEFORE UPDATE ON main.up_next WHEN NEW.slug = 'c' AND "
            "NEW.position <> OLD.position BEGIN SELECT RAISE(ABORT, 'cut'); END")));
        QVERIFY(!library_->upNext().move(at("a", 2), at("b", 1)));
        QCOMPARE(order(), before);
        const auto backup = library_->upNext().remove(at("a", 1));
        QVERIFY(backup);
        QVERIFY(!library_->upNext().restore(*backup));
        QCOMPARE(order(), QStringLiteral("b1 c1 a2"));
        QVERIFY(database_->run(QStringLiteral("DROP TRIGGER cut")));
        QVERIFY(library_->upNext().restore(*backup));
        QCOMPARE(order(), before);
        QVERIFY(library_->upNext().move(at("a", 2), at("b", 1)));
        QCOMPARE(order(), QStringLiteral("a1 a2 b1 c1"));

        // Gone in the middle of it: what was not committed never happened.
        {
            auto connection = database_->connection();
            QVERIFY(connection.transaction());
            QVERIFY(UpNext::leave(*database_, QStringLiteral("a")));
            QCOMPARE(order(), QStringLiteral("b1 c1"));
        }
        open();
        QCOMPARE(order(), QStringLiteral("a1 a2 b1 c1"));
    }

    // Watched, by a player or by hand, it leaves; stopped halfway or not watched, it stays.
    void leavesWhenItIsWatched() {
        const auto a = QStringLiteral("a");
        QVERIFY(fill({at("a", 1), at("b", 1), at("a", 2), at("a", 3), at("a", 4), at("b", 2)}));
        QVERIFY(library_->setWatchState(a, 1, WatchState::Watching, 600'000, 1'440'000));
        QVERIFY(library_->markEpisodes(a, {1}, false));
        QCOMPARE(order(), QStringLiteral("a1 b1 a2 a3 a4 b2"));
        QVERIFY(library_->setWatchState(a, 1, WatchState::Watched));
        QCOMPARE(order(), QStringLiteral("b1 a2 a3 a4 b2")); // and never another work's
        const auto marked =
            library_->change(a, [&] { return library_->markEpisodes(a, {3}, true); });
        QVERIFY(marked);
        QCOMPARE(order(), QStringLiteral("b1 a2 a4 b2"));
        // The mark undone, it is back in its place, whatever moved meanwhile.
        QVERIFY(library_->upNext().move(at("b", 1), std::nullopt));
        QVERIFY(library_->undo(*marked));
        QCOMPARE(order(), QStringLiteral("a2 a3 a4 b2 b1"));
        // Played since, the mark stays, and so does what it took.
        const auto again =
            library_->change(a, [&] { return library_->markEpisodes(a, {4}, true); });
        QVERIFY(library_->setWatchState(a, 4, WatchState::Watching, 60'000, 1'440'000));
        QVERIFY(library_->undo(*again));
        QCOMPARE(order(), QStringLiteral("a2 a3 b2 b1"));
        QVERIFY(library_->upNext().put(at("a", 4), UpNext::Place::Last));
        QVERIFY(library_->upNext().move(at("a", 4), at("b", 2)));
        // Up to one: those watched before are there to be watched again.
        QVERIFY(library_->upNext().put(at("a", 1), UpNext::Place::Last));
        QVERIFY(library_->setWatchedThrough(a, 3));
        QCOMPARE(order(), QStringLiteral("a4 b2 b1 a1"));
        // Undoing something else on it does not take it out.
        const auto seen =
            library_->change(a, [&] { return library_->markEpisodes(a, {1}, false); });
        QVERIFY(library_->undo(*seen));
        QCOMPARE(order(), QStringLiteral("a4 b2 b1 a1"));
        // Watched once more, it is done.
        QVERIFY(library_->setWatchState(a, 1, WatchState::Watched));
        QCOMPARE(order(), QStringLiteral("a4 b2 b1"));
    }

    void removalsComeBackToTheirPlace() {
        auto& list = library_->upNext();
        QVERIFY(fill({at("a", 1), at("b", 1), at("c", 1), at("b", 2), at("a", 2)}));
        const auto one = list.remove(at("c", 1));
        QVERIFY(one && !one->empty());
        QVERIFY(list.remove(at("c", 1))->empty());
        QVERIFY(list.restore(*one));
        QCOMPARE(order(), QStringLiteral("a1 b1 c1 b2 a2"));

        const auto all = list.clear();
        QCOMPARE(order(), QString());
        QVERIFY(list.put(at("c", 5), UpNext::Place::Last)); // since
        QVERIFY(list.restore(*all));
        QCOMPARE(order(), QStringLiteral("a1 b1 c1 b2 a2 c5"));

        // A work that leaves the library takes its episodes, and only its.
        const auto b = QStringLiteral("b");
        const auto gone = library_->change(b, [&] { return library_->removePersonalRecord(b); });
        QVERIFY(gone);
        QCOMPARE(order(), QStringLiteral("a1 c1 a2 c5"));
        QVERIFY(library_->setWatchState(QStringLiteral("a"), 1, WatchState::Watched));
        QVERIFY(library_->undo(*gone));
        QCOMPARE(order(), QStringLiteral("b1 c1 b2 a2 c5")); // what was watched since does not
        QVERIFY(list.restore({}));
        QCOMPARE(order(), QStringLiteral("b1 c1 b2 a2 c5"));
    }

    void saysWhatARowNeeds() {
        const auto a = QStringLiteral("a");
        QVERIFY(fill({at("a", 2), at("b", 1), at("c", 7)})); // c has no episode 7 yet
        const auto file = dir_->filePath(QStringLiteral("a2.mkv"));
        const auto copy = dir_->filePath(QStringLiteral("a2 (2).mkv"));
        QVERIFY(library_->setEpisodeFile(a, 2, file, 5));
        QVERIFY(library_->importEpisodeFile(a, 2, copy, 5, false));
        QVERIFY(library_->setWatchState(a, 1, WatchState::Watched, 0, 1'400'000));
        QVERIFY(library_->setWatchState(a, 2, WatchState::Watching, 300'000, 1'440'000));
        library::AnimeRecord film;
        film.slug = QStringLiteral("b");
        film.title = QStringLiteral("La película");
        film.category = QStringLiteral("Película");
        film.episodeCount = 1;
        QVERIFY(library_->saveSnapshot(film));

        const auto rows = *library_->upNext().episodes();
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows.at(0).title, QStringLiteral("A"));
        QCOMPARE(rows.at(0).files, (QStringList{file, copy}));
        QCOMPARE(rows.at(0).state, WatchState::Watching);
        QCOMPARE(rows.at(0).positionMs, 300'000);
        QCOMPARE(rows.at(0).durationMs, 1'440'000);
        QCOMPARE(rows.at(0).usualMs, 1'420'000);
        QVERIFY(!rows.at(0).single);
        QVERIFY(rows.at(1).single && rows.at(1).film);
        QCOMPARE(rows.at(2).key, at("c", 7));
        QCOMPARE(rows.at(2).state, WatchState::Unwatched);
        QVERIFY(rows.at(2).files.isEmpty());
        QCOMPARE(*library_->upNext().episodesOf(a), rows.first(1));
        QVERIFY(library_->upNext().episodesOf(QStringLiteral("nobody"))->isEmpty());
    }

    // One move is a few statements, however long the list is.
    void aMoveCostsTheSameWithFiveHundred() {
        for (int number = 1; number <= 500; ++number) {
            QVERIFY(library_->upNext().put(at("a", number), UpNext::Place::Last));
        }
        const auto before = database_->statementCount();
        QVERIFY(library_->upNext().move(at("a", 500), at("a", 250)));
        QVERIFY(database_->statementCount() - before <= 6);
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(library_->upNext().episodes()->size(), 500);
        qInfo("500 episodes read in %lld us", timer.nsecsElapsed() / 1000);
    }
};

QTEST_GUILESS_MAIN(UpNextTest)
#include "up_next_test.moc"
