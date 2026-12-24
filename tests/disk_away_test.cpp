#include "app/anime_view.h"
#include "app/backup_view.h"
#include "app/downloads_view.h"
#include "app/library_model.h"
#include "app/storage_view.h"
#include "download_test_support.h"
#include "downloads/keep_ahead.h"
#include "folder_link.h"

#include <QSignalSpy>
#include <QSqlRecord>
#include <QTest>

#include <map>

using namespace animehub;
using namespace animehub::testing;
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;
using downloads::TaskIssue;
using downloads::TaskState;
using library::Absence;

namespace {

const auto kAway = u"El disco no está conectado"_s;
const auto kOther = u"En esa carpeta hay otro disco"_s;
const auto kLost = u"El archivo no está en su carpeta"_s;

// What AppController puts on a library and its queue, tied as it ties them: every place that names
// a downloaded episode. One is made for each start.
struct App {
    FakeDownloadFixture& f;
    app::AppSettings settings;
    library::LibraryService library;
    const bool tied = tie(); // before any of the places below looks for a file
    playback::Player player;
    app::LibraryModel model;
    downloads::KeepAhead keep;
    app::DownloadsView downloads;
    app::StorageView storage;
    backup::BackupService copies;
    app::BackupView backup;
    std::map<QString, std::unique_ptr<app::AnimeView>> pages;
    QStringList said; // the notices, in order

    explicit App(FakeDownloadFixture& fixture, bool restored = false)
        : f(fixture), settings(f.root->filePath(u"settings.ini"_s), f.downloadsDir),
          library(*f.library, *f.api, nullptr,
                  [this](const QString& path,
                         qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                      const auto bin = f.root->filePath(u"bin-"_s + QFileInfo(path).fileName());
                      if (!QFile::rename(path, bin)) {
                          return std::unexpected(platform::TrashProblem::Refused);
                      }
                      return bin;
                  }),
          player(
              *f.library, [] { return playback::PlayerSettings{}; },
              [](const QString&) { return false; }),
          model(library, *f.manager, *f.api),
          keep({.database = *f.database,
                .library = library,
                .downloads = *f.manager,
                .settings = [this] { return downloadSettings(); }}),
          downloads(*f.manager, library, player, settings),
          storage(library, model, *f.manager, [this] { return settings.downloadDirectory(); }),
          copies(f.root->path()), backup(copies, library, settings) {
        const auto say = [this](const QString& text) { said.append(text); };
        QObject::connect(&settings, &app::AppSettings::downloadDirectoryChanged, &library,
                         [this] { f.downloadsDir = settings.downloadDirectory(); });
        QObject::connect(&settings, &app::AppSettings::downloadDirectoryChosen, &library,
                         [this] { f.manager->useDisk(settings.downloadDirectory()); });
        QObject::connect(&downloads, &app::DownloadsView::message, &library, say);
        QObject::connect(f.manager.get(), &downloads::DownloadManager::taskCompleted, &library,
                         [this](qint64 id) {
                             const auto task = f.manager->task(id);
                             library.arrived(task->slug, task->targetPath);
                         });
        keep.start(true, restored);
        backup.refreshFiles();
        QObject::connect(&f.manager->disks(), &downloads::KnownDisks::changed, &library,
                         [this, first = true]() mutable {
                             if (!std::exchange(first, false)) {
                                 backup.refreshFiles();
                             }
                             library.verifyFilesAsync();
                         });
        QObject::connect(&f.manager->disks(), &downloads::KnownDisks::left, &library,
                         &library::LibraryService::verifyFilesAsync);
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            auto& page = pages[slug] = std::make_unique<app::AnimeView>(
                app::Services{*f.api, library, *f.manager, player, settings, {}, &model, &keep});
            QObject::connect(page.get(), &app::AnimeView::message, &library, say);
            page->open(slug);
        }
        storage.setActive(true);
    }

    bool tie() {
        library.setDownloadDirectory([this] { return f.downloadsDir; });
        library.setWhereabouts(
            downloads::whereabouts([this]() -> auto& { return f.manager->disks(); }));
        return true;
    }

    [[nodiscard]] downloads::DownloadSettings downloadSettings() const {
        return {.directory = f.downloadsDir,
                .providers = f.providers,
                .maxConcurrent = f.maxConcurrent};
    }

    // What the page says of an episode.
    [[nodiscard]] QString standing(const QString& slug, double number) {
        auto* episodes = pages[slug]->episodes();
        return episodes
            ->data(episodes->index(episodes->rowOf(number)), app::EpisodeModel::StandingRole)
            .toString();
    }
    [[nodiscard]] QString figure(const QString& slug, const QString& caption) {
        for (const auto& figure : pages[slug]->figures()) {
            if (const auto map = figure.toMap(); map.value(u"caption"_s) == caption) {
                return map.value(u"value"_s).toString();
            }
        }
        return {};
    }
    [[nodiscard]] static const app::DownloadSeriesRow* row(const app::DownloadSeriesModel* model,
                                                           const QString& slug) {
        const auto& rows = model->rows();
        const auto it = std::ranges::find(rows, slug, &app::DownloadSeriesRow::slug);
        return it == rows.end() ? nullptr : &*it;
    }
    [[nodiscard]] QString summary(const QString& slug) {
        const auto* found = row(downloads.completed(), slug);
        return found ? found->summary : QString();
    }
    [[nodiscard]] QString problem(const QString& slug) {
        const auto* found = row(downloads.current(), slug);
        return found ? found->problemText : QString();
    }
    [[nodiscard]] QString action(const QString& slug) {
        const auto* found = row(downloads.current(), slug);
        return found && !found->problems.isEmpty() ? found->problems.first().actionText : QString();
    }
    // What the last thing done says.
    template <class Do> QString says(Do what) {
        said.clear();
        what();
        return said.isEmpty() ? QString() : said.last();
    }
};

} // namespace

// A library whose downloads are on a disk that goes and comes, or that another one replaces, as the
// whole application shows it. Three works: "Descargar los próximos episodios" is on for Frieren.
class DiskAwayTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;
    std::unique_ptr<FakeDisk> disk_;
    std::unique_ptr<App> app_;
    const QList<Episode> all_{
        {kFrieren, 1}, {kFrieren, 2}, {kBebop, 1}, {kBebop, 2}, {kDandadan, 1}};

private slots:
    void init() {
        f_.init(false);
        disk_ = std::make_unique<FakeDisk>(f_.root->path());
        f_.volumeId = disk_->volumeId();
        f_.downloadsDir = disk_->downloads();
        f_.serveMegaApi();
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            f_.resolveTo(resolution({{"MEGA", megaUrl()}}), slug);
            QVERIFY(f_.library->setInLibrary(slug, true));
            QList<api::Episode> episodes;
            for (int number = 1; number <= 4; ++number) {
                episodes.append({.id = slug + QString::number(number), .number = double(number)});
            }
            QVERIFY(f_.library->syncEpisodes(slug, episodes, false));
        }
        f_.makeManager();
        app_ = std::make_unique<App>(f_);
        QVERIFY(f_.enqueueMany(kBebop, {1, 2}));
        QVERIFY(f_.enqueueMany(kDandadan, {1}));
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2}));
        for (const auto& [slug, number] : all_) {
            QTRY_VERIFY_WITH_TIMEOUT(!pathOf(slug, number).isEmpty(), kDownloadTestTimeout);
        }
        QTRY_COMPARE_WITH_TIMEOUT(volumes(), QStringList{u"disk"_s}, kDownloadTestTimeout);
    }

    void cleanup() {
        app_.reset();
        f_.cleanup();
        disk_.reset();
    }

    // Started without its disk, nothing is forgotten, nothing is offered for download, and every
    // place says why. Back in, everything is as it was, without starting again.
    void aStartWithoutTheDiskForgetsNothing_data() {
        FakeDisk::rows();
    }
    void aStartWithoutTheDiskForgetsNothing() {
        QFETCH(const QString, instead);
        const auto before = everything();
        stop();
        disk_->unplug(instead);
        start();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::Away,
                                      kDownloadTestTimeout);
        }
        for (const auto& [slug, number] : all_) {
            QCOMPARE(app_->standing(slug, number), kAway + u'.');
            QVERIFY(app_->pages[slug]->episodes()->files(number).isEmpty()); // to drag out
        }
        // Those that were never downloaded are still the only ones to download.
        QCOMPARE(app_->pages[kBebop]->missingCount(), 2);
        QCOMPARE(app_->pages[kDandadan]->missingCount(), 3);
        QCOMPARE(app_->pages[kBebop]->primaryAction(), app::AnimeView::PrimaryAction::Play);
        QVERIFY2(app_->figure(kBebop, u"En disco"_s).endsWith(u" · "_s + kAway),
                 qPrintable(app_->figure(kBebop, u"En disco"_s)));
        // Doing something with one says the same.
        const auto sentence = kAway + u'.';
        auto& page = *app_->pages[kBebop];
        QCOMPARE(app_->says([&] { page.play(1); }), sentence);
        QCOMPARE(app_->says([&] { page.trashFile(1); }), sentence);
        QCOMPARE(app_->says([&] { page.showFile(1); }), sentence);
        QTRY_VERIFY(app_->summary(kBebop).startsWith(kAway));
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            const auto* row = App::row(app_->downloads.completed(), slug);
            QVERIFY(row);
            QVERIFY2(row->summary.startsWith(kAway + u" · "_s), qPrintable(row->summary));
            QVERIFY(!row->filesGone);
            QCOMPARE(row->episodes.first().detail, kAway + u'.');
            QCOMPARE(row->episodes.first().stateText, kAway);
        }
        const auto task = f_.taskFor(kBebop, 1);
        QVERIFY(task);
        QCOMPARE(app_->says([&] { app_->downloads.play(task->id); }), sentence);
        app_->downloads.downloadAgain(kBebop);
        QVERIFY(inLine().isEmpty());
        QTRY_VERIFY(app_->storage.diskGone());
        // From the bin's side: nothing to move, nothing forgotten.
        const auto cleaned = app_->library.trashFiles(kBebop, {1, 2});
        QVERIFY(cleaned && cleaned->files.isEmpty());
        QCOMPARE(cleaned->kept, (std::map<library::Kept, int>{{library::Kept::Away, 2}}));
        QCOMPARE(everything(), before);

        disk_->plug();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::None,
                                      kDownloadTestTimeout);
            QCOMPARE(app_->standing(slug, number), u"En disco"_s);
            QCOMPARE(app_->pages[slug]->episodes()->files(number).size(), 1);
        }
        QTRY_VERIFY(!app_->summary(kBebop).contains(kAway));
        QTRY_VERIFY(!app_->storage.diskGone());
        QVERIFY(!app_->figure(kBebop, u"En disco"_s).contains(kAway));
        QCOMPARE(everything(), before);
    }

    // What the library never had is downloaded when it is asked for, and waits for the disk; what
    // is on it is not downloaded twice into the same place, not even chosen by hand. Several that
    // wait say in the page what they say in Descargas.
    void onlyWhatIsNotOnTheDiskIsDownloaded_data() {
        FakeDisk::rows();
    }
    void onlyWhatIsNotOnTheDiskIsDownloaded() {
        QFETCH(const QString, instead);
        disk_->unplug(instead);
        // The first who misses one makes the library look for the rest.
        QCOMPARE(app_->says([&] { app_->pages[kBebop]->play(2); }), kAway + u'.');
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), Absence::Away,
                                  kDownloadTestTimeout);
        auto& page = *app_->pages[kBebop];
        page.episodes()->toggle(1, false);
        QCOMPARE(page.episodes()->selectedMissing(), 0);
        page.downloadSelection();
        QVERIFY(inLine().isEmpty());
        page.downloadMissing();
        const auto waits = [this](double number) {
            const auto task = f_.taskFor(kBebop, number);
            return task && task->state == TaskState::Waiting && task->issue == TaskIssue::DiskAway;
        };
        QTRY_VERIFY_WITH_TIMEOUT(waits(3) && waits(4), kDownloadTestTimeout);
        QCOMPARE(inLine(), (QList<Episode>{{kBebop, 3}, {kBebop, 4}}));
        const auto why = instead == u"another disk" ? kOther : kAway;
        QTRY_COMPARE(app_->problem(kBebop), why);
        QTRY_VERIFY2(app_->figure(kBebop, u"Descarga"_s).startsWith(why),
                     qPrintable(QVariant(page.figures()).toStringList().join(u'|')));
        QCOMPARE(app_->standing(kBebop, 3), why + u'.');
        QCOMPARE(app_->standing(kBebop, 1), kAway + u'.');

        disk_->plug();
        for (const double number : {3, 4}) {
            QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(pathOf(kBebop, number)), kDownloadTestTimeout);
        }
    }

    // On its own disk, what is not there was deleted: the library forgets it, also at a start, and
    // it can be downloaded. The rest stays.
    void whatWasDeletedFromItsDiskIsForgotten_data() {
        QTest::addColumn<bool>("closed"); // when it was deleted
        QTest::newRow("open") << false;
        QTest::newRow("closed") << true;
    }
    void whatWasDeletedFromItsDiskIsForgotten() {
        QFETCH(const bool, closed);
        const auto path = pathOf(kBebop, 1);
        if (closed) {
            stop();
        }
        QVERIFY(QFile::remove(path));
        if (closed) {
            const auto next = pathOf(kFrieren, 1); // which its rule would bring
            QVERIFY(QFile::remove(next));
            start();
            QTRY_VERIFY_WITH_TIMEOUT(pathOf(kFrieren, 1).isEmpty(), kDownloadTestTimeout);
            QCOMPARE(refused(), QStringList{u"name=keep_ahead.skip/%1/1"_s.arg(kFrieren)});
            QVERIFY(inLine().isEmpty());
        } else {
            // Whoever misses it says so, and the library knows it at once.
            QCOMPARE(app_->says([&] { app_->pages[kBebop]->play(1); }),
                     u"El archivo ya no está en el disco."_s);
            QVERIFY(pathOf(kBebop, 1).isEmpty());
        }
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kBebop, 1).isEmpty(), kDownloadTestTimeout);
        QTRY_COMPARE(app_->standing(kBebop, 1), u"Sin descargar"_s);
        QCOMPARE(app_->pages[kBebop]->missingCount(), 3);
        QVERIFY(!pathOf(kBebop, 2).isEmpty());
        QTRY_VERIFY([&] {
            const auto* row = App::row(app_->downloads.completed(), kBebop);
            return row && row->goneCount == 1 && row->filesOnDisk == 1;
        }());
    }

    // Nobody can tell where a file is whose folder is not in its place: the library keeps it, does
    // not say that it has it, and who wants it can download it again.
    void whatNobodyCanTellIsKeptAndCanBeDownloaded() {
        const auto folder = QFileInfo(pathOf(kBebop, 1)).absolutePath();
        const auto path = pathOf(kBebop, 1);
        stop();
        const auto aside = f_.root->filePath(u"aside"_s);
        QVERIFY(QDir().rename(f_.downloadsDir, aside)); // the whole download folder
        start();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), Absence::Lost, kDownloadTestTimeout);
        QCOMPARE(app_->standing(kBebop, 1), kLost + u'.');
        QCOMPARE(app_->says([&] { app_->pages[kBebop]->play(1); }), kLost + u'.');
        QTRY_COMPARE(app_->row(app_->downloads.completed(), kBebop)->episodes.first().detail,
                     kLost + u'.');
        QCOMPARE(pathOf(kBebop, 1), path);
        // Nothing by itself: the rule waits too.
        QVERIFY(inLine().isEmpty());
        QCOMPARE(app_->pages[kBebop]->missingCount(), 4);

        QVERIFY(QDir().rename(aside, f_.downloadsDir));
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), Absence::None, kDownloadTestTimeout);
        QCOMPARE(app_->standing(kBebop, 1), u"En disco"_s);
        QCOMPARE(app_->pages[kBebop]->missingCount(), 2);

        // Away again, and the person does not wait.
        QVERIFY(QDir().rename(f_.downloadsDir, aside));
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), Absence::Lost, kDownloadTestTimeout);
        app_->pages[kBebop]->download(1);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path), kDownloadTestTimeout);
        QTRY_COMPARE(app_->library.absence(path), Absence::None);
        QCOMPARE(QFileInfo(path).absolutePath(), folder);
    }

    // A disk that broke: with the downloads going to another place, its episodes can be downloaded
    // there, chosen by hand. Not as part of anything else.
    void theVideosOfADiskThatDiedCanBeDownloadedElsewhere() {
        disk_->unplug(u"nothing"_s);
        const auto lost = pathOf(kBebop, 1);
        app_->settings.setDownloadDirectory(f_.root->filePath(u"Elsewhere"_s));
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(lost), Absence::Away, kDownloadTestTimeout);
        auto& page = *app_->pages[kBebop];
        QCOMPARE(page.missingCount(), 2);
        page.episodes()->toggle(1, false);
        QCOMPARE(page.episodes()->selectedMissing(), 1);
        page.downloadSelection();
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kBebop, 1).startsWith(f_.downloadsDir) &&
                                     QFile::exists(pathOf(kBebop, 1)),
                                 kDownloadTestTimeout);
        QTRY_COMPARE(app_->standing(kBebop, 1), u"En disco"_s);
        QCOMPARE(app_->standing(kBebop, 2), kAway + u'.');
    }

    // Another disk has the place of the one that broke. Taking it, from the row that waits or by
    // choosing the folder again, lets go on what was in progress, in line and out of its schedule;
    // of the old videos nothing is said to be deleted, nor goes to the bin. If the old disk comes
    // back, its videos are there again.
    void aDiskThatReplacesAnotherIsTakenWhenThePersonSaysSo_data() {
        QTest::addColumn<bool>("fromTheRow"); // else from Ajustes
        QTest::addColumn<bool>("folder");     // whether it has the download folder
        QTest::newRow("Usar este disco") << true << true;
        QTest::newRow("Usar este disco, without the folder") << true << false;
        QTest::newRow("the folder again in Ajustes") << false << true;
        QTest::newRow("the folder again in Ajustes, without it") << false << false;
    }
    void aDiskThatReplacesAnotherIsTakenWhenThePersonSaysSo() {
        QFETCH(const bool, fromTheRow);
        QFETCH(const bool, folder);
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        const auto old = filesNow();
        const auto links = everything(u"SELECT * FROM episode_file"_s);
        QVERIFY(!links.isEmpty());

        // One in progress when the disk goes, one in line behind it, and one with its schedule.
        f_.maxConcurrent = 1;
        f_.manager->reconcileConcurrency();
        int transfers = 0;
        f_.engine->setAddHandler([&](FakeTransferEngine::Entry& entry) -> std::optional<QString> {
            if (++transfers == 1) {
                disk_->unplug(u"another disk"_s);
                if (!folder) {
                    QDir(disk_->downloads()).removeRecursively();
                }
                entry.status = decltype(entry.status)::Error;
                entry.errorCode = 17; // aria2: input or output failed
                return std::nullopt;
            }
            FakeTransferEngine::writeBytes(entry.partialPath, megaEncrypted());
            entry.status = decltype(entry.status)::Complete;
            entry.completedBytes = entry.totalBytes = megaEncrypted().size();
            return std::nullopt;
        });
        QVERIFY(f_.enqueueMany(kBebop, {3, 4}));
        const auto waits = [this](const QString& slug, double number) {
            const auto task = f_.taskFor(slug, number);
            return task && task->state == TaskState::Waiting &&
                   task->issue == TaskIssue::DiskAway &&
                   task->issueDetail == downloads::kAnotherDisk;
        };
        QTRY_VERIFY_WITH_TIMEOUT(waits(kBebop, 3) && waits(kBebop, 4), kDownloadTestTimeout);
        // Out of its hours from here on.
        const auto now = QTime::currentTime();
        const int minute = now.hour() * 60 + now.minute();
        f_.schedule = {.mode = downloads::ScheduleMode::Window,
                       .startMinute = (minute + 600) % 1440,
                       .endMinute = (minute + 660) % 1440};
        f_.manager->reconcileConcurrency();
        QVERIFY(
            f_.manager->enqueue(kDandadan, 2, titleOf(kDandadan), downloads::TaskOrigin::Manual));
        QTRY_COMPARE(app_->problem(kBebop), kOther);
        QCOMPARE(app_->action(kBebop), u"Usar este disco"_s);
        QTRY_COMPARE(app_->standing(kBebop, 1), kAway + u'.');
        QCOMPARE(volumes(), QStringList{u"disk"_s});
        QVERIFY(filesNow().isEmpty());

        if (fromTheRow) {
            app_->downloads.fixProblem(kBebop, u"disk"_s);
        } else {
            app_->settings.setDownloadDirectory(app_->settings.downloadDirectory());
        }
        QTRY_COMPARE_WITH_TIMEOUT(volumes(), (QStringList{u"disk"_s, u"other"_s}),
                                  kDownloadTestTimeout);
        QTRY_VERIFY(f_.taskFor(kBebop, 3)->state != TaskState::Waiting);
        f_.schedule = {};
        f_.manager->reconcileConcurrency();
        // What the rule wants is not on this disk: it is downloaded to it.
        for (const auto& [slug, number] : QList<Episode>{
                 {kBebop, 3}, {kBebop, 4}, {kDandadan, 2}, {kFrieren, 1}, {kFrieren, 2}}) {
            QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(slug, number)->state, TaskState::Completed,
                                      kDownloadTestTimeout);
            QTRY_VERIFY(QFile::exists(pathOf(slug, number)));
            QTRY_COMPARE(app_->standing(slug, number), u"En disco"_s);
        }
        QCOMPARE(transfers, 6);
        // The rest is still of the library: on the other disk, or nobody can tell.
        for (const auto& row : links) {
            QVERIFY(everything(u"SELECT * FROM episode_file"_s).contains(row));
        }
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), Absence::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(app_->standing(kBebop, 1), kLost + u'.');
        QCOMPARE(refused(), QStringList{});
        QVERIFY(app_->keep.takeUntold().isEmpty());
        QVERIFY(inLine().isEmpty());
        restartApp();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), Absence::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});

        disk_->plug();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::None,
                                      kDownloadTestTimeout);
            QCOMPARE(app_->standing(slug, number), u"En disco"_s);
        }
        QCOMPARE(filesNow(), old);
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 3)), Absence::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});
    }

    // What was made to go on by the change of disk is given up when the old one comes back: its
    // videos are there, and the queue and its history are as they were.
    void theVideosThatComeBackAreNotDownloadedAgain_data() {
        QTest::addColumn<bool>("restarted"); // before the old disk is back
        QTest::newRow("at once") << false;
        QTest::newRow("after a new start") << true;
    }
    void theVideosThatComeBackAreNotDownloadedAgain() {
        QFETCH(const bool, restarted);
        const auto old = filesNow();
        const auto done = f_.taskFor(kFrieren, 1)->id;
        disk_->unplug(u"another disk"_s);
        f_.manager->setQueueRunning(false);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kFrieren, 1)), Absence::Away,
                                  kDownloadTestTimeout);
        QVERIFY(f_.manager->useDisk(f_.downloadsDir));
        QTRY_COMPARE_WITH_TIMEOUT(inLine(), (QList<Episode>{{kFrieren, 1}, {kFrieren, 2}}),
                                  kDownloadTestTimeout);
        if (restarted) {
            restartApp();
            QCOMPARE(inLine(), (QList<Episode>{{kFrieren, 1}, {kFrieren, 2}}));
        }
        disk_->plug();
        QTRY_COMPARE_WITH_TIMEOUT(inLine(), QList<Episode>{}, kDownloadTestTimeout);
        if (!restarted) {
            QCOMPARE(f_.taskFor(kFrieren, 1)->id, done);
            QCOMPARE(f_.taskFor(kFrieren, 1)->state, TaskState::Completed);
        }
        QCOMPARE(refused(), QStringList{});
        QCOMPARE(filesNow(), old);
    }

    // The videos of the library were nowhere the first time AnimeHub looked: a copy restored on
    // another computer, or deleted by hand before AnimeHub knew the disks. What is unknown is where
    // they are, and nothing else: the rule goes on, and downloads what it wants.
    void aLibraryWithoutItsVideosGoesOnDownloading_data() {
        QTest::addColumn<bool>("restored");
        QTest::addColumn<bool>("folder"); // whether there is a download folder
        QTest::addColumn<bool>("again");  // the rule is turned off and on, instead of a new start
        for (const bool folder : {true, false}) {
            const auto* where = folder ? "" : ", without the folder";
            QTest::addRow("restored, at the next start%s", where) << true << folder << false;
            QTest::addRow("restored, asked for again%s", where) << true << folder << true;
            QTest::addRow("deleted by hand%s", where) << false << folder << true;
        }
    }
    void aLibraryWithoutItsVideosGoesOnDownloading() {
        QFETCH(const bool, restored);
        QFETCH(const bool, folder);
        QFETCH(const bool, again);
        stop();
        QVERIFY(QDir(f_.downloadsDir).removeRecursively());
        QVERIFY(!folder || QDir().mkpath(f_.downloadsDir));
        if (!restored) {
            forgetDisks();
            QVERIFY(f_.database->run(u"UPDATE anime SET keep_ahead = 0"_s));
        }
        start(restored);
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::Lost,
                                      kDownloadTestTimeout);
            QCOMPARE(app_->standing(slug, number), kLost + u'.');
        }
        QVERIFY(inLine().isEmpty()); // the person may say where they are
        if (again) {
            QVERIFY(app_->keep.setRule(kFrieren, {}));
            QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2}));
        } else {
            restartApp();
        }
        for (const double number : {1, 2}) {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, number), kDownloadTestTimeout);
            QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kFrieren, number), u"En disco"_s,
                                      kDownloadTestTimeout);
        }
        QCOMPARE(refused(), QStringList{});
        restartApp();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), Absence::Lost,
                                  kDownloadTestTimeout);
        QVERIFY(inLine().isEmpty());

        // From here on it is known what the person deletes.
        deleteByHand(kFrieren, 1);
        QTRY_COMPARE_WITH_TIMEOUT(refused(), skipped({1}), kDownloadTestTimeout);
        restartApp();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
        QCOMPARE(refused(), skipped({1}));
    }

    // A copy restored on a computer without the disk it names, and with another folder.
    void aDiskThisComputerNeverHadHoldsNothing() {
        stop();
        disk_->unplug(u"nothing"_s);
        const auto gone = f_.root->filePath(u"gone"_s);
        QVERIFY(QDir().mkpath(gone));
        QVERIFY(linkFolder(gone, disk_->place()));
        QVERIFY(QDir().rmdir(gone));
        f_.downloadsDir = f_.root->filePath(u"Elsewhere"_s);
        start(true);
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::Away,
                                      kDownloadTestTimeout);
        }
        QVERIFY(inLine().isEmpty());
        restartApp();
        for (const double number : {1, 2}) {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, number), kDownloadTestTimeout);
            QVERIFY(pathOf(kFrieren, number).startsWith(f_.downloadsDir));
        }
        QCOMPARE(app_->standing(kBebop, 1), kAway + u'.');
        QCOMPARE(refused(), QStringList{});
    }

    // Its disk was not there the first time AnimeHub looked: once it is, it is the one, and what
    // was downloaded meanwhile where it goes takes nothing from it.
    void aDiskThatWasNotThereTheFirstTime_data() {
        FakeDisk::rows();
    }
    void aDiskThatWasNotThereTheFirstTime() {
        QFETCH(const QString, instead);
        const auto old = filesNow();
        stop();
        forgetDisks();
        disk_->unplug(instead);
        start();
        for (const double number : {1, 2}) {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, number), kDownloadTestTimeout);
        }
        QTRY_VERIFY_WITH_TIMEOUT(inLine().isEmpty(), kDownloadTestTimeout);
        disk_->plug();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::None,
                                      kDownloadTestTimeout);
        }
        QTRY_COMPARE_WITH_TIMEOUT(volumes(), QStringList{u"disk"_s}, kDownloadTestTimeout);
        QCOMPARE(filesNow(), old);
        QCOMPARE(refused(), QStringList{});
        deleteByHand(kFrieren, 1);
        QTRY_COMPARE_WITH_TIMEOUT(refused(), skipped({1}), kDownloadTestTimeout);
    }

    // The same, with one more downloaded meanwhile: the old disk does not have it, and is as much
    // its own as the other.
    void aDiskThatWasNotThereTheFirstTimeLacksWhatCameLater() {
        stop();
        forgetDisks();
        disk_->unplug(u"another disk"_s);
        start();
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(inLine().isEmpty(), kDownloadTestTimeout);
        disk_->plug();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::None,
                                      kDownloadTestTimeout);
        }
        QTRY_COMPARE_WITH_TIMEOUT(volumes(), (QStringList{u"disk"_s, u"other"_s}),
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 3)), Absence::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});
    }

    // The same with a link to the disk in its place, which leads nowhere meanwhile.
    void aLinkedDiskThatWasNotThereTheFirstTime() {
        const auto old = filesNow();
        stop();
        forgetDisks();
        const auto real = f_.root->filePath(u"real"_s);
        const auto aside = f_.root->filePath(u"aside"_s);
        QVERIFY(QDir().rename(disk_->place(), real));
        QVERIFY(linkFolder(real, disk_->place()));
        QVERIFY(QDir().rename(real, aside));
        start();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::Away,
                                      kDownloadTestTimeout);
        }
        QVERIFY(inLine().isEmpty());
        QVERIFY(QDir().rename(aside, real));
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), Absence::None,
                                      kDownloadTestTimeout);
        }
        QTRY_COMPARE_WITH_TIMEOUT(volumes(), QStringList{u"disk"_s}, kDownloadTestTimeout);
        QCOMPARE(filesNow(), old);
        QCOMPARE(refused(), QStringList{});
    }

    // The same letter, empty, and another serial: nobody can tell it from a disk that is not his,
    // so it says so where the disk is looked for, and one action ends it.
    void aFormattedDiskIsTakenWithOneAction() {
        stop();
        QVERIFY(QDir(disk_->place()).removeRecursively());
        QVERIFY(QDir().mkpath(disk_->place()));
        disk_->set(u"formatted"_s);
        for (int times = 0; times < 2; ++times) {
            start();
            QTRY_VERIFY_WITH_TIMEOUT(app_->storage.anotherDisk(), kDownloadTestTimeout);
            QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kFrieren, 1), kAway + u'.',
                                      kDownloadTestTimeout);
            QVERIFY(inLine().isEmpty());
            QCOMPARE(filesNow(), QStringList{});
            if (times == 0) {
                stop();
            }
        }
        app_->storage.useDisk();
        for (const double number : {1, 2}) {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, number), kDownloadTestTimeout);
            QTRY_COMPARE(app_->standing(kFrieren, number), u"En disco"_s);
        }
        QTRY_VERIFY(!app_->storage.diskGone());
        QCOMPARE(app_->standing(kBebop, 1), kLost + u'.');
        QCOMPARE(refused(), QStringList{});
        QVERIFY(app_->keep.takeUntold().isEmpty());

        app_->pages[kFrieren]->trashFile(1);
        QTRY_COMPARE_WITH_TIMEOUT(refused(), skipped({1}), kDownloadTestTimeout);
        restartApp();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), Absence::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(refused(), skipped({1}));
        QVERIFY(!app_->storage.diskGone());
    }

    // One video that was not there the first time is that one: what the person deletes afterwards
    // is deleted, and the rule goes on after it.
    void aVideoMissingTheFirstTimeSaysNothingOfTheRest_data() {
        QTest::addColumn<bool>("byHand");
        QTest::newRow("Eliminar") << false;
        QTest::newRow("deleted by hand") << true;
    }
    void aVideoMissingTheFirstTimeSaysNothingOfTheRest() {
        QFETCH(const bool, byHand);
        stop();
        forgetDisks();
        QVERIFY(QFile::remove(pathOf(kBebop, 2)));
        start();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 2)), Absence::Lost,
                                  kDownloadTestTimeout);
        for (const double number : {1, 2}) {
            if (byHand) {
                deleteByHand(kFrieren, number);
            } else {
                app_->pages[kFrieren]->trashFile(number);
            }
        }
        QTRY_COMPARE_WITH_TIMEOUT(refused(), skipped({1, 2}), kDownloadTestTimeout);
        restartApp();
        for (const double number : {3, 4}) {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, number), kDownloadTestTimeout);
        }
        QCOMPARE(refused(), skipped({1, 2}));
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 2)), Absence::Lost,
                                  kDownloadTestTimeout);

        // Put back by hand, it is as any other.
        FakeTransferEngine::writeBytes(pathOf(kBebop, 2), "video");
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 2)), Absence::None,
                                  kDownloadTestTimeout);
        deleteByHand(kBebop, 2);
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kBebop, 2).isEmpty(), kDownloadTestTimeout);
    }

    // Watched with its disk away, a video goes to the bin once the disk is back, as it would have.
    void whatIsWatchedWithItsDiskAwayGoesToTheBinLater_data() {
        FakeDisk::rows();
    }
    void whatIsWatchedWithItsDiskAwayGoesToTheBinLater() {
        QFETCH(const QString, instead);
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        const auto first = pathOf(kFrieren, 1);
        disk_->unplug(instead);
        for (const double number : {1, 2}) {
            QVERIFY(app_->library.markWatched(kFrieren, number));
        }
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(first), Absence::Away,
                                  kDownloadTestTimeout);
        QCOMPARE(pathOf(kFrieren, 1), first);
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kFrieren, 1).isEmpty(), kDownloadTestTimeout);
        QVERIFY(QFile::exists(f_.root->filePath(u"bin-"_s + QFileInfo(first).fileName())));
        QVERIFY(isThere(kFrieren, 2)); // the last one watched
        QCOMPARE(refused(), QStringList{});
    }

    // The download folder renamed, and a download by hand that makes it again: what was in it was
    // not deleted, and is there again with its name.
    void aDownloadThatMakesTheFolderAgainForgetsNothing_data() {
        QTest::addColumn<bool>("queued"); // before the folder went
        QTest::newRow("asked for then") << false;
        QTest::newRow("queued before") << true;
    }
    void aDownloadThatMakesTheFolderAgainForgetsNothing() {
        QFETCH(const bool, queued);
        const auto path = pathOf(kBebop, 1);
        const auto aside = f_.root->filePath(u"aside"_s);
        QVERIFY(app_->keep.setRule(kFrieren, {}));
        if (queued) {
            f_.manager->setQueueRunning(false);
            app_->pages[kDandadan]->download(2);
        }
        QVERIFY(QDir().rename(f_.downloadsDir, aside));
        if (queued) {
            f_.manager->setQueueRunning(true);
        } else {
            app_->pages[kDandadan]->download(2);
        }
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 2), kDownloadTestTimeout);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), Absence::Lost, kDownloadTestTimeout);
        QCOMPARE(pathOf(kBebop, 1), path);
        QVERIFY(QDir(f_.downloadsDir).removeRecursively());
        QVERIFY(QDir().rename(aside, f_.downloadsDir));
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), Absence::None, kDownloadTestTimeout);
    }

    // An empty mount point shows the system's disk: it is not offered as the new one.
    void theSystemsDiskIsNotOffered() {
        disk_->unplug(u"an empty mount point"_s);
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        QTRY_COMPARE_WITH_TIMEOUT(app_->problem(kBebop), kAway, kDownloadTestTimeout);
        QVERIFY(app_->action(kBebop) != u"Usar este disco"_s);
        app_->storage.readDisk();
        QTRY_VERIFY(app_->storage.diskGone());
        QVERIFY(!app_->storage.anotherDisk());

        // Nor taken for the one that was offered a moment ago.
        disk_->set(u"other"_s);
        QTRY_COMPARE_WITH_TIMEOUT(app_->action(kBebop), u"Usar este disco"_s, kDownloadTestTimeout);
        disk_->set(u"system"_s);
        QCOMPARE(app_->says([&] { app_->downloads.fixProblem(kBebop, u"disk"_s); }), kAway + u'.');
        QCOMPARE(volumes(), QStringList{u"disk"_s});
    }

private:
    void stop() {
        app_.reset();
        bool stopped = false;
        f_.manager->shutdown([&] { stopped = true; }, false);
        QVERIFY(stopped);
        f_.manager.reset();
        f_.engine.reset();
    }
    void start(bool restored = false) {
        f_.makeManager();
        app_ = std::make_unique<App>(f_, restored);
    }
    // As a library from before AnimeHub knew the disks.
    void forgetDisks() {
        QVERIFY(f_.database->run(u"DELETE FROM maintenance WHERE name LIKE 'volume/%' OR name "
                                 u"LIKE 'video/%'"_s));
    }
    [[nodiscard]] bool isThere(const QString& slug, double number) const {
        const auto path = pathOf(slug, number);
        return !path.isEmpty() && QFile::exists(path);
    }
    void deleteByHand(const QString& slug, double number) {
        QVERIFY(QFile::remove(pathOf(slug, number)));
        app_->library.verifyFilesAsync();
    }
    [[nodiscard]] static QStringList skipped(const QList<int>& numbers) {
        QStringList names;
        for (const auto number : numbers) {
            names.append(u"name=keep_ahead.skip/%1/%2"_s.arg(kFrieren).arg(number));
        }
        return names;
    }
    void restartApp() {
        stop();
        start();
    }

    [[nodiscard]] QString pathOf(const QString& slug, double number) const {
        const auto episode = f_.library->episode(slug, number);
        return episode && *episode ? (*episode)->filePath : QString();
    }

    [[nodiscard]] QList<Episode> inLine() const {
        QList<Episode> episodes;
        for (const auto& task : f_.manager->tasks()) {
            if (task.active()) {
                episodes.append({task.slug, task.number});
            }
        }
        std::ranges::sort(episodes);
        return episodes;
    }

    // The videos in the place of the disk.
    [[nodiscard]] QStringList filesNow() const {
        QStringList names;
        QDirIterator it(disk_->place(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            names.append(it.next());
        }
        names.sort();
        return names;
    }

    [[nodiscard]] QStringList volumes() const {
        QStringList names;
        auto rows = f_.database->run(
            u"SELECT substr(name, 8) FROM maintenance WHERE name LIKE 'volume/%' ORDER BY name"_s);
        while (rows && rows->next()) {
            names.append(rows->value(0).toString().section(u'/', 0, 0));
        }
        return names;
    }

    // What the person is taken to have deleted or not to want.
    [[nodiscard]] QStringList refused() const {
        return everything(
            u"SELECT name FROM maintenance WHERE name LIKE 'keep_ahead.%' AND name NOT LIKE "
            u"'keep_ahead.bin%'"_s);
    }

    [[nodiscard]] QStringList everything(const QString& query) const {
        QStringList found;
        auto rows = f_.database->run(query);
        while (rows && rows->next()) {
            const auto record = rows->record();
            QStringList values;
            for (int column = 0; column < record.count(); ++column) {
                values.append(record.fieldName(column) + u'=' + record.value(column).toString());
            }
            found.append(values.join(u' '));
        }
        found.sort();
        return found;
    }
    // The whole library, row by row.
    [[nodiscard]] QStringList everything() const {
        QStringList rows;
        for (
            const auto& table : everything(
                u"SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'"_s)) {
            const auto name = table.section(u'=', 1);
            for (const auto& row : everything(u"SELECT * FROM "_s + name)) {
                rows.append(name + u' ' + row);
            }
        }
        return rows;
    }
};

QTEST_MAIN(DiskAwayTest)
#include "disk_away_test.moc"
