#include "app/anime_view.h"
#include "app/display.h"
#include "app/library_model.h"
#include "app/up_next_view.h"

#include "support/library_dump.h"
#include "support/library_test_support.h"
#include "support/patient.h"

#include <QDir>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTest>

#include <functional>
#include <memory>

using namespace animehub;
using app::AnimeView;
using app::DownloadRequests;
using app::LibraryModel;
using app::UpNextView;
using downloads::TaskState;
using testing::everythingIn;
using testing::LibraryFixture;

namespace {

const auto kRun = QStringLiteral("run");
const auto kOne = QStringLiteral("one");
const auto kBefore = QStringLiteral("before");

enum class Queue { Running, Paused, OutOfHours };

// The pages that ask for downloads, over one library: "Run", of `count` episodes and the first one
// seen, "One", of two and one seen, and an episode of "Before" in the queue already.
struct World {
    LibraryFixture f;
    std::unique_ptr<playback::Player> player;
    std::unique_ptr<app::AppSettings> settings;
    std::unique_ptr<AnimeView> page;
    std::unique_ptr<LibraryModel> library;
    std::unique_ptr<UpNextView> playlist;
    QList<QVariantList> told;
    bool again = false; // the last one is the one before it, told again
    QList<QVariantList> questions;
    DownloadRequests* asked = nullptr; // the one that told

    bool open(bool later, Queue queue, int count = 3) {
        f.starts = !later;
        if (!f.add(kRun, QStringLiteral("Run"), count, 1) ||
            !f.add(kOne, QStringLiteral("One"), 2, 1) ||
            !f.add(kBefore, QStringLiteral("Before"), 1)) {
            return false;
        }
        if (queue == Queue::OutOfHours) {
            f.schedule = {.mode = downloads::ScheduleMode::StartAt,
                          .startAtUtc = QDateTime::currentDateTimeUtc().addSecs(5 * 3600)};
        }
        // Without its transfers starting: what is in line stays there.
        const bool queued = f.manager
                                ->enqueueMany(kBefore, {1}, QStringLiteral("Before"),
                                              downloads::TaskOrigin::Automatic)
                                .has_value();
        f.manager->setQueueRunning(queue != Queue::Paused);
        f.manager->evaluateSchedule();
        player = std::make_unique<playback::Player>(
            *f.repo, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        settings = std::make_unique<app::AppSettings>(
            f.root.filePath(QStringLiteral("settings.ini")), f.downloads);
        page = std::make_unique<AnimeView>(
            app::Services{*f.api, *f.service, *f.manager, *player, *settings});
        page->open(kRun);
        library = std::make_unique<LibraryModel>(*f.service, *f.manager, *f.api);
        playlist = std::make_unique<UpNextView>(*f.service, *f.manager, *player);
        for (auto* requests : {page->requests(), library->requests(), playlist->requests()}) {
            QObject::connect(requests, &DownloadRequests::told, requests,
                             [this, requests](const QString& text, const QString& way_out,
                                              const QString& change, bool problem, bool once_more) {
                                 told.append({text, way_out, change, problem});
                                 again = once_more;
                                 asked = requests;
                             });
            QObject::connect(
                requests, &DownloadRequests::confirmationNeeded, requests,
                [this, requests](const QString& title, const QString& text, const QString& action) {
                    questions.append({title, text, action});
                    asked = requests;
                });
        }
        return queued;
    }

    // Once the disk has said its room to whoever asked before.
    [[nodiscard]] bool looked() const {
        bool said = false;
        f.manager->readRoom(f.manager.get(), [&said] { said = true; });
        return QTest::qWaitFor([&said] { return said; });
    }
    // All that is kept, but for when the queue last wrote each row.
    [[nodiscard]] QStringList everything() const {
        return everythingIn(*f.db, {QStringLiteral("updated_at")});
    }
    // "before 1 queued, run 2 held": every download, in its order.
    [[nodiscard]] QString line() const {
        QStringList line;
        for (const auto& task : f.manager->tasks()) {
            line.append(QStringLiteral("%1 %2 %3")
                            .arg(task.slug)
                            .arg(task.number)
                            .arg(task.held                         ? QStringLiteral("held")
                                 : task.state == TaskState::Paused ? QStringLiteral("paused")
                                                                   : QStringLiteral("queued")));
        }
        return line.join(QStringLiteral(", "));
    }
};

using Way = std::function<void(World&)>;

} // namespace

// Every way of asking for a download, in every state of the queue and with both values of "Al
// añadir descargas": what goes in, what the queue keeps, what is said and how it is taken back.
class DownloadRequestsTest final : public QObject {
    Q_OBJECT

    static void ways() {
        QTest::addColumn<Way>("way");
        QTest::addColumn<QString>("what");
        QTest::addColumn<QString>("in"); // the episodes of it
        QTest::newRow("the button of the page")
            << Way([](World& w) { w.page->downloadUnwatched(); })
            << QStringLiteral("2 episodios de Run") << QStringLiteral("run 2, run 3");
        QTest::newRow("also the watched ones, in its menu")
            << Way([](World& w) { w.page->downloadMissing(); })
            << QStringLiteral("3 episodios de Run") << QStringLiteral("run 1, run 2, run 3");
        QTest::newRow("a range, in its menu")
            << Way([](World& w) { w.page->downloadRange(1, 2); })
            << QStringLiteral("2 episodios de Run") << QStringLiteral("run 1, run 2");
        QTest::newRow("the row of an episode")
            << Way([](World& w) { w.page->download(2); }) << QStringLiteral("Episodio 2 de Run")
            << QStringLiteral("run 2");
        QTest::newRow("the chosen episodes") << Way([](World& w) {
            w.page->episodes()->toggle(3, false);
            w.page->episodes()->toggle(1, false);
            w.page->downloadSelection();
        }) << QStringLiteral("2 episodios de Run")
                                             << QStringLiteral("run 1, run 3");
        QTest::newRow("a card") << Way([](World& w) { w.library->downloadPendingOf(kRun); })
                                << QStringLiteral("2 episodios de Run")
                                << QStringLiteral("run 2, run 3");
        QTest::newRow("the menu of a card")
            << Way([](World& w) { w.library->downloadWork(kRun, QStringLiteral("Run"), {}, {2}); })
            << QStringLiteral("Episodio 2 de Run") << QStringLiteral("run 2");
        QTest::newRow("all to download, in Inicio and Descargas")
            << Way([](World& w) { w.library->downloadPending(); })
            << QStringLiteral("3 episodios de 2 animes") << QStringLiteral("one 2, run 2, run 3");
        QTest::newRow("the chosen animes")
            << Way([](World& w) { w.library->downloadWorks({kRun, kOne}, false); })
            << QStringLiteral("3 episodios de 2 animes") << QStringLiteral("run 2, run 3, one 2");
        QTest::newRow("the chosen animes, also the watched ones")
            << Way([](World& w) { w.library->downloadWorks({kRun, kOne}, true); })
            << QStringLiteral("5 episodios de 2 animes")
            << QStringLiteral("run 1, run 2, run 3, one 1, one 2");
        QTest::newRow("a row of the playlist")
            << Way([](World& w) { w.playlist->act(0); }) << QStringLiteral("Episodio 3 de Run")
            << QStringLiteral("run 3");
        QTest::newRow("all of the playlist")
            << Way([](World& w) { w.playlist->downloadMissing(); })
            << QStringLiteral("2 episodios de 2 animes") << QStringLiteral("run 3, one 2");
    }

private slots:
    void init() {
        QGuiApplication::styleHints()->setMouseDoubleClickInterval(0); // each press is its own
    }

    // The button that leaves an episode for later starts it from then on: a double press on it
    // leaves it there, and its notice still starts it at once.
    void aDoublePressLeavesItForLater() {
        World w;
        QVERIFY(w.open(true, Queue::Paused));
        QGuiApplication::styleHints()->setMouseDoubleClickInterval(60'000);
        const auto held = [&w](double number) {
            const auto task = w.f.manager->activeTaskFor(kRun, number);
            return task && task->held;
        };
        w.page->download(2);
        w.page->download(2);
        QVERIFY(held(2));
        QCOMPARE(w.told.size(), 1);
        w.page->requests()->proceed();
        QVERIFY(!held(2));
        w.page->download(3);
        QTRY_COMPARE(w.library->selection({kRun}).value(QStringLiteral("missing")).toInt(), 1);
        w.library->downloadPendingOf(kRun); // a press on something else
        QVERIFY(!held(3));
        w.page->download(1);
        QVERIFY(held(1));
        QGuiApplication::styleHints()->setMouseDoubleClickInterval(0);
        w.page->download(1);
        QVERIFY(!held(1));
    }

    void everyWaySaysTheSame_data() {
        ways();
    }
    void everyWaySaysTheSame() {
        QFETCH(Way, way);
        QFETCH(QString, what);
        QFETCH(QString, in);
        const bool one = in.count(u',') == 0;
        for (const bool later : {false, true}) {
            for (const auto queue : {Queue::Running, Queue::Paused, Queue::OutOfHours}) {
                World w;
                QVERIFY(w.open(later, queue));
                w.playlist->append(kRun, {3});
                w.playlist->append(kOne, {2});
                w.playlist->setActive(true);
                QTRY_COMPARE(w.playlist->missingCount(), 2);
                const auto before = w.everything();
                const auto button = w.page->batchDownloadText();
                QCOMPARE(w.line(), QStringLiteral("before 1 queued"));
                way(w);

                // One notice, with why it waits and the way out of it.
                QCOMPARE(w.questions.size(), 0);
                QCOMPARE(w.told.size(), 1);
                const auto hour = app::display::time(w.f.schedule.startAtUtc.toLocalTime());
                const auto said = later ? what + QStringLiteral(" en Descargas, para más tarde")
                                  : queue == Queue::Paused
                                      ? what + QStringLiteral(" en cola. La cola está en pausa")
                                  : queue == Queue::OutOfHours
                                      ? what + QStringLiteral(" en cola. ") +
                                            (one ? QStringLiteral("Empieza a las ")
                                                 : QStringLiteral("Empiezan a las ")) +
                                            hour
                                      : what + QStringLiteral(" en cola");
                const auto way_out = later                        ? QStringLiteral("Descargar")
                                     : queue == Queue::Paused     ? QStringLiteral("Reanudar cola")
                                     : queue == Queue::OutOfHours ? QStringLiteral("Iniciar ahora")
                                                                  : QString();
                const auto change = what + (later ? QStringLiteral(" en Descargas, para más tarde")
                                                  : QStringLiteral(" en cola"));
                QCOMPARE(w.told.first(), (QVariantList{said, way_out, change, false}));
                QVERIFY(!w.again);

                // It goes after what was there, which stays as it was, and so does the queue.
                const auto mark = later ? QStringLiteral(" held") : QStringLiteral(" queued");
                const auto line = QStringLiteral("before 1 queued, ") +
                                  QString(in).replace(QStringLiteral(","), mark + u',') + mark;
                QCOMPARE(w.line(), line);
                QCOMPARE(w.f.manager->queueRunning(), queue != Queue::Paused);
                QCOMPARE(w.f.manager->scheduleBlocked(), queue == Queue::OutOfHours);

                // Every table as it was, once.
                w.asked->undo();
                COMPARE_LIBRARY(w.everything(), before);
                w.asked->undo();
                COMPARE_LIBRARY(w.everything(), before);

                // And the way out goes on with it.
                w.told.clear();
                QTRY_COMPARE(w.playlist->missingCount(), 2);
                QTRY_COMPARE(w.page->batchDownloadText(), button);
                way(w);
                QCOMPARE(w.told.size(), 1);
                w.told.clear();
                w.asked->proceed();
                QCOMPARE(w.f.manager->heldCount(), 0);
                if (later) {
                    // Said again, with the queue as it is.
                    QCOMPARE(w.told.size(), 1);
                    QVERIFY(w.told.first().first().toString().startsWith(
                        what + QStringLiteral(" en cola")));
                } else {
                    QVERIFY(w.f.manager->queueRunning() && !w.f.manager->scheduleBlocked());
                }
            }
        }
    }

    // It goes in all the same: said once the disk answers, with how much is missing and the way to
    // what there is to clean. What is for later takes no room until it starts.
    void whatDoesNotFitIsSaid_data() {
        ways();
    }
    void whatDoesNotFitIsSaid() {
        QFETCH(Way, way);
        QFETCH(QString, what);
        const auto missing = QStringLiteral(". No cabe todo en el disco. Faltan aprox. 268 MB");
        for (const bool later : {false, true}) {
            for (const auto queue : {Queue::Running, Queue::Paused, Queue::OutOfHours}) {
                World w;
                *w.f.room = 0;
                QVERIFY(w.open(later, queue));
                w.playlist->append(kRun, {3});
                w.playlist->append(kOne, {2});
                w.playlist->setActive(true);
                QTRY_COMPARE(w.playlist->missingCount(), 2);
                const auto before = w.everything();
                way(w);
                QCOMPARE(w.told.size(), 1);
                QVERIFY(w.looked());
                if (later) {
                    QCOMPARE(w.told.size(), 1);
                    w.asked->proceed();
                    QCOMPARE(w.told.size(), 2);
                    QVERIFY(w.looked());
                    w.told.removeFirst();
                }
                QCOMPARE(w.told.size(), 2);
                QVERIFY(w.told.first().first().toString().startsWith(what +
                                                                     QStringLiteral(" en cola")));
                QCOMPARE(w.told.last(), (QVariantList{w.told.first().first().toString() + missing,
                                                      QStringLiteral("Almacenamiento"),
                                                      what + QStringLiteral(" en cola"), true}));
                QVERIFY(w.again);

                const auto line = w.line();
                QSignalSpy storage(w.asked, &DownloadRequests::storageAsked);
                w.asked->proceed();
                QCOMPARE(storage.size(), 1);
                QCOMPARE(w.line(), line);
                QCOMPARE(w.f.manager->queueRunning(), queue != Queue::Paused);
                w.asked->undo();
                if (!later) { // else, back for later
                    COMPARE_LIBRARY(w.everything(), before);
                }
                QVERIFY(w.looked());
                QCOMPARE(w.told.size(), 2);
            }
        }
    }
    // The disk answers for the last notice: neither what was taken back meanwhile, nor what was
    // left for later, nor what fits is said again.
    void onlyTheLastNoticeSaysWhatDoesNotFit() {
        World w;
        *w.f.room = 0;
        QVERIFY(w.open(false, Queue::Paused));
        const auto told = [&w] {
            QStringList told;
            for (const auto& notice : std::exchange(w.told, {})) {
                told.append(notice.first().toString());
            }
            return told;
        };
        const auto queued = [](int number) {
            return QStringLiteral("Episodio %1 de Run en cola").arg(number);
        };
        const auto paused = QStringLiteral(". La cola está en pausa");
        const auto missing = QStringLiteral(". No cabe todo en el disco. Faltan aprox. 268 MB");

        w.page->download(2);
        w.asked->undo();
        QVERIFY(w.looked());
        QCOMPARE(told(), QStringList{queued(2) + paused});

        // Nor what was there and is, once taken back, stopped as it was.
        w.page->download(2);
        const auto id = w.f.manager->activeTaskFor(kRun, 2)->id;
        w.f.manager->pause(id);
        QVERIFY(w.looked());
        told();
        w.page->download(2);
        w.asked->undo();
        QCOMPARE(w.f.manager->task(id)->state, TaskState::Paused);
        QVERIFY(w.looked());
        QCOMPARE(told(), QStringList{queued(2) + paused});

        w.page->download(2);
        w.page->download(3);
        w.asked->moveToLater({id});
        QVERIFY(w.looked());
        QCOMPARE(told(), (QStringList{queued(2) + paused, queued(3) + paused,
                                      QStringLiteral("Movido a Más tarde")}));

        w.page->download(1);
        w.asked->removeFromLater({id});
        QVERIFY(w.looked());
        QCOMPARE(told(), (QStringList{queued(1) + paused, QStringLiteral("Quitado de Más tarde")}));

        // The line does not fit, but what is added is not to go.
        w.f.starts = false;
        emit w.f.manager->addingChanged();
        w.page->download(2);
        QVERIFY(w.looked());
        QCOMPARE(told(),
                 QStringList{QStringLiteral("Episodio 2 de Run en Descargas, para más tarde")});
        w.asked->proceed();
        w.asked->proceed(); // the queue goes on before the disk answers: it is said as it is then
        QVERIFY(w.looked());
        QCOMPARE(told(), (QStringList{queued(2) + paused, queued(2) + missing}));

        *w.f.room = 1LL << 40;
        w.f.starts = true;
        emit w.f.manager->addingChanged();
        w.library->downloadWork(kOne, QStringLiteral("One"), {}, {2});
        QVERIFY(w.looked());
        QCOMPARE(told(), QStringList{QStringLiteral("Episodio 2 de One en cola")});
    }

    // Many at once are asked first, by all of them alike and by none that asked already.
    void everyWayAsksFirstWhenTheyAreMany_data() {
        QTest::addColumn<Way>("way");
        QTest::addColumn<QString>("what");
        QTest::addColumn<int>("episodes");
        const auto rest = QStringLiteral("28 episodios de Run");
        QTest::newRow("the button of the page")
            << Way([](World& w) { w.page->downloadUnwatched(); }) << rest << 28;
        QTest::newRow("the chosen episodes") << Way([](World& w) {
            w.page->episodes()->selectAll();
            w.page->downloadSelection();
        }) << QStringLiteral("29 episodios de Run")
                                             << 29;
        QTest::newRow("a card") << Way([](World& w) { w.library->downloadPendingOf(kRun); }) << rest
                                << 28;
        QTest::newRow("the menu of a card") << Way([](World& w) {
            QList<double> numbers;
            for (int number = 2; number <= 29; ++number) {
                numbers.append(number);
            }
            w.library->downloadWork(kRun, QStringLiteral("Run"), {}, numbers);
        }) << rest << 28;
        QTest::newRow("all to download, in Inicio and Descargas")
            << Way([](World& w) { w.library->downloadPending(); }) << QStringLiteral("29 episodios")
            << 29;
        QTest::newRow("the chosen animes")
            << Way([](World& w) { w.library->downloadWorks({kRun, kOne}, true); })
            << QStringLiteral("31 episodios") << 31;
        QTest::newRow("all of the playlist") << Way([](World& w) {
            QList<double> numbers;
            for (int number = 1; number <= 25; ++number) {
                numbers.append(number);
            }
            w.playlist->append(kRun, numbers);
            w.playlist->setActive(true);
            QTRY_COMPARE(w.playlist->missingCount(), 25);
            w.playlist->downloadMissing();
        }) << QStringLiteral("25 episodios de Run")
                                             << 25;
    }
    void everyWayAsksFirstWhenTheyAreMany() {
        QFETCH(Way, way);
        QFETCH(QString, what);
        QFETCH(int, episodes);
        for (const bool later : {false, true}) {
            World w;
            QVERIFY(w.open(later, Queue::Running, 29));
            way(w);
            QCOMPARE(w.questions.size(), 1);
            QCOMPARE(w.questions.first().at(0).toString(),
                     later ? QStringLiteral("¿Añadir ") + what + QStringLiteral(" a descargas?")
                           : QStringLiteral("¿Descargar ") + what + QLatin1Char('?'));
            QVERIFY(w.questions.first().at(1).toString().contains(
                QDir::toNativeSeparators(w.f.downloads)));
            QCOMPARE(w.questions.first().at(2).toString(),
                     later ? QStringLiteral("Añadir a descargas") : QStringLiteral("Descargar"));
            QCOMPARE(w.told.size(), 0);
            QCOMPARE(w.line(), QStringLiteral("before 1 queued"));
            w.asked->confirm();
            QCOMPARE(w.told.size(), 1);
            QCOMPARE(w.f.manager->tasks().size(), episodes + 1);
            w.asked->confirm(); // once
            QCOMPARE(w.told.size(), 1);
        }
    }
    // The question that waits for the disk is about what it says, whatever is asked for meanwhile;
    // and each of those counts.
    void aQuestionIsAboutWhatItSays() {
        testing::SleepingDisk disk;
        World w;
        QVERIFY(w.open(false, Queue::Paused, 30));
        w.f.service->setWhereabouts(disk.whereabouts());
        disk.sleep();
        w.page->downloadMissing();
        w.page->open(kOne);
        w.page->download(2);
        w.page->download(1);
        QCOMPARE(w.questions.size(), 0);
        disk.wake();
        QTRY_COMPARE(w.questions.size(), 1);
        QTRY_VERIFY(w.line().endsWith(QStringLiteral("one 1 queued, one 2 queued")));
        QVERIFY(w.questions.first().first().toString().contains(QStringLiteral("de Run")));
        QVERIFY(!w.line().contains(QStringLiteral("run ")));
        w.page->requests()->confirm();
        QVERIFY(w.line().contains(QStringLiteral("run 30 queued")));
        w.f.service->setWhereabouts({});
    }

    void aRangeWasAskedAlready() {
        World w;
        QVERIFY(w.open(false, Queue::Running, 29));
        w.page->downloadRange(1, 29);
        QCOMPARE(w.questions.size(), 0);
        QCOMPARE(w.f.manager->tasks().size(), 30);
    }
    void twentyFourAreNotMany() {
        World w;
        QVERIFY(w.open(false, Queue::Running, 25));
        w.page->downloadUnwatched();
        QCOMPARE(w.questions.size(), 0);
        QCOMPARE(w.told.first().first().toString(), QStringLiteral("24 episodios de Run en cola"));
    }

    // Asked again, with some of them there and all of them there.
    void whatIsThereIsNotAddedTwice() {
        World w;
        QVERIFY(w.open(false, Queue::Running));
        const auto ask = [&w](const QList<double>& numbers) {
            w.told.clear();
            w.library->downloadWork(kRun, QStringLiteral("Run"), {}, numbers);
            return w.told.isEmpty() ? QVariantList() : w.told.first();
        };
        QCOMPARE(ask({}), QVariantList());
        ask({2});
        const auto with_two = w.everything();
        QCOMPARE(ask({2, 3}),
                 (QVariantList{QStringLiteral("Episodio 3 de Run en cola. 1 ya estaba"), QString(),
                               QStringLiteral("Episodio 3 de Run en cola"), false}));
        w.asked->undo(); // the one that was there stays
        COMPARE_LIBRARY(w.everything(), with_two);
        QCOMPARE(ask({2}),
                 (QVariantList{QStringLiteral("Ya está en cola"), QString(), QString(), false}));
        ask({3});
        QCOMPARE(ask({2, 3}),
                 (QVariantList{QStringLiteral("Ya están en cola"), QString(), QString(), false}));
        QCOMPARE(w.f.manager->tasks().size(), 3);
        w.asked->undo(); // nothing was done since the third went in
        COMPARE_LIBRARY(w.everything(), with_two);
    }

    // Gone on with since, whole: there is nothing to take back, and it says so. A part of it goes.
    void whatWentOnIsNotTakenBack() {
        const auto undone = [](World& w) {
            const QSignalSpy declined(w.asked, &DownloadRequests::undoDeclined);
            w.asked->undo();
            return declined.isEmpty();
        };
        for (const bool whole : {true, false}) {
            World w;
            QVERIFY(w.open(false, Queue::Paused));
            w.page->downloadRange(whole ? 2 : 1, 2);
            auto task = w.f.manager->activeTaskFor(kRun, 2).value();
            task.state = TaskState::Completed;
            QVERIFY(w.f.queue->save(task));
            w.f.manager->start(true);
            const auto ended = w.everything();
            QCOMPARE(undone(w), !whole);
            QCOMPARE(w.everything() == ended, whole);
            QCOMPARE(w.f.manager->task(task.id)->state, TaskState::Completed);
            QVERIFY(!w.f.manager->activeTaskFor(kRun, 1));
        }
        World w;
        QVERIFY(w.open(false, Queue::Paused));
        const auto id = [&w] { return w.f.manager->activeTaskFor(kRun, 3)->id; };
        w.page->download(3);
        w.page->requests()->moveToLater({id()});
        w.f.manager->release({id()}, false);
        QVERIFY(!undone(w));
        w.page->requests()->moveToLater({id()});
        w.page->requests()->removeFromLater({id()});
        QVERIFY(
            w.f.manager->enqueue(kRun, 3, QStringLiteral("Run"), downloads::TaskOrigin::Automatic));
        const auto again = w.everything();
        QVERIFY(!undone(w));
        COMPARE_LIBRARY(w.everything(), again);
    }

    // Kept for later as a work, with an episode of it in "Más tarde": asked for, it starts; and
    // taken back, it waits again.
    void aWorkForLaterStartsWithItsDownload() {
        World w;
        QVERIFY(w.open(true, Queue::Paused));
        w.page->download(3);
        for (const auto& ask : {Way([](World& w) { w.page->resumeDownload(3); }),
                                Way([](World& w) { w.page->download(3); }), Way([](World& w) {
                                    w.library->downloadWork(kRun, QStringLiteral("Run"), {}, {3});
                                })}) {
            QVERIFY(w.f.service->saveForLater(*w.f.repo->anime(kRun).value()));
            const auto before = w.everything();
            ask(w);
            QCOMPARE(w.f.manager->heldCount(), 0);
            QVERIFY(!w.f.repo->anime(kRun).value()->watchLater);
            w.asked->undo();
            COMPARE_LIBRARY(w.everything(), before);
        }
    }

    // Paused or failed, it is what the person asks to go on with; left for later, only without
    // anything new beside it. Taken back, it is as it was.
    void whatWasStoppedGoesOn() {
        World w;
        QVERIFY(w.open(false, Queue::Running));
        w.library->downloadWork(kRun, QStringLiteral("Run"), {}, {2});
        const auto id = w.f.manager->activeTaskFor(kRun, 2)->id;
        w.f.manager->pause(id);
        const auto paused = w.everything();
        w.library->downloadWork(kRun, QStringLiteral("Run"), {}, {2});
        QCOMPARE(w.told.last().first().toString(), QStringLiteral("Episodio 2 de Run en cola"));
        QCOMPARE(w.f.manager->task(id)->state, TaskState::Queued);
        w.asked->undo();
        COMPARE_LIBRARY(w.everything(), paused);
    }
    // What JDownloader has goes on there, with the queue stopped and whatever is chosen.
    void whatJDownloaderHasIsNotSaidToWait() {
        for (const bool later : {false, true}) {
            // Without its answer it is not sent again: it is where it was.
            for (const bool answered : {true, false}) {
                World w;
                QVERIFY(w.open(later, Queue::Paused));
                w.page->download(2);
                w.told.clear();
                auto there = *w.f.manager->activeTaskFor(kRun, 2);
                there.state = TaskState::Failed;
                there.held = false;
                there.engine = downloads::DownloadEngine::JDownloaderLocal;
                there.engineEndpoint = QStringLiteral("http://127.0.0.1:1"); // nobody
                there.engineSubmission = QStringLiteral("sent");
                there.engineJobId = answered ? 7 : 0;
                QVERIFY(w.f.queue->save(there));
                w.f.manager->start(true);
                w.library->downloadWork(kRun, QStringLiteral("Run"), {}, {2});
                QCOMPARE(w.told,
                         (QList<QVariantList>{
                             {answered ? QStringLiteral("Episodio 2 de Run en cola")
                                       : QStringLiteral("Ya está en Descargas"),
                              QString(),
                              answered ? QStringLiteral("Episodio 2 de Run en cola") : QString(),
                              false}}));
            }
        }
    }
    void whatWasLeftForLaterStartsByItself() {
        World w;
        QVERIFY(w.open(true, Queue::Running));
        const auto ask = [&w](const QList<double>& numbers) {
            w.library->downloadWork(kRun, QStringLiteral("Run"), {}, numbers);
            return w.told.takeLast().first().toString();
        };
        QCOMPARE(ask({2}), QStringLiteral("Episodio 2 de Run en Descargas, para más tarde"));
        QCOMPARE(ask({2, 3}),
                 QStringLiteral("Episodio 3 de Run en Descargas, para más tarde. 1 ya estaba"));
        QCOMPARE(w.f.manager->heldCount(), 2);
        const auto held = w.everything();
        QCOMPARE(ask({2}), QStringLiteral("Episodio 2 de Run en cola"));
        QCOMPARE(w.line(), QStringLiteral("before 1 queued, run 2 queued, run 3 held"));
        w.asked->undo();
        COMPARE_LIBRARY(w.everything(), held);
        // Started by the person, it is theirs: nothing leaves it for later again.
        QCOMPARE(ask({2, 3}), QStringLiteral("2 episodios de Run en cola"));
        QCOMPARE(w.f.manager->heldCount(), 0);
    }

    // What the buttons ask for and what they say is one thing, whatever is there already.
    void theButtonSaysWhatItDoes() {
        World w;
        QVERIFY(w.open(false, Queue::Running));
        QTRY_COMPARE(w.page->batchDownloadText(), QStringLiteral("Descargar restantes (2)"));
        w.f.starts = false;
        emit w.f.manager->addingChanged(); // Ajustes, with the page open
        QTRY_COMPARE(w.page->batchDownloadText(),
                     QStringLiteral("Añadir restantes a descargas (2)"));
        w.page->download(2);
        QTRY_COMPARE(w.page->batchDownloadText(), QStringLiteral("Añadir ep. 3 a descargas"));
        w.page->download(3);
        // Nothing else to add: it starts them.
        QTRY_COMPARE(w.page->batchDownloadText(), QStringLiteral("Descargar restantes (2)"));
        QTRY_VERIFY(!w.page->hasDownloads());
        w.page->downloadUnwatched();
        QCOMPARE(w.f.manager->heldCount(), 0);
        QTRY_VERIFY(w.page->hasDownloads());
    }

    // A title as long as they come leaves room for the rest of the notice.
    void aLongTitleIsCut() {
        World w;
        QVERIFY(w.open(false, Queue::Paused));
        QVERIFY(w.f.add(QStringLiteral("long"), QString(200, u'x'), 2));
        w.library->downloadWork(QStringLiteral("long"), QString(200, u'x'), {}, {1});
        const auto said = w.told.last().first().toString();
        QCOMPARE(said, QStringLiteral("Episodio 1 de ") + QString(59, u'x') +
                           QStringLiteral("… en cola. La cola está en pausa"));
    }

    // From the queue to "Más tarde", the series or an episode, with either value of the setting:
    // said, and taken back with every table as it was.
    void whatIsInTheQueueIsMovedToLater() {
        for (const bool later : {false, true}) {
            for (const auto queue : {Queue::Running, Queue::Paused, Queue::OutOfHours}) {
                World w;
                QVERIFY(w.open(later, queue));
                QVERIFY(!w.page->canMoveToLater());
                w.page->moveToLater();
                QCOMPARE(w.told.size(), 0);
                w.page->downloadUnwatched();
                if (later) {
                    w.asked->proceed();
                }
                QCOMPARE(w.line(), QStringLiteral("before 1 queued, run 2 queued, run 3 queued"));
                QTRY_VERIFY(w.page->canMoveToLater());
                QVERIFY(w.page->canMoveToLater(3) && !w.page->canMoveToLater(1));
                const auto before = w.everything();
                w.told.clear();

                w.page->moveToLater();
                QCOMPARE(w.told, (QList<QVariantList>{{QStringLiteral("2 episodios movidos a "
                                                                      "Más tarde"),
                                                       QString(),
                                                       QStringLiteral("2 episodios movidos a "
                                                                      "Más tarde"),
                                                       false}}));
                QCOMPARE(w.line(), QStringLiteral("before 1 queued, run 2 held, run 3 held"));
                QTRY_VERIFY(!w.page->canMoveToLater());
                w.asked->undo();
                COMPARE_LIBRARY(w.everything(), before);

                w.f.heldStart = QDateTime(QDate(2026, 12, 28), QTime(23, 0));
                QTRY_VERIFY(w.page->canMoveToLater(3));
                w.page->moveToLater(3);
                QCOMPARE(w.told.last().first().toString(),
                         queue == Queue::Running
                             ? QStringLiteral("Movido a Más tarde. Empieza a las 23:00")
                             : QStringLiteral("Movido a Más tarde. Pasa a la cola a las 23:00"));
                QCOMPARE(w.told.last().at(2).toString(), QStringLiteral("Movido a Más tarde"));
                QCOMPARE(w.line(), QStringLiteral("before 1 queued, run 2 queued, run 3 held"));
                w.asked->undo();
                COMPARE_LIBRARY(w.everything(), before);
                w.asked->undo();
                COMPARE_LIBRARY(w.everything(), before);
                QCOMPARE(w.f.manager->queueRunning(), queue != Queue::Paused);
            }
        }
    }

    // With an hour for what is left for later, the notice says it.
    void theHourIsSaid() {
        World w;
        w.f.heldStart = QDateTime(QDate(2026, 12, 28), QTime(23, 0));
        QVERIFY(w.open(true, Queue::Running));
        w.page->download(2);
        QCOMPARE(
            w.told.last().first().toString(),
            QStringLiteral("Episodio 2 de Run en Descargas, para más tarde. Empieza a las 23:00"));
    }
};

QTEST_MAIN(DownloadRequestsTest)
#include "download_requests_test.moc"
