#include "library/history.h"
#include "library/library_repository.h"

#include <QElapsedTimer>
#include <QScopeGuard>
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
        QVERIFY(library_->history().clear());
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
        player.play(kMinute);
        player.pause(30 * kMinute);
        player.seek(10 * kMinute); // as far as the pause was long, or not
        player.pause(4 * kMinute);
        player.seek(14 * kMinute);
        player.pause(8 * kMinute);
        player.close();
        QCOMPARE(only("watched_ms"), kMinute - 40); // from the first report on
        // It ended when it last played, not when the player closed.
        QCOMPARE(only("ended_at"), at(2026, 3, 1) + kMinute);
    }

    void sleepIsNotTime() {
        for (const bool steady_goes_on : {true, false}) {
            QVERIFY(library_->history().clear());
            FakePlayer player(*library_, at(2026, 3, 1, 22, 0));
            player.play(10 * kMinute);
            player.sleep(8 * 60 * kMinute, steady_goes_on);
            player.play(kMinute);
            player.close();
            QCOMPARE(viewings().size(), 1);
            QVERIFY(qAbs(only("watched_ms") - 11 * kMinute) <= 1000);
        }
    }

    // Closed at once, there is one all the same, and it says how little it was.
    void closedAtOnceLeavesOne() {
        FakePlayer player(*library_, at(2026, 3, 1));
        player.seek(0);
        player.close();
        QCOMPARE(viewings(), QStringList{QStringLiteral("1 player 0")});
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
        player.play(kMinute);
        const auto removal = library_->history().clear();
        QVERIFY(removal);
        player.play(kMinute);
        QCOMPARE(viewings().size(), 0);
        // Undone, it is there and goes on.
        QVERIFY(library_->history().undo(*removal));
        player.play(kMinute);
        player.close();
        QCOMPARE(viewings().size(), 1);
        QVERIFY(only("watched_ms") > 2 * kMinute);
    }

    // Marks by hand and the player, on the same episodes.
    void marksAndPlaybacksDoNotRepeat() {
        // Marked while it plays: the player says it better.
        FakePlayer player(*library_, at(2026, 3, 1));
        QVERIFY(database_->run(QStringLiteral("UPDATE viewing SET started_at = 0")));
        player.play(kMinute);
        QVERIFY(library_->markEpisodes(kSlug, {1}, true));
        // The mark is of now; the playback of that day.
        QVERIFY(database_->run(QStringLiteral("UPDATE viewing SET ended_at = ? WHERE source = "
                                              "'marked'"),
                               {player.wall()}));
        QCOMPARE(viewings().size(), 2);
        player.play(kEpisode - kMinute);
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

    void aMarkUndoneLeavesEverythingAsItWas() {
        view(kSlug, 1, QStringLiteral("imported"), at(2026, 1, 5), kEpisode, true);
        QVERIFY(database_->run(
            QStringLiteral("UPDATE episode SET state = 2, state_at = ? WHERE number = 1"),
            {at(2026, 1, 5)}));
        QVERIFY(library_->markEpisodes(kSlug, {2, 3}, true));
        QVERIFY(library_->setWatchState(kSlug, 4, WatchState::Watching, 5 * kMinute, kEpisode));
        const auto everything = [this] {
            QStringList rows;
            for (const auto* table : {"viewing", "episode"}) {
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
        QList<double> all;
        for (int number = 1; number <= 12; ++number) {
            all.append(number);
        }
        const std::array<std::function<bool()>, 4> marks{
            [&] { return library_->setAllUnwatched(kSlug).has_value(); },
            [&] { return library_->setWatchedThrough(kSlug, 12).has_value(); },
            [&] { return library_->markEpisodes(kSlug, {1, 3, 5}, false).has_value(); },
            [&] { return library_->markEpisodes(kSlug, {4, 5, 6}, true).has_value(); }};
        for (const auto& mark : marks) {
            const auto backup = library_->backUpWatch(kSlug, all);
            QVERIFY(backup);
            QVERIFY(mark());
            QVERIFY(everything() != before);
            QVERIFY(library_->restoreWatch(*backup));
            QCOMPARE(everything(), before);
        }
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
        QVERIFY(library_->history().clear());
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
        const auto all = library_->history().clear();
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

        QVERIFY(library_->history().undo(*all));
        QCOMPARE(viewings().size(), before.size() - 1);
        QVERIFY(library_->history().undo(*one));
        QCOMPARE(viewings().size(), before.size());
        QVERIFY(library_->history().undo(*one)); // twice brings nothing twice
        QCOMPARE(viewings().size(), before.size());

        // An episode marked as not watched meanwhile does not get its mark back.
        const auto again = library_->history().clear();
        QVERIFY(library_->markEpisodes(kSlug, {2}, false));
        QVERIFY(library_->history().undo(*again));
        QCOMPARE(viewings().size(), before.size() - 1);

        // Out of the library, there is nothing left of it, nor to bring back.
        const auto last = library_->history().clear();
        QVERIFY(library_->history().undo(*last));
        const auto gone =
            library_->history().remove(library_->history().page({}, {}, 50)->lines.first().ids);
        QVERIFY(library_->removePersonalRecord(kSlug));
        QCOMPARE(viewings().size(), 0);
        QVERIFY(library_->history().undo(*gone));
        QCOMPARE(viewings().size(), 0);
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
        const std::array<std::pair<const char*, std::function<bool()>>, 8> questions{
            {{"first page", [&] { return history.page({}, {}, 50).has_value(); }},
             {"a page far back", [&] { return history.page({}, next, 50).has_value(); }},
             {"an anime's page",
              [&] { return history.page(QStringLiteral("work-7"), {}, 50).has_value(); }},
             {"week", [&] { return history.statistics(today.addDays(-6), today).has_value(); }},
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
            const auto removal = library_->history().clear();
            cleared = std::min(cleared, timer.nsecsElapsed());
            QVERIFY(removal);
            QVERIFY(history.page({}, {}, 50)->lines.isEmpty());
            timer.restart();
            QVERIFY(library_->history().undo(*removal));
            undone = std::min(undone, timer.nsecsElapsed());
        }
        QVERIFY(history.statistics()->episodes == 20'000);
        qInfo("clear: %.1f ms, undo: %.1f ms", static_cast<double>(cleared) / 1e6,
              static_cast<double>(undone) / 1e6);
    }
};

QTEST_GUILESS_MAIN(HistoryTest)
#include "history_test.moc"
