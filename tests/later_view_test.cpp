#include "app/display.h"
#include "app/later_view.h"

#include "support/library_dump.h"
#include "support/sized_videos.h"

#include <QGuiApplication>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTest>

using namespace animehub;
using namespace animehub::testing;
using app::DownloadRequests;
using app::LaterView;
using downloads::TaskState;
using Place = SizedVideos::Place;

// "Más tarde" in Descargas: what was added without starting, by series, and how it starts.
class LaterViewTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;
    std::unique_ptr<SizedVideos> videos_;
    std::unique_ptr<library::LibraryService> service_;
    std::unique_ptr<app::AppSettings> settings_;
    std::unique_ptr<downloads::HeldSizes> sizes_;
    std::unique_ptr<LaterView> view_;
    QDateTime now_;
    QList<QVariantList> told_;

    void open() {
        settings_ = std::make_unique<app::AppSettings>(
            f_.root->filePath(QStringLiteral("settings.ini")), f_.downloadsDir);
        sizes_ =
            std::make_unique<downloads::HeldSizes>(*f_.manager, *f_.api, *f_.mega, *f_.pixeldrain);
        view_ = std::make_unique<LaterView>(*f_.manager, *service_, *settings_, *sizes_, nullptr,
                                            [this] { return now_; });
        connect(view_->requests(), &DownloadRequests::told, this,
                [this](const QString& text, const QString& way_out, const QString& change,
                       bool problem) { told_.append({text, way_out, change, problem}); });
    }
    void close() {
        view_.reset();
        sizes_.reset();
        settings_.reset();
    }
    // AnimeHub closed and open again: its pages are made before the queue is read.
    void reopen() {
        close();
        f_.beforeStart = [this] {
            open();
            f_.manager->setQueueRunning(false);
        };
        f_.restart();
        f_.beforeStart = {};
    }
    void leave(const QString& slug, const QList<double>& numbers) {
        QVERIFY(
            f_.manager->enqueueMany(slug, numbers, titleOf(slug), downloads::TaskOrigin::Manual));
    }
    [[nodiscard]] QStringList everything() const {
        return everythingIn(*f_.database, {QStringLiteral("updated_at")});
    }
    // "Sousou no Frieren · 3 episodios · 900 MB", each series, with what it says is wrong.
    [[nodiscard]] QStringList rows() const {
        QStringList rows;
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            if (const auto* row = view_->series()->row(slug)) {
                QStringList said{row->title, row->summary};
                for (const auto& text : {row->amountText, row->problemText}) {
                    if (!text.isEmpty()) {
                        said.append(text);
                    }
                }
                rows.append(said.join(QStringLiteral(" · ")));
            }
        }
        return rows;
    }
    // Episodes of `slug` by what the queue does with them, those in line first.
    [[nodiscard]] QString line(const QString& slug) const {
        QStringList line;
        for (const auto& task : f_.manager->tasks()) {
            if (task.slug == slug) {
                line.append(QString::number(task.number) + (task.held ? QStringLiteral(" held")
                                                            : task.forced
                                                                ? QStringLiteral(" forced")
                                                                : QStringLiteral(" in line")));
            }
        }
        return line.join(QStringLiteral(", "));
    }

private slots:
    void init() {
        QGuiApplication::styleHints()->setMouseDoubleClickInterval(0); // each press is its own
        f_.init();
        f_.enqueueStartsQueue = false;
        f_.manager->setQueueRunning(false); // what goes in line stays there
        videos_ = std::make_unique<SizedVideos>(f_);
        videos_->serve();
        service_ = std::make_unique<library::LibraryService>(*f_.library, *f_.api);
        now_ = QDateTime(QDate(2026, 12, 28), QTime(18, 0));
        told_.clear();
        open();
    }
    void cleanup() {
        close();
        service_.reset();
        f_.cleanup();
        videos_.reset();
    }

    // Nothing, one and forty of them: how many, how much and what no server has.
    void saysHowManyAndHowMuch() {
        QCOMPARE(view_->count(), 0);
        QCOMPARE(view_->ready(), 0);
        QCOMPARE(rows(), QStringList());

        videos_->put(kFrieren, {1}, {Place::Mega});
        leave(kFrieren, {1});
        QTRY_COMPARE(view_->count(), 1);
        QCOMPARE(view_->summary(), QStringLiteral("1 episodio · Buscando enlaces…"));
        QCOMPARE(videos_->asked.size(), 0); // nobody looks
        view_->setActive(true);
        QTRY_COMPARE(view_->summary(), QStringLiteral("1 episodio · 300 MB"));
        QCOMPARE(rows(), QStringList(QStringLiteral("Sousou no Frieren · 1 episodio · 300 MB")));
        QVERIFY(view_->problem().isEmpty());

        // The one of a server that says no size counts as the rest do, and is not said as known.
        videos_->put(kBebop, {1, 2}, {Place::Mega});
        videos_->put(kBebop, {3}, {Place::Mp4Upload});
        leave(kBebop, {1, 2, 3, 4});
        QTRY_COMPARE(view_->problem(), QStringLiteral("1 sin servidores disponibles"));
        QCOMPARE(view_->summary(), QStringLiteral("5 episodios · unos 1,2 GB"));
        QCOMPARE(view_->ready(), 4);
        QCOMPARE(rows().last(), QStringLiteral("Cowboy Bebop · 4 episodios · unos 900 MB · "
                                               "Ep. 4 sin servidores disponibles"));

        QList<double> many;
        QList<int> places;
        for (int number = 1; number <= 40; ++number) {
            many.append(number);
            places.append(number);
        }
        videos_->put(kDandadan, places, {Place::Mega});
        leave(kDandadan, many);
        QTRY_COMPARE(view_->summary(), QStringLiteral("45 episodios · unos 13,2 GB"));
        QCOMPARE(view_->series()->row(kDandadan)->episodes.size(), 40);
        QCOMPARE(view_->series()->row(kDandadan)->amountText, QStringLiteral("12,0 GB"));
        QCOMPARE(view_->series()->row(kDandadan)->episodes.at(9).number, 10); // in their order
    }

    // Without the servers of the API it says how many, and does not say it looks for them.
    void withoutNetworkItSaysHowMany() {
        videos_->apiStatus = 503;
        leave(kFrieren, {1, 2});
        view_->setActive(true);
        QTRY_COMPARE(view_->summary(), QStringLiteral("2 episodios"));
        QCOMPARE(view_->ready(), 2);
    }

    void aSeriesOrAllOfItStarts() {
        videos_->put(kFrieren, {1, 2}, {Place::Mega});
        videos_->put(kBebop, {1}, {Place::Mega});
        leave(kFrieren, {1, 2, 3});
        leave(kBebop, {1, 2});
        view_->setActive(true);
        QTRY_COMPARE(view_->ready(), 3);
        const auto before = everything();

        // What no server has stays, and it says so.
        view_->start(kFrieren);
        QCOMPARE(line(kFrieren), QStringLiteral("1 in line, 2 in line, 3 held"));
        QCOMPARE(line(kBebop), QStringLiteral("1 held, 2 held"));
        QCOMPARE(told_.size(), 1);
        QCOMPARE(told_.last(),
                 (QVariantList{QStringLiteral("2 episodios de Sousou no Frieren en cola. La cola "
                                              "está en pausa. 1 sin servidores se queda en Más "
                                              "tarde"),
                               QStringLiteral("Reanudar cola"),
                               QStringLiteral("2 episodios de Sousou no Frieren en cola"), false}));
        QVERIFY(!f_.manager->queueRunning()); // the queue is the person's
        view_->requests()->undo();
        COMPARE_LIBRARY(everything(), before);

        view_->start();
        QCOMPARE(line(kFrieren), QStringLiteral("1 in line, 2 in line, 3 held"));
        QCOMPARE(line(kBebop), QStringLiteral("1 in line, 2 held"));
        QCOMPARE(told_.last().first().toString(),
                 QStringLiteral("3 episodios de 2 animes en cola. La cola está en pausa. 2 sin "
                                "servidores se quedan en Más tarde"));
        view_->requests()->undo();
        COMPARE_LIBRARY(everything(), before);

        // One alone, though no server had it: the queue will say what happens.
        view_->startEpisode(f_.manager->activeTaskFor(kFrieren, 3)->id);
        QCOMPARE(line(kFrieren), QStringLiteral("3 in line, 1 held, 2 held"));
        view_->requests()->undo();
        COMPARE_LIBRARY(everything(), before);
    }

    // Forced from its menu, it is only that: neither the queue nor the rest of the series.
    void forcingTakesOnlyThat() {
        videos_->put(kFrieren, {1, 2}, {Place::Mega});
        leave(kFrieren, {1, 2});
        leave(kBebop, {1});
        QVERIFY(f_.manager->enqueueMany(kDandadan, {1}, titleOf(kDandadan),
                                        downloads::TaskOrigin::Automatic));
        const auto before = everything();
        f_.maxExtraForced = 0; // nothing of it starts, to compare
        view_->startEpisode(f_.manager->activeTaskFor(kFrieren, 2)->id, true);
        QCOMPARE(line(kFrieren), QStringLiteral("2 forced, 1 held"));
        QCOMPARE(line(kBebop), QStringLiteral("1 held"));
        QCOMPARE(line(kDandadan), QStringLiteral("1 in line"));
        QCOMPARE(told_.last(),
                 (QVariantList{
                     QStringLiteral("Descarga forzada: episodio 2 de Sousou no Frieren"), QString(),
                     QStringLiteral("Descarga forzada: episodio 2 de Sousou no Frieren"), false}));
        view_->requests()->undo();
        QCOMPARE(line(kFrieren), QStringLiteral("1 held, 2 held"));
        COMPARE_LIBRARY(everything(), before);
    }

    // Taken out, the episode is downloaded nowhere; the undo leaves every row as it was.
    void takingOutHasItsUndo() {
        leave(kFrieren, {1, 2});
        leave(kBebop, {1});
        QTRY_COMPARE(view_->count(), 3);
        const auto before = everything();
        const auto told = [this](const QString& text) {
            QCOMPARE(told_.takeLast(), (QVariantList{text, QString(), text, false}));
        };
        view_->removeEpisode(f_.manager->activeTaskFor(kFrieren, 2)->id);
        told(QStringLiteral("Quitado de Más tarde"));
        QCOMPARE(line(kFrieren), QStringLiteral("1 held"));
        view_->requests()->undo();
        COMPARE_LIBRARY(everything(), before);
        view_->remove(kFrieren);
        told(QStringLiteral("2 episodios quitados de Más tarde"));
        QCOMPARE(line(kFrieren), QString());
        QCOMPARE(line(kBebop), QStringLiteral("1 held"));
        view_->requests()->undo();
        COMPARE_LIBRARY(everything(), before);
        view_->remove();
        QTRY_COMPARE(view_->count(), 0);
        view_->requests()->undo();
        COMPARE_LIBRARY(everything(), before);
        QTRY_COMPARE(view_->count(), 3);
    }

    // Its picture and the names of its episodes are read once, and again when the library has
    // others.
    void namesAreReadOnceAndFollowTheLibrary() {
        leave(kFrieren, {1, 2});
        QTRY_COMPARE(view_->count(), 2);
        const auto title = [this] {
            return view_->series()->rows().first().episodes.first().title;
        };
        const auto asked = f_.database->statementCount();
        f_.manager->noteSize(f_.manager->activeTaskFor(kFrieren, 1)->id, 1000);
        const auto saved = f_.database->statementCount() - asked;
        f_.manager->noteSize(f_.manager->activeTaskFor(kFrieren, 2)->id, 1000);
        QTRY_COMPARE(view_->series()->rows().first().episodes.last().stateText,
                     app::display::bytes(1000));
        QCOMPARE(f_.database->statementCount() - asked, 2 * saved); // what saving them takes
        api::Episode named{.id = QStringLiteral("f1"), .number = 1};
        named.title = QStringLiteral("El final del viaje");
        QVERIFY(f_.library->syncEpisodes(kFrieren, {named}, false));
        service_->announce(kFrieren);
        QTRY_COMPARE(title(), QStringLiteral("El final del viaje"));
    }

    // It is there after a restart, with its hour, and still nothing of it starts by itself.
    void survivesARestart() {
        leave(kFrieren, {1, 2});
        view_->setStart(23 * 60);
        reopen();
        f_.manager->setQueueRunning(true);
        QTRY_COMPARE(view_->count(), 2);
        QCOMPARE(view_->startMinute(), 23 * 60);
        QCOMPARE(view_->startText(), QStringLiteral("Empiezan a las 23:00"));
        QTest::qWait(50);
        QCOMPARE(line(kFrieren), QStringLiteral("1 held, 2 held"));
    }

    // The hour is the next time it is that o'clock, and it is used once.
    void startsAtItsHour() {
        leave(kFrieren, {1, 2});
        QSignalSpy changed(view_.get(), &LaterView::startChanged);
        QCOMPARE(view_->startMinute(), -1);
        QCOMPARE(view_->startText(), QString());
        view_->setStart(17 * 60 + 30); // gone today
        QCOMPARE(settings_->laterStart(), QDateTime(QDate(2026, 12, 29), QTime(17, 30)));
        view_->setStart(18 * 60); // it is that o'clock
        QCOMPARE(settings_->laterStart(), QDateTime(QDate(2026, 12, 29), QTime(18, 0)));
        view_->setStart(23 * 60);
        QCOMPARE(settings_->laterStart(), QDateTime(QDate(2026, 12, 28), QTime(23, 0)));
        QCOMPARE(changed.size(), 3);
        // The night the clock goes back, 02:30 comes again half an hour before three.
        const QTimeZone madrid(QByteArrayLiteral("Europe/Madrid"));
        now_ = QDateTime(QDate(2026, 10, 25), QTime(0, 40), QTimeZone::UTC).toTimeZone(madrid);
        view_->setStart(2 * 60 + 30);
        QCOMPARE(settings_->laterStart(),
                 QDateTime(QDate(2026, 10, 25), QTime(1, 30), QTimeZone::UTC));
        view_->setStart(-1);
        QCOMPARE(view_->startMinute(), -1);

        now_ = QDateTime(QDate(2026, 12, 28), QTime(22, 59, 59, 900));
        view_->setStart(23 * 60);
        QTest::qWait(30);
        QCOMPARE(f_.manager->heldCount(), 2);
        now_ = now_.addMSecs(200);
        QTRY_COMPARE(f_.manager->heldCount(), 0);
        QCOMPARE(line(kFrieren), QStringLiteral("1 in line, 2 in line"));
        QCOMPARE(view_->startMinute(), -1);
        QCOMPARE(told_.size(), 1);
        QCOMPARE(told_.first().first().toString(),
                 QStringLiteral("2 episodios de Sousou no Frieren en cola. La cola está en pausa"));
        QVERIFY(!f_.manager->queueRunning()); // paused by the person, it waits with the rest
    }

    // Missed with AnimeHub closed, it starts as soon as it is open, and it is said why.
    void anHourMissedStartsOnOpening() {
        leave(kFrieren, {1, 2});
        view_->setStart(23 * 60);
        now_ = QDateTime(QDate(2026, 12, 28), QTime(22, 30));
        reopen();
        QCOMPARE(f_.manager->heldCount(), 2); // not yet
        QCOMPARE(view_->startMinute(), 23 * 60);
        now_ = QDateTime(QDate(2026, 12, 28), QTime(23, 20));
        reopen();
        QCOMPARE(line(kFrieren), QStringLiteral("1 in line, 2 in line"));
        QCOMPARE(view_->startMinute(), -1);
        QCOMPARE(told_.size(), 1);
        const auto said = told_.first().first().toString();
        QVERIFY2(said.startsWith(QStringLiteral("2 episodios de Sousou no Frieren en cola")),
                 qPrintable(said));
        QVERIFY2(said.endsWith(QStringLiteral("Empezaban a las 23:00")), qPrintable(said));
        view_->requests()->undo();
        QCOMPARE(line(kFrieren), QStringLiteral("1 held, 2 held"));
        QCOMPARE(view_->startMinute(), -1); // and it waits for the person
    }

    // The hour says what the queue will do by then, and the notice of what it did gives one alone.
    void theHourSaysWhatTheQueueWillDo() {
        const auto starts = QStringLiteral("Empiezan a las 23:00");
        const auto joins = QStringLiteral("Pasan a la cola a las 23:00");
        leave(kFrieren, {1, 2});
        QTRY_COMPARE(view_->count(), 2);
        f_.manager->setQueueRunning(true);
        view_->setStart(23 * 60);
        QCOMPARE(view_->startText(), starts);
        QSignalSpy changed(view_.get(), &LaterView::startChanged);
        f_.manager->setQueueRunning(false);
        QCOMPARE(view_->startText(), joins);
        QCOMPARE(changed.size(), 1);
        f_.manager->setQueueRunning(true);
        QCOMPARE(view_->startText(), starts);
        QCOMPARE(changed.size(), 2);

        // Whatever it is now, what counts is that hour.
        f_.nowLocal = [this] { return now_; };
        const auto opens = [this](int from, int to) {
            f_.schedule = {.mode = downloads::ScheduleMode::Window,
                           .startMinute = from * 60,
                           .endMinute = to * 60};
            f_.manager->evaluateSchedule();
        };
        opens(20, 23);
        QCOMPARE(view_->startText(), joins);
        opens(22, 7);
        QCOMPARE(view_->startText(), starts);
        opens(1, 7);
        QCOMPARE(view_->startText(), joins);
        changed.clear();
        settings_->setScheduleWindow(60, 7 * 60, downloads::kAllDaysMask);
        QVERIFY(!changed.isEmpty());
        QCOMPARE(view_->requests()->hourText(1, settings_->laterStart()),
                 QStringLiteral("Pasa a la cola a las 23:00"));

        now_ = QDateTime(QDate(2026, 12, 28), QTime(23, 20)); // the computer slept past it
        f_.manager->evaluateSchedule();
        view_->setStart(-1);
        settings_->setLaterStart(QDateTime(QDate(2026, 12, 28), QTime(23, 0)));
        QCOMPARE(f_.manager->heldCount(), 0);
        QCOMPARE(told_.takeLast().first().toString(),
                 QStringLiteral("2 episodios de Sousou no Frieren en cola. Empiezan a las 01:00"));
    }

    // An hour being chosen says its day, and that it only joins the queue when it does.
    void anHourBeingChosenSaysItsDay() {
        leave(kFrieren, {1, 2});
        QTRY_COMPARE(view_->count(), 2);
        f_.manager->setQueueRunning(true);
        const auto now = QDateTime(QDate(2026, 12, 28), QTime(18, 0)).toMSecsSinceEpoch();
        QCOMPARE(view_->chosenText(23 * 60, now), QStringLiteral("Hoy a las 23:00"));
        QCOMPARE(view_->chosenText(18 * 60, now), QStringLiteral("Mañana a las 18:00"));
        QCOMPARE(view_->chosenText(18 * 60, now - 1), QStringLiteral("Hoy a las 18:00"));
        f_.schedule = {.mode = downloads::ScheduleMode::Window,
                       .startMinute = 22 * 60,
                       .endMinute = 24 * 60 - 1};
        QCOMPARE(view_->chosenText(23 * 60, now), QStringLiteral("Hoy a las 23:00"));
        QCOMPARE(view_->chosenText(2 * 60, now),
                 QStringLiteral("Pasan a la cola mañana a las 02:00"));
        f_.manager->setQueueRunning(false);
        QCOMPARE(view_->chosenText(23 * 60, now),
                 QStringLiteral("Pasan a la cola hoy a las 23:00"));
        view_->removeEpisode(f_.manager->activeTaskFor(kFrieren, 2)->id);
        QTRY_COMPARE(view_->count(), 1);
        QCOMPARE(view_->chosenText(23 * 60, now), QStringLiteral("Pasa a la cola hoy a las 23:00"));
    }

    // With nothing left by then, it is forgotten: what is added after it waits for the person.
    void anHourWithNothingIsForgotten() {
        view_->setStart(23 * 60);
        now_ = QDateTime(QDate(2026, 12, 28), QTime(23, 1));
        reopen();
        QCOMPARE(view_->startMinute(), -1);
        leave(kFrieren, {1});
        QTest::qWait(80);
        QCOMPARE(f_.manager->heldCount(), 1);
    }
};

QTEST_MAIN(LaterViewTest)
#include "later_view_test.moc"
