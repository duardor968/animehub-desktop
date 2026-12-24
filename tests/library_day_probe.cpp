// What a library of 186 works asks the API in a day, and how long a new episode takes to be told.
// Not a test: it is run by hand, before and after a change to what follows the API.
//   .\scripts\run.ps1 out\build\windows-debug\tests\library-day-probe.exe
// An hour goes by in three seconds, for the server, for the library's clock and for its timers.
// The home names no episode, so what is measured is what the works and their changes say. A day
// each:
//   ages     the server does not know /anime/changes: every work by its age, as 0.7.1 did
//   first    it does, and the library comes from 0.7.1
//   changes  it does, and the library is up to date

#include "fake_api.h"
#include "library/library_repository.h"
#include "library/library_service.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QTest>
#include <QTimer>

#include <cstdio>

using namespace animehub;
using namespace std::chrono_literals;

namespace {

constexpr int kFaster = 1200;
constexpr qint64 kHour = 3'600'000;
constexpr int kAiring = 12;
constexpr int kFinished = 174;
constexpr int kEpisodes = 6; // that come out in the day
constexpr int kOthers = 14;  // works of the library that change without an episode

std::chrono::milliseconds faster(std::chrono::milliseconds time) {
    return std::max(1ms, time / kFaster);
}

struct Day {
    int home = 0;
    int changes = 0;
    int works = 0;
    qsizetype requests = 0;
    int told = 0;
    double slowest = 0; // minutes from the server having an episode to the notice
};

Day run(const QString& mode) {
    testing::FakeApi server;
    auto opened = storage::Database::open(QStringLiteral(":memory:"));
    if (!server.listen() || !opened) {
        qFatal("cannot start");
    }
    auto& database = **opened;
    const auto start = storage::nowMs();
    server.now = start;
    {
        library::LibraryRepository seed(database);
        for (int index = 0; index < kAiring + kFinished; ++index) {
            const bool airing = index < kAiring;
            const auto slug = QStringLiteral("work-%1").arg(index);
            const auto status = airing ? QStringLiteral("AIRING") : QStringLiteral("FINISHED");
            server.add(slug, status, 12);
            library::AnimeRecord record;
            record.slug = slug;
            record.title = slug;
            record.status = api::statusFromKey(status);
            QList<api::Episode> episodes;
            for (int number = 1; number <= 12; ++number) {
                episodes.append(
                    {.id = slug + QString::number(number), .number = static_cast<double>(number)});
            }
            // Finished ones were looked at along the last day, as the drip left them, or along the
            // last week, as the net does.
            const int along = mode == u"changes" ? 7 * 24 : 24;
            const auto looked =
                start - (airing ? 1 : (index - kAiring) * along / kFinished) * kHour;
            if (!seed.saveSnapshot(record) || !seed.setInLibrary(slug, true) ||
                !seed.syncEpisodes(slug, episodes, false) ||
                !database.run(QStringLiteral("UPDATE anime SET refreshed_at = ? WHERE slug = ?"),
                              {looked, slug})) {
                qFatal("cannot write the library");
            }
        }
        if (mode == u"changes" &&
            !seed.changeLog().advance(
                {.text = server.until(),
                 .ms = server.now / testing::FakeApi::kStep * testing::FakeApi::kStep},
                QDateTime::currentDateTimeUtc())) {
            qFatal("cannot write the library");
        }
    }
    if (mode == u"ages") {
        server.onChanges = [](const QString&) {
            return testing::FakeApi::Response{.status = 404, .body = "{\"title\":\"Not Found\"}"};
        };
    }

    QElapsedTimer clock;
    clock.start();
    const auto now = [&] { return start + clock.elapsed() * kFaster; };
    library::LibraryRepository repository(database);
    QNetworkAccessManager network;
    api::ApiClient api(network, {.baseUrl = server.url()});
    library::LibraryService service(repository, api);
    const library::LibraryService::MaintenancePolicy usual;
    service.setMaintenancePolicy({
        .startupSweepDelay = faster(usual.startupSweepDelay),
        .sweepInterval = faster(usual.sweepInterval),
        .sweepSpacing = faster(usual.sweepSpacing),
        .finishedSweepSpacing = faster(usual.finishedSweepSpacing),
        .franchiseExpansionSpacing = faster(usual.franchiseExpansionSpacing),
        .homeInterval = faster(usual.homeInterval),
        .sleepGap = 24h, // these timers and this clock do not go together
        .changesInterval = faster(usual.changesInterval),
        .changesRetry = faster(usual.changesRetry),
        .now = [&] { return QDateTime::fromMSecsSinceEpoch(now(), QTimeZone::UTC); },
    });

    Day day;
    QHash<QString, qint64> out;
    QObject::connect(&service, &library::LibraryService::newEpisodes, &service,
                     [&](const QString& slug, const QList<double>&) {
                         ++day.told;
                         day.slowest = std::max(day.slowest, double(now() - out[slug]) / 60'000);
                     });
    int changed = 0;
    QTimer world;
    QObject::connect(&world, &QTimer::timeout, &world, [&] {
        server.now = std::max(server.now, now());
        // Spread over the day, and all of them early enough to be told in it.
        constexpr int kAll = kEpisodes + kOthers;
        if (changed < kAll && server.now - start >= (changed * 2 + 1) * 23 * kHour / (2 * kAll)) {
            const bool episode = changed % (kAll / kEpisodes) == 0 && changed / 3 < kEpisodes;
            const auto slug =
                QStringLiteral("work-%1").arg(episode ? changed / 3 : kAiring + changed * 7);
            out[slug] = server.now;
            server.change(slug, episode ? 1 : 0);
            ++changed;
        }
    });
    world.start(1);
    service.startWatching();
    QTest::qWait(static_cast<int>(24 * kHour / kFaster));

    day.home = server.homes;
    day.changes = static_cast<int>(server.sinces.size());
    day.works = static_cast<int>(server.refreshes.size());
    day.requests = server.requests();
    return day;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    std::printf("day\thome\tchanges\tworks\trequests of works\tall\ttold\tslowest (min)\n");
    for (const auto* mode : {"ages", "first", "changes"}) {
        const auto day = run(QString::fromLatin1(mode));
        std::printf("%s\t%d\t%d\t%d\t%lld\t%lld\t%d\t%.0f\n", mode, day.home, day.changes,
                    day.works, static_cast<long long>(day.requests - day.home - day.changes),
                    static_cast<long long>(day.requests), day.told, day.slowest);
        std::fflush(stdout);
    }
    return 0;
}
