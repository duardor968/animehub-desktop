#include "app/display.h"
#include "app/downloads_selection.h"

#include "support/library_dump.h"
#include "support/sized_videos.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTest>

#include <algorithm>
#include <numeric>

using namespace animehub;
using namespace animehub::testing;
using app::DownloadsSelection;
using app::DownloadsView;
using downloads::TaskState;
using Main = DownloadsSelection::Main;
using Section = DownloadsSelection::Section;
using Place = SizedVideos::Place;

namespace {

QString nameOf(int index) {
    return QStringLiteral("s%1").arg(index, 2, 10, QLatin1Char('0'));
}

// Descargas over a queue of its own, with nothing out of this computer. Its transfer engine is not
// ready unless a test says so: what goes in line stays there.
struct World {
    FakeDownloadFixture f;
    std::unique_ptr<library::LibraryService> service;
    std::unique_ptr<playback::Player> player;
    std::unique_ptr<app::AppSettings> settings;
    std::unique_ptr<downloads::HeldSizes> sizes;
    std::unique_ptr<DownloadsView> view;
    std::unique_ptr<app::LaterView> later;
    std::unique_ptr<DownloadsSelection> selection;
    // Everything told, and the questions asked.
    QStringList told;
    QList<QStringList> asked;
    int completed = 0;    // one after another
    QList<qint64> beside; // of each file sent to the bin, what went before it in the same action

    void init() {
        QGuiApplication::styleHints()->setMouseDoubleClickInterval(0); // each press is its own
        f.init(false);
        f.undoTime = std::chrono::minutes(1);
        f.jdEndpoint = closedPort();
        service = std::make_unique<library::LibraryService>(
            *f.library, *f.api, nullptr,
            [this](const QString& path,
                   qint64 before) -> std::expected<QString, platform::TrashProblem> {
                beside.append(before);
                const auto kept =
                    f.root->filePath(QStringLiteral("bin-") + QFileInfo(path).fileName());
                if (path.contains(QStringLiteral("stuck")) || !QFile::rename(path, kept)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return kept;
            },
            [](const QString& from, const QString& to) { return QFile::rename(from, to); },
            [](const QString& /*path*/) { return false; });
        player = std::make_unique<playback::Player>(
            *f.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        settings = std::make_unique<app::AppSettings>(
            f.root->filePath(QStringLiteral("settings.ini")), f.downloadsDir);
    }

    void open(bool ready = false) {
        f.beforeStart = [this, ready] { f.engine->setAutoReady(ready); };
        f.makeManager();
        view = std::make_unique<DownloadsView>(*f.manager, *service, *player, *settings);
        sizes = std::make_unique<downloads::HeldSizes>(*f.manager, *f.api, *f.mega, *f.pixeldrain);
        later = std::make_unique<app::LaterView>(*f.manager, *service, *settings, *sizes);
        selection = std::make_unique<DownloadsSelection>();
        selection->setDownloads(view.get());
        selection->setLater(later.get());
        const auto tell = [this](const QString& text) { told.append(text); };
        QObject::connect(view.get(), &DownloadsView::undoable, view.get(), tell);
        QObject::connect(view.get(), &DownloadsView::message, view.get(), tell);
        QObject::connect(view->requests(), &app::DownloadRequests::told, view.get(), tell);
        QObject::connect(later->requests(), &app::DownloadRequests::told, later.get(), tell);
        QObject::connect(
            selection.get(), &DownloadsSelection::removalAsked, selection.get(),
            [this](const QString& question, const QString& detail, const QString& action) {
                asked.append({question, detail, action});
            });
    }

    ~World() {
        selection.reset();
        later.reset();
        sizes.reset();
        view.reset();
        f.cleanup();
        settings.reset();
        player.reset();
        service.reset();
    }

    void add(const QString& slug, double number, TaskState state,
             const std::function<void(downloads::Task&)>& change = {},
             downloads::DownloadEngine engine = downloads::DownloadEngine::Native) {
        auto task = f.repository->create(
            slug, number, slug.toUpper(), api::Audio::Sub, downloads::TaskOrigin::Manual,
            QDir(f.downloadsDir).filePath(QStringLiteral("%1/%1 - %2").arg(slug).arg(number)),
            engine, QStringLiteral("http://127.0.0.1:1"));
        QVERIFY(task);
        task->state = state;
        if (state == TaskState::Completed) {
            task->finishedAt = QDateTime::fromSecsSinceEpoch(1'700'000'000 + ++completed);
        }
        if (change) {
            change(*task);
        }
        QVERIFY(f.repository->save(*task));
    }
    void addOnDisk(const QString& slug, double number, const QString& name) {
        library::AnimeRecord anime;
        anime.slug = slug;
        anime.title = slug.toUpper();
        QVERIFY(f.library->saveSnapshot(anime));
        const auto path =
            QDir(f.downloadsDir).filePath(slug + u'/' + name + QStringLiteral(".mp4"));
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("video") == 5);
        file.close();
        add(slug, number, TaskState::Completed, [&path](downloads::Task& task) {
            task.targetPath = path;
            task.bytesDone = task.bytesTotal = 5;
        });
        QVERIFY(f.library->setEpisodeFile(slug, number, path, 5));
    }

    // `count` series of five episodes, one of each kind after another: in line; paused in part;
    // failed in part; waiting for MEGA; paused half way; with one that JDownloader has; waiting for
    // the connection; and finished in part.
    void fill(int count) {
        const auto later_on = QDateTime::currentDateTimeUtc().addSecs(3600);
        const auto half = [](downloads::Task& task) {
            task.bytesDone = 40'000'000;
            task.bytesTotal = 100'000'000;
            task.provider = api::Provider::Pixeldrain;
        };
        const auto broken = [](downloads::Task& task) {
            task.issue = downloads::TaskIssue::SourceRemoved;
        };
        for (int index = 0; index < count; ++index) {
            for (int number = 1; number <= 5; ++number) {
                const auto slug = nameOf(index);
                switch (index % 8) {
                case 0:
                    add(slug, number, TaskState::Queued);
                    break;
                case 1:
                    add(slug, number, number <= 3 ? TaskState::Paused : TaskState::Queued);
                    break;
                case 2:
                    number <= 2 ? add(slug, number, TaskState::Failed, broken)
                                : add(slug, number, TaskState::Queued);
                    break;
                case 3:
                    number == 1 ? add(slug, number, TaskState::Waiting,
                                      [&](downloads::Task& task) {
                                          half(task);
                                          task.provider = api::Provider::Mega;
                                          task.issue = downloads::TaskIssue::Quota;
                                          task.issueDetail = downloads::kMegaStatedTime;
                                          task.retryAt = later_on;
                                      })
                                : add(slug, number, TaskState::Queued);
                    break;
                case 4:
                    add(slug, number, TaskState::Paused, half);
                    break;
                case 5:
                    number == 1 ? add(
                                      slug, number, TaskState::Downloading,
                                      [&](downloads::Task& task) {
                                          half(task);
                                          task.engineSubmission = QStringLiteral("intent");
                                          task.enginePhase = QStringLiteral("transferring");
                                          task.engineJobId = 42;
                                      },
                                      downloads::DownloadEngine::JDownloaderLocal)
                                : add(slug, number, TaskState::Queued);
                    break;
                case 6:
                    number == 1 ? add(slug, number, TaskState::Waiting,
                                      [&](downloads::Task& task) {
                                          task.issue = downloads::TaskIssue::Network;
                                          task.retryAt = later_on;
                                      })
                                : add(slug, number, TaskState::Queued);
                    break;
                default:
                    number <= 2   ? add(slug, number, TaskState::Completed)
                    : number == 3 ? add(slug, number, TaskState::Failed, broken)
                                  : add(slug, number, TaskState::Queued);
                    break;
                }
            }
        }
    }

    // The queue as it is, in order. What JDownloader has changes by itself as it is asked for.
    [[nodiscard]] QStringList queue() const {
        QStringList queue;
        for (const auto& task : f.manager->tasks()) {
            const bool own = !task.handedOver();
            queue.append(QStringLiteral("%1 %2 %3%4%5%6 %7 %8")
                             .arg(task.slug)
                             .arg(task.number)
                             .arg(own ? downloads::stateKey(task.state) : QStringLiteral("jd"),
                                  task.held ? QStringLiteral(" held") : QString(),
                                  task.pausedWithAll ? QStringLiteral(" all") : QString(),
                                  !own && task.enginePhase.startsWith(u"cancel")
                                      ? QStringLiteral(" leaving")
                                      : QString())
                             .arg(own ? task.bytesDone : 0)
                             .arg(own ? downloads::issueKey(task.issue) : QString()));
        }
        return queue;
    }
    [[nodiscard]] QStringList order() const {
        QStringList order;
        for (const auto& task : f.manager->tasks()) {
            if (task.inQueue() && !order.contains(task.slug)) {
                order.append(task.slug);
            }
        }
        return order;
    }
    [[nodiscard]] int writes(const std::function<void()>& action) const {
        const int before = walCommitCount(f.dbPath);
        action();
        return walCommitCount(f.dbPath) - before;
    }
    void choose(Section section, const QStringList& slugs) {
        selection->clear();
        for (const auto& slug : slugs) {
            selection->choose(section, slug);
        }
    }
};

// A series of the line, wherever of it the series is.
app::DownloadSeriesRow rowOf(const World& world, const QString& slug) {
    for (const auto* part : {world.view->current(), world.view->active()}) {
        if (const auto* row = part->row(slug)) {
            return *row;
        }
    }
    return *world.view->queue()->row(slug);
}

} // namespace

// Several series of Descargas chosen at once: which ones, what is said of them, and that doing it
// for all of them is doing it for each.
class DownloadsSelectionTest final : public QObject {
    Q_OBJECT

private slots:
    void allAtOnceIsOneByOne_data() {
        QTest::addColumn<QString>("action");
        QTest::addColumn<int>("chosen");
        QTest::addColumn<bool>("queueRuns");
        for (const auto* action :
             {"pause", "resume", "retry", "now", "force", "first", "last", "later", "cancel"}) {
            for (const int chosen : {1, 2, 7, 40}) {
                for (const bool runs : {true, false}) {
                    QTest::addRow("%s-%d%s", action, chosen, runs ? "" : "-queue-paused")
                        << QString::fromLatin1(action) << chosen << runs;
                }
            }
        }
    }
    void allAtOnceIsOneByOne() {
        QFETCH(const QString, action);
        QFETCH(const int, chosen);
        QFETCH(const bool, queueRuns);
        World one;
        World all;
        for (auto* world : {&one, &all}) {
            world->init();
            world->fill(40);
            world->open();
            world->f.manager->setQueueRunning(queueRuns);
            QTRY_COMPARE(world->view->queueRunning(), queueRuns);
        }
        QCOMPARE(all.queue(), one.queue());
        QStringList slugs;
        for (int step = 0; step < chosen; ++step) {
            slugs.append(nameOf(step * 11 % 40));
        }
        all.choose(Section::Line, slugs);
        const auto& selection = *all.selection;
        QCOMPARE(selection.count(), chosen);
        QCOMPARE(selection.text(), app::display::animes(chosen));

        int leave = 0;
        for (const auto& slug : std::as_const(slugs)) {
            leave += rowOf(one, slug).cancelCount;
        }

        // Each by its own menu, in the order of the line; to the front, from the last one.
        const auto before = all.queue();
        const auto line = one.order();
        auto turns = slugs;
        std::ranges::sort(turns, {}, [&line](const QString& slug) { return line.indexOf(slug); });
        if (action == u"first") {
            std::ranges::reverse(turns);
        }
        // What «Deshacer» brings back of each: its episodes and place, without what was erased.
        QStringList broughtBack;
        if (action == u"cancel") {
            for (const auto& slug : std::as_const(turns)) {
                one.view->cancelSeries(slug);
                one.view->undo();
            }
            broughtBack = one.queue();
        }
        bool applies = false;
        for (const auto& slug : std::as_const(turns)) {
            const auto now = rowOf(one, slug);
            if (action == u"pause" && now.canPause) {
                one.view->pauseSeries(slug);
            } else if (action == u"resume" && now.canResume) {
                one.view->resumeSeries(slug);
            } else if (action == u"retry" && now.canRetry) {
                one.view->retryFailed(slug);
            } else if (action == u"now" && now.canRetryNow) {
                one.view->retryWaiting(slug);
            } else if (action == u"force" && now.hasForceable) {
                one.view->forceSeries(slug);
            } else if (action == u"first") {
                one.view->move(slug, DownloadsView::Move::First);
            } else if (action == u"last") {
                one.view->move(slug, DownloadsView::Move::Last);
            } else if (action == u"later" && one.view->canMoveToLater(slug)) {
                one.view->moveToLater(slug);
            } else if (action == u"cancel") {
                one.view->cancelSeries(slug);
            } else {
                continue;
            }
            applies = true;
        }

        // The bar offers it when it does something, and does it in one change.
        if (action == u"pause") {
            QCOMPARE(selection.canPause(), applies);
            QCOMPARE(all.writes([&] { all.selection->pause(); }), applies ? 1 : 0);
        } else if (action == u"resume") {
            QCOMPARE(selection.mainAction() == Main::Resume, applies);
            QCOMPARE(all.writes([&] {
                if (applies) {
                    all.selection->act();
                }
            }),
                     applies ? 1 : 0);
        } else if (action == u"retry") {
            QCOMPARE(selection.mainAction() == Main::Retry || !selection.retryText().isEmpty(),
                     applies);
            QCOMPARE(all.writes([&] { all.selection->retry(); }), applies ? 1 : 0);
        } else if (action == u"now") {
            QCOMPARE(selection.canRetryNow(), applies);
            QCOMPARE(all.writes([&] { all.selection->retryNow(); }), applies ? 1 : 0);
        } else if (action == u"force") {
            QCOMPARE(selection.canForce(), applies);
            QCOMPARE(all.writes([&] { all.selection->force(); }), applies ? 1 : 0);
        } else if (action == u"first" || action == u"last") {
            const bool first = action == u"first";
            const bool moves = one.queue() != before;
            QCOMPARE(first ? selection.canMoveFirst() : selection.canMoveLast(), moves);
            QCOMPARE(
                all.writes([&] { first ? all.selection->moveFirst() : all.selection->moveLast(); }),
                moves ? 1 : 0);
        } else if (action == u"later") {
            QCOMPARE(selection.canMoveToLater(), applies);
            QCOMPARE(all.writes([&] { all.selection->moveToLater(); }), 1);
            QCOMPARE(all.told.size(), 1);
        } else {
            QCOMPARE(selection.removeText().remove(u'…'),
                     QStringLiteral("Cancelar ") + app::display::episodes(leave));
            all.selection->remove();
            QCOMPARE(all.asked.size(), selection.removeText().endsWith(u'…') ? 1 : 0);
            if (!all.asked.isEmpty()) {
                QCOMPARE(all.queue(), before); // nothing before the answer
                QCOMPARE(all.writes([&] { all.selection->confirmRemoval(); }), 1);
            }
            // As the question: of one, what leaves; of several, how many they are.
            QCOMPARE(all.told,
                     QStringList(chosen > 1 ? QStringLiteral("%1 animes quitados").arg(chosen)
                                 : leave == 1
                                     ? QStringLiteral("Descarga quitada")
                                     : QStringLiteral("%1 descargas quitadas").arg(leave)));
        }
        QCOMPARE(all.queue(), one.queue());
        if (action == u"pause" && !queueRuns) { // and what the queue goes on with is the same
            for (auto* world : {&one, &all}) {
                world->f.manager->setQueueRunning(true);
            }
            QCOMPARE(all.queue(), one.queue());
        }

        // And one step back, whatever they were; JDownloader lets go of its own.
        if (action == u"later") {
            all.view->requests()->undo();
            QCOMPARE(all.queue(), before);
        } else if (action == u"cancel") {
            all.view->undo();
            const auto own = [](QStringList queue) {
                queue.removeIf([](const QString& line) { return line.contains(u" jd"); });
                return queue;
            };
            QCOMPARE(own(all.queue()), own(broughtBack));
        }
    }

    // In the order they are seen, of one section, and only what is on view.
    void whatIsChosen() {
        World world;
        world.init();
        world.fill(8);
        world.add(QStringLiteral("held"), 1, TaskState::Paused,
                  [](downloads::Task& task) { task.held = true; });
        world.add(QStringLiteral("s03"), 9, TaskState::Paused,
                  [](downloads::Task& task) { task.held = true; });
        world.add(QStringLiteral("done"), 1, TaskState::Completed);
        world.open();
        auto& selection = *world.selection;
        const auto chosen = [&](Section section) {
            QStringList chosen;
            for (const auto& slug :
                 QStringList{QStringLiteral("held"), QStringLiteral("done")} + world.order()) {
                if (selection.holds(section, slug)) {
                    chosen.append(slug);
                }
            }
            return chosen;
        };
        // The one that JDownloader brings is on top, and the rest under it in their order.
        QCOMPARE(world.view->current()->rows().first().slug, nameOf(5));

        // One in and out; a span from the last one, up to the one on top.
        selection.choose(Section::Line, nameOf(2));
        QCOMPARE(chosen(Section::Line), QStringList{nameOf(2)});
        selection.choose(Section::Line, nameOf(2));
        QCOMPARE(selection.count(), 0);
        selection.choose(Section::Line, nameOf(4), true); // from nowhere: itself
        QCOMPARE(chosen(Section::Line), QStringList{nameOf(4)});
        selection.choose(Section::Line, nameOf(3), true);
        QCOMPARE(chosen(Section::Line), (QStringList{nameOf(3), nameOf(4)}));
        selection.choose(Section::Line, nameOf(5), true); // from the fourth, still
        QCOMPARE(selection.count(), 6);
        QVERIFY(!selection.holds(Section::Line, nameOf(6)));
        QVERIFY(!selection.everything());

        // Another section lets go of it, though it has something of the same series.
        selection.choose(Section::Later, nameOf(3));
        QCOMPARE(chosen(Section::Line), QStringList());
        QCOMPARE(chosen(Section::Later), QStringList{nameOf(3)});
        QVERIFY(selection.section() == Section::Later);
        selection.choose(Section::Later, QStringLiteral("held"), true);
        QCOMPARE(selection.count(), 2);
        QVERIFY(selection.everything());
        selection.choose(Section::Completed, QStringLiteral("nobody"));
        QCOMPARE(selection.count(), 2); // not there: nothing changes
        selection.chooseAll(world.view->completed());
        QCOMPARE(chosen(Section::Completed), QStringList{QStringLiteral("done")});

        // All, of where one is: under one heading, and with the one on top those that follow it.
        auto* queue = world.view->queue();
        selection.choose(Section::Line, nameOf(2));
        QVERIFY(!selection.everything());
        selection.chooseAll();
        QCOMPARE(selection.count(), 7);
        QVERIFY(!selection.holds(Section::Line, nameOf(5)));
        QVERIFY(selection.everything());
        selection.choose(Section::Line, nameOf(5));
        QCOMPARE(selection.count(), 8);
        selection.choose(Section::Line, nameOf(2));
        QVERIFY(!selection.everything());
        selection.chooseAll(queue); // with the one on top, which was chosen
        QCOMPARE(selection.count(), 8);
        QVERIFY(selection.everything());
        selection.clear();
        selection.choose(Section::Line, nameOf(5));
        QVERIFY(!selection.everything());
        selection.chooseAll();
        QCOMPARE(selection.count(), 8);
        // From there on, a span starts in it.
        selection.clear();
        selection.chooseAll(world.later->series());
        selection.chooseAll(queue);
        QCOMPARE(chosen(Section::Later), QStringList());
        selection.choose(Section::Line, nameOf(2), true);
        QCOMPARE(selection.count(), 7);

        // Folded away, they are not there to be chosen.
        selection.choose(Section::Line, nameOf(5));
        selection.fold(queue, true);
        QCOMPARE(chosen(Section::Line), QStringList{nameOf(5)});
        QVERIFY(selection.everything());
        selection.chooseAll();
        selection.chooseAll(queue);
        QCOMPARE(selection.count(), 1);
        selection.fold(queue, false);
        QCOMPARE(selection.count(), 1);

        // Let go of, the bar still says what it said, for as long as it takes to go.
        const auto said = selection.text();
        selection.clear();
        QCOMPARE(selection.count(), 0);
        QCOMPARE(selection.text(), said);
        QVERIFY(!selection.holds(Section::Line, nameOf(5)));
    }

    // The queue moves under it: a slot takes one, one ends, one is taken out. Each stays chosen for
    // as long as it is in the section, and nothing else is.
    void aQueueThatMoves() {
        World world;
        world.init();
        world.f.maxConcurrent = 1;
        for (int index = 0; index < 4; ++index) {
            world.add(nameOf(index), 1, TaskState::Queued);
            library::AnimeRecord anime;
            anime.slug = anime.title = nameOf(index);
            QVERIFY(world.f.library->saveSnapshot(anime));
            world.f.resolveTo(resolution({{"MEGA", megaUrl()}}), nameOf(index));
        }
        world.f.serveMegaApi();
        world.open(true);
        world.f.engine->setAutoHold(8, megaEncrypted().size());
        const auto onTop = [&](int index) {
            const auto& rows = world.view->current()->rows();
            return !rows.isEmpty() && rows.first().slug == nameOf(index) && rows.first().running;
        };
        QTRY_VERIFY(onTop(0));
        auto& selection = *world.selection;
        world.choose(Section::Line, {nameOf(1), nameOf(2)});
        QSignalSpy changes(&selection, &DownloadsSelection::chosenChanged);

        world.view->pauseSeries(nameOf(0));
        QTRY_VERIFY(onTop(1)); // taken by the slot, out of "A continuación"
        QCoreApplication::processEvents();
        QCOMPARE(selection.count(), 2);
        QCOMPARE(changes.size(), 0);
        QVERIFY(selection.holds(Section::Line, nameOf(1)) &&
                !selection.holds(Section::Line, nameOf(0)));

        // What can be done with them is read again as they change.
        QVERIFY(selection.canPause());
        QVERIFY(selection.mainAction() == Main::Nothing);
        selection.pause();
        QTRY_VERIFY(onTop(3));
        QTRY_VERIFY(!selection.canPause());
        QCOMPARE(selection.mainText(), QStringLiteral("Reanudar"));

        // Taken out by its own menu, and the other one finished.
        world.view->cancelSeries(nameOf(2));
        QTRY_COMPARE(selection.count(), 1);
        QCOMPARE(selection.text(), QStringLiteral("1 anime"));
        world.view->cancelSeries(nameOf(3));
        selection.act();
        const auto ended = [&] {
            for (const auto& entry : world.f.engine->entries()) {
                world.f.engine->complete(entry.gid, megaEncrypted());
            }
            return world.view->completed()->row(nameOf(1)) != nullptr;
        };
        QTRY_VERIFY(ended());
        QTRY_COMPARE(selection.count(), 0);
        QVERIFY(!selection.holds(Section::Completed, nameOf(1)));
    }

    // To an end, all of them in the order they had; already there, it is not offered.
    void toAnEndOfTheLine() {
        World world;
        world.init();
        for (int index = 0; index < 6; ++index) {
            world.add(nameOf(index), 1, TaskState::Paused);
        }
        world.add(nameOf(0), 2, TaskState::Paused, [](downloads::Task& task) { task.held = true; });
        world.open();
        auto& selection = *world.selection;
        world.choose(Section::Line, {nameOf(4), nameOf(2)});
        QVERIFY(selection.canMoveFirst() && selection.canMoveLast());
        selection.moveFirst();
        QCOMPARE(world.order(),
                 (QStringList{nameOf(2), nameOf(4), nameOf(0), nameOf(1), nameOf(3), nameOf(5)}));
        QTRY_VERIFY(!selection.canMoveFirst());
        QCOMPARE(selection.count(), 2);
        selection.moveLast();
        QCOMPARE(world.order(),
                 (QStringList{nameOf(0), nameOf(1), nameOf(3), nameOf(5), nameOf(2), nameOf(4)}));
        QTRY_VERIFY(!selection.canMoveLast() && selection.canMoveFirst());
        selection.chooseAll(world.view->current());
        QCOMPARE(selection.count(), 6);
        QVERIFY(!selection.canMoveFirst() && !selection.canMoveLast());

        // What one of them left for later is not of the line.
        selection.act();
        const auto queue = world.queue();
        QCOMPARE(queue.filter(QStringLiteral("queued")).size(), 6);
        QCOMPARE(queue.filter(QStringLiteral("paused held")).size(), 1);
    }

    // Beside one that can be forced, one with nothing but failed ones is left as it is.
    void eachOnlyWhatItsMenuOffers() {
        World world;
        world.init();
        world.add(nameOf(0), 1, TaskState::Queued);
        world.add(nameOf(1), 1, TaskState::Failed);
        world.add(nameOf(2), 1, TaskState::Failed);
        world.add(nameOf(2), 2, TaskState::Waiting, [](downloads::Task& task) {
            task.issue = downloads::TaskIssue::Network;
            task.retryAt = QDateTime::currentDateTimeUtc().addSecs(3600);
        });
        world.open();
        world.choose(Section::Line, {nameOf(0), nameOf(1)});
        QVERIFY(world.selection->canForce());
        world.selection->force();
        const auto forced = [&](int index) {
            const auto tasks = world.f.manager->tasks();
            return std::ranges::any_of(tasks, [&](const downloads::Task& task) {
                return task.slug == nameOf(index) && task.forced;
            });
        };
        QVERIFY(forced(0) && !forced(1));
        QCOMPARE(world.queue().filter(QStringLiteral("failed")).size(), 2);
        // And trying again now is for what waits, not for what failed in the same series.
        world.choose(Section::Line, {nameOf(1), nameOf(2)});
        QVERIFY(world.selection->canRetryNow());
        world.selection->retryNow();
        QCOMPARE(world.queue().filter(QStringLiteral("failed")).size(), 2);
        QCOMPARE(world.queue().filter(QStringLiteral("waiting")).size(), 0);
    }

    // The words of the bar: those of the menu of one series, and what the question says of several.
    void whatIsSaid() {
        World world;
        world.init();
        world.fill(8);
        world.open();
        auto& selection = *world.selection;
        // Paused in part and failed: first what was paused.
        world.choose(Section::Line, {nameOf(1), nameOf(2)});
        QCOMPARE(selection.mainText(), QStringLiteral("Reanudar"));
        QCOMPARE(selection.retryText(), QStringLiteral("Reintentar fallidos"));
        QCOMPARE(selection.removeText(), QStringLiteral("Cancelar 10 episodios"));
        world.choose(Section::Line, {nameOf(2)});
        QCOMPARE(selection.mainText(), QStringLiteral("Reintentar fallidos"));
        QCOMPARE(selection.retryText(), QString());
        world.choose(Section::Line, {nameOf(7)});
        QCOMPARE(selection.mainText(), QStringLiteral("Reintentar"));

        // As one series alone says it.
        world.choose(Section::Line, {nameOf(4)});
        selection.remove();
        QCOMPARE(world.asked.takeLast(),
                 (QStringList{QStringLiteral("¿Cancelar 5 episodios de S04?"),
                              QStringLiteral("Se borrarán los 200 MB descargados de 5 episodios."),
                              QStringLiteral("Cancelar 5 episodios")}));
        QCOMPARE(world.view->queue()->row(nameOf(4))->cancelText,
                 QStringLiteral("Se borrarán los 200 MB descargados de 5 episodios."));
        // One episode of several series is said with its series, and what stays.
        world.choose(Section::Line, {nameOf(3), nameOf(7)});
        QCOMPARE(selection.removeText(), QStringLiteral("Cancelar 8 episodios…"));
        selection.remove();
        QCOMPARE(world.asked.takeLast(),
                 (QStringList{QStringLiteral("¿Cancelar 8 episodios de 2 animes?"),
                              QStringLiteral("Se borrarán los 40 MB descargados del episodio 1 de "
                                             "S03. Los 2 episodios completos se quedan."),
                              QStringLiteral("Cancelar 8 episodios")}));

        // And of those that go, the ones that are downloading: here, the one JDownloader brings.
        world.choose(Section::Line, {nameOf(4), nameOf(5)});
        selection.remove();
        QCOMPARE(
            world.asked.takeLast().at(1),
            QStringLiteral("Se borrarán los 200 MB descargados de 5 episodios. 1 episodio se está "
                           "descargando ahora."));

        // Taken out and brought back while it was asked: it is not the one asked about any more.
        world.choose(Section::Line, {nameOf(3), nameOf(4)});
        selection.remove();
        world.asked.clear();
        world.view->cancelSeries(nameOf(4));
        QTRY_COMPARE(selection.count(), 1);
        world.view->undo();
        QTRY_VERIFY(world.view->queue()->row(nameOf(4)) != nullptr);
        selection.confirmRemoval();
        QCOMPARE(world.queue().filter(nameOf(4) + u' ').size(), 5);
        QCOMPARE(world.queue().filter(nameOf(3) + u' ').size(), 0);
        world.view->undo();
        QTRY_VERIFY(world.view->queue()->row(nameOf(3)) != nullptr);

        // Left for later while it was asked: it stays there.
        world.choose(Section::Line, {nameOf(3), nameOf(4)});
        selection.remove();
        world.asked.clear();
        world.view->moveToLater(nameOf(4));
        selection.confirmRemoval();
        QCOMPARE(world.queue().filter(nameOf(4) + u' ').filter(QStringLiteral(" held")).size(), 5);
        QCOMPARE(world.queue().filter(nameOf(3) + u' ').size(), 0);
        world.view->undo();
        world.view->requests()->undo();
        QTRY_VERIFY(world.view->queue()->row(nameOf(3)) != nullptr);
        QTRY_VERIFY(world.view->queue()->row(nameOf(4)) != nullptr);
        world.choose(Section::Line, {nameOf(3), nameOf(7)});
        selection.remove();
        world.asked.clear();

        // While it is asked one is added and another one goes: only what the question said goes.
        world.add(nameOf(3), 6, TaskState::Queued);
        QVERIFY(world.f.manager->enqueueMany(nameOf(7), {6}, QStringLiteral("S07"),
                                             downloads::TaskOrigin::Automatic));
        selection.choose(Section::Line, nameOf(0));
        selection.confirmRemoval();
        QStringList left;
        for (const auto& task : world.f.manager->tasks()) {
            if (task.slug == nameOf(3) || task.slug == nameOf(7) || task.slug == nameOf(0)) {
                left.append(task.slug + QString::number(task.number));
            }
        }
        std::ranges::sort(left);
        QCOMPARE(left, (QStringList{QStringLiteral("s001"), QStringLiteral("s002"),
                                    QStringLiteral("s003"), QStringLiteral("s004"),
                                    QStringLiteral("s005"), QStringLiteral("s071"),
                                    QStringLiteral("s072"), QStringLiteral("s076")}));
        world.view->undo();
        const auto back = world.queue();
        selection.confirmRemoval(); // answered already
        QCOMPARE(world.queue(), back);
    }

    // Left for later: how many of them start, what no server has, and out of there.
    void leftForLater() {
        World world;
        world.init();
        world.f.enqueueStartsQueue = false;
        SizedVideos videos(world.f);
        videos.serve();
        world.open();
        world.f.manager->setQueueRunning(false);
        videos.put(kFrieren, {1, 2}, {Place::Mega});
        videos.put(kDandadan, {1}, {Place::Mega});
        QVERIFY(world.f.enqueueMany(kFrieren, {1, 2, 3}));
        QVERIFY(world.f.enqueueMany(kBebop, {1, 2}));
        QVERIFY(world.f.enqueueMany(kDandadan, {1}));
        world.later->setActive(true);
        QTRY_COMPARE(world.later->ready(), 3);
        auto& selection = *world.selection;
        const auto held = [&] {
            QStringList held;
            for (const auto& task : world.f.manager->tasks()) {
                if (task.held) {
                    held.append(titleOf(task.slug).first(1) + QString::number(task.number));
                }
            }
            return held;
        };
        const auto before = held();

        world.choose(Section::Later, {kBebop});
        QVERIFY(selection.mainAction() == Main::LookAgain);
        QCOMPARE(selection.mainText(), QStringLiteral("Reintentar"));
        const auto looked = videos.asked.size();
        selection.act();
        const auto bebopMissing = [&] {
            const auto tasks = world.f.manager->tasks();
            return std::ranges::all_of(tasks, [&](const downloads::Task& task) {
                return task.slug != kBebop ||
                       world.sizes->answer(task) == downloads::HeldSizes::Answer::Missing;
            });
        };
        QTRY_VERIFY(videos.asked.size() > looked && bebopMissing());
        QTRY_COMPARE(world.later->ready(), 3);

        world.choose(Section::Later, {kFrieren, kBebop});
        QTRY_COMPARE(selection.mainText(), QStringLiteral("Descargar (2)"));
        QVERIFY(selection.mainAction() == Main::Start);
        QCOMPARE(world.writes([&] { selection.act(); }), 1);
        QCOMPARE(held(), (QStringList{QStringLiteral("S3"), QStringLiteral("C1"),
                                      QStringLiteral("C2"), QStringLiteral("D1")}));
        QCOMPARE(world.told, QStringList(QStringLiteral(
                                 "2 episodios de Sousou no Frieren en cola. La cola está en pausa. "
                                 "3 sin servidores se quedan en Más tarde")));
        world.later->requests()->undo();
        QCOMPARE(held(), before);

        QTRY_COMPARE(world.later->count(), 6);
        world.told.clear();
        world.choose(Section::Later, {kDandadan, kFrieren});
        QCOMPARE(selection.removeText(), QStringLiteral("Quitar de Más tarde"));
        QCOMPARE(world.writes([&] { selection.remove(); }), 1);
        QCOMPARE(held(), (QStringList{QStringLiteral("C1"), QStringLiteral("C2")}));
        QCOMPARE(world.asked.size(), 0);
        QCOMPARE(world.told, QStringList(QStringLiteral("4 episodios quitados de Más tarde")));
        world.later->requests()->undo();
        QCOMPARE(held(), before);
    }

    // Finished: out of the list, or with their videos to the bin, and all back at once.
    void finished() {
        World world;
        world.init();
        world.addOnDisk(QStringLiteral("a"), 1, QStringLiteral("one"));
        world.addOnDisk(QStringLiteral("a"), 2, QStringLiteral("two"));
        world.addOnDisk(QStringLiteral("b"), 1, QStringLiteral("three"));
        world.addOnDisk(QStringLiteral("c"), 1, QStringLiteral("stuck"));
        world.add(QStringLiteral("gone"), 1, TaskState::Completed);
        world.open();
        auto& selection = *world.selection;
        const auto listed = [&] {
            QStringList listed;
            for (const auto& task : world.f.manager->tasks()) {
                listed.append(task.slug + QString::number(task.number));
            }
            std::ranges::sort(listed);
            return listed.join(u' ');
        };
        const auto all = QStringLiteral("a1 a2 b1 c1 gone1");
        QCOMPARE(listed(), all);
        // Without the notes of when each disk was looked at, which come when they come.
        const auto everything = [&] {
            auto rows = everythingIn(*world.f.database, {QStringLiteral("updated_at")});
            rows.removeIf([](const QString& row) { return row.startsWith(u"maintenance "); });
            return rows;
        };

        // Nothing on disk to lose: at once.
        world.choose(Section::Completed, {QStringLiteral("gone")});
        QCOMPARE(selection.removeText(), QStringLiteral("Quitar de la lista"));
        QVERIFY(selection.mainAction() == Main::Nothing);
        selection.remove();
        QCOMPARE(world.asked.size(), 0);
        QCOMPARE(listed(), QStringLiteral("a1 a2 b1 c1"));
        world.view->undo();
        QTRY_VERIFY(world.view->completed()->row(QStringLiteral("gone")) != nullptr);

        const QStringList some{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("gone")};
        world.choose(Section::Completed, some);
        // Dragged out of the window: the videos there are of all of them, and of no other.
        QStringList dragged;
        for (const auto& file : selection.files()) {
            dragged.append(QFileInfo(file.toLocalFile()).fileName());
        }
        std::ranges::sort(dragged);
        QCOMPARE(dragged, (QStringList{QStringLiteral("one.mp4"), QStringLiteral("three.mp4"),
                                       QStringLiteral("two.mp4")}));
        QCOMPARE(selection.removeText(), QStringLiteral("Quitar…"));
        selection.remove();
        QCOMPARE(
            world.asked.takeLast(),
            (QStringList{QStringLiteral("¿Quitar 3 animes de Descargas?"),
                         QStringLiteral("3 episodios · %1 en disco.").arg(app::display::bytes(15)),
                         QString()}));
        QCOMPARE(listed(), all);
        world.told.clear();
        QCOMPARE(world.writes([&] { selection.confirmRemoval(); }), 1);
        QCOMPARE(listed(), QStringLiteral("c1"));
        QCOMPARE(world.told, QStringList(QStringLiteral("3 animes quitados")));
        world.view->undo();
        QCOMPARE(listed(), all);

        // One more of them comes while it is asked: nothing was said of it, and it stays.
        const auto idOf = [&](const QString& slug, double number) {
            const auto tasks = world.f.manager->tasks();
            return std::ranges::find_if(tasks,
                                        [&](const downloads::Task& task) {
                                            return task.slug == slug && task.number == number;
                                        })
                ->id;
        };
        const auto on_disk = [&](const QString& name) {
            return QFile::exists(QDir(world.f.downloadsDir).filePath(name));
        };
        for (const bool bin : {false, true}) {
            QTRY_VERIFY(world.view->completed()->rows().size() == 4);
            QTRY_COMPARE(world.view->completed()->row(QStringLiteral("a"))->episodes.size(), 2);
            world.view->forget(idOf(QStringLiteral("a"), 2));
            QTRY_COMPARE(world.view->completed()->row(QStringLiteral("a"))->episodes.size(), 1);
            world.choose(Section::Completed, {QStringLiteral("a"), QStringLiteral("gone")});
            selection.remove();
            world.view->undo();
            selection.confirmRemoval(bin);
            QCOMPARE(listed(), QStringLiteral("a2 b1 c1"));
            QVERIFY(on_disk(QStringLiteral("a/two.mp4")));
            QCOMPARE(on_disk(QStringLiteral("a/one.mp4")), !bin);
            world.view->undo();
            QCOMPARE(listed(), all);
        }

        // With no video left to move, its row goes all the same beside one that cannot, and back.
        QTRY_VERIFY(world.view->completed()->rows().size() == 4);
        world.told.clear();
        world.choose(Section::Completed, {QStringLiteral("gone"), QStringLiteral("c")});
        selection.remove();
        selection.confirmRemoval(true);
        QCOMPARE(listed(), QStringLiteral("a1 a2 b1 c1"));
        QCOMPARE(world.told, QStringList(QStringLiteral(
                                 "Descarga quitada. Un archivo sigue en el disco: está en uso.")));
        world.view->undo();
        QCOMPARE(listed(), all);

        // Nor when the video goes by itself while it is asked: it is not said to be in the bin.
        QTRY_VERIFY(world.view->completed()->rows().size() == 4);
        world.told.clear();
        world.choose(Section::Completed, {QStringLiteral("b"), QStringLiteral("gone")});
        selection.remove();
        const auto video = QDir(world.f.downloadsDir).filePath(QStringLiteral("b/three.mp4"));
        QVERIFY(QFile::rename(video, video + u'x'));
        selection.confirmRemoval(true);
        QCOMPARE(listed(), QStringLiteral("a1 a2 c1"));
        QCOMPARE(world.told, QStringList(QStringLiteral("2 animes quitados")));
        world.view->undo();
        QCOMPARE(listed(), all);
        QVERIFY(QDir().mkpath(QFileInfo(video).absolutePath()));
        QVERIFY(QFile::rename(video + u'x', video));
        QVERIFY(world.f.library->setEpisodeFile(QStringLiteral("b"), 1, video, 5));
        world.service->verifyFilesAsync();

        // To the bin, one that cannot go stays, with its row, and the rest comes back together.
        QTRY_VERIFY(world.view->completed()->rows().size() == 4);
        QTRY_COMPARE(world.view->completed()->row(QStringLiteral("a"))->episodes.size(), 2);
        world.told.clear();
        QTRY_COMPARE(world.view->completed()->row(QStringLiteral("b"))->filesOnDisk, 1);
        const auto before = everything();
        selection.chooseAll(world.view->completed());
        selection.remove();
        world.beside.clear();
        selection.confirmRemoval(true);
        // One action for the bin, that has to hold all of it.
        QCOMPARE(world.beside, (QList<qint64>{0, 0, 5, 10}));
        QCOMPARE(listed(), QStringLiteral("c1"));
        QCOMPARE(world.told.size(), 1);
        QCOMPARE(world.told.first(),
                 QStringLiteral("3 episodios movidos a la Papelera · %1. Un archivo sigue en el "
                                "disco: está en uso.")
                     .arg(app::display::bytes(15)));
        world.view->undo();
        QCOMPARE(listed(), all);
        COMPARE_LIBRARY(everything(), before);
        QCOMPARE(world.told.size(), 1);

        // What one of them loses on the way back, the others do not, though they come after it.
        QCOMPARE(world.view->completed()->rows()[2].slug, QStringLiteral("b"));
        selection.chooseAll(world.view->completed());
        selection.remove();
        selection.confirmRemoval(true);
        world.told.clear();
        QVERIFY(world.f.database->run(
            QStringLiteral("CREATE TEMP TRIGGER full BEFORE INSERT ON media_file WHEN NEW.path "
                           "LIKE '%three.mp4' BEGIN SELECT RAISE(ABORT, 'no'); END")));
        world.view->undo();
        QCOMPARE(listed(), QStringLiteral("a1 a2 c1 gone1"));
        QCOMPARE(world.told.size(), 1);
        QVERIFY(world.told.first().startsWith(QStringLiteral("No se pudo guardar el cambio")));
        QVERIFY(QFile::exists(QDir(world.f.downloadsDir).filePath(QStringLiteral("a/one.mp4"))));

        // Finished while it was asked about cancelling it: it stays.
        QList<qint64> ids;
        for (const auto& task : world.f.manager->tasks()) {
            ids.append(task.id);
        }
        world.view->cancelEpisodes(ids);
        QCOMPARE(listed(), QStringLiteral("a1 a2 c1 gone1"));
    }

    // Asked about one episode, it ends or is left for later before the answer: it stays.
    void anEpisodeThatWentIsNotCancelled() {
        World world;
        world.init();
        world.add(nameOf(0), 1, TaskState::Completed);
        world.add(nameOf(0), 2, TaskState::Paused);
        world.add(nameOf(0), 3, TaskState::Paused, [](downloads::Task& task) { task.held = true; });
        world.open();
        QList<double> left;
        for (const auto& task : world.f.manager->tasks()) {
            world.view->cancel(task.id);
        }
        for (const auto& task : world.f.manager->tasks()) {
            left.append(task.number);
        }
        std::ranges::sort(left);
        QCOMPARE(left, (QList<double>{1, 3}));
        QCOMPARE(world.told, QStringList{QStringLiteral("Descarga quitada")});
    }

    // What is taken back is in its rows as soon as it is asked for.
    void whatComesBackIsThereAtOnce() {
        World world;
        world.init();
        world.add(nameOf(0), 1, TaskState::Paused);
        world.add(nameOf(1), 1, TaskState::Paused, [](downloads::Task& task) { task.held = true; });
        world.open();
        world.view->cancelSeries(nameOf(0));
        world.later->remove(nameOf(1));
        QTRY_VERIFY(world.view->current()->rows().isEmpty());
        QTRY_VERIFY(world.later->series()->rows().isEmpty());
        world.view->undo();
        world.view->catchUp();
        QCOMPARE(world.view->current()->rows().size(), 1);
        world.later->requests()->undo();
        world.later->catchUp();
        QCOMPARE(world.later->series()->rows().size(), 1);
    }

    // Forty series of twenty-five episodes: chosen all at once within a frame.
    void choosingAllTakesNoTime() {
        World world;
        world.init();
        for (int index = 0; index < 40; ++index) {
            for (int number = 1; number <= 25; ++number) {
                world.add(nameOf(index), number, TaskState::Paused);
            }
        }
        world.open();
        auto& selection = *world.selection;
        qint64 best = std::numeric_limits<qint64>::max();
        for (int turn = 0; turn < 20; ++turn) {
            selection.clear();
            QElapsedTimer timer;
            timer.start();
            selection.chooseAll(world.view->current());
            best = std::min(best, timer.nsecsElapsed());
        }
        QCOMPARE(selection.count(), 40);
        qInfo("40 series, 1000 episodes: %.2f ms", static_cast<double>(best) / 1e6);
        QVERIFY(best < 16'000'000);
    }
};

QTEST_MAIN(DownloadsSelectionTest)
#include "downloads_selection_test.moc"
