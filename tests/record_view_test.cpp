#include "app/display.h"
#include "app/history_view.h"
#include "app/stats_view.h"

#include "library/library_service.h"

#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <utility>

using namespace animehub;
using app::HistoryView;
using app::StatsView;
using app::YearView;

namespace {

constexpr qint64 kMinute = 60'000;
constexpr qint64 kEpisode = 24 * kMinute;

qint64 at(const QDate& day, int hour = 21, int minute = 30) {
    return QDateTime(day, QTime(hour, minute)).toMSecsSinceEpoch();
}

QVariantMap named(const QVariantList& list, const QString& key) {
    for (const auto& item : list) {
        if (item.toMap().value(QStringLiteral("key")).toString() == key) {
            return item.toMap();
        }
    }
    return {};
}

QStringList keys(const QVariantList& list) {
    QStringList keys;
    for (const auto& item : list) {
        keys.append(item.toMap().value(QStringLiteral("key")).toString());
    }
    return keys;
}

// A library in a file, as the app's, and what the three pages are made of.
struct Fixture {
    QTemporaryDir root;
    std::unique_ptr<storage::Database> database;
    std::unique_ptr<library::LibraryRepository> repository;
    QNetworkAccessManager network;
    std::unique_ptr<api::ApiClient> api;
    std::unique_ptr<library::LibraryService> service;

    bool open(bool in_memory = false) {
        auto opened =
            storage::Database::open(in_memory ? QStringLiteral(":memory:")
                                              : root.filePath(QStringLiteral("library.sqlite3")));
        if (!opened) {
            return false;
        }
        database = std::move(*opened);
        repository = std::make_unique<library::LibraryRepository>(*database);
        api = std::make_unique<api::ApiClient>(
            network, api::ApiClient::Options{.baseUrl = QUrl(QStringLiteral("http://127.0.0.1:1/")),
                                             .cacheDirectory = root.path()});
        service = std::make_unique<library::LibraryService>(*repository, *api);
        return true;
    }

    void add(const QString& title, int episodes, const QString& genres = {},
             const QString& category = QStringLiteral("TV Anime")) {
        library::AnimeRecord anime;
        anime.slug = title.toLower();
        anime.title = title;
        anime.genres = genres;
        anime.category = category;
        anime.status = api::AnimeStatus::Finished;
        anime.episodeCount = episodes;
        anime.posterUrl = QUrl(QStringLiteral("https://cdn.example/%1.png").arg(anime.slug));
        QVERIFY(repository->saveSnapshot(anime));
        QVERIFY(repository->setInLibrary(anime.slug, true));
        QList<api::Episode> list;
        for (int number = 1; number <= episodes; ++number) {
            api::Episode episode;
            episode.number = number;
            list.append(episode);
        }
        QVERIFY(repository->syncEpisodes(anime.slug, list, false));
    }

    void play(const QString& slug, double number, qint64 ended, qint64 watched = kEpisode,
              bool finished = true) {
        QVERIFY(database->run(
            QStringLiteral("INSERT INTO viewing (slug, number, source, started_at, ended_at, "
                           "watched_ms, finished) VALUES (?, ?, 'player', ?, ?, ?, ?)"),
            {slug, number, ended - watched, ended, watched, finished ? 1 : 0}));
        if (finished) {
            QVERIFY(repository->setWatchState(slug, number, library::WatchState::Watched));
        }
    }
};

// "Hoy | Frieren | Episodio 3 | 24 min | 21:30"
QStringList linesOf(const HistoryView& view) {
    QStringList lines;
    for (int row = 0; row < view.rowCount(); ++row) {
        const auto index = view.index(row);
        QStringList parts;
        for (const auto role : {HistoryView::DayRole, HistoryView::TitleRole, HistoryView::TextRole,
                                HistoryView::DetailRole, HistoryView::TimeRole}) {
            parts.append(view.data(index, role).toString());
        }
        lines.append(parts.join(QStringLiteral(" | ")));
    }
    return lines;
}

} // namespace

class RecordViewTest final : public QObject {
    Q_OBJECT

private slots:
    void theHistoryReadsAsWhatWasDone() {
        Fixture f;
        QVERIFY(f.open());
        HistoryView view(*f.service);
        QVERIFY(!view.empty()); // not read yet
        view.setActive(true);
        QVERIFY(view.empty());

        f.add(QStringLiteral("Frieren"), 28);
        f.add(QStringLiteral("Perfect Blue"), 1, {}, QStringLiteral("Película"));
        // Today's at its very start, an hour later where the clocks change at midnight: whatever
        // the hour, what is marked now comes later.
        const auto today = QDate::currentDate();
        const auto start = today.startOfDay();
        const auto first = start.time().toString(QStringLiteral("HH:mm"));
        f.play(QStringLiteral("frieren"), 1, at(today.addDays(-400)));
        f.play(QStringLiteral("frieren"), 3, at(today.addDays(-1)));
        f.play(QStringLiteral("frieren"), 4, at(today.addDays(-1), 22, 0), 8 * kMinute, false);
        f.play(QStringLiteral("perfect blue"), 1, start.toMSecsSinceEpoch(), 81 * kMinute);
        f.play(QStringLiteral("frieren"), 5, start.toMSecsSinceEpoch(), 9'000, false);
        // Not one by one: what is on view is read again once.
        QSignalSpy counts(&view, &HistoryView::countChanged);
        f.service->announce(QStringLiteral("frieren"));
        f.service->announce(QStringLiteral("perfect blue"));
        QTRY_COMPARE(view.rowCount(), 5);
        QCOMPARE(counts.size(), 1);
        const auto lines = linesOf(view);
        QCOMPARE(lines[0],
                 QStringLiteral("Hoy | Frieren | Episodio 5 | Menos de 1 min · sin terminar | ") +
                     first);
        QCOMPARE(lines[1], QStringLiteral("Hoy | Perfect Blue | Película | 1 h 21 min | ") + first);
        QCOMPARE(lines[2],
                 QStringLiteral("Ayer | Frieren | Episodio 4 | 8 min · sin terminar | 22:00"));
        QCOMPARE(lines[3], QStringLiteral("Ayer | Frieren | Episodio 3 | 24 min | 21:30"));
        QVERIFY2(lines[4].contains(QString::number(today.addDays(-400).year())),
                 qPrintable(lines[4]));

        QVERIFY(f.service->markWatchedThrough(QStringLiteral("frieren"), 12));
        QTRY_COMPARE(view.rowCount(), 6);
        QVERIFY(view.data(view.index(0), HistoryView::MarkedRole).toBool());
        QCOMPARE(view.data(view.index(0), HistoryView::TextRole).toString(),
                 QStringLiteral("10 episodios marcados como vistos"));
        QCOMPARE(view.data(view.index(0), HistoryView::DetailRole).toString(), QString());
        QVERIFY(f.service->markWatched(QStringLiteral("frieren"), 20));
        QTRY_VERIFY(view.data(view.index(0), HistoryView::TextRole)
                        .toString()
                        .startsWith(QStringLiteral("11 episodios"))); // a moment later: one line
    }

    void removingAsksNothingAndComesBack() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 28);
        const auto today = QDate::currentDate();
        for (int number = 1; number <= 5; ++number) {
            f.play(QStringLiteral("frieren"), number, at(today.addDays(-number)));
        }
        HistoryView view(*f.service);
        view.setActive(true);
        HistoryView page(*f.service); // the anime's own
        page.setSlug(QStringLiteral("frieren"));
        page.setActive(true);
        QCOMPARE(page.summary(), QStringLiteral("2 h · última vez: ayer"));
        const auto before = linesOf(view);
        QSignalSpy undoable(&view, &HistoryView::undoable);
        QSignalSpy removed(&view, &HistoryView::rowsRemoved);
        QSignalSpy reset(&view, &HistoryView::modelReset);
        view.remove(1);
        QCOMPARE(undoable.size(), 1);
        QCOMPARE(removed.size(), 1);
        QCOMPARE(removed.first().at(1).toInt(), 1);
        QCOMPARE(linesOf(view), before.first(1) + before.mid(2));
        QTRY_COMPARE(page.rowCount(), 4);
        view.undo();
        QTRY_COMPARE(linesOf(view), before);
        view.clear();
        QTRY_VERIFY(view.empty());
        QTRY_VERIFY(page.empty());
        QCOMPARE(page.summary(), QString());
        view.undo();
        QTRY_COMPARE(linesOf(view), before);
        QTRY_COMPARE(page.rowCount(), 5);
        QCOMPARE(reset.size(), 0);
        QCOMPARE((*f.repository->entry(QStringLiteral("frieren")))->watchedEpisodes, 5);
        view.remove(-1);
        view.remove(99);
        view.undo(); // nothing to undo
        QCOMPARE(view.rowCount(), 5);
        // Nor what was removed before, while all of it goes.
        const QSignalSpy declined(&view, &HistoryView::undoDeclined);
        view.remove(1);
        view.clear();
        view.undo();
        QCOMPARE(declined.size(), 1);
        QTRY_VERIFY(view.empty());
        QTRY_COMPARE(undoable.last().first().toString(), QStringLiteral("Historial borrado"));
        view.undo();
        QTRY_COMPARE(view.rowCount(), 4);
        QCOMPARE(declined.size(), 1);
    }

    // What «Deshacer» brings back is said by its row, wherever it is by then; End reads it all.
    void theLineThatComesBackAndTheLastOne() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 200);
        const auto today = QDate::currentDate();
        for (int number = 1; number <= 150; ++number) {
            f.play(QStringLiteral("frieren"), number, at(today.addDays(-number)));
        }
        HistoryView view(*f.service);
        view.setActive(true);
        QSignalSpy restored(&view, &HistoryView::lineRestored);
        view.remove(4);
        f.play(QStringLiteral("frieren"), 151, at(today, 0, 1)); // another, above it
        view.undo();
        QTRY_COMPARE(restored.size(), 1);
        QCOMPARE(restored.takeFirst().first().toInt(), 5);
        QCOMPARE(view.data(view.index(5), HistoryView::EpisodeRole).toDouble(), 5.0);
        view.clear();
        QTRY_VERIFY(view.empty());
        view.undo();
        QTRY_COMPARE(restored.size(), 1);
        QCOMPARE(restored.first().first().toInt(), 0);

        QSignalSpy whole(&view, &HistoryView::wholeRead);
        QVERIFY(view.canFetchMore({}));
        view.readWhole();
        QTRY_COMPARE(whole.size(), 1);
        QCOMPARE(view.rowCount(), 151);
        QCOMPARE(view.data(view.index(150), HistoryView::EpisodeRole).toDouble(), 150.0);
        view.readWhole(); // it is there
        QCOMPARE(whole.size(), 2);
        // Closed before it is read, nobody waits for it any more.
        HistoryView closed(*f.service);
        closed.setActive(true);
        QSignalSpy late(&closed, &HistoryView::wholeRead);
        closed.readWhole();
        closed.setActive(false);
        QTest::qWait(150);
        QCOMPARE(late.size(), 0);
        QCOMPARE(restored.size(), 1);
    }

    // The oldest line, alone in its day, comes back past the end of what was left on view: with
    // everything read, and again with years of it and another line removed before.
    void theLastLineComesBackToItsPlace_data() {
        QTest::addColumn<int>("days");
        QTest::addColumn<int>("removals");
        QTest::newRow("a year") << 329 << 1;
        QTest::newRow("twenty thousand") << 20'000 << 2;
    }
    void theLastLineComesBackToItsPlace() {
        QFETCH(const int, days);
        QFETCH(const int, removals);
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 1);
        constexpr qint64 kDay = 24LL * 3600 * 1000;
        const auto now = at(QDate::currentDate(), 0, 1);
        QVERIFY(f.database->run(QStringLiteral(R"sql(
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ?)
INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, finished)
    SELECT 'frieren', 1, 'player', ? - i * ? - 1440000, ? - i * ?, 1440000, 1 FROM n)sql"),
                                {days, now, kDay, now, kDay}));
        HistoryView view(*f.service);
        view.setActive(true);
        QSignalSpy whole(&view, &HistoryView::wholeRead);
        view.readWhole();
        QTRY_COMPARE_WITH_TIMEOUT(whole.size(), 1, 60'000);
        QCOMPARE(view.rowCount(), days);

        QSignalSpy restored(&view, &HistoryView::lineRestored);
        for (int removal = 0; removal < removals; ++removal) {
            view.remove(view.rowCount() - 1);
        }
        QCOMPARE(view.rowCount(), days - removals);
        view.undo();
        QTRY_COMPARE_WITH_TIMEOUT(restored.size(), 1, 60'000);
        QCOMPARE(view.rowCount(), days - removals + 1);
        QCOMPARE(restored.first().first().toInt(), view.rowCount() - 1);
        QVERIFY(!view.canFetchMore({}));
    }

    // A list asks for more as soon as rows leave or come, while they still do.
    void aListThatAsksMeanwhile() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 200);
        const auto today = QDate::currentDate();
        for (int number = 1; number <= 150; ++number) {
            f.play(QStringLiteral("frieren"), number, at(today.addDays(-number)));
        }
        HistoryView view(*f.service);
        const auto ask = [&view] {
            if (view.canFetchMore({})) {
                view.fetchMore({});
            }
        };
        connect(&view, &HistoryView::rowsRemoved, &view, ask);
        connect(&view, &HistoryView::rowsInserted, &view, [&, asked = false]() mutable {
            if (!std::exchange(asked, true)) {
                ask();
                asked = false;
            }
        });
        view.setActive(true);
        const auto coherent = [&view, today] {
            for (int row = 0; row < view.rowCount(); ++row) {
                const auto number = view.data(view.index(row), HistoryView::EpisodeRole).toDouble();
                const auto day = view.data(view.index(row), HistoryView::DayRole).toString();
                if (number != row + 1 ||
                    day != app::display::pastDay(today.addDays(-(row + 1)), today)) {
                    return false;
                }
            }
            return view.rowCount() >= 50;
        };
        QVERIFY(coherent());
        // The newest leaves behind the view's back, and comes back with others.
        QVERIFY(f.database->run(QStringLiteral("UPDATE viewing SET ended_at = ended_at - 1 WHERE "
                                               "number > 5")));
        QVERIFY(f.database->run(
            QStringLiteral("CREATE TEMP TABLE kept AS SELECT * FROM viewing WHERE number <= 3")));
        QVERIFY(f.database->run(QStringLiteral("DELETE FROM viewing WHERE number <= 3")));
        f.service->announce(QStringLiteral("frieren"));
        QTRY_COMPARE(view.data(view.index(0), HistoryView::EpisodeRole).toDouble(), 4.0);
        QVERIFY(f.database->run(QStringLiteral("INSERT INTO viewing SELECT * FROM kept")));
        f.service->announce(QStringLiteral("frieren"));
        QTRY_COMPARE(view.data(view.index(0), HistoryView::EpisodeRole).toDouble(), 1.0);
        QVERIFY(coherent());
        while (view.canFetchMore({})) {
            view.fetchMore({});
        }
        QCOMPARE(view.rowCount(), 150);
        QVERIFY(coherent());
    }

    // Twenty thousand lines: what takes long does not stop the window. It says the longest it was
    // stopped.
    void yearsOfHistoryDoNotStopTheWindow() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 1);
        QVERIFY(f.database->run(QStringLiteral(R"sql(
WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < 19999)
INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, finished)
    SELECT 'frieren', 1, 'player', ? - i * 4800000 - 1440000, ? - i * 4800000, 1440000, 1
    FROM n)sql"),
                                {storage::nowMs(), storage::nowMs()}));
        HistoryView view(*f.service);
        view.setActive(true);
        while (view.canFetchMore({})) {
            view.fetchMore({});
        }
        QCOMPARE(view.rowCount(), 20'000);
        QElapsedTimer clock;
        QTimer beat;
        qint64 last = 0;
        qint64 longest = 0;
        connect(&beat, &QTimer::timeout, this, [&] {
            const auto now = clock.nsecsElapsed();
            longest = std::max(longest, now - std::exchange(last, now));
        });
        const auto stopped = [&](const char* what, const auto& act, const auto& done) {
            const auto statements = f.database->statementCount();
            clock.start();
            last = longest = 0;
            beat.start(0);
            act();
            QTRY_VERIFY2_WITH_TIMEOUT(done(), what, 60'000);
            QTest::qWait(150);
            beat.stop();
            qInfo("%s: %.1f ms", what, static_cast<double>(longest) / 1e6);
            QVERIFY2(f.database->statementCount() - statements <= 2, what);
        };
        QSignalSpy changed(&view, &HistoryView::dataChanged);
        QVERIFY(f.database->run(QStringLiteral("UPDATE viewing SET watched_ms = 60000 WHERE id "
                                               "= 1")));
        stopped(
            "read again", [&] { f.service->announce(QStringLiteral("frieren")); },
            [&] { return changed.size() == 1; });
        stopped("clear", [&] { view.clear(); }, [&] { return view.empty(); });
        stopped("undo", [&] { view.undo(); }, [&] { return view.rowCount() >= 50; });
    }

    // Opened for a few seconds, an episode is neither a line nor the last time.
    void openedByMistakeIsNotHistory() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 28);
        f.play(QStringLiteral("frieren"), 1, at(QDate::currentDate().addDays(-1)),
               2 * 60 * kMinute);
        HistoryView page(*f.service);
        page.setSlug(QStringLiteral("frieren"));
        page.setActive(true);
        QVERIFY(f.repository->recordPlayback(
            {.slug = QStringLiteral("frieren"), .number = 2, .positionMs = 0}));
        QVERIFY(f.repository->recordPlayback(
            {.slug = QStringLiteral("frieren"), .number = 2, .positionMs = 3000, .closed = true}));
        f.service->announce(QStringLiteral("frieren"));
        QTest::qWait(300);
        QCOMPARE(page.rowCount(), 1);
        QCOMPARE(page.summary(), QStringLiteral("2 h · última vez: ayer"));
    }

    void moreIsReadAsItScrolls() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 200);
        const auto today = QDate::currentDate();
        for (int number = 1; number <= 120; ++number) {
            f.play(QStringLiteral("frieren"), number,
                   at(today.addDays(-(number / 2) - 1), number % 2 == 0 ? 20 : 12));
        }
        HistoryView view(*f.service);
        view.setActive(true);
        QVERIFY(view.rowCount() >= 50 && view.rowCount() < 60);
        while (view.canFetchMore({})) {
            view.fetchMore({});
        }
        QCOMPARE(view.rowCount(), 120);
        // A change keeps what was read.
        f.play(QStringLiteral("frieren"), 150, at(today, 0, 1));
        f.service->announce(QStringLiteral("frieren"));
        QTRY_COMPARE(view.data(view.index(0), HistoryView::EpisodeRole).toDouble(), 150.0);
        QVERIFY(view.rowCount() >= 120);
        // Closed, nothing is read.
        view.setActive(false);
        const auto statements = f.database->statementCount();
        f.service->announce(QStringLiteral("frieren"));
        QTest::qWait(150);
        QCOMPARE(f.database->statementCount(), statements);
    }

    // The day is looked at only while its page is on view and someone can see it.
    void theDayIsWatchedOnlyInSight() {
        Fixture f;
        QVERIFY(f.open());
        HistoryView view(*f.service);
        auto& day = view.day();
        day.setWindowShown(false);
        view.setActive(true);
        QVERIFY(!day.watching());
        day.setWindowShown(true);
        QVERIFY(day.watching());
        day.setWindowShown(false);
        QVERIFY(!day.watching());
        view.setActive(false);
        day.setWindowShown(true);
        QVERIFY(!day.watching());
    }

    // Returning to the window on another day updates "Hoy" to "Ayer" at once, without waiting for
    // the 30-second timer. The code is the same everywhere; only here can a test change the day.
    void theDayUpdatesOnReturn() {
#ifndef Q_OS_UNIX
        QSKIP("the day moves with TZ");
#else
        const auto saved_tz = qgetenv("TZ");
        const auto restore = qScopeGuard([&saved_tz] {
            saved_tz.isNull() ? qunsetenv("TZ") : qputenv("TZ", saved_tz);
            tzset();
        });
        const auto set_zone = [](int offset_hours) {
            // POSIX TZ reverses the sign: UTC+2 is "XXX-2", UTC-2 is "XXX+2".
            const QByteArray spec = "XXX" + QByteArray(offset_hours >= 0 ? "-" : "+") +
                                    QByteArray::number(std::abs(offset_hours));
            qputenv("TZ", spec);
            tzset();
        };
        // Pick two zones two hours apart whose local hours are 22:xx and 00:xx of the next day,
        // so both sit at least an hour away from midnight at any time of day.
        const int utc_hour = QDateTime::currentDateTimeUtc().time().hour();
        const int before_offset = utc_hour <= 10 ? -2 - utc_hour : 22 - utc_hour;
        const int after_offset = before_offset + 2;
        set_zone(before_offset);
        const auto advance_day = [&] { set_zone(after_offset); };
        const auto step_back = [&] { set_zone(before_offset); };

        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 12);
        // At noon: still the same day once the zone moves two hours.
        f.play(QStringLiteral("frieren"), 1, at(QDate::currentDate(), 12, 0));

        HistoryView view(*f.service);
        view.setActive(true);
        QCOMPARE(view.rowCount(), 1);
        QCOMPARE(view.data(view.index(0), HistoryView::DayRole).toString(), QStringLiteral("Hoy"));

        QSignalSpy day_changed(&view.day(), &app::DayWatch::changed);
        QSignalSpy data_changed(&view, &QAbstractItemModel::dataChanged);
        view.day().setWindowShown(false);
        advance_day();
        QCOMPARE(day_changed.size(), 0);
        QCOMPARE(view.data(view.index(0), HistoryView::DayRole).toString(), QStringLiteral("Hoy"));

        // Showing the window updates what the person reads right away.
        view.day().setWindowShown(true);
        QCOMPARE(view.data(view.index(0), HistoryView::DayRole).toString(), QStringLiteral("Ayer"));
        QVERIFY(!data_changed.isEmpty());
        QCOMPARE(day_changed.size(), 1);

        // While the page itself is not on view, returning to the window announces nothing.
        view.setActive(false);
        view.day().setWindowShown(false);
        step_back();
        view.day().setWindowShown(true);
        QCOMPARE(day_changed.size(), 1);
#endif
    }

    void statisticsOfEachPeriod() {
        Fixture f;
        QVERIFY(f.open());
        StatsView stats(*f.service);
        const auto shown = [&stats] { return !stats.loading(); };
        stats.setActive(true);
        QVERIFY(stats.loading()); // off this thread
        QTRY_VERIFY(shown());
        QVERIFY(stats.empty() && stats.periodEmpty());
        QVERIFY(!stats.hasPrevious() && !stats.hasNext());
        QCOMPARE(stats.periodText(), QStringLiteral("Esta semana"));

        f.add(QStringLiteral("Frieren"), 4, QStringLiteral("Drama, Aventura"));
        f.add(QStringLiteral("Bocchi"), 12, QStringLiteral("Comedia"));
        const auto today = QDate::currentDate();
        for (int number = 1; number <= 4; ++number) {
            f.play(QStringLiteral("frieren"), number, at(today.addDays(number - 4), 0, 30));
        }
        f.play(QStringLiteral("bocchi"), 1, at(today.addYears(-3), 12));
        QVERIFY(f.repository->setWatchState(QStringLiteral("bocchi"), 2,
                                            library::WatchState::Watched)); // no date
        f.service->announce(QStringLiteral("frieren"));
        QTRY_VERIFY(!stats.empty() && shown());
        stats.setPeriod(StatsView::Period::All);
        QTRY_VERIFY(shown());
        QCOMPARE(stats.periodText(), QStringLiteral("Todo"));
        QCOMPARE(keys(stats.figures()),
                 (QStringList{QStringLiteral("time"), QStringLiteral("episodes"),
                              QStringLiteral("finished"), QStringLiteral("streak")}));
        const auto figure = [&stats](const char* key, const char* what) {
            return named(stats.figures(), QString::fromLatin1(key))
                .value(QString::fromLatin1(what))
                .toString();
        };
        // Four and one played; one more nobody timed, and it says so.
        QCOMPARE(figure("time", "value"), QStringLiteral("≈ 2 h 24 min"));
        QCOMPARE(stats.works().first().toMap().value(QStringLiteral("timeText")).toString(),
                 QStringLiteral("1 h 36 min"));
        QCOMPARE(stats.works().last().toMap().value(QStringLiteral("timeText")).toString(),
                 QStringLiteral("≈ 48 min"));
        QCOMPARE(stats.genres().last().toMap().value(QStringLiteral("timeText")).toString(),
                 QStringLiteral("48 min")); // the total says what is an estimate
        QCOMPARE(figure("episodes", "value"), QStringLiteral("6"));
        QCOMPARE(figure("episodes", "detail"), QStringLiteral("1 sin fecha"));
        QCOMPARE(figure("finished", "value"), QStringLiteral("1"));
        QCOMPARE(figure("streak", "value"), QStringLiteral("4 días"));
        QCOMPARE(stats.barsCaption(), QStringLiteral("Por año")); // more than two years
        QCOMPARE(stats.bars().size(), today.year() - today.addYears(-3).year() + 1);
        QCOMPARE(stats.works().first().toMap().value(QStringLiteral("title")).toString(),
                 QStringLiteral("Frieren"));
        // The most time first, and by name what has the same.
        QStringList genres;
        for (const auto& genre : stats.genres()) {
            genres.append(genre.toMap().value(QStringLiteral("name")).toString());
        }
        QCOMPARE(genres, (QStringList{QStringLiteral("Aventura"), QStringLiteral("Drama"),
                                      QStringLiteral("Comedia")}));
        QCOMPARE(stats.genres().first().toMap().value(QStringLiteral("share")).toDouble(), 1.0);

        for (const auto period :
             {StatsView::Period::Week, StatsView::Period::Month, StatsView::Period::Year}) {
            stats.setPeriod(period);
            QTRY_VERIFY(shown());
            const auto bars = stats.bars();
            QCOMPARE(bars.size(), period == StatsView::Period::Week    ? 7
                                  : period == StatsView::Period::Month ? today.daysInMonth()
                                                                       : 12);
            int episodes = 0;
            int current = 0;
            QVERIFY(!figure("time", "value").contains(u'≈')); // all of it was played
            for (const auto& bar : bars) {
                episodes += bar.toMap().value(QStringLiteral("episodes")).toInt();
                current += bar.toMap().value(QStringLiteral("current")).toBool() ? 1 : 0;
            }
            QCOMPARE(figure("episodes", "value"), QString::number(episodes));
            QCOMPARE(current, 1);
            QCOMPARE(figure("streak", "value"), QStringLiteral("4 días")); // it reaches today
            QVERIFY(stats.hasPrevious() && !stats.hasNext());
            stats.previous();
            QTRY_VERIFY(shown());
            QVERIFY(stats.hasNext());
            QVERIFY(!keys(stats.figures()).contains(QStringLiteral("streak"))); // over
            stats.next();
            QTRY_VERIFY(shown());
            QCOMPARE(stats.bars(), bars);
            stats.next(); // there is no next one
            QCOMPARE(stats.bars(), bars);
        }
        // Read again while something plays, it neither loads nor changes what stays the same.
        {
            QSignalSpy changed(&stats, &StatsView::changed);
            const auto statements = f.database->statementCount();
            f.service->announce(QStringLiteral("frieren"));
            QTest::qWait(600);
            QCOMPARE(changed.size(), 0);
            QCOMPARE(f.database->statementCount(), statements); // on its own connection
            f.play(QStringLiteral("frieren"), 1, at(today, 0, 31), 5 * kMinute, false);
            f.service->announce(QStringLiteral("frieren"));
            QTRY_COMPARE(changed.size(), 1);
            QVERIFY(!stats.loading());
        }
        // Many steps at once end on the last one.
        stats.setPeriod(StatsView::Period::Year);
        for (int step = 0; step < 5; ++step) {
            stats.previous();
        }
        QTRY_VERIFY(shown());
        QCOMPARE(stats.periodText(), QString::number(today.addYears(-3).year()));
        QCOMPARE(figure("episodes", "value"), QStringLiteral("1"));
        QVERIFY(!stats.hasPrevious());
        // The one of today, from another of the same length and from one of another.
        for (const auto period : {StatsView::Period::Year, StatsView::Period::Week}) {
            stats.showCurrent(period);
            QTRY_VERIFY(shown());
            QCOMPARE(stats.period(), period);
            QVERIFY(!stats.hasNext());
        }
        stats.setPeriod(StatsView::Period::Year);
        for (int step = 0; step < 5; ++step) {
            stats.previous();
        }
        QTRY_VERIFY(shown());
        // One that cannot be read says so, and what is on view goes on under its own name.
        // Nor is there a streak now in a year that is over.
        const auto figures = stats.figures();
        QCOMPARE(keys(figures), (QStringList{QStringLiteral("time"), QStringLiteral("episodes"),
                                             QStringLiteral("finished")}));
        QVERIFY(f.database->run(QStringLiteral("DROP TABLE viewing")));
        QSignalSpy message(&stats, &StatsView::message);
        stats.setPeriod(StatsView::Period::Month);
        QTRY_COMPARE(message.size(), 1);
        QVERIFY(message.first().at(1).toBool());
        QVERIFY(!stats.loading());
        QCOMPARE(stats.period(), StatsView::Period::Year);
        QCOMPARE(stats.periodText(), QString::number(today.addYears(-3).year()));
        QCOMPARE(stats.figures(), figures);
    }

    // A week says how it stands against the one before, with the figures each of them shows.
    void aWeekAgainstTheLast() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 28, QStringLiteral("Drama"));
        const QDate monday(2026, 1, 5); // the last one has the new year in it
        int number = 0;
        const auto play = [&](const QDate& day, int episodes) {
            for (int i = 0; i < episodes; ++i) {
                f.play(QStringLiteral("frieren"), ++number, at(day, 0, 1 + i));
            }
        };
        play(monday.addDays(-15), 2); // two weeks before the last
        play(monday.addDays(-7), 3);
        play(monday, 1);
        StatsView stats(*f.service, nullptr, [monday] { return monday.addDays(2); });
        const auto detail = [&stats](const char* key) {
            return named(stats.figures(), QString::fromLatin1(key))
                .value(QStringLiteral("detail"))
                .toString();
        };
        const auto details = [&detail] { return std::pair(detail("time"), detail("episodes")); };
        const auto both = [](const char* time, const char* episodes) {
            return std::pair(QString::fromUtf8(time), QString::fromUtf8(episodes));
        };
        stats.setActive(true);
        QTRY_VERIFY(!stats.loading());
        // Not over: it is no less yet.
        QCOMPARE(details(), both("La semana pasada, 1 h 12 min", "La semana pasada, 3"));
        const auto again = [&f] { f.service->announce(QStringLiteral("frieren")); };
        play(monday, 2);
        again();
        QTRY_COMPARE(details(),
                     both("Lo mismo que la semana pasada", "Lo mismo que la semana pasada"));
        play(monday, 2);
        again();
        QTRY_COMPARE(details(),
                     both("48 min más que la semana pasada", "2 más que la semana pasada"));
        stats.previous();
        QTRY_VERIFY(!stats.loading());
        QCOMPARE(details(), both("", "")); // nothing in the one before it
        stats.previous();
        QTRY_VERIFY(!stats.loading());
        QVERIFY(stats.periodEmpty());
        stats.previous();
        QTRY_VERIFY(!stats.loading());
        play(monday.addDays(-22), 3); // over, it can be less
        again();
        QTRY_COMPARE(details(), both("24 min menos que la anterior", "1 menos que la anterior"));
        // Of no other period.
        stats.setPeriod(StatsView::Period::Month);
        QTRY_VERIFY(!stats.loading());
        QCOMPARE(details(), both("", ""));
    }

    // On view as Sunday turns into Monday, the week before is no longer the last one.
    void theLastWeekAsAnotherBegins() {
        Fixture f;
        QVERIFY(f.open());
        f.add(QStringLiteral("Frieren"), 28);
        QDate today(2026, 1, 11);
        f.play(QStringLiteral("frieren"), 1, at(today.addDays(-8)));
        StatsView stats(*f.service, nullptr, [&today] { return today; });
        stats.setActive(true);
        QTRY_VERIFY(!stats.loading());
        stats.previous();
        QTRY_VERIFY(!stats.loading());
        QString told;
        const auto tell = [&stats, &told] { told = stats.periodText(); };
        tell();
        QCOMPARE(told, QStringLiteral("La semana pasada"));
        connect(&stats, &StatsView::changed, &stats, tell);
        today = today.addDays(1);
        f.service->announce(QStringLiteral("frieren"));
        QTRY_COMPARE(told, QStringLiteral("29 dic 2025 – 4 ene"));
        QVERIFY(!stats.loading());
        QVERIFY(!stats.periodEmpty());
        stats.next();
        QTRY_COMPARE(told, QStringLiteral("La semana pasada"));
    }

    // Hours nobody timed are told without minutes.
    void anEstimateIsNotToTheMinute() {
        Fixture f;
        QVERIFY(f.open(true));
        f.add(QStringLiteral("Frieren"), 28);
        for (int number = 1; number <= 28; ++number) {
            QVERIFY(f.repository->setWatchState(QStringLiteral("frieren"), number,
                                                library::WatchState::Watched));
        }
        StatsView stats(*f.service);
        stats.setPeriod(StatsView::Period::All);
        stats.setActive(true);
        QTRY_VERIFY(!stats.loading());
        QCOMPARE(named(stats.figures(), QStringLiteral("time")).value(QStringLiteral("value")),
                 QStringLiteral("≈ 11 h")); // 28 of 24 min
    }

    void aYearWithLittleTellsLittle() {
        Fixture f;
        QVERIFY(f.open(true));
        YearView year(*f.service, {}, {});
        year.setActive(true);
        const int now = QDate::currentDate().year();
        QCOMPARE(year.year(), now);
        QVERIFY(year.empty());
        QVERIFY(year.highlights().isEmpty());
        year.prepareImage(false);
        QVERIFY(!year.imageBusy()); // nothing to draw

        f.add(QStringLiteral("Frieren"), 28, QStringLiteral("Aventura"));
        for (int number = 1; number <= 3; ++number) {
            f.play(QStringLiteral("frieren"), number, at(QDate(now - 1, 5, number)));
        }
        // In a year with nothing yet, the last one opens.
        YearView january(*f.service, {}, {});
        january.setActive(true);
        QCOMPARE(january.year(), now - 1);
        QCOMPARE(january.years(), (QList<int>{now, now - 1}));
        QCOMPARE(keys(january.highlights()),
                 (QStringList{QStringLiteral("time"), QStringLiteral("episodes"),
                              QStringLiteral("streak"), QStringLiteral("first")}));
        QCOMPARE(named(january.highlights(), QStringLiteral("first"))
                     .value(QStringLiteral("detail"))
                     .toString(),
                 QStringLiteral("1 may"));
        january.setYear(now);
        QVERIFY(january.empty());
        january.setYear(1990); // not one of its years
        QCOMPARE(january.year(), now);
    }

    // The year that is over, or this one from December on: the one there is something to tell of.
    void theYearToTellIsOffered() {
        Fixture f;
        QVERIFY(f.open(true));
        const auto today = QDate::currentDate();
        const int now = today.year();
        QCOMPARE(YearView(*f.service, {}, {}).offered(), now); // nothing yet
        f.add(QStringLiteral("Frieren"), 28);
        f.play(QStringLiteral("frieren"), 1, at(QDate(now, 1, 1), 0, 1));
        QCOMPARE(YearView(*f.service, {}, {}).offered(), now); // there is no other
        f.play(QStringLiteral("frieren"), 2, at(QDate(now - 3, 5, 2)));
        const int over = today.month() == 12 ? now : now - 1;
        YearView year(*f.service, {}, {});
        QCOMPARE(year.offered(), over);
        year.setActive(true);
        // It goes back over the years without anything.
        QCOMPARE(year.year(), today.month() == 12 ? now : now - 3);
        QCOMPARE(year.years().size(), 4);
        f.play(QStringLiteral("frieren"), 3, at(QDate(now - 1, 5, 2)));
        YearView last(*f.service, {}, {});
        last.setActive(true);
        QCOMPARE(last.year(), over);
    }

    // The art of the most watched that has one, on the page and behind the figures of the image.
    void theYearWearsItsArt() {
        Fixture f;
        QVERIFY(f.open());
        const int now = QDate::currentDate().year();
        const QUrl art(QStringLiteral("https://cdn.example/wide.png"));
        for (const auto& title : {QStringLiteral("Frieren"), QStringLiteral("Mushishi")}) {
            f.add(title, 4);
        }
        library::AnimeRecord with;
        with.slug = QStringLiteral("mushishi");
        with.title = QStringLiteral("Mushishi");
        with.backdropUrl = art;
        QVERIFY(f.repository->saveSnapshot(with));
        for (int number = 1; number <= 4; ++number) {
            f.play(QStringLiteral("frieren"), number, at(QDate(now, 1, 1), number));
        }
        f.play(QStringLiteral("mushishi"), 1, at(QDate(now, 1, 1), 6));
        const auto cache = f.root.filePath(QStringLiteral("cache/images"));
        QList<QImage> copied;
        YearView year(*f.service, cache, [&copied](const QImage& image) { copied.append(image); });
        year.setActive(true);
        QTRY_VERIFY(!year.loading());
        QCOMPARE(year.works().size(), 2);
        QCOMPARE(year.artUrl(), art);
        const auto draw = [&year] {
            year.prepareImage(false);
            QTRY_VERIFY(year.imageReady());
            year.copyImage();
        };
        draw(); // never seen: without it
        {
            QNetworkDiskCache pictures;
            pictures.setCacheDirectory(cache);
            QImage wide(1920, 1080, QImage::Format_RGB32);
            wide.fill(QColor(0x40, 0xc0, 0x40));
            QNetworkCacheMetaData data;
            data.setUrl(art);
            data.setSaveToDisk(true);
            data.setRawHeaders({{"Content-Type", "image/png"}});
            auto* file = pictures.prepare(data);
            QVERIFY(file);
            QVERIFY(wide.save(file, "PNG"));
            pictures.insert(file);
        }
        draw();
        QCOMPARE(copied.size(), 2);
        QCOMPARE(copied[0].size(), copied[1].size());
        QVERIFY(copied[0].pixelColor(1070, 40).saturation() < 40);
        QVERIFY(copied[1].pixelColor(1070, 40).saturation() > 120);
        // Under the words it leaves them their contrast, and below it is gone.
        QVERIFY(copied[1].pixelColor(5, 40).lightness() < 90);
        const int foot = copied[1].height() - 5;
        QCOMPARE(copied[1].pixelColor(1070, foot), copied[0].pixelColor(1070, foot));
        // One of the two was only left halfway: they are two all the same, there and below.
        QVERIFY(f.database->run(
            QStringLiteral("UPDATE viewing SET finished = 0 WHERE slug = 'mushishi'")));
        f.service->announce(QStringLiteral("mushishi"));
        const auto episodes = [&year] {
            return named(year.highlights(), QStringLiteral("episodes"));
        };
        QTRY_COMPARE(episodes().value(QStringLiteral("value")).toString(), QStringLiteral("4"));
        QCOMPARE(episodes().value(QStringLiteral("detail")).toString(), QStringLiteral("2 animes"));
    }

    // Over the worst art of each theme, black behind dark words and white behind light ones, the
    // small words of the figures keep the contrast of a text.
    void theFiguresReadOverAnyArt() {
        const auto channel = [](double value) {
            return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        };
        const auto luminance = [&](const QColor& color) {
            return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF()) +
                   0.0722 * channel(color.blueF());
        };
        for (const bool light : {false, true}) {
            // «Animes terminados», the longest, up to the end of the row, where the art shows most.
            app::YearCard card{
                .year = 2025,
                .figures = {{QStringLiteral("De anime"), QStringLiteral("25 h")},
                            {QStringLiteral("Episodios"), QStringLiteral("61")},
                            {QStringLiteral("Animes terminados"), QStringLiteral("5")}},
                .works = {{.title = QStringLiteral("Mushishi")}}};
            const auto plain = app::drawYearCard(card, {}, light);
            card.art = QImage(1920, 1080, QImage::Format_RGB32);
            card.art.fill(light ? Qt::black : Qt::white);
            const auto image = app::drawYearCard(card, {}, light);
            card.figures = {{QString(), QString()}, {QString(), QString()}, {QString(), QString()}};
            const auto behind = app::drawYearCard(card, {}, light);
            // The band of the captions: their ink, and the worst that is behind any letter.
            const QRect band(72, 285, 936, 30);
            double ink = light ? 1 : 0;
            double under = light ? 1 : 0;
            for (int y = band.top(); y <= band.bottom(); ++y) {
                for (int x = band.left(); x <= band.right(); ++x) {
                    const auto far = [light](double a, double b) {
                        return light ? std::min(a, b) : std::max(a, b);
                    };
                    ink = far(ink, luminance(plain.pixelColor(x, y)));
                    if (image.pixel(x, y) != behind.pixel(x, y)) {
                        under = far(under, luminance(behind.pixelColor(x, y)));
                    }
                }
            }
            const auto contrast = (std::max(ink, under) + 0.05) / (std::min(ink, under) + 0.05);
            qInfo("%s: %.2f", light ? "light" : "dark", contrast);
            QVERIFY(contrast >= 4.5);
        }
    }

    // One, two or three posters fill the width with their words, and none leaves a hole.
    void theRowOfCoversForAnyNumber() {
        const auto work = [](int i) {
            QImage poster(260, 370, QImage::Format_RGB32);
            poster.fill(QColor::fromHsv(80 * i, 200, 170));
            return app::YearCard::Work{.title = QStringLiteral("Honzuki no Gekokujou: Shisho ni "
                                                               "Naru Tame ni wa"),
                                       .detail = QStringLiteral("4 h 24 min"),
                                       .poster = poster};
        };
        for (const bool light : {false, true}) {
            app::YearCard card{.year = 2025,
                               .figures = {{QStringLiteral("De anime"), QStringLiteral("25 h")}}};
            for (int count = 1; count <= 4; ++count) {
                card.works.append(work(count - 1));
                const auto image = app::drawYearCard(card, {}, light);
                const auto canvas = image.pixelColor(5, image.height() - 5);
                int right = 0;
                for (int y = 430; y < 1000; ++y) {
                    for (int x = 1079; x > right; --x) {
                        if (qAbs(image.pixelColor(x, y).lightness() - canvas.lightness()) > 90) {
                            right = x;
                            break;
                        }
                    }
                }
                QVERIFY2(right > 800 && right <= 1008, qPrintable(QString::number(right)));
                if (const auto keep = qEnvironmentVariable("ANIMEHUB_CARDS"); !keep.isEmpty()) {
                    QDir().mkpath(keep);
                    image.save(QDir(keep).filePath(
                        QStringLiteral("%1-%2.png")
                            .arg(light ? QStringLiteral("light") : QStringLiteral("dark"),
                                 QString::number(count))));
                }
            }
        }
    }

    // The image: off this thread, with the posters the cache has, legible in both themes and
    // with nothing in it but the year. ANIMEHUB_CARDS=<folder> keeps them, to look at.
    void theImageOfTheYear() {
        Fixture f;
        QVERIFY(f.open());
        const auto cache = f.root.filePath(QStringLiteral("cache/images"));
        const int now = QDate::currentDate().year();
        const QStringList titles{
            QStringLiteral("Sousou no Frieren"),
            QStringLiteral(
                "Honzuki no Gekokujou: Shisho ni Naru Tame ni wa Shudan wo Erandeiraremasen"),
            QStringLiteral("Bocchi the Rock!"), QStringLiteral("Perfect Blue"),
            QStringLiteral("Mushishi")};
        const auto ink = [](int i) { return QColor::fromHsv(70 * i, 140, 170); };
        {
            QNetworkDiskCache posters;
            posters.setCacheDirectory(cache);
            for (int i = 0; i < titles.size(); ++i) {
                f.add(titles[i], 12, QStringLiteral("Aventura, Fantasía"));
                for (int number = 1; number <= 12 - 2 * i; ++number) {
                    f.play(titles[i].toLower(), number, at(QDate(now, 1, 1).addDays(i + number)));
                }
                if (i == 1) {
                    continue; // its poster was never seen
                }
                QImage poster(260, 370, QImage::Format_RGB32);
                poster.fill(ink(i));
                QNetworkCacheMetaData data;
                data.setUrl(
                    QUrl(QStringLiteral("https://cdn.example/%1.png").arg(titles[i].toLower())));
                data.setSaveToDisk(true);
                // The disk cache does not give back what came without headers.
                data.setRawHeaders({{"Content-Type", "image/png"}});
                auto* file = posters.prepare(data);
                QVERIFY(file);
                QVERIFY(poster.save(file, "PNG"));
                posters.insert(file);
            }
        }
        QVERIFY(f.service->setScore(titles[0].toLower(), 3));
        {
            YearView one(*f.service, {}, {});
            one.setActive(true);
            QTRY_VERIFY(!one.loading());
            // The best of one is nothing to tell.
            QVERIFY(named(one.highlights(), QStringLiteral("score")).isEmpty());
        }
        QVERIFY(f.service->setScore(titles[2].toLower(), 9));
        QList<QImage> copied;
        YearView year(*f.service, cache, [&copied](const QImage& image) { copied.append(image); });
        year.setActive(true);
        QTRY_VERIFY(!year.loading());
        QCOMPARE(named(year.highlights(), QStringLiteral("score"))
                     .value(QStringLiteral("value"))
                     .toString(),
                 titles[2]);
        QCOMPARE(named(year.highlights(), QStringLiteral("genre"))
                     .value(QStringLiteral("detail"))
                     .toString(),
                 QStringLiteral("5 de 5 animes"));
        year.copyImage(); // there is none yet
        QVERIFY(copied.isEmpty());

        for (const bool light : {false, true}) {
            QSignalSpy message(&year, &YearView::message);
            year.prepareImage(light);
            QVERIFY(year.imageBusy() && !year.imageReady());
            QTRY_VERIFY(year.imageReady());
            QVERIFY(!year.imageBusy());
            QVERIFY(year.imageUrl().toString().startsWith(QStringLiteral("data:image/png")));
            const auto path =
                f.root.filePath(light ? QStringLiteral("light") : QStringLiteral("dark.png"));
            year.saveImage(QUrl::fromLocalFile(path));
            QTRY_COMPARE(message.size(), 1);
            QVERIFY(!message.first().at(1).toBool());
            const auto file = light ? path + QStringLiteral(".png") : path;
            const QImage saved(file);
            QCOMPARE(saved.width(), 1080);
            QVERIFY(saved.height() >= 1080 && saved.height() <= 1600);
            QCOMPARE(saved.pixelColor(5, 5).lightness() > 128, light);
            // The posters the cache has are on it; the one it has not leaves its place.
            for (int i = 0; i < 4; ++i) {
                const auto seen = saved.pixelColor(180 + i * 240, 715);
                QCOMPARE(seen.rgb() == ink(i).rgb(), i != 1);
                QCOMPARE(seen.saturation() < 80, i == 1);
                // And its place says which one it is.
                int written = 0;
                for (int y = 425; y < 700; ++y) {
                    for (int x = 85 + i * 240; x < 275 + i * 240; ++x) {
                        written += qAbs(saved.pixelColor(x, y).lightness() - seen.lightness()) > 90;
                    }
                }
                QCOMPARE(written > 200, i == 1);
            }
            QVERIFY(saved.textKeys().isEmpty());
            QFile raw(file);
            QVERIFY(raw.open(QIODevice::ReadOnly));
            const auto bytes = raw.readAll();
            for (const auto& chunk : {"tEXt", "iTXt", "zTXt", "tIME", "eXIf"}) {
                QVERIFY2(!bytes.contains(chunk), chunk);
            }
            QVERIFY(!bytes.contains(QSysInfo::machineHostName().toUtf8()));
            if (const auto keep = qEnvironmentVariable("ANIMEHUB_CARDS"); !keep.isEmpty()) {
                QDir().mkpath(keep);
                saved.save(QDir(keep).filePath(light ? QStringLiteral("light.png")
                                                     : QStringLiteral("dark.png")));
            }
            year.copyImage();
            QCOMPARE(copied.size(), light ? 2 : 1);
        }
        // What it tells changes: it is drawn again, in the same theme.
        const auto drawn = year.imageUrl();
        f.play(titles[4].toLower(), 12, at(QDate(now, 1, 20)), 3 * kEpisode);
        f.service->announce(titles[4].toLower());
        QTRY_VERIFY(year.imageReady() && year.imageUrl() != drawn);
        year.copyImage();
        QCOMPARE(copied.last().pixelColor(5, 5), copied.at(1).pixelColor(5, 5));
        QVERIFY(copied.last() != copied.at(1));
        QSignalSpy refused(&year, &YearView::message);
        year.saveImage(QUrl::fromLocalFile(f.root.filePath(QStringLiteral("none/such.png"))));
        QTRY_COMPARE(refused.size(), 1);
        QVERIFY(refused.first().at(1).toBool());
        year.setActive(false);
        QVERIFY(!year.imageReady());
        // A page that goes while it is drawn takes nothing with it.
        {
            YearView gone(*f.service, cache, {});
            gone.setActive(true);
            QTRY_VERIFY(!gone.loading());
            gone.prepareImage(false);
        }
        QTest::qWait(50);
    }
};

QTEST_MAIN(RecordViewTest)
#include "record_view_test.moc"
