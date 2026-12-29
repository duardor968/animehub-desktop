#include "app/display.h"
#include "app/schedule.h"

#include <QTest>
#include <QTimeZone>

using namespace animehub;
namespace display = app::display;

class DisplayTest final : public QObject {
    Q_OBJECT

private slots:
    void saysWhyFilesAreLeftOnDisk() {
        using library::Kept;
        QCOMPARE(display::leftOnDisk({}), QString());
        QCOMPARE(display::leftOnDisk({{Kept::TooBig, 1}}),
                 QStringLiteral("Un archivo sigue en el disco: no cabe en la Papelera."));
        QCOMPARE(display::leftOnDisk({{Kept::TooBig, 2}}),
                 QStringLiteral("2 archivos siguen en el disco: no caben en la Papelera."));
        QCOMPARE(display::leftOnDisk({{Kept::NoBin, 1}}),
                 QStringLiteral("Un archivo sigue en el disco: está en un disco sin Papelera."));
        QCOMPARE(display::leftOnDisk({{Kept::Shared, 2}}),
                 QStringLiteral("2 archivos siguen en el disco: contienen otros episodios."));
        QCOMPARE(display::leftOnDisk({{Kept::InUse, 2}, {Kept::TooBig, 1}}),
                 QStringLiteral("3 archivos siguen en el disco: 2 en uso, 1 no cabe en la "
                                "Papelera."));
    }

    // One way of saying a day across the app: today and tomorrow by name, the weekday within the
    // coming week, the date from then on; always as the start of a line.
    void daysReadOneWay_data() {
        QTest::addColumn<QDate>("day");
        QTest::addColumn<QString>("expected");
        const QDate today(2026, 10, 31); // a Saturday
        QTest::newRow("today") << today << QStringLiteral("Hoy");
        QTest::newRow("tomorrow") << today.addDays(1) << QStringLiteral("Mañana");
        QTest::newRow("this tuesday") << today.addDays(3) << QStringLiteral("Martes");
        QTest::newRow("this wednesday") << today.addDays(4) << QStringLiteral("Miércoles");
        QTest::newRow("six days on") << today.addDays(6) << QStringLiteral("Viernes");
        // The same weekday a week on would read as this one's.
        QTest::newRow("a week on") << today.addDays(7) << QStringLiteral("7 nov");
        QTest::newRow("next year") << QDate(2027, 1, 12) << QStringLiteral("12 ene 2027");
        QTest::newRow("gone by") << today.addDays(-18) << QStringLiteral("13 oct");
    }
    void daysReadOneWay() {
        QFETCH(QDate, day);
        QFETCH(QString, expected);
        QCOMPARE(display::day(day, QDate(2026, 10, 31)), expected);
    }

    // The time on the 24-hour clock after the day; after a date, set apart.
    void aDayAndItsTime() {
        const QDateTime now(QDate(2026, 10, 31), QTime(9, 0));
        QCOMPARE(display::when(QDateTime(QDate(2026, 11, 3), QTime(11, 42)), now),
                 QStringLiteral("Martes 11:42"));
        QCOMPARE(display::when(QDateTime(QDate(2026, 10, 31), QTime(22, 0)), now),
                 QStringLiteral("Hoy 22:00"));
        QCOMPARE(display::when(QDateTime(QDate(2026, 11, 7), QTime(8, 5)), now),
                 QStringLiteral("7 nov, 08:05"));
        QCOMPARE(display::date(QDateTime(QDate(2026, 10, 13), QTime(12, 0)), QDate(2026, 10, 31)),
                 QStringLiteral("13 oct"));
    }

    // The day of the moment itself: in the hour that autumn repeats, what comes later is still
    // today.
    void theSingleStartOfTheQueue() {
        const QTimeZone madrid(QByteArrayLiteral("Europe/Madrid"));
        const auto first = // 02:30, before the clock goes back
            QDateTime(QDate(2026, 10, 25), QTime(0, 30), QTimeZone::UTC).toTimeZone(madrid);
        QCOMPARE(display::singleStart(first.addSecs(3600), first),
                 QStringLiteral("Hoy a las 02:30, una sola vez"));
        QCOMPARE(display::singleStart(first.addDays(1), first),
                 QStringLiteral("Mañana a las 02:30, una sola vez"));
        QCOMPARE(display::singleStart(first.addSecs(20), first),
                 QStringLiteral("Hoy a las 02:30, una sola vez"));
        const auto passed = QStringLiteral("La hora ya ha pasado: empieza al cerrar");
        QCOMPARE(display::singleStart(first, first), passed);
        QCOMPARE(display::singleStart(first.addDays(-1), first), passed);
    }

    // While AnimeHub waits for the JDownloader it started, the episode says so.
    void aHandOverWaitingForJDownloaderSaysItOpens() {
        downloads::Task task;
        task.state = downloads::TaskState::Resolving;
        QCOMPARE(display::download(task), QStringLiteral("Buscando el archivo…"));
        task.engine = downloads::DownloadEngine::JDownloaderLocal;
        task.enginePhase = QStringLiteral("launching");
        QCOMPARE(display::download(task), QStringLiteral("Abriendo JDownloader…"));
    }

    // Under a kilobyte nothing has arrived: only the size is said.
    void whatHasNotBegunOnlySaysItsSize() {
        QCOMPARE(display::amount(999, 30'000'000), QStringLiteral("30 MB"));
        QCOMPARE(display::amount(1'000, 30'000'000), QStringLiteral("1 KB de 30 MB"));
        downloads::Task task;
        task.bytesTotal = 30'000'000;
        for (const qint64 done : {0, 400}) {
            task.bytesDone = done;
            task.state = downloads::TaskState::Paused;
            QCOMPARE(display::download(task), QStringLiteral("En pausa · 30 MB"));
            task.state = downloads::TaskState::Downloading;
            QCOMPARE(display::download(task), QStringLiteral("Descargando · 30 MB"));
        }
    }

    // Under a kilobyte a second nothing goes: neither a speed of none nor the days it would take.
    void whatHardlyGoesSaysNoSpeedNorTime() {
        downloads::Task task;
        task.state = downloads::TaskState::Downloading;
        task.bytesDone = 5'000'000;
        task.bytesTotal = 10'000'000;
        for (const qint64 speed : {0, 60, 999}) {
            task.bytesPerSecond = speed;
            QCOMPARE(display::download(task), QStringLiteral("Descargando · 5,0 MB de 10 MB"));
        }
        task.bytesPerSecond = 1'000;
        QCOMPARE(display::download(task),
                 QStringLiteral("5,0 MB de 10 MB · 1 KB/s · queda 1 h 23 min"));
        task.bytesTotal = 0;
        QCOMPARE(display::download(task), QStringLiteral("1 KB/s"));
        task.bytesPerSecond = 0;
        QCOMPARE(display::download(task), QStringLiteral("Descargando"));

        // The longest that is still told is a hundred hours.
        task.bytesDone = 0;
        task.bytesPerSecond = 1'000;
        task.bytesTotal = 360'000'000;
        QCOMPARE(display::download(task), QStringLiteral("360 MB · 1 KB/s · quedan 100 h"));
        task.bytesTotal = 2'000'000'000;
        QCOMPARE(display::download(task), QStringLiteral("2,0 GB · 1 KB/s"));
        QCOMPARE(display::shortRemainingPhrase(100 * 3600), QStringLiteral("quedan 100 h"));
        QCOMPARE(display::shortRemainingPhrase(100 * 3600 + 1), QString());
        // What is left to watch of a long series is as long as it is.
        QCOMPARE(display::remainingPhrase(120 * 3600), QStringLiteral("quedan 120 h"));
    }

    // The agenda's day headings and lines, by the same rule.
    void whyAFewEpisodesDoNotGoReadsAfterTheirCount() {
        using downloads::TaskIssue;
        QCOMPARE(display::spaceProblem(0), QString());
        QCOMPARE(display::spaceProblem(1'200'000'000),
                 QStringLiteral("No cabe todo en el disco. Faltan aprox. 1,2 GB"));
        QCOMPARE(display::issueCount(TaskIssue::NoSpace, 2),
                 QStringLiteral("2 sin espacio en el disco"));
        QCOMPARE(display::issueCount(TaskIssue::SourceRemoved, 1),
                 QStringLiteral("1 retirado del servidor"));
        QCOMPARE(display::issueCount(TaskIssue::SourceRemoved, 3),
                 QStringLiteral("3 retirados del servidor"));
        QCOMPARE(display::issueCount(TaskIssue::Connection, 1, api::Provider::Pixeldrain),
                 QStringLiteral("1 sin conexión con Pixeldrain"));
        QCOMPARE(display::issueCount(TaskIssue::Connection, 2),
                 QStringLiteral("2 sin conexión con el servidor"));
        QCOMPARE(display::issueCount(TaskIssue::Quota, 4, api::Provider::TransferIt),
                 QStringLiteral("4 en espera de transfer.it"));
        QCOMPARE(display::issueCount(TaskIssue::DiskAway, 2),
                 QStringLiteral("2 en espera del disco"));
    }

    void theAgendaUsesTheSameDays() {
        const QDateTime now(QDate(2026, 10, 31), QTime(9, 0));
        const app::schedule::Next tuesday{.number = 5,
                                          .at = QDateTime(QDate(2026, 11, 3), QTime(10, 36))};
        QCOMPARE(app::schedule::badge(tuesday, now), QString());
        const app::schedule::Next later{.number = 7,
                                        .at = QDateTime(QDate(2026, 11, 7), QTime(8, 41))};
        // Late stays where it is, under "Hoy", and says so; one due on an earlier day keeps
        // that day beside its hour.
        const app::schedule::Next late{.number = 8, .at = now.addSecs(-5 * 3600), .late = true};
        QCOMPARE(app::schedule::state(late, now), QStringLiteral("late"));
        QCOMPARE(app::schedule::badge(late, now), QStringLiteral("Retrasado"));
        const app::schedule::Next overnight{
            .number = 8, .at = now.addSecs(-30 * 3600), .late = true};
        // Still to come today, or due within the grace: "Próximo", as on AnimeHub Web.
        const app::schedule::Next tonight{.number = 9, .at = now.addSecs(12 * 3600)};
        QCOMPARE(app::schedule::state(tonight, now), QStringLiteral("upcoming"));
        QCOMPARE(app::schedule::badge(tonight, now), QStringLiteral("Próximo"));
        const app::schedule::Next due{.number = 9, .at = now.addSecs(-3600)};
        QCOMPARE(app::schedule::state(due, now), QStringLiteral("upcoming"));
        QCOMPARE(app::schedule::badge(due, now), QStringLiteral("Próximo"));
        QCOMPARE(app::schedule::state(tuesday, now), QString());
    }

    // A slot whose episode came out today stays today, as aired, instead of reading as a date a
    // week on; the agenda never reaches a seventh day.
    void theAgendaShowsWhatAiredToday() {
        const QDateTime now(QDate(2026, 11, 25), QTime(15, 0));
        api::ScheduleEntry slot;
        slot.anime.status = api::AnimeStatus::Airing;
        slot.latestEpisode.number = 9;
        slot.basisPublishedAt = QDateTime(QDate(2026, 11, 25), QTime(9, 37));
        QCOMPARE(app::schedule::next(slot, now)->at.date(), QDate(2026, 12, 2));
        const auto today = app::schedule::agenda(slot, now);
        QVERIFY(today && today->aired);
        QCOMPARE(today->number, 9.0);
        QCOMPARE(app::schedule::state(*today, now), QStringLiteral("aired"));
        QCOMPARE(app::schedule::badge(*today, now), QStringLiteral("Emitido"));

        // A finale out today uses "Final" / "finale"; the day after, the slot is gone.
        slot.isFinalEpisode = true;
        slot.anime.status = api::AnimeStatus::Finished;
        const auto finale = app::schedule::agenda(slot, now);
        QVERIFY(finale && finale->aired && finale->finale);
        QCOMPARE(app::schedule::state(*finale, now), QStringLiteral("finale"));
        QCOMPARE(app::schedule::badge(*finale, now), QStringLiteral("Final"));
        QVERIFY(!app::schedule::agenda(slot, now.addDays(1)));

        // Out yesterday: next week's, six days on at most.
        slot.isFinalEpisode = false;
        slot.anime.status = api::AnimeStatus::Airing;
        slot.basisPublishedAt = QDateTime(QDate(2026, 11, 24), QTime(23, 50));
        const auto coming = app::schedule::agenda(slot, now);
        QVERIFY(coming && !coming->aired);
        QCOMPARE(coming->number, 10.0);
        QCOMPARE(coming->at.date(), QDate(2026, 12, 1));

        // Two days late, by the network: still today's. A saved copy cannot tell, so it goes by
        // the week: the next one, with its number.
        slot.basisPublishedAt = QDateTime(QDate(2026, 11, 16), QTime(12, 0));
        const auto late = app::schedule::agenda(slot, now);
        QVERIFY(late && late->late && app::schedule::isToday(*late, now));
        QCOMPARE(late->number, 10.0);
        const auto copied = app::schedule::agenda(slot, now, true);
        QVERIFY(copied && !copied->late);
        QCOMPARE(copied->number, 11.0);
        QCOMPARE(copied->at.date(), QDate(2026, 11, 30));
        // Due this morning, it stays today's without saying what became of it.
        slot.basisPublishedAt = QDateTime(QDate(2026, 11, 18), QTime(9, 0));
        const auto morning = app::schedule::agenda(slot, now, true);
        QVERIFY(morning && !morning->late && app::schedule::isToday(*morning, now));
        QCOMPARE(morning->number, 10.0);
    }

    // [at, at + 3h) stays "Próximo" / "upcoming" (never "Ahora"), switching to "Retrasado" /
    // "late" at exactly +3h.
    void graceWindowTransitionsAtThreeHours() {
        api::ScheduleEntry entry;
        entry.anime.status = api::AnimeStatus::Airing;
        entry.latestEpisode.number = 4;
        entry.basisPublishedAt = QDateTime(QDate(2026, 11, 18), QTime(12, 0));
        const QDateTime expected_at(QDate(2026, 11, 25), QTime(12, 0));

        const auto at_release = app::schedule::agenda(entry, expected_at);
        QVERIFY(at_release && !at_release->late);
        QCOMPARE(app::schedule::state(*at_release, expected_at), QStringLiteral("upcoming"));
        QCOMPARE(app::schedule::badge(*at_release, expected_at), QStringLiteral("Próximo"));

        const auto end_of_grace = expected_at.addSecs(3 * 3600 - 1);
        const auto within_grace = app::schedule::agenda(entry, end_of_grace);
        QVERIFY(within_grace && !within_grace->late);
        QCOMPARE(app::schedule::state(*within_grace, end_of_grace), QStringLiteral("upcoming"));
        QCOMPARE(app::schedule::badge(*within_grace, end_of_grace), QStringLiteral("Próximo"));

        const auto at_three_hours = expected_at.addSecs(3 * 3600);
        const auto late = app::schedule::agenda(entry, at_three_hours);
        QVERIFY(late && late->late);
        QCOMPARE(app::schedule::state(*late, at_three_hours), QStringLiteral("late"));
        QCOMPARE(app::schedule::badge(*late, at_three_hours), QStringLiteral("Retrasado"));
    }

    // Weekly projection uses addDays(7) so DST spring-forward and fall-back preserve local hour.
    void weeklyProjectionKeepsLocalHourAcrossDst() {
        const QTimeZone madrid(QByteArrayLiteral("Europe/Madrid"));
        QVERIFY(madrid.isValid());

        api::ScheduleEntry spring;
        spring.anime.status = api::AnimeStatus::Airing;
        spring.latestEpisode.number = 1;
        spring.basisPublishedAt = QDateTime(QDate(2026, 3, 28), QTime(15, 30), madrid);
        const auto spring_next = app::schedule::next(spring, spring.basisPublishedAt.addDays(2));
        QVERIFY(spring_next);
        QCOMPARE(spring_next->at.date(), QDate(2026, 4, 4));
        QCOMPARE(spring_next->at.time(), QTime(15, 30));
        QCOMPARE(spring.basisPublishedAt.secsTo(spring_next->at), 7LL * 86400 - 3600);

        api::ScheduleEntry fall;
        fall.anime.status = api::AnimeStatus::Airing;
        fall.latestEpisode.number = 1;
        fall.basisPublishedAt = QDateTime(QDate(2026, 10, 24), QTime(15, 30), madrid);
        const auto fall_next = app::schedule::next(fall, fall.basisPublishedAt.addDays(2));
        QVERIFY(fall_next);
        QCOMPARE(fall_next->at.date(), QDate(2026, 10, 31));
        QCOMPARE(fall_next->at.time(), QTime(15, 30));
        QCOMPARE(fall.basisPublishedAt.secsTo(fall_next->at), 7LL * 86400 + 3600);
    }

    void bytesFormattingUsesSpanishDecimalsForSmallMegabytesAndGigabytes() {
        QCOMPARE(display::bytes(0), QStringLiteral("0 KB"));
        QCOMPARE(display::bytes(500'000), QStringLiteral("500 KB"));
        QCOMPARE(display::bytes(1'100'000), QStringLiteral("1,1 MB"));
        QCOMPARE(display::bytes(1'400'000), QStringLiteral("1,4 MB"));
        QCOMPARE(display::bytes(10'000'000), QStringLiteral("10 MB"));
        QCOMPARE(display::bytes(286'000'000), QStringLiteral("286 MB"));
        QCOMPARE(display::bytes(2'000'000'000), QStringLiteral("2,0 GB"));
    }

    void aDurationIsReadAtAGlance() {
        constexpr qint64 kMinute = 60'000;
        QCOMPARE(display::duration(0), QStringLiteral("0 min"));
        QCOMPARE(display::duration(9'000), QStringLiteral("Menos de 1 min"));
        QCOMPARE(display::duration(24 * kMinute), QStringLiteral("24 min"));
        QCOMPARE(display::duration(59 * kMinute + 40'000), QStringLiteral("1 h"));
        QCOMPARE(display::duration(61 * kMinute), QStringLiteral("1 h 1 min"));
        QCOMPARE(display::duration(99 * 60 * kMinute + 59 * kMinute),
                 QStringLiteral("99 h 59 min"));
        QCOMPARE(display::duration(100 * 60 * kMinute + 29 * kMinute), QStringLiteral("100 h"));
        QCOMPARE(display::duration(12'345 * 60 * kMinute), QStringLiteral("12.345 h"));
        QCOMPARE(display::episodes(0), QStringLiteral("0 episodios"));
        QCOMPARE(display::episodes(1), QStringLiteral("1 episodio"));
        QCOMPARE(display::episodes(12'000), QStringLiteral("12.000 episodios"));
        QCOMPARE(display::episodes(2321), QStringLiteral("2.321 episodios"));
    }

    // Four digits too, wherever it is said; the number of an episode is its name.
    void aCountIsReadInThrees() {
        QCOMPARE(display::count(0), QStringLiteral("0"));
        QCOMPARE(display::count(842), QStringLiteral("842"));
        QCOMPARE(display::count(2214), QStringLiteral("2.214"));
        QCOMPARE(display::count(917'992), QStringLiteral("917.992"));
        QCOMPARE(display::count(1'000'000), QStringLiteral("1.000.000"));
        QCOMPARE(display::count(-100), QStringLiteral("-100"));
        QCOMPARE(display::count(-2214), QStringLiteral("-2.214"));
        QCOMPARE(display::shortEpisode(1071), QStringLiteral("Ep. 1071"));
    }

    void aDayGoneByIsAHeading() {
        const QDate today(2026, 1, 2);
        QCOMPARE(display::pastDay(today, today), QStringLiteral("Hoy"));
        QCOMPARE(display::pastDay(today.addDays(-1), today), QStringLiteral("Ayer"));
        QCOMPARE(display::pastDay(QDate(2025, 12, 30), today), QStringLiteral("30 dic 2025"));
        QCOMPARE(display::pastDay(QDate(2026, 5, 4), QDate(2026, 5, 20)),
                 QStringLiteral("Lunes, 4 may"));
    }

    void remainingDurationAndSpanishPlurals() {
        QCOMPARE(display::remaining(0), QStringLiteral("menos de un minuto"));
        QCOMPARE(display::remaining(59), QStringLiteral("menos de un minuto"));
        QCOMPARE(display::remaining(60), QStringLiteral("1 min"));
        QCOMPARE(display::remaining(61), QStringLiteral("2 min"));
        QCOMPARE(display::remaining(3599), QStringLiteral("1 h"));
        QCOMPARE(display::remaining(3600), QStringLiteral("1 h"));
        QCOMPARE(display::remaining(3660), QStringLiteral("1 h 1 min"));
        QCOMPARE(display::remaining(7200), QStringLiteral("2 h"));
        QCOMPARE(display::remaining(7320), QStringLiteral("2 h 2 min"));

        QCOMPARE(display::remainingPhrase(30), QStringLiteral("queda menos de un minuto"));
        QCOMPARE(display::remainingPhrase(30, true), QStringLiteral("Queda menos de un minuto"));
        QCOMPARE(display::remainingPhrase(60), QStringLiteral("queda 1 min"));
        QCOMPARE(display::remainingPhrase(60, true), QStringLiteral("Queda 1 min"));
        QCOMPARE(display::remainingPhrase(120), QStringLiteral("quedan 2 min"));
        QCOMPARE(display::remainingPhrase(120, true), QStringLiteral("Quedan 2 min"));
        QCOMPARE(display::remainingPhrase(3600), QStringLiteral("queda 1 h"));
        QCOMPARE(display::remainingPhrase(3600, true), QStringLiteral("Queda 1 h"));
        QCOMPARE(display::remainingPhrase(3660), QStringLiteral("queda 1 h 1 min"));
        QCOMPARE(display::remainingPhrase(7200), QStringLiteral("quedan 2 h"));
        QCOMPARE(display::remainingPhrase(7200, true), QStringLiteral("Quedan 2 h"));

        QCOMPARE(display::shortRemainingPhrase(0), QString());
        QCOMPARE(display::shortRemainingPhrase(1), QStringLiteral("queda 1 s"));
        QCOMPARE(display::shortRemainingPhrase(2), QStringLiteral("quedan 2 s"));
        QCOMPARE(display::shortRemainingPhrase(60), QStringLiteral("queda 1 min"));
        QCOMPARE(display::shortRemainingPhrase(120), QStringLiteral("quedan 2 min"));
        QCOMPARE(display::shortRemainingPhrase(3600), QStringLiteral("queda 1 h"));
        QCOMPARE(display::shortRemainingPhrase(7200), QStringLiteral("quedan 2 h"));

        downloads::Task downloading;
        downloading.state = downloads::TaskState::Downloading;
        downloading.bytesDone = 0;
        downloading.bytesTotal = 30'000'000;
        downloading.bytesPerSecond = 1'000'000;
        QVERIFY(
            display::download(downloading).contains(QStringLiteral("queda menos de un minuto")));
        downloading.bytesTotal = 60'000'000;
        QVERIFY(display::download(downloading).contains(QStringLiteral("queda 1 min")));
        downloading.bytesTotal = 3'600'000'000;
        QVERIFY(display::download(downloading).contains(QStringLiteral("queda 1 h")));
        QVERIFY(!display::download(downloading).contains(QStringLiteral("0 min")));

        downloads::Task cancelled;
        cancelled.state = downloads::TaskState::Cancelled;
        QCOMPARE(display::download(cancelled), QStringLiteral("Cancelado"));
    }

    void storageAndSpeedLimitErrorsTranslateRawEnglishAndKeepSpanish() {
        QCOMPARE(
            display::storageError(
                QStringLiteral("the library was written by a newer AnimeHub (schema 9)")),
            QStringLiteral("La biblioteca fue creada por una versión más reciente de AnimeHub."));
        QCOMPARE(display::storageError(QStringLiteral("database is locked")),
                 QStringLiteral("La biblioteca está ocupada. Vuelve a intentarlo."));
        // Another program holds the copy made before updating the library.
        QCOMPARE(display::storageError(QStringLiteral(
                     "the library's copy is busy (C:/AnimeHub/library.sqlite3.schema-9.bak): "
                     "Acceso denegado.")),
                 QStringLiteral("La biblioteca está ocupada. Vuelve a intentarlo."));
        QCOMPARE(display::storageError(QStringLiteral("database or disk is full")),
                 QStringLiteral("No queda espacio en el disco."));
        QCOMPARE(
            display::storageError(QStringLiteral("attempt to write a readonly database")),
            QStringLiteral(
                "No se pudo escribir en la biblioteca. Comprueba los permisos de la carpeta."));
        QCOMPARE(display::storageError(QStringLiteral("database disk image is malformed")),
                 QStringLiteral("El archivo de la biblioteca está dañado."));
        QCOMPARE(display::storageError(QStringLiteral("unknown personal anime")),
                 QStringLiteral("Este anime ya no está en la biblioteca."));
        QCOMPARE(display::storageError(QStringLiteral("empty franchise title")),
                 QStringLiteral("El nombre de la franquicia no puede estar vacío."));
        const auto generic =
            display::storageError(QStringLiteral("SQLITE_ERROR: near syntax error"));
        QVERIFY(!generic.contains(QStringLiteral("SQLITE"), Qt::CaseInsensitive));
        QVERIFY(!generic.contains(QStringLiteral("syntax"), Qt::CaseInsensitive));

        const auto spanish = QStringLiteral(
            "El archivo Frieren.mkv contiene otros episodios fuera de la selección.");
        QCOMPARE(display::storageError(spanish), spanish);

        const auto conn_err = display::speedLimitError(QStringLiteral("Connection refused"));
        QVERIFY(!conn_err.contains(QStringLiteral("Connection"), Qt::CaseInsensitive));
        QVERIFY(conn_err.contains(QStringLiteral("no respondió")));
        const auto rpc_err = display::speedLimitError(QStringLiteral("Invalid option value"));
        QVERIFY(!rpc_err.contains(QStringLiteral("Invalid"), Qt::CaseInsensitive));
        QVERIFY(rpc_err.contains(QStringLiteral("límite de velocidad")));
    }
};

QTEST_GUILESS_MAIN(DisplayTest)
#include "display_test.moc"
