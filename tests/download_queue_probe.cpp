// What a long queue costs the interface's thread: each action of the Downloads page, with its
// save and what follows it (that page, the library and the page of a series in the queue), on
// 1,000 episodes in line. Not a test: it is run by hand, in Release, before and after a change to
// the queue or its page. The Release presets build no tests:
//   cmake --preset windows-release -B <folder> -DBUILD_TESTING=ON
//   cmake --build <folder> --target download-queue-probe
//   .\scripts\run.ps1 <folder>\download-queue-probe.exe [episodes]
// Each line gives the call itself and the longest turn of the event loop until it settles: the
// median of five, and the worst in parentheses.

#include "app/anime_view.h"
#include "app/app_settings.h"
#include "app/downloads_view.h"
#include "app/library_model.h"
#include "download_test_support.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>

#include <cstdio>

using namespace animehub;
using namespace animehub::testing;

namespace {

class Application final : public QCoreApplication {
public:
    using QCoreApplication::QCoreApplication;

    bool notify(QObject* receiver, QEvent* event) override {
        if (!QThread::isMainThread()) {
            return QCoreApplication::notify(receiver, event);
        }
        if (depth_++ > 0) {
            const bool done = QCoreApplication::notify(receiver, event);
            --depth_;
            return done;
        }
        QElapsedTimer turn;
        turn.start();
        const bool done = QCoreApplication::notify(receiver, event);
        --depth_;
        longest = std::max(longest, turn.nsecsElapsed());
        return done;
    }

    qint64 longest = 0;

private:
    int depth_ = 0;
};

struct Page {
    FakeDownloadFixture queue;
    std::unique_ptr<library::LibraryService> library;
    std::unique_ptr<playback::Player> player;
    std::unique_ptr<app::AppSettings> settings;
    std::unique_ptr<app::LibraryModel> list;
    std::unique_ptr<app::DownloadsView> view;
    std::unique_ptr<app::AnimeView> anime;
    QStringList slugs;

    void open(int series, int episodes) {
        queue.init(false);
        queue.pollInterval = std::chrono::milliseconds(100); // slower than the page follows
        queue.makeManager();
        queue.manager->setQueueRunning(false);
        library = std::make_unique<library::LibraryService>(*queue.library, *queue.api);
        player = std::make_unique<playback::Player>(
            *queue.library, [] { return playback::PlayerSettings{}; },
            [](const QString&) { return false; });
        settings = std::make_unique<app::AppSettings>(
            queue.root->filePath(QStringLiteral("settings.ini")), queue.downloadsDir);
        for (int index = 0; index < series; ++index) {
            library::AnimeRecord anime;
            anime.slug = QStringLiteral("anime-%1").arg(index);
            anime.title = QStringLiteral("Anime %1").arg(index);
            slugs.append(anime.slug);
            QList<api::Episode> listed;
            QList<double> numbers;
            for (int number = 1; number <= episodes / series; ++number) {
                listed.append({.id = QString::number(number), .number = double(number)});
                numbers.append(number);
            }
            if (!queue.library->saveSnapshot(anime) ||
                !queue.library->setInLibrary(anime.slug, true) ||
                !queue.library->syncEpisodes(anime.slug, listed, false) ||
                !queue.manager->enqueueMany(anime.slug, numbers, anime.title,
                                            downloads::TaskOrigin::Manual)) {
                qFatal("the queue could not be filled");
            }
        }
        queue.serveMegaApi();
        for (const auto& slug : std::as_const(slugs)) {
            queue.resolveTo(resolution({{"MEGA", megaUrl()}}), slug);
        }
        queue.engine->setAutoHold(64 * 1024, megaEncrypted().size());
        list = std::make_unique<app::LibraryModel>(*library, *queue.manager, *queue.api);
        list->start();
        view = std::make_unique<app::DownloadsView>(*queue.manager, *library, *player, *settings);
        anime = std::make_unique<app::AnimeView>(
            app::Services{*queue.api, *library, *queue.manager, *player, *settings});
        anime->open(slugs.last());
    }

    ~Page() {
        anime.reset();
        view.reset();
        list.reset();
        queue.cleanup();
    }
};

struct Cost {
    qint64 call = 0;
    qint64 turn = 0; // the longest until it settles
};

Cost once(Application& application, const std::function<void()>& action) {
    application.longest = 0;
    QElapsedTimer clock;
    clock.start();
    action();
    const auto call = clock.nsecsElapsed();
    QTest::qWait(150); // the page follows within 60 ms
    return {.call = call, .turn = application.longest};
}

void print(const char* name, QList<Cost> costs) {
    const auto ms = [&costs](qint64 Cost::* part, bool worst) {
        std::ranges::sort(costs, {}, part);
        return double((worst ? costs.last() : costs.at(costs.size() / 2)).*part) / 1e6;
    };
    std::printf("  %-24s %6.2f ms (%6.2f)   then %6.2f ms (%6.2f)\n", name, ms(&Cost::call, false),
                ms(&Cost::call, true), ms(&Cost::turn, false), ms(&Cost::turn, true));
}

// `back` puts things as they were, unmeasured, when the action leaves nothing to repeat it on.
void measure(Application& application, const char* name, const std::function<void()>& action,
             const std::function<void()>& back = {}) {
    QList<Cost> costs;
    for (int time = 0; time < 5; ++time) {
        costs.append(once(application, action));
        if (back) {
            back();
            QTest::qWait(150);
        }
    }
    print(name, costs);
}

void run(Application& application, int series, int episodes) {
    std::printf("%d episodes of %d series\n", episodes, series);
    Page page;
    page.open(series, episodes);
    auto& manager = *page.queue.manager;
    auto& view = *page.view;
    QTest::qWait(300);
    using Move = app::DownloadsView::Move;
    const auto ids = [&manager](qsizetype count) {
        QList<qint64> ids;
        for (const auto& task : manager.tasks()) {
            if (ids.size() < count) {
                ids.append(task.id);
            }
        }
        return ids;
    };
    const auto first = [&manager] { return manager.tasks().first(); };
    measure(application, "nothing, 150 ms", [] {});
    const auto pause_first = [&] { view.pause(first().id); };
    const auto resume_first = [&] { view.resume(first().id); };
    measure(application, "pause an episode", pause_first, resume_first);
    view.pause(first().id);
    measure(application, "resume it", resume_first, pause_first);
    view.resume(first().id);
    measure(application, "series to the end", [&] { view.move(first().slug, Move::Last); });
    measure(application, "series to the start",
            [&] { view.move(manager.tasks().last().slug, Move::First); });
    measure(application, "series down", [&] {
        if (!view.queue()->rows().isEmpty()) {
            view.move(view.queue()->rows().first().slug, Move::Down);
        }
    });
    measure(application, "episode to the end", [&] { view.moveEpisode(first().id, Move::Last); });
    measure(application, "episode down", [&] { view.moveEpisode(first().id, Move::Down); });
    const auto resume_all = [&] {
        manager.resumeAll();
        manager.setQueueRunning(false); // before anything of it transfers
    };
    measure(application, "pause all", [&] { view.pauseAll(); }, resume_all);
    view.pauseAll();
    measure(application, "resume all", resume_all, [&] { view.pauseAll(); });
    resume_all();
    const auto pause_series = [&] { view.pauseSeries(first().slug); };
    const auto resume_series = [&] { view.resumeSeries(first().slug); };
    measure(application, "pause a series", pause_series, resume_series);
    view.pauseSeries(first().slug);
    measure(application, "resume a series", resume_series, pause_series);
    view.resumeSeries(first().slug);
    const auto undo = [&] { view.undo(); };
    const auto everything = ids(episodes);
    for (const auto& [name, count] :
         {std::pair{"remove 1", 1}, std::pair{"remove 10", 10},
          std::pair{"remove half", episodes / 2}, std::pair{"remove all", episodes}}) {
        const auto some = everything.first(count);
        measure(application, name, [&] { view.removeDownloads(some); }, undo);
    }
    view.removeDownloads(everything);
    measure(application, "undo all", undo, [&] { view.removeDownloads(everything); });
    view.undo();
    // Two transfers, polled as the app does, with a new figure each time.
    view.toggleQueueRunning();
    if (!QTest::qWaitFor([&] { return page.queue.engine->activeGids().size() == 2; })) {
        qFatal("nothing transfers");
    }
    QTest::qWait(300);
    qint64 done = 64 * 1024;
    measure(application, "transferring, 150 ms", [&] {
        done += 1024;
        for (const auto& gid : page.queue.engine->activeGids()) {
            page.queue.engine->setProgress(gid, done, megaEncrypted().size(), 64 * 1024, false);
        }
    });
}

} // namespace

int main(int argc, char* argv[]) {
    Application application(argc, argv);
    const int episodes = argc > 1 ? QString::fromLocal8Bit(argv[1]).toInt() : 1000;
    run(application, 40, episodes);
    run(application, 1, episodes);
    run(application, episodes, episodes);
    return 0;
}
