#include "library/history.h"
#include "library/library_repository.h"
#include "library_dump.h"

#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <ctime>

using namespace animehub;
using namespace animehub::library;

namespace {

constexpr qint64 kMinute = 60'000;
constexpr qint64 kEpisode = 24 * kMinute;
const auto kSlug = QStringLiteral("frieren");

qint64 at(int year, int month, int day, int hour = 12, int minute = 0) {
    return QDateTime(QDate(year, month, day), QTime(hour, minute)).toMSecsSinceEpoch();
}

// A player on an episode: it goes on by itself, and tells its position every `every` ms.
class FakePlayer {
public:
    FakePlayer(LibraryRepository& library, qint64 wall_ms, double number = 1)
        : library_(library), wall_(wall_ms), number_(number) {}

    // Plays `ms` of real time.
    void play(qint64 ms, double speed = 1, qint64 every = 40) {
        for (qint64 gone = 0; gone < ms; gone += every) {
            wait(every);
            position_ += static_cast<qint64>(static_cast<double>(every) * speed);
            tell();
        }
    }
    void seek(qint64 position) {
        position_ = position;
        tell();
    }
    // mpv says nothing in a pause; the players that are asked repeat the position.
    void pause(qint64 ms, qint64 every = 0) {
        if (every == 0) {
            wait(ms);
            return;
        }
        for (qint64 gone = 0; gone < ms; gone += every) {
            wait(every);
            tell();
        }
    }
    // The PC asleep: some systems count that time in their steady clock, some do not.
    void sleep(qint64 ms, bool steady_goes_on) {
        wall_ += ms;
        steady_ += steady_goes_on ? ms : 0;
    }
    void close() {
        report(true);
    }
    void go(double number) {
        close();
        number_ = number;
        position_ = 0;
    }
    [[nodiscard]] qint64 wall() const {
        return wall_;
    }
    // Whole seconds, as VLC says it.
    bool wholeSeconds = false;
    bool durationKnown = true;

private:
    void wait(qint64 ms) {
        wall_ += ms;
        steady_ += ms;
    }
    void tell() {
        report(false);
    }
    void report(bool closed) {
        const auto said = wholeSeconds ? position_ / 1000 * 1000 : position_;
        QVERIFY(library_.recordPlayback({.slug = kSlug,
                                         .number = number_,
                                         .positionMs = said,
                                         .durationMs = durationKnown ? kEpisode : 0,
                                         .finished = position_ * 10 >= kEpisode * 9,
                                         .closed = closed},
                                        {.wallMs = wall_, .steadyMs = steady_}));
    }

    LibraryRepository& library_;
    qint64 wall_;
    qint64 steady_ = 1'000'000;
    double number_;
    qint64 position_ = 0;
};

} // namespace

class HistoryTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<LibraryRepository> library_;

    void add(const QString& slug, int episodes, const QString& genres = {},
             api::AnimeStatus status = api::AnimeStatus::Finished) {
        AnimeRecord anime;
        anime.slug = slug;
        anime.title = slug.toUpper();
        anime.genres = genres;
        anime.status = status;
        anime.episodeCount = episodes;
        QVERIFY(library_->saveSnapshot(anime));
        QVERIFY(library_->setInLibrary(slug, true));
        QList<api::Episode> list;
        for (int number = 1; number <= episodes; ++number) {
            api::Episode episode;
            episode.number = number;
            list.append(episode);
        }
        QVERIFY(library_->syncEpisodes(slug, list, false));
    }

    // "1 player 1440000 finished", in the order they were written.
    [[nodiscard]] QStringList viewings(const QString& slug = kSlug) const {
        QStringList rows;
        auto query = database_->run(
            QStringLiteral("SELECT number, source, watched_ms, finished FROM viewing WHERE slug = "
                           "? ORDER BY id"),
            {slug});
        while (query && query->next()) {
            rows.append(
                QStringLiteral("%1 %2 %3%4")
                    .arg(query->value(0).toDouble())
                    .arg(query->value(1).toString())
                    .arg(query->value(2).toLongLong())
                    .arg(query->value(3).toBool() ? QStringLiteral(" finished") : QString()));
        }
        return rows;
    }

    // "4 2024" or "4 now", the oldest of each episode first.
    [[nodiscard]] QStringList years() const {
        QStringList rows;
        auto query = database_->run(
            QStringLiteral("SELECT number, ended_at FROM viewing ORDER BY number, ended_at"));
        while (query && query->next()) {
            const auto day = QDateTime::fromMSecsSinceEpoch(query->value(1).toLongLong());
            rows.append(QStringLiteral("%1 %2")
                            .arg(query->value(0).toDouble())
                            .arg(day.date().year() == 2024 ? QStringLiteral("2024")
                                                           : QStringLiteral("now")));
        }
        return rows;
    }

    [[nodiscard]] qint64 only(const char* column) const {
        auto query = database_->run(
            QStringLiteral("SELECT %1, COUNT(*) FROM viewing").arg(QLatin1StringView(column)));
        return query && query->next() && query->value(1).toInt() == 1 ? query->value(0).toLongLong()
                                                                      : -1;
    }

    void view(const QString& slug, double number, const QString& source, qint64 ended,
              qint64 watched, bool finished) {
        QVERIFY(database_->run(
            QStringLiteral("INSERT INTO viewing (slug, number, source, started_at, ended_at, "
                           "watched_ms, finished) VALUES (?, ?, ?, ?, ?, ?, ?)"),
            {slug, number, source, ended - watched, ended, watched, finished ? 1 : 0}));
    }

    // A library in memory answers at once.
    Stored<int> clear() {
        Stored<int> removal;
        library_->history().clear(this, [&](const Stored<int>& cleared) { removal = cleared; });
        return removal;
    }
    Stored<void> undo(int removal) {
        Stored<void> undone = std::unexpected(storage::StorageError{});
        library_->history().undo(removal, this,
                                 [&](const Stored<void>& result) { undone = result; });
        return undone;
    }

    // What the library itself says, to compare every figure with.
    [[nodiscard]] std::pair<int, int> libraryCounts() const {
        int episodes = 0;
        int finished = 0;
        const auto entries = library_->entries(true);
        for (const auto& entry : *entries) {
            episodes += entry.watchedEpisodes;
            finished += entry.finished() ? 1 : 0;
        }
        return {episodes, finished};
    }

private slots:
    void init() {
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<LibraryRepository>(*database_);
        add(kSlug, 12, QStringLiteral("Aventura, Drama"));
    }

    void cleanup() {
        library_.reset();
        database_.reset();
    }

    // One viewing per playback, and only the time it really played, at any speed and however
    // often the player says where it is.
    void countsWhatWasReallyPlayed_data() {
        QTest::addColumn<int>("every");
        QTest::addColumn<bool>("whole");
        QTest::newRow("mpv, each frame") << 40 << false;
        QTest::newRow("a player asked every second") << 1000 << false;
        QTest::newRow("asked every second, late") << 1130 << false;
        QTest::newRow("VLC, whole seconds") << 1000 << true;
        QTest::newRow("VLC, late") << 1130 << true;
    }
    void countsWhatWasReallyPlayed() {
        QFETCH(int, every);
        QFETCH(bool, whole);
        const auto close_to = [](qint64 value, qint64 wanted) {
            return qAbs(value - wanted) <= 3000;
        };
        FakePlayer player(*library_, at(2026, 3, 1));
        player.wholeSeconds = whole;
        player.play(5 * kMinute, 1, every);
        player.pause(40 * kMinute, every == 40 ? 0 : every);
        player.play(kMinute, 1, every);
        player.seek(15 * kMinute); // forth
        player.play(kMinute, 1, every);
        player.seek(2 * kMinute); // and back
        player.play(kMinute, 1, every);
        player.close();
        QCOMPARE(viewings().size(), 1);
        QVERIFY2(close_to(only("watched_ms"), 8 * kMinute),
                 qPrintable(QString::number(only("watched_ms"))));
        QCOMPARE(only("finished"), 0);

        // The whole episode at ×2 is twelve minutes of a person's life.
        QVERIFY(clear());
        FakePlayer fast(*library_, at(2026, 3, 2));
        fast.wholeSeconds = whole;
        fast.play(12 * kMinute, 2, every);
        fast.close();
        QCOMPARE(viewings().size(), 1);
        QVERIFY2(close_to(only("watched_ms"), 12 * kMinute),
                 qPrintable(QString::number(only("watched_ms"))));
        QCOMPARE(only("finished"), 1);
    }

    void jumpsWhilePausedAreNotTime() {
        FakePlayer player(*library_, at(2026, 3, 1));
        player.play(3 * kMinute);
        player.pause(30 * kMinute);
        player.seek(10 * kMinute); // as far as the pause was long, or not
        player.pause(4 * kMinute);
        player.seek(14 * kMinute);
        player.pause(8 * kMinute);
        player.close();
        QCOMPARE(only("watched_ms"), 3 * kMinute - 40); // from the first report on
        // It ended when it last played, not when the player closed.
        QCOMPARE(only("ended_at"), at(2026, 3, 1) + 3 * kMinute);
    }

    void sleepIsNotTime() {
        for (const bool steady_goes_on : {true, false}) {
            QVERIFY(clear());
            FakePlayer player(*library_, at(2026, 3, 1, 22, 0));
            player.play(10 * kMinute);
            player.sleep(8 * 60 * kMinute, steady_goes_on);
            player.play(kMinute);
            player.close();
            QCOMPARE(viewings().size(), 1);
            QVERIFY(qAbs(only("watched_ms") - 11 * kMinute) <= 1000);
        }
    }

    // Opening an episode is not watching it: from two minutes, or a twentieth of it, on.
    void openedForSecondsLeavesNone() {
        const auto start = at(2026, 3, 1);
        FakePlayer player(*library_, start);
        player.seek(0);
        player.close();
        player.play(kMinute);
        player.close();
        QVERIFY(viewings().isEmpty());
        player.play(80'000); // of 24 minutes
        player.close();
        QCOMPARE(viewings().size(), 1);
        QCOMPARE(only("finished"), 0);

        FakePlayer unknown(*library_, start + 10 * kMinute, 2); // for how long it lasts
        unknown.durationKnown = false;
        unknown.play(110'000);
        QCOMPARE(viewings().size(), 1);
        unknown.play(20'000);
        QCOMPARE(viewings().size(), 2);
        // It started when it started.
        const auto line = library_->history().page({}, {}, 50)->lines.first();
        QCOMPARE(line.numbers, QList<double>{2});
        QCOMPARE(line.startedAt, start + 10 * kMinute + 40);

        FakePlayer ending(*library_, start, 3); // the last seconds of it
        ending.seek(kEpisode - 20'000);
        ending.close();
        QCOMPARE(viewings().last(), QStringLiteral("3 player 0 finished"));
    }

    // It is written while it plays: AnimeHub killed loses a few seconds, no more. Followed again,
    // by this AnimeHub or another, it goes on in the same viewing.
    void aNewAnimeHubGoesOnWithTheSameViewing() {
        const auto start = at(2026, 3, 1);
        {
            FakePlayer player(*library_, start);
            player.play(10 * kMinute);
            // Killed: nobody closes it.
        }
        QVERIFY(only("watched_ms") >= 10 * kMinute - 5100);
        library_ = std::make_unique<LibraryRepository>(*database_);
        FakePlayer again(*library_, start + 12 * kMinute);
        again.seek(12 * kMinute);
        again.play(12 * kMinute);
        again.close();
        QCOMPARE(viewings().size(), 1);
        QCOMPARE(only("finished"), 1);
        QVERIFY(qAbs(only("watched_ms") - 22 * kMinute) <= 5200);
        QCOMPARE(only("started_at"), start + 40);
    }

    void watchedAgainIsAnotherViewing() {
        FakePlayer player(*library_, at(2026, 3, 1));
        player.play(kEpisode);
        player.close();
        player.close(); // said twice: the end of the file, and the player closing
        QCOMPARE(viewings().size(), 1);
        player.seek(0);
        player.play(kEpisode);
        player.close();
        QCOMPARE(viewings().size(), 2);
        // One line, in the same sitting.
        const auto page = library_->history().page({}, {}, 50);
        QVERIFY(page);
        QCOMPARE(page->lines.size(), 1);
        QCOMPARE(page->lines.first().ids.size(), 2);
        QCOMPARE(page->lines.first().finished, 2);
        // And hours later, another one; left before its end, it is not the same sitting either.
        FakePlayer later(*library_, at(2026, 3, 1, 20));
        later.play(5 * kMinute);
        later.close();
        FakePlayer night(*library_, at(2026, 3, 1, 22));
        night.play(5 * kMinute);
        night.close();
        QCOMPARE(viewings().size(), 4);
        QCOMPARE(library_->history().page({}, {}, 50)->lines.size(), 3);
    }

    void aPlaylistLeavesOneOfEach() {
        FakePlayer player(*library_, at(2026, 3, 1, 23, 0));
        for (const double next : {2.0, 3.0, 4.0}) {
            player.play(kEpisode);
            player.go(next);
        }
        player.play(3 * kMinute);
        player.close();
        const auto rows = viewings();
        QCOMPARE(rows.size(), 4);
        for (int i = 0; i < 3; ++i) {
            QVERIFY2(rows[i].endsWith(QStringLiteral("finished")), qPrintable(rows[i]));
        }
        // The one that went over midnight is on the day it ended, whole.
        const auto page = library_->history().page({}, {}, 50);
        QCOMPARE(page->lines.size(), 4);
        QCOMPARE(page->lines[0].numbers, QList<double>{4});
        QCOMPARE(page->lines[1].day, QDate(2026, 3, 2));
        QCOMPARE(page->lines[2].day, QDate(2026, 3, 1));
        QCOMPARE(page->lines[2].numbers, QList<double>{2});
    }

    void aRemovedOneDoesNotComeBackWhileItPlays() {
        FakePlayer player(*library_, at(2026, 3, 1));
        player.play(2 * kMinute);
        QCOMPARE(viewings().size(), 1);
        const auto removal = clear();
        QVERIFY(removal);
        player.play(kMinute);
        QCOMPARE(viewings().size(), 0);
        // Undone, it is there and goes on.
        QVERIFY(undo(*removal));
        player.play(kMinute);
        player.close();
        QCOMPARE(viewings().size(), 1);
        QVERIFY(only("watched_ms") > 3 * kMinute);
    }

    // Marks by hand and the player, on the same episodes.
    void marksAndPlaybacksDoNotRepeat() {
        // Marked while it plays: the player says it better.
        FakePlayer player(*library_, at(2026, 3, 1));
        QVERIFY(database_->run(QStringLiteral("UPDATE viewing SET started_at = 0")));
        player.play(2 * kMinute);
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        // The mark is of now; the playback of that day.
        QVERIFY(database_->run(QStringLiteral("UPDATE viewing SET ended_at = ? WHERE source = "
                                              "'marked'"),
                               {player.wall()}));
        QCOMPARE(viewings().size(), 2);
        player.play(kEpisode - 2 * kMinute);
        player.close();
        QVERIFY(library_->setWatchState(kSlug, 1, WatchState::Watched));
        QCOMPARE(viewings().size(), 1);
        QVERIFY(viewings().first().startsWith(QStringLiteral("1 player")));

        // Watched already, a mark says nothing new.
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        QCOMPARE(viewings().size(), 1);
        QVERIFY(library_->setWatchedThrough(kSlug, 3));
        QCOMPARE(viewings().mid(1), (QStringList{QStringLiteral("2 marked 0 finished"),
                                                 QStringLiteral("3 marked 0 finished")}));
        QCOMPARE(library_->history().statistics()->episodes, 3);

        // Taken back: what was played stays played; the marks go.
        QVERIFY(library_->setAllUnwatched(kSlug));
        QCOMPARE(viewings().size(), 1);
        QCOMPARE(library_->history().statistics()->episodes, 0);
        QVERIFY(library_->history().statistics()->watchedMs > 0);
    }

    // Marked as watched while it plays, the player is told not to say otherwise; taken back, or
    // in another playback, it is.
    void aMarkWhileItPlaysIsTheLastWord() {
        const auto says = [this](bool closed = false) {
            return library_->recordPlayback(
                {.slug = kSlug, .number = 1, .positionMs = 60'000, .closed = closed});
        };
        QVERIFY(!says().value_or(true));
        QVERIFY(library_->markEpisodes(kSlug, {2}, true)); // another one
        QVERIFY(!says().value_or(true));
        const auto marked =
            library_->change(kSlug, [this] { return library_->markEpisodes(kSlug, {1}, true); });
        QVERIFY(marked);
        QVERIFY(says().value_or(false));
        QVERIFY(library_->undo(*marked));
        QVERIFY(!says().value_or(true));
        QVERIFY(library_->setWatchedThrough(kSlug, 3));
        QVERIFY(says().value_or(false));
        QVERIFY(library_->setAllUnwatched(kSlug));
        QVERIFY(!says().value_or(true));
        QVERIFY(library_->setWatchedThrough(kSlug, 3));
        QVERIFY(says(true).value_or(false)); // its last word too
        QVERIFY(!says().value_or(true));     // watched again
    }

    // How long an episode was played, or is known to last, outlives a mark by hand.
    void whatIsTimedOutlivesAMark() {
        view(kSlug, 1, QStringLiteral("imported"), at(2026, 1, 5), kEpisode, true);
        QVERIFY(library_->setWatchState(kSlug, 1, WatchState::Watched));
        QVERIFY(library_->markEpisodes(kSlug, {1}, false));
        QCOMPARE(viewings(), QStringList{QStringLiteral("1 imported 1440000 finished")});
        QCOMPARE(library_->history().statistics()->episodes, 0);
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        const auto all = library_->history().statistics();
        QCOMPARE(all->episodes, 1);
        QCOMPARE(all->undatedEpisodes, 0);
        QCOMPARE(all->watchedMs, kEpisode);
    }

    void aMarkUndoneLeavesEverythingAsItWas() {
        view(kSlug, 1, QStringLiteral("imported"), at(2026, 1, 5), kEpisode, true);
        QVERIFY(database_->run(
            QStringLiteral("UPDATE episode SET state = 2, state_at = ? WHERE number = 1"),
            {at(2026, 1, 5)}));
        QVERIFY(library_->markEpisodes(kSlug, {2, 3}, true));
        QVERIFY(library_->setWatchState(kSlug, 4, WatchState::Watching, 5 * kMinute, kEpisode));
        const auto everything = [this] {
            QStringList rows;
            for (const auto* table : {"viewing", "episode", "anime"}) {
                auto query = database_->run(
                    QStringLiteral("SELECT * FROM %1 ORDER BY 1, 2").arg(QLatin1StringView(table)));
                while (query && query->next()) {
                    QStringList values;
                    for (int column = 0; query->value(column).isValid(); ++column) {
                        values.append(query->value(column).toString());
                    }
                    rows.append(values.join(u'|'));
                }
            }
            return rows;
        };
        const auto before = everything();
        const std::array<std::function<Stored<void>()>, 5> marks{
            [&] { return library_->setAllUnwatched(kSlug); },
            [&] { return library_->setUnwatchedFrom(kSlug, 2); },
            [&] { return library_->setWatchedThrough(kSlug, 12); },
            [&] { return library_->markEpisodes(kSlug, {1, 3, 5}, false); },
            [&] { return library_->markEpisodes(kSlug, {4, 5, 6}, true); }};
        for (const auto& mark : marks) {
            const auto marked = library_->change(kSlug, mark);
            QVERIFY(marked);
            QVERIFY(everything() != before);
            QVERIFY(library_->undo(*marked));
            QCOMPARE(everything(), before);
        }
        // One nobody had listed yet, half way and with another one started since: gone too.
        const auto listed = library_->episodes(kSlug)->size();
        const auto marked = library_->change(kSlug, [&] {
            return library_->setWatchState(kSlug, 20, WatchState::Watching, kMinute, kEpisode);
        });
        QVERIFY(marked);
        QCOMPARE(library_->episodes(kSlug)->size(), listed + 1);
        QVERIFY(library_->setWatchState(kSlug, 5, WatchState::Watching, kMinute, kEpisode));
        QVERIFY(library_->undo(*marked));
        QCOMPARE(library_->episodes(kSlug)->size(), listed);
    }

    // Watched by a mark of 2024, taken as not watched and marked again from another place: taken
    // back, it has the date it had, and once. What was marked besides stays.
    void anOldMarkIsTakenBackWithItsDate() {
        const auto then = at(2024, 3, 1);
        const auto mark = [&](double number) {
            view(kSlug, number, QStringLiteral("marked"), then, 0, true);
        };
        const auto stateOf = [this](double number) {
            return library_->episode(kSlug, number)->value().state;
        };
        const auto taken = [this](const QList<double>& numbers) {
            const auto change = library_->change(
                kSlug, [&] { return library_->markEpisodes(kSlug, numbers, false); });
            testing::aMomentLater();
            return change;
        };
        for (const double number : {4, 5, 8}) {
            mark(number);
        }
        // Of the third nobody knows when: the mark made since is the one there is.
        QVERIFY(database_->run(
            QStringLiteral("UPDATE episode SET state = 2, state_at = ? WHERE number IN (3, 4, 5)"),
            {then}));
        // The last, seen then, was being watched again: its new mark says something else.
        QVERIFY(library_->setWatchState(kSlug, 8, WatchState::Watching, kMinute, kEpisode));

        const auto again = taken({3, 4, 8});
        QVERIFY(again);
        QCOMPARE(years(), QStringList{QStringLiteral("5 2024")});
        QVERIFY(library_->markEpisodes(kSlug, {5}, false));
        QVERIFY(library_->markEpisodes(kSlug, {3, 4, 5, 6, 8}, true));
        QVERIFY(library_->undo(*again));
        const QStringList dated{QStringLiteral("3 now"),  QStringLiteral("4 2024"),
                                QStringLiteral("5 now"),  QStringLiteral("6 now"),
                                QStringLiteral("8 2024"), QStringLiteral("8 now")};
        QCOMPARE(years(), dated);
        QVERIFY(library_->undo(*again)); // twice is no more
        QCOMPARE(years(), dated);
        for (const double number : {3, 4, 5, 6, 8}) {
            QCOMPARE(stateOf(number), WatchState::Watched);
        }

        // Started since, and then left for another one: it is not seen, and the history does not
        // say otherwise. Seen to its end, it has its date again.
        auto without = dated;
        without.removeOne(QStringLiteral("4 2024"));
        const auto started = taken({4});
        QVERIFY(started);
        for (const double number : {4, 7}) {
            QVERIFY(
                library_->setWatchState(kSlug, number, WatchState::Watching, kMinute, kEpisode));
            QVERIFY(library_->undo(*started));
            QCOMPARE(stateOf(4), number == 4 ? WatchState::Watching : WatchState::Unwatched);
            QCOMPARE(years(), without);
        }
        QVERIFY(library_->setWatchState(kSlug, 4, WatchState::Watched));
        QVERIFY(library_->undo(*started));
        QCOMPARE(years(), dated);

        // Taken as not watched again since: so it stays.
        const auto twice = taken({4});
        QVERIFY(twice);
        QVERIFY(library_->markEpisodes(kSlug, {4}, false));
        QVERIFY(library_->undo(*twice));
        QCOMPARE(stateOf(4), WatchState::Unwatched);
        QCOMPARE(years(), without);
    }

    // What a player played then, or 0.7.1 brought with its length, is a date as good as a mark's.
    // One it did not finish is not: the mark made since says that it was seen.
    void anOldPlaybackIsTheDateToo() {
        const auto then = at(2024, 3, 1);
        const QList<double> numbers{0.5, 1, 2, 3};
        QVERIFY(library_->markEpisodes(kSlug, numbers, false)); // the first, listed
        view(kSlug, 0.5, QStringLiteral("imported"), then, kEpisode, true);
        view(kSlug, 1, QStringLiteral("player"), then, kEpisode, true);
        view(kSlug, 2, QStringLiteral("player"), then, kEpisode, true);
        view(kSlug, 2, QStringLiteral("marked"), then + kMinute, 0, true);
        view(kSlug, 3, QStringLiteral("player"), then, 5 * kMinute, false);
        QVERIFY(database_->run(QStringLiteral("UPDATE episode SET state = 2, state_at = ? WHERE "
                                              "number < 4"),
                               {then}));
        const auto before = years();
        const auto unmarked =
            library_->change(kSlug, [&] { return library_->markEpisodes(kSlug, numbers, false); });
        QVERIFY(unmarked);
        testing::aMomentLater();
        QVERIFY(library_->markEpisodes(kSlug, numbers, true));
        QVERIFY(library_->undo(*unmarked));
        const auto after = before + QStringList{QStringLiteral("3 now")};
        QCOMPARE(years(), after);
        QVERIFY(library_->undo(*unmarked)); // twice is no more
        QCOMPARE(years(), after);
        for (const auto number : numbers) {
            QCOMPARE(library_->episode(kSlug, number)->value().state, WatchState::Watched);
        }

        // Another thing taken back leaves the mark made since, and so does a mark of one that was
        // not seen until then.
        const auto scored = library_->change(kSlug, [&] { return library_->setScore(kSlug, 9); });
        QVERIFY(scored);
        QVERIFY(library_->markEpisodes(kSlug, {1}, false));
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        QVERIFY(library_->undo(*scored));
        QVERIFY(years().contains(QStringLiteral("1 now")));
        view(kSlug, 6, QStringLiteral("player"), then, kEpisode, true);
        const auto marked =
            library_->change(kSlug, [&] { return library_->markEpisodes(kSlug, {6}, true); });
        QVERIFY(marked);
        testing::aMomentLater();
        QVERIFY(library_->markEpisodes(kSlug, {6}, false));
        QVERIFY(library_->markEpisodes(kSlug, {6}, true));
        QVERIFY(library_->undo(*marked));
        QCOMPARE(years().last(), QStringLiteral("6 now"));
    }

    // Marked, and marked again since: the first mark is what says it. Neither an older time it was
    // seen nor one that did not reach its end does.
    void aMarkRepeatedSinceStays() {
        view(kSlug, 4, QStringLiteral("player"), at(2024, 3, 1), kEpisode, true);
        const auto marked =
            library_->change(kSlug, [&] { return library_->markEpisodes(kSlug, {4, 5}, true); });
        QVERIFY(marked);
        testing::aMomentLater();
        view(kSlug, 5, QStringLiteral("player"), QDateTime::currentMSecsSinceEpoch(), kMinute,
             false);
        QVERIFY(library_->setWatchState(kSlug, 4, WatchState::Watched));
        QVERIFY(library_->setWatchState(kSlug, 5, WatchState::Watched));
        const auto before = viewings();
        QCOMPARE(before.size(), 4);
        QVERIFY(library_->undo(*marked));
        QCOMPARE(viewings(), before);
    }

    // What was changed again since is the person's last word, and there is one in progress.
    void undoLeavesTheLastWord() {
        const auto episode = [this](double number) {
            return library_->episode(kSlug, number)->value();
        };
        QVERIFY(library_->setScore(kSlug, 7));
        const auto scored = library_->change(kSlug, [&] { return library_->setScore(kSlug, 9); });
        const auto noted = library_->change(
            kSlug, [&] { return library_->setNote(kSlug, QStringLiteral("Una.")); });
        QVERIFY(scored && noted);
        QVERIFY(library_->setScore(kSlug, 5));
        QVERIFY(library_->setNote(kSlug, QStringLiteral("Otra.")));
        QVERIFY(library_->undo(*noted) && library_->undo(*scored));
        QCOMPARE((*library_->anime(kSlug))->score, 5);
        QCOMPARE((*library_->anime(kSlug))->note, QStringLiteral("Otra."));

        // Half way, taken as not watched; then another was started.
        QVERIFY(library_->setWatchState(kSlug, 4, WatchState::Watching, 5 * kMinute, kEpisode));
        const auto none = library_->change(kSlug, [&] { return library_->setAllUnwatched(kSlug); });
        QVERIFY(none);
        testing::aMomentLater();
        QVERIFY(library_->setWatchState(kSlug, 5, WatchState::Watching, kMinute, kEpisode));
        QVERIFY(library_->undo(*none));
        QCOMPARE(episode(4).state, WatchState::Unwatched);
        QCOMPARE(episode(4).positionMs, 5 * kMinute);
        QCOMPARE(episode(5).state, WatchState::Watching);

        // Put at a minute, and taken as not watched since.
        const auto put = library_->change(kSlug, [&] {
            return library_->setWatchState(kSlug, 4, WatchState::Watching, 9 * kMinute, kEpisode);
        });
        QVERIFY(put);
        testing::aMomentLater();
        QVERIFY(library_->markEpisodes(kSlug, {4}, false));
        QVERIFY(library_->undo(*put));
        QCOMPARE(episode(4).state, WatchState::Unwatched);
        QCOMPARE(episode(4).positionMs, 0);

        // One nobody had listed, gone on with since.
        const auto listed = library_->change(kSlug, [&] {
            return library_->setWatchState(kSlug, 20, WatchState::Watching, kMinute, kEpisode);
        });
        QVERIFY(listed);
        testing::aMomentLater();
        QVERIFY(library_->setWatchState(kSlug, 20, WatchState::Watching, 3 * kMinute, kEpisode));
        QVERIFY(library_->undo(*listed));
        QVERIFY(library_->episode(kSlug, 20)->has_value());
        QCOMPARE(episode(20).positionMs, 3 * kMinute);

        // Out of the playlist with its mark: back in it, but not one marked again since.
        for (const double number : {8, 9}) {
            QVERIFY(library_->upNext().put({.slug = kSlug, .number = number}, UpNext::Place::Last));
        }
        const auto seen =
            library_->change(kSlug, [&] { return library_->markEpisodes(kSlug, {8, 9}, true); });
        QVERIFY(seen);
        QCOMPARE(library_->upNext().backUp(kSlug)->chosen.size(), 0);
        testing::aMomentLater();
        QVERIFY(library_->markEpisodes(kSlug, {9}, true));
        QVERIFY(library_->undo(*seen));
        QCOMPARE(library_->upNext().backUp(kSlug)->chosen,
                 QSet<EpisodeKey>({{.slug = kSlug, .number = 8}}));
    }

    void linesGroupByDaySittingAndMark() {
        add(QStringLiteral("film"), 1);
        QVERIFY(library_->setWatchedThrough(kSlug, 12));
        QVERIFY(library_->setWatchedThrough(QStringLiteral("film"), 1));
        const auto today = library_->history().page({}, {}, 50);
        QCOMPARE(today->lines.size(), 2);
        QVERIFY(today->lines[0].single && today->lines[0].marked);
        QCOMPARE(today->lines[1].ids.size(), 12);
        QCOMPARE(today->lines[1].numbers.first(), 1);
        QCOMPARE(today->lines[1].numbers.last(), 12);
        QVERIFY(!today->next);

        // What came with the update: marked long ago at once, or played.
        QVERIFY(clear());
        view(kSlug, 1, QStringLiteral("imported"), at(2026, 1, 5, 10), 0, true);
        view(kSlug, 2, QStringLiteral("imported"), at(2026, 1, 5, 10) + 5, 0, true);
        view(kSlug, 3, QStringLiteral("imported"), at(2026, 1, 5, 11), 0, true);
        view(kSlug, 4, QStringLiteral("imported"), at(2026, 1, 5, 12), kEpisode, true);
        view(kSlug, 5, QStringLiteral("player"), at(2026, 1, 5, 13), 0, true); // system's player
        const auto old = library_->history().page({}, {}, 50);
        QCOMPARE(old->lines.size(), 4);
        QVERIFY(!old->lines[0].marked && !old->lines[0].timeKnown);
        QVERIFY(!old->lines[1].marked && old->lines[1].timeKnown);
        QCOMPARE(old->lines[2].numbers, QList<double>{3});
        QCOMPARE(old->lines[3].numbers, (QList<double>{1, 2}));
        QCOMPARE(library_->history().page(QStringLiteral("film"), {}, 50)->lines.size(), 0);
    }

    // Pages are whole days, together they are everything, once.
    void pagesByWholeDays() {
        for (int day = 0; day < 40; ++day) {
            for (int number = 1; number <= 3; ++number) {
                view(kSlug, number, QStringLiteral("player"),
                     at(2026, 1, 1, 10 + number) + day * 24LL * 60 * kMinute, kEpisode, true);
            }
        }
        QList<HistoryLine> paged;
        std::optional<qint64> next;
        int pages = 0;
        do {
            auto page = library_->history().page({}, next, 10);
            QVERIFY(page);
            QVERIFY(paged.isEmpty() || page->lines.isEmpty() ||
                    paged.last().day != page->lines.first().day);
            paged += page->lines;
            next = page->next;
            ++pages;
        } while (next);
        QCOMPARE(paged.size(), 120);
        QCOMPARE(pages, 10);
        QCOMPARE(paged, library_->history().page({}, {}, 1000)->lines);
    }

    void removingNeverChangesWhatIsWatched() {
        QVERIFY(library_->setWatchedThrough(kSlug, 12));
        view(kSlug, 1, QStringLiteral("player"), at(2026, 2, 1), kEpisode, true);
        const auto before = viewings();
        const auto counts = libraryCounts();
        const auto line = library_->history().page({}, {}, 50)->lines.last();
        QCOMPARE(line.ids.size(), 1);
        const auto one = library_->history().remove(line.ids);
        QVERIFY(one);
        QCOMPARE(viewings().size(), before.size() - 1);
        const auto all = clear();
        QVERIFY(all);
        QCOMPARE(viewings().size(), 0);
        QCOMPARE(libraryCounts(), counts);
        // The library still says what it says, and that nobody knows when.
        const auto statistics = library_->history().statistics();
        QCOMPARE(statistics->episodes, 12);
        QCOMPARE(statistics->undatedEpisodes, 12);
        QCOMPARE(statistics->finishedWorks, 1);
        QCOMPARE(statistics->undatedWorks, 1);
        QCOMPARE(statistics->watchedMs, 0);

        QVERIFY(undo(*all));
        QCOMPARE(viewings().size(), before.size() - 1);
        QVERIFY(undo(*one));
        QCOMPARE(viewings().size(), before.size());
        QVERIFY(undo(*one)); // twice brings nothing twice
        QCOMPARE(viewings().size(), before.size());

        // An episode marked as not watched meanwhile does not get its mark back.
        const auto again = clear();
        QVERIFY(library_->markEpisodes(kSlug, {2}, false));
        QVERIFY(undo(*again));
        QCOMPARE(viewings().size(), before.size() - 1);

        // Out of the library, there is nothing left of it, nor to bring back.
        const auto last = clear();
        QVERIFY(undo(*last));
        const auto gone =
            library_->history().remove(library_->history().page({}, {}, 50)->lines.first().ids);
        QVERIFY(library_->removePersonalRecord(kSlug));
        QCOMPARE(viewings().size(), 0);
        QVERIFY(undo(*gone));
        QCOMPARE(viewings().size(), 0);
    }

    // What leaves the history comes back as it was, table by table, also the mark of an episode
    // that was started again and left for another one.
    void undoLeavesTheLibraryAsItWas() {
        add(QStringLiteral("film"), 1);
        QVERIFY(library_->setWatchedThrough(kSlug, 4));
        QVERIFY(library_->setWatchState(kSlug, 2, WatchState::Watching, 5 * kMinute, kEpisode));
        QVERIFY(library_->setWatchState(kSlug, 5, WatchState::Watching, 5 * kMinute, kEpisode));
        view(kSlug, 5, QStringLiteral("player"), at(2026, 2, 1), 5 * kMinute, false);
        view(QStringLiteral("film"), 1, QStringLiteral("imported"), at(2026, 1, 5), 0, true);
        const auto before = testing::everythingIn(*database_);
        const auto page = library_->history().page({}, {}, 50);
        QCOMPARE(page->lines.size(), 3);
        for (const auto& line : page->lines) {
            const auto removal = library_->history().remove(line.ids);
            QVERIFY(removal);
            QVERIFY(testing::everythingIn(*database_) != before);
            QVERIFY(undo(*removal));
            COMPARE_LIBRARY(testing::everythingIn(*database_), before);
        }
        const auto all = clear();
        QVERIFY(undo(*all));
        COMPARE_LIBRARY(testing::everythingIn(*database_), before);

        // And with something else changed in between, that stays.
        const auto again = clear();
        QVERIFY(library_->setFlag(kSlug, Flag::Favorite, true));
        view(kSlug, 6, QStringLiteral("player"), at(2026, 2, 2), kEpisode, true);
        const auto since = testing::everythingIn(*database_);
        QVERIFY(undo(*again));
        QVERIFY(library_->anime(kSlug)->value().favorite);
        QCOMPARE(viewings().size(), 6); // four marks, one begun and the new one
        const auto now = testing::everythingIn(*database_);
        for (const auto& row : since) {
            QVERIFY2(now.contains(row), qPrintable(row));
        }
    }

    // Every figure adds up, and agrees with the library.
    void statisticsAgreeWithTheLibrary() {
        const auto film = QStringLiteral("film");
        const auto airing = QStringLiteral("airing");
        add(film, 1, QStringLiteral("Drama"));
        add(airing, 6, QStringLiteral("Comedia"), api::AnimeStatus::Airing);
        // Finished in January, but for its last episode; the film in February; the rest, before
        // anyone kept a date.
        for (int number = 1; number <= 12; ++number) {
            view(kSlug, number, QStringLiteral("player"),
                 number < 12 ? at(2026, 1, number) : at(2026, 2, 3), kEpisode, true);
            QVERIFY(library_->setWatchState(kSlug, number, WatchState::Watched));
        }
        view(kSlug, 5, QStringLiteral("player"), at(2026, 3, 1), kEpisode, true); // again
        view(film, 1, QStringLiteral("imported"), at(2026, 2, 10), 110 * kMinute, true);
        QVERIFY(library_->setWatchState(film, 1, WatchState::Watched));
        for (const int number : {1, 2, 3}) {
            QVERIFY(library_->setWatchState(airing, number, WatchState::Watched));
        }
        view(airing, 3, QStringLiteral("marked"), at(2026, 2, 11), 0, true);
        view(airing, 4, QStringLiteral("player"), at(2026, 2, 12), 5 * kMinute, false);

        const auto& history = library_->history();
        const auto all = history.statistics();
        QVERIFY(all);
        QCOMPARE(std::pair(all->episodes, all->finishedWorks), libraryCounts());
        QCOMPARE(all->episodes, 16);
        QCOMPARE(all->finishedWorks, 2);
        QCOMPARE(all->undatedEpisodes, 2);
        QCOMPARE(all->undatedWorks, 0);
        QCOMPARE(all->watchedMs, 13 * kEpisode + 115 * kMinute);
        QCOMPARE(all->estimatedMs, 3 * kEpisode); // the three of the airing one

        const auto january = history.statistics(QDate(2026, 1, 1), QDate(2026, 1, 31));
        const auto february = history.statistics(QDate(2026, 2, 1), QDate(2026, 2, 28));
        const auto march = history.statistics(QDate(2026, 3, 1), QDate(2026, 3, 31));
        QCOMPARE(january->episodes, 11);
        QCOMPARE(january->finishedWorks, 0);
        QCOMPARE(february->episodes, 3); // 12, the film and the mark
        QCOMPARE(february->finishedWorks, 2);
        QCOMPARE(february->watchedMs, kEpisode + 115 * kMinute);
        QCOMPARE(march->episodes, 1); // seen again
        QCOMPARE(march->finishedWorks, 0);
        const auto year = history.statistics(QDate(2026, 1, 1), QDate(2026, 12, 31));
        QCOMPARE(year->episodes, 14); // once each
        QCOMPARE(year->finishedWorks, 2);
        QCOMPARE(year->watchedMs, january->watchedMs + february->watchedMs + march->watchedMs);
        QVERIFY(year->first);
        QCOMPARE(year->first->slug, kSlug);
        QCOMPARE(year->first->date, QDate(2026, 1, 1));

        for (const auto& statistics : {*all, *january, *february, *march, *year}) {
            qint64 time = 0;
            int episodes = 0;
            for (const auto& day : statistics.days) {
                time += day.watchedMs;
                episodes += day.episodes;
            }
            QCOMPARE(time, statistics.watchedMs);
            QCOMPARE(episodes, statistics.episodes - statistics.undatedEpisodes);
            time = 0;
            episodes = 0;
            for (const auto& work : statistics.works) {
                time += work.watchedMs;
                episodes += work.episodes;
            }
            QCOMPARE(time, statistics.watchedMs);
            QCOMPARE(episodes, statistics.episodes);
        }
        // A mark is not a day of watching.
        const auto days = history.playedDays();
        QCOMPARE(days->size(), 15);
        QVERIFY(!days->contains(QDate(2026, 2, 11)));
    }

    // A week is compared with one by its totals: they are those its own page shows, over a change
    // of the clocks and of year too.
    void totalsAreThoseOfTheStatistics_data() {
        QTest::addColumn<QByteArray>("zone");
        QTest::addColumn<QDate>("monday");
        QTest::newRow("the clocks go forward") << QByteArray("Europe/Madrid") << QDate(2026, 3, 23);
        QTest::newRow("the clocks go back") << QByteArray("Europe/Madrid") << QDate(2026, 10, 19);
        QTest::newRow("at midnight") << QByteArray("America/Havana") << QDate(2026, 3, 2);
        QTest::newRow("a new year") << QByteArray("Europe/Madrid") << QDate(2025, 12, 29);
    }
    void totalsAreThoseOfTheStatistics() {
        QFETCH(QByteArray, zone);
        QFETCH(QDate, monday);
#ifndef Q_OS_WIN // where the zone of a process cannot be changed
        const auto former = qgetenv("TZ");
        const auto restore = qScopeGuard([&former] {
            former.isNull() ? qunsetenv("TZ") : qputenv("TZ", former);
            tzset();
        });
        qputenv("TZ", zone);
        tzset();
#endif
        const auto moment = [](const QDate& day, int hour, int minute) {
            return QDateTime(day, QTime(hour, minute)).toMSecsSinceEpoch();
        };
        const auto player = QStringLiteral("player");
        const auto marked = QStringLiteral("marked");
        const auto sunday = monday.addDays(6);
        const auto film = QStringLiteral("film");
        const auto gone = QStringLiteral("gone");
        add(film, 1);
        QVERIFY(database_->run(
            QStringLiteral("UPDATE anime SET category = 'Película' WHERE slug = 'film'")));
        add(gone, 2);
        view(kSlug, 1, player, moment(monday.addDays(-1), 23, 59), kEpisode, true); // before
        view(kSlug, 2, player, moment(monday, 3, 0), kEpisode, true);
        view(kSlug, 2, player, moment(sunday, 20, 0), kEpisode, true); // again: one episode
        view(kSlug, 3, player, moment(sunday, 23, 59), kEpisode, true);
        view(kSlug, 4, player, moment(sunday.addDays(1), 0, 30), kEpisode, true); // after
        view(kSlug, 5, player, moment(sunday, 12, 0), 5 * kMinute, false);        // not to its end
        view(kSlug, 6, marked, moment(sunday, 13, 0), 0, true);
        view(film, 1, marked, moment(sunday, 14, 0), 0, true);
        // Marked at once: nobody knows when. And out of the library, only its time counts.
        view(kSlug, 7, marked, moment(sunday, 15, 0), 0, true);
        view(kSlug, 8, marked, moment(sunday, 15, 0), 0, true);
        view(gone, 1, player, moment(sunday, 16, 0), kEpisode, true);
        for (const int number : {1, 2, 3, 4, 6, 7, 8}) {
            QVERIFY(library_->setWatchState(kSlug, number, WatchState::Watched));
        }
        QVERIFY(library_->setWatchState(film, 1, WatchState::Watched));
        QVERIFY(library_->setWatchState(gone, 1, WatchState::Watched));
        QVERIFY(library_->setInLibrary(gone, false));

        const auto& history = library_->history();
        const auto same = [&](const QDate& from, const QDate& to) {
            const auto whole = history.statistics(from, to);
            const auto totals = history.totals(from, to);
            return whole && totals &&
                   *totals == History::Totals{.watchedMs = whole->watchedMs,
                                              .estimatedMs = whole->estimatedMs,
                                              .episodes = whole->episodes};
        };
        QCOMPARE(*history.totals(monday, sunday),
                 (History::Totals{.watchedMs = 4 * kEpisode + 5 * kMinute,
                                  .estimatedMs = kEpisode + 90 * kMinute,
                                  .episodes = 4}));
        for (int week = -1; week <= 1; ++week) {
            QVERIFY(same(monday.addDays(7 * week), sunday.addDays(7 * week)));
        }
        // With what the others of its work last.
        QVERIFY(database_->run(QStringLiteral(
            "UPDATE episode SET duration_ms = 600000 WHERE slug = 'frieren' AND number = 9")));
        QCOMPARE(history.totals(monday, sunday)->estimatedMs, 100 * kMinute);
        QVERIFY(same(monday, sunday));
        QCOMPARE(*history.totals(monday.addDays(-70), monday.addDays(-64)), History::Totals{});
    }

    // Works that took the same go by title, and by what the number in it is worth.
    void worksOfTheSameTimeGoByTitle() {
        for (const auto* slug : {"saga 10", "saga 9"}) {
            add(QString::fromLatin1(slug), 1);
            QVERIFY(library_->setWatchState(QString::fromLatin1(slug), 1, WatchState::Watched));
        }
        const auto works = library_->history().statistics()->works;
        QCOMPARE(works.size(), 2);
        QCOMPARE(works.first().title, QStringLiteral("SAGA 9"));
    }

    // Several episodes of a work marked at once were seen nobody knows when: they are in the whole
    // and in the history, and in no week, month nor year.
    void aBlockOfMarksHasNoDate() {
        add(QStringLiteral("other"), 12);
        add(QStringLiteral("film"), 1);
        const auto old = at(2026, 2, 2);
        for (int number = 1; number <= 5; ++number) { // before there was a history
            view(QStringLiteral("other"), number, QStringLiteral("imported"), old, 0, true);
            QVERIFY(library_->setWatchState(QStringLiteral("other"), number, WatchState::Watched));
        }
        const auto& history = library_->history();
        QCOMPARE(*history.firstDay(), QDate());
        view(QStringLiteral("film"), 1, QStringLiteral("imported"), old, 0, true); // same instant
        QVERIFY(library_->setWatchState(QStringLiteral("film"), 1, WatchState::Watched));
        QCOMPARE(*history.firstDay(), QDate(2026, 2, 2));
        QVERIFY(library_->setWatchedThrough(kSlug, 12));
        const auto today = QDate::currentDate();
        const auto all = history.statistics();
        QCOMPARE(all->episodes, 18);
        QCOMPARE(all->undatedEpisodes, 17);
        QCOMPARE(all->finishedWorks, 2);
        QCOMPARE(all->undatedWorks, 1);
        QCOMPARE(all->days.size(), 1);
        QCOMPARE(history.statistics(today.addDays(-1), today)->episodes, 0);
        const auto february = history.statistics(QDate(2026, 2, 1), QDate(2026, 2, 28));
        QCOMPARE(february->episodes, 1); // the film
        QCOMPARE(february->works.size(), 1);
        QCOMPARE(history.page({}, {}, 50)->lines.size(), 3);

        // One of the block played later: then it has a day.
        view(QStringLiteral("other"), 3, QStringLiteral("player"), at(2026, 3, 1), kEpisode, true);
        QCOMPARE(history.statistics(QDate(2026, 3, 1), QDate(2026, 3, 1))->episodes, 1);
        QCOMPARE(history.statistics()->undatedEpisodes, 16);
        // Marked one by one, each one has its own.
        add(QStringLiteral("daily"), 12);
        view(QStringLiteral("daily"), 1, QStringLiteral("marked"), at(2026, 4, 1), 0, true);
        view(QStringLiteral("daily"), 2, QStringLiteral("marked"), at(2026, 4, 1) + 1, 0, true);
        for (const int number : {1, 2}) {
            QVERIFY(library_->setWatchState(QStringLiteral("daily"), number, WatchState::Watched));
        }
        QCOMPARE(history.statistics(QDate(2026, 4, 1), QDate(2026, 4, 1))->episodes, 2);
    }

    // The time nobody measured is told apart: the length of the episode, that of the others of
    // its work, or the usual one.
    void whatNobodyTimedIsEstimated() {
        const auto film = [this](const QString& slug) {
            AnimeRecord anime;
            anime.slug = slug;
            anime.title = slug;
            anime.category = QStringLiteral("Película");
            anime.episodeCount = 1;
            QVERIFY(library_->saveSnapshot(anime));
            QVERIFY(library_->setInLibrary(slug, true));
        };
        const auto lasts = [this](const QString& slug, double number, qint64 ms) {
            QVERIFY(library_->setWatchState(slug, number, WatchState::Watching, 1000, ms));
            QVERIFY(library_->setWatchState(slug, number, WatchState::Unwatched));
        };
        const auto& history = library_->history();
        const auto estimated = [&] { return history.statistics()->estimatedMs; };
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        QCOMPARE(estimated(), 24 * kMinute);
        QCOMPARE(history.statistics()->watchedMs, 0);
        const auto today = QDate::currentDate();
        const auto week = history.statistics(today.addDays(-1), today);
        QCOMPARE(week->estimatedMs, 24 * kMinute);
        QCOMPARE(week->works.first().estimatedMs, 24 * kMinute);
        for (const auto& day : week->days) {
            QCOMPARE(day.watchedMs, 0); // only what was played
        }
        lasts(kSlug, 5, 12 * kMinute);
        lasts(kSlug, 6, 13 * kMinute);
        lasts(kSlug, 7, 50 * kMinute);
        QCOMPARE(estimated(), 13 * kMinute);
        lasts(kSlug, 1, 11 * kMinute); // its own
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        QCOMPARE(estimated(), 11 * kMinute);
        QVERIFY(library_->markEpisodes(kSlug, {1}, false));

        film(QStringLiteral("one"));
        QVERIFY(library_->markEpisodes(QStringLiteral("one"), {1}, true));
        QCOMPARE(estimated(), 90 * kMinute);
        film(QStringLiteral("two"));
        lasts(QStringLiteral("two"), 1, 110 * kMinute);
        QCOMPARE(estimated(), 110 * kMinute);
        // Played, there is nothing to estimate.
        view(QStringLiteral("one"), 1, QStringLiteral("player"), at(2026, 3, 1), 100 * kMinute,
             true);
        QCOMPARE(estimated(), 0);
        QCOMPARE(history.statistics()->watchedMs, 100 * kMinute);
    }

    // The statistics ask several things: an episode marked between two of them is in all of the
    // answers or in none.
    void aReadIsOfOneMoment() {
        QTemporaryDir folder;
        auto opened = storage::Database::open(folder.filePath(QStringLiteral("library.sqlite3")));
        QVERIFY(opened);
        library_.reset();
        database_ = std::move(*opened);
        library_ = std::make_unique<LibraryRepository>(*database_);
        add(kSlug, 12);
        view(kSlug, 1, QStringLiteral("player"), at(2026, 3, 1), kEpisode, true);
        QVERIFY(library_->setWatchState(kSlug, 1, WatchState::Watched));
        QSemaphore asked;
        QSemaphore written;
        std::optional<Stored<std::pair<int, int>>> answer;
        library_->history().ask<std::pair<int, int>>(
            this,
            [&](const History& history) -> Stored<std::pair<int, int>> {
                const int before = history.statistics()->episodes;
                asked.release();
                written.acquire();
                return std::pair(before, history.statistics()->episodes);
            },
            [&](const Stored<std::pair<int, int>>& pair) { answer = pair; });
        asked.acquire();
        const bool marked = library_->markEpisodes(kSlug, {2}, true).has_value();
        written.release();
        QTRY_VERIFY(answer.has_value());
        QVERIFY(marked);
        QCOMPARE(answer->value(), std::pair(1, 1));
        QCOMPARE(library_->history().statistics()->episodes, 2);
    }

    // Days are the person's: the night the clocks change, and another time zone.
    void daysFollowTheLocalClock() {
#ifdef Q_OS_WIN
        QSKIP("the time zone of a Windows process cannot be changed");
#else
        const auto former = qgetenv("TZ");
        const auto restore = qScopeGuard([&former] {
            former.isNull() ? qunsetenv("TZ") : qputenv("TZ", former);
            tzset();
        });
        const auto zone = [](const char* name) {
            qputenv("TZ", name);
            tzset();
        };
        zone("Europe/Madrid");
        // 29 March 2026, 2:00 becomes 3:00: the day has 23 hours. An episode over the change
        // lasts what it lasts.
        const auto start = QDateTime(QDate(2026, 3, 29), QTime(1, 50)).toMSecsSinceEpoch();
        FakePlayer player(*library_, start);
        player.play(kEpisode);
        player.close();
        QVERIFY(qAbs(only("watched_ms") - kEpisode) <= 1000);
        view(kSlug, 2, QStringLiteral("player"), start + 22 * 60 * kMinute, kEpisode, true);
        QCOMPARE(library_->history().page({}, {}, 50)->lines.first().day, QDate(2026, 3, 30));
        const auto day = library_->history().statistics(QDate(2026, 3, 29), QDate(2026, 3, 29));
        QCOMPARE(day->days.size(), 1);
        // In Havana, the same instants are of the day before.
        zone("America/Havana");
        QCOMPARE(library_->history().page({}, {}, 50)->lines.last().day, QDate(2026, 3, 28));
        QCOMPARE(viewings().size(), 2);
#endif
    }

    // Three years of a thousand anime, and how long each thing takes. Pages and playbacks are
    // answered on the GUI thread; statistics, off it (History::ask).
    void twentyThousandViewingsAreQuick() {
        QVERIFY(database_->transaction([this]() -> Stored<void> {
            for (int work = 0; work < 1000; ++work) {
                const auto slug = QStringLiteral("work-%1").arg(work);
                AnimeRecord anime;
                anime.slug = slug;
                anime.title = QStringLiteral("Work %1").arg(work);
                anime.genres = QStringLiteral("Aventura, Comedia, Drama, Fantasía");
                anime.status = api::AnimeStatus::Finished;
                anime.episodeCount = 20;
                if (auto saved = library_->saveSnapshot(anime); !saved) {
                    return saved;
                }
                if (auto kept = library_->setInLibrary(slug, true); !kept) {
                    return kept;
                }
            }
            if (auto episodes = database_->run(QStringLiteral(R"sql(
WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < 19999)
INSERT INTO episode (slug, number, known_at, state, state_at)
    SELECT 'work-' || (i / 20), i % 20 + 1, 0, 2, 0 FROM n)sql"));
                !episodes) {
                return std::unexpected(episodes.error());
            }
            // A viewing every 80 minutes until now.
            auto viewings = database_->run(QStringLiteral(R"sql(
WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < 19999)
INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, finished)
    SELECT 'work-' || (i / 20), i % 20 + 1, 'player', ? - (20000 - i) * 4800000 - 1440000,
           ? - (20000 - i) * 4800000, 1440000, 1 FROM n)sql"),
                                           {storage::nowMs(), storage::nowMs()});
            if (!viewings) {
                return std::unexpected(viewings.error());
            }
            return {};
        }));
        const auto& history = library_->history();
        const auto today = QDate::currentDate();
        const auto next = history.page({}, {}, 5000)->next;
        QVERIFY(next);
        const std::array<std::pair<const char*, std::function<bool()>>, 9> questions{
            {{"first page", [&] { return history.page({}, {}, 50).has_value(); }},
             {"a page far back", [&] { return history.page({}, next, 50).has_value(); }},
             {"an anime's page",
              [&] { return history.page(QStringLiteral("work-7"), {}, 50).has_value(); }},
             {"week", [&] { return history.statistics(today.addDays(-6), today).has_value(); }},
             {"the week before",
              [&] { return history.totals(today.addDays(-13), today.addDays(-7)).has_value(); }},
             {"year", [&] { return history.statistics(today.addDays(-364), today).has_value(); }},
             {"all", [&] { return history.statistics()->episodes == 20'000; }},
             {"days", [&] { return history.playedDays()->size() > 1000; }},
             {"playback", [&] {
                  return library_
                      ->recordPlayback(
                          {.slug = kSlug, .number = 1, .positionMs = 0, .closed = true})
                      .has_value();
              }}}};
        for (const auto& [name, ask] : questions) {
            qint64 best = std::numeric_limits<qint64>::max();
            for (int round = 0; round < 5; ++round) {
                QElapsedTimer timer;
                timer.start();
                QVERIFY2(ask(), name);
                best = std::min(best, timer.nsecsElapsed());
            }
            qInfo("%s: %.1f ms", name, static_cast<double>(best) / 1e6);
        }
        qint64 cleared = std::numeric_limits<qint64>::max();
        qint64 undone = cleared;
        for (int round = 0; round < 5; ++round) {
            QElapsedTimer timer;
            timer.start();
            const auto removal = clear();
            cleared = std::min(cleared, timer.nsecsElapsed());
            QVERIFY(removal);
            QVERIFY(history.page({}, {}, 50)->lines.isEmpty());
            timer.restart();
            QVERIFY(undo(*removal));
            undone = std::min(undone, timer.nsecsElapsed());
        }
        QVERIFY(history.statistics()->episodes == 20'000);
        qInfo("clear: %.1f ms, undo: %.1f ms", static_cast<double>(cleared) / 1e6,
              static_cast<double>(undone) / 1e6);
    }
};

QTEST_GUILESS_MAIN(HistoryTest)
#include "history_test.moc"
