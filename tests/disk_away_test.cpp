#include "app/anime_view.h"
#include "app/backup_view.h"
#include "app/display.h"
#include "app/downloads_view.h"
#include "app/library_model.h"
#include "app/storage_view.h"
#include "download_test_support.h"
#include "downloads/keep_ahead.h"
#include "folder_link.h"
#include "real_disks.h"
#include "util/in_pool.h"

#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSqlRecord>
#include <QTemporaryDir>
#include <QTest>

#include <filesystem>
#include <map>

using namespace animehub;
using namespace animehub::testing;
using namespace Qt::StringLiterals;
using namespace std::chrono_literals;
using downloads::TaskIssue;
using downloads::TaskState;
using library::FileState;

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
    QStringList said;   // the notices, in order
    QStringList played; // files the system's player was given
    QStringList shown;  // files the system's file manager was asked to show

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
              *f.library,
              [this] {
                  return playback::PlayerSettings{
                      .kind = playback::PlayerKind::System,
                      .isThere = [ask = library.asker()](const QString& file) {
                          return library::isThere(ask(file));
                      }};
              },
              [this](const QString& path) {
                  played.append(path);
                  return true;
              }),
          model(library, *f.manager, *f.api),
          keep({.database = *f.database,
                .library = library,
                .downloads = *f.manager,
                .settings = [this] { return downloadSettings(); }}),
          downloads(*f.manager, library, player, settings, nullptr,
                    {.open = show(), .reveal = show()}),
          storage(library, model, *f.manager, [this] { return settings.downloadDirectory(); }),
          copies(f.root->path()), backup(copies, library, *f.api, settings) {
        const auto say = [this](const QString& text) { said.append(text); };
        QObject::connect(&settings, &app::AppSettings::downloadDirectoryChanged, &library,
                         [this] { f.downloadsDir = settings.downloadDirectory(); });
        QObject::connect(&settings, &app::AppSettings::downloadDirectoryChosen, &library, [this] {
            const auto folder = settings.downloadDirectory();
            library.ask({.who = &library,
                         .what = QStringLiteral("chosen folder"),
                         .paths = {.folders = {folder}},
                         .act = [this, folder] { f.manager->useDisk(folder, true); },
                         .asked = true});
        });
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
        QObject::connect(&f.manager->disks(), &downloads::KnownDisks::changed, &library.undos(),
                         &library::WaitingUndos::lookAgain);
        QObject::connect(&f.manager->disks(), &downloads::KnownDisks::left, &library,
                         &library::LibraryService::verifyFilesAsync);
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            auto& page = pages[slug] =
                std::make_unique<app::AnimeView>(app::Services{*f.api,
                                                               library,
                                                               *f.manager,
                                                               player,
                                                               settings,
                                                               {.open = show(), .reveal = show()},
                                                               &model,
                                                               &keep});
            QObject::connect(page.get(), &app::AnimeView::message, &library, say);
            page->open(slug);
        }
        storage.setActive(true);
    }

    std::function<void(const QString&)> show() {
        return [this](const QString& path) { shown.append(path); };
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
    [[nodiscard]] QString figure(const QString& slug, const QString& caption,
                                 const QString& what = u"value"_s) {
        for (const auto& figure : pages[slug]->figures()) {
            if (const auto map = figure.toMap(); map.value(u"caption"_s) == caption) {
                return map.value(what).toString();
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
    // What the last thing done says. Never pump events before `what` (callers may have captured
    // state right beforehand); if DiskRequests deferred `what` off-thread because the per-tick
    // patience budget was spent or another look was in flight, wait for the pool round and pump
    // its queued delivery before reading `said`.
    template <class Do> QString says(Do what) {
        said.clear();
        what();
        for (int turn = 0; turn < 3 && said.isEmpty(); ++turn) {
            if (!QTest::qWaitFor([&] { return util::pool().activeThreadCount() == 0; },
                                 kDownloadTestTimeout)) {
                break;
            }
            QCoreApplication::processEvents();
        }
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

    // What stands for the disk with that in its place, and how it is said.
    static FileState stateWith(const QString& instead) {
        return instead == u"another disk" ? FileState::Replaced : FileState::Away;
    }
    static QString wordsWith(const QString& instead) {
        return instead == u"another disk" ? kOther : kAway;
    }

private slots:
    void init() {
        f_.init(false);
        disk_ = std::make_unique<FakeDisk>(f_.root->path());
        f_.volumeOf = disk_->volumeOf();
        f_.diskPatience = disk_->patience();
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
        const auto why = wordsWith(instead);
        const auto before = everything();
        stop();
        disk_->unplug(instead);
        start();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)),
                                      stateWith(instead), kDownloadTestTimeout);
        }
        for (const auto& [slug, number] : all_) {
            QCOMPARE(app_->standing(slug, number), why + u'.');
            QVERIFY(app_->pages[slug]->episodes()->files(number).isEmpty()); // to drag out
        }
        // Those that were never downloaded are still the only ones to download.
        QCOMPARE(app_->pages[kBebop]->missingCount(), 2);
        QCOMPARE(app_->pages[kDandadan]->missingCount(), 3);
        QCOMPARE(app_->pages[kBebop]->primaryAction(), app::AnimeView::PrimaryAction::Play);
        QVERIFY2(app_->figure(kBebop, u"En disco"_s).endsWith(u" · "_s + why),
                 qPrintable(app_->figure(kBebop, u"En disco"_s)));
        // Doing something with one says the same.
        const auto sentence = why + u'.';
        auto& page = *app_->pages[kBebop];
        QCOMPARE(app_->says([&] { page.play(1); }), sentence);
        QCOMPARE(app_->says([&] { page.trashFile(1); }), sentence);
        QCOMPARE(app_->says([&] { page.showFile(1); }), sentence);
        QCOMPARE(app_->says([&] { page.openFolder(); }), sentence);
        // One in place of the other is a problem of the row, with its button; a disk that is not
        // there, what the row says.
        const bool replaced = why == kOther;
        const auto says = [&](const QString& slug) {
            const auto* row = App::row(app_->downloads.completed(), slug);
            return !row       ? QString()
                   : replaced ? row->problemText
                              : row->summary.section(u" · "_s, 0, 0);
        };
        QTRY_COMPARE(says(kBebop), why);
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            const auto* row = App::row(app_->downloads.completed(), slug);
            QVERIFY(row);
            QCOMPARE(says(slug), why);
            QCOMPARE(row->problems.isEmpty(), !replaced);
            QVERIFY(!replaced || row->problems.first().actionText == u"Usar este disco");
            QVERIFY(!row->filesGone);
            QCOMPARE(row->episodes.first().detail, why + u'.');
            QCOMPARE(row->episodes.first().stateText, why);
        }
        const auto task = f_.taskFor(kBebop, 1);
        QVERIFY(task);
        QCOMPARE(app_->says([&] { app_->downloads.play(task->id); }), sentence);
        QCOMPARE(app_->says([&] { app_->downloads.showFile(task->id); }), sentence);
        QCOMPARE(app_->says([&] { app_->downloads.openSeriesFolder(kBebop); }), sentence);
        app_->downloads.downloadAgain(kBebop);
        QVERIFY(inLine().isEmpty());
        QTRY_VERIFY(app_->storage.diskGone());
        // From the bin's side: nothing to move, nothing forgotten.
        const auto cleaned = app_->library.trashFiles(kBebop, {1, 2});
        QVERIFY(cleaned && cleaned->files.isEmpty());
        QCOMPARE(cleaned->kept,
                 (std::map<library::Kept, int>{
                     {replaced ? library::Kept::Replaced : library::Kept::Away, 2}}));
        QCOMPARE(everything(), before);

        disk_->plug();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Here,
                                      kDownloadTestTimeout);
            QCOMPARE(app_->standing(slug, number), u"En disco"_s);
            QCOMPARE(app_->pages[slug]->episodes()->files(number).size(), 1);
        }
        QTRY_VERIFY(says(kBebop) != why);
        QTRY_VERIFY(!app_->storage.diskGone());
        QVERIFY(!app_->figure(kBebop, u"En disco"_s).contains(why));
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
        const auto why = wordsWith(instead);
        disk_->unplug(instead);
        // The first who misses one makes the library look for the rest.
        QCOMPARE(app_->says([&] { app_->pages[kBebop]->play(2); }), why + u'.');
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), stateWith(instead),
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
        QTRY_COMPARE(app_->problem(kBebop), why);
        QTRY_VERIFY2(app_->figure(kBebop, u"Descarga"_s).startsWith(why),
                     qPrintable(QVariant(page.figures()).toStringList().join(u'|')));
        QCOMPARE(app_->standing(kBebop, 3), why + u'.');
        QCOMPARE(app_->standing(kBebop, 1), why + u'.');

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
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout); // in its place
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
        FakeDisk::move(f_.downloadsDir, aside); // the whole download folder
        start();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), FileState::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(app_->standing(kBebop, 1), kLost + u'.');
        QCOMPARE(app_->says([&] { app_->pages[kBebop]->play(1); }), kLost + u'.');
        QTRY_COMPARE(app_->row(app_->downloads.completed(), kBebop)->episodes.first().detail,
                     kLost + u'.');
        QCOMPARE(pathOf(kBebop, 1), path);
        // Nothing by itself: the rule waits too.
        QVERIFY(inLine().isEmpty());
        QCOMPARE(app_->pages[kBebop]->missingCount(), 4);

        FakeDisk::move(aside, f_.downloadsDir);
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), FileState::Here,
                                  kDownloadTestTimeout);
        QCOMPARE(app_->standing(kBebop, 1), u"En disco"_s);
        QCOMPARE(app_->pages[kBebop]->missingCount(), 2);

        // Away again, and the person does not wait.
        FakeDisk::move(f_.downloadsDir, aside);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), FileState::Lost,
                                  kDownloadTestTimeout);
        app_->pages[kBebop]->download(1);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path), kDownloadTestTimeout);
        QTRY_COMPARE(app_->library.absence(path), FileState::Here);
        QCOMPARE(QFileInfo(path).absolutePath(), folder);
    }

    // A disk that broke: with the downloads going to another place, its episodes can be downloaded
    // there, chosen by hand. Not as part of anything else.
    void theVideosOfADiskThatDiedCanBeDownloadedElsewhere() {
        disk_->unplug(u"nothing"_s);
        const auto lost = pathOf(kBebop, 1);
        app_->settings.setDownloadDirectory(f_.root->filePath(u"Elsewhere"_s));
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(lost), FileState::Away,
                                  kDownloadTestTimeout);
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
        QTRY_COMPARE(app_->standing(kBebop, 1), kOther + u'.');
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
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(app_->standing(kBebop, 1), kLost + u'.');
        QCOMPARE(refused(), QStringList{});
        QVERIFY(app_->keep.takeUntold().isEmpty());
        QVERIFY(inLine().isEmpty());
        restartApp();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});

        disk_->plug();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Here,
                                      kDownloadTestTimeout);
            QCOMPARE(app_->standing(slug, number), u"En disco"_s);
        }
        QCOMPARE(filesNow(), old);
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 3)), FileState::Lost,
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
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kFrieren, 1)), FileState::Replaced,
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
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Lost,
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
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Lost,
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
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Away,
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

    // Its disk was not there the first time AnimeHub looked, and the first one where it saw a video
    // is that of what was downloaded meanwhile: his says so once it is there, and one action ends
    // it. Nothing is taken from it.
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
        useTheOther();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Here,
                                      kDownloadTestTimeout);
        }
        QTRY_COMPARE_WITH_TIMEOUT(volumes().size(), 2, kDownloadTestTimeout);
        QCOMPARE(filesNow(), old);
        QCOMPARE(refused(), QStringList{});
        // Neither is one of them deleted for being on one disk alone.
        QVERIFY(QFile::exists(pathOf(kFrieren, 1)));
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
        useTheOther();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Here,
                                      kDownloadTestTimeout);
        }
        QTRY_COMPARE_WITH_TIMEOUT(volumes(), (QStringList{u"disk"_s, u"other"_s}),
                                  kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 3)), FileState::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});
    }

    // The first time AnimeHub looks, a backup copy has the place of the disk, and nothing tells
    // them apart: it is the disk of the folder. Nothing goes to its bin nor is refused for that,
    // and the other one is taken with one action, whole.
    void aCopyThatWasThereTheFirstTimeCostsNothing() {
        QVERIFY(app_->library.markWatched(kFrieren, 1));
        QVERIFY(app_->library.markWatched(kFrieren, 2));
        for (const double number : {3, 4}) { // what the rule brings then
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, number), kDownloadTestTimeout);
        }
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        const auto old = filesNow();
        const auto copy = f_.root->filePath(u"copy"_s);
        for (const auto& path : old) {
            const auto to = copy + path.sliced(disk_->place().size());
            QVERIFY(QDir().mkpath(QFileInfo(to).absolutePath()));
            QVERIFY(path == pathOf(kDandadan, 1) || QFile::copy(path, to));
        }
        stop();
        forgetDisks();
        disk_->unplug(u"nothing"_s);
        FakeDisk::move(copy, disk_->place());
        disk_->set(u"copy"_s);
        const auto there = filesNow();
        start();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kDandadan, 1)), FileState::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(volumes(), QStringList{u"copy"_s});
        QCOMPARE(app_->standing(kBebop, 1), u"En disco"_s);
        QCOMPARE(filesNow(), there);

        disk_->plug();
        useTheOther();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Here,
                                      kDownloadTestTimeout);
        }
        QCOMPARE(filesNow(), old);
        QCOMPARE(refused(), QStringList{});
        QVERIFY(app_->keep.takeUntold().isEmpty());
    }

    // The same with a link to the disk in its place, which leads nowhere meanwhile.
    void aLinkedDiskThatWasNotThereTheFirstTime() {
        const auto old = filesNow();
        stop();
        forgetDisks();
        const auto real = f_.root->filePath(u"real"_s);
        const auto aside = f_.root->filePath(u"aside"_s);
        FakeDisk::move(disk_->place(), real);
        QVERIFY(linkFolder(real, disk_->place()));
        FakeDisk::move(real, aside);
        start();
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Away,
                                      kDownloadTestTimeout);
        }
        QVERIFY(inLine().isEmpty());
        FakeDisk::move(aside, real);
        for (const auto& [slug, number] : all_) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), FileState::Here,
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
            QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kFrieren, 1), kOther + u'.',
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
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Lost,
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
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 2)), FileState::Lost,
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
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 2)), FileState::Lost,
                                  kDownloadTestTimeout);

        // Put back by hand, it is as any other.
        FakeTransferEngine::writeBytes(pathOf(kBebop, 2), "video");
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 2)), FileState::Here,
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
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(first), stateWith(instead),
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
        FakeDisk::move(f_.downloadsDir, aside);
        if (queued) {
            f_.manager->setQueueRunning(true);
        } else {
            app_->pages[kDandadan]->download(2);
        }
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 2), kDownloadTestTimeout);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), FileState::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(pathOf(kBebop, 1), path);
        QVERIFY(QDir(f_.downloadsDir).removeRecursively());
        FakeDisk::move(aside, f_.downloadsDir);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(path), FileState::Here,
                                  kDownloadTestTimeout);
    }

    // Another disk with the same names, whole or not: a backup copy, or somebody else's. It is not
    // taken for the one of the folder, whatever is missing from the library or was watched before:
    // nothing on it goes to the bin until the person says that it is theirs.
    void aCopyOfTheDiskIsNotTheDisk_data() {
        QTest::addColumn<bool>("whole");
        QTest::addColumn<bool>("unknown"); // the library names a video nobody has ever seen
        QTest::addColumn<bool>("before");  // what was watched, with no disk in yet
        for (const bool whole : {true, false}) {
            for (const bool unknown : {false, true}) {
                for (const bool before : {false, true}) {
                    QTest::addRow("%s%s, watched %s", whole ? "whole" : "without one",
                                  unknown ? ", one never seen" : "", before ? "before" : "then")
                        << whole << unknown << before;
                }
            }
        }
    }
    void aCopyOfTheDiskIsNotTheDisk() {
        QFETCH(const bool, whole);
        QFETCH(const bool, unknown);
        QFETCH(const bool, before);
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        if (unknown) {
            stop();
            forgetDisks();
            QVERIFY(QFile::remove(pathOf(kBebop, 2)));
            start();
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 2)), FileState::Lost,
                                      kDownloadTestTimeout);
        }
        const auto first = pathOf(kFrieren, 1);
        const auto copy = f_.root->filePath(u"copy"_s);
        for (const auto& path : filesNow()) {
            if (whole || path != pathOf(kDandadan, 1)) {
                const auto to = copy + path.sliced(disk_->place().size());
                QVERIFY(QDir().mkpath(QFileInfo(to).absolutePath()) && QFile::copy(path, to));
            }
        }
        disk_->unplug(u"nothing"_s);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(first), FileState::Away,
                                  kDownloadTestTimeout);
        const auto watch = [this] {
            for (const double number : {1, 2}) {
                QVERIFY(app_->library.markWatched(kFrieren, number));
            }
        };
        if (before) {
            watch();
        }
        FakeDisk::move(copy, disk_->place());
        disk_->set(u"copy"_s);
        const auto there = filesNow();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(first), FileState::Replaced,
                                  kDownloadTestTimeout);
        if (!before) {
            watch();
        }
        QTRY_COMPARE(app_->standing(kBebop, 1), kOther + u'.');
        if (!before) { // a new start does not go over what was watched until then
            restartApp();
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(first), FileState::Replaced,
                                      kDownloadTestTimeout);
        }
        QCOMPARE(filesNow(), there);
        QCOMPARE(volumes(), QStringList{u"disk"_s});
        QCOMPARE(refused(), QStringList{});
        // Not by hand either, and it says why.
        QCOMPARE(app_->says([&] { app_->pages[kFrieren]->trashFile(1); }), kOther + u'.');
        QCOMPARE(filesNow(), there);

        // It is the person's, and one action makes it as the other was; or their own is back.
        if (whole) {
            app_->pages[kFrieren]->useDisk();
        } else {
            disk_->plug();
        }
        QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kBebop, 1), u"En disco"_s, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(QFile::exists(first), !before, kDownloadTestTimeout);
        QTRY_COMPARE(pathOf(kFrieren, 1).isEmpty(), before);
        QVERIFY(isThere(kFrieren, 2)); // the last one watched
        QCOMPARE(refused(), QStringList{});
    }

    // The portable folder copied to the system's own disk, one video short: its files are there,
    // and where it says that it is another disk, it can be taken.
    void aFolderOnTheSystemsDiskIsOfferedForWhatItHolds() {
        stop();
        QVERIFY(QFile::remove(pathOf(kBebop, 2)));
        disk_->set(u"system"_s);
        start();
        QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kBebop, 1), kOther + u'.', kDownloadTestTimeout);
        app_->pages[kBebop]->download(3);
        QTRY_COMPARE_WITH_TIMEOUT(app_->problem(kBebop), kOther, kDownloadTestTimeout);
        QCOMPARE(app_->action(kBebop), u"Usar este disco"_s);
        QTRY_VERIFY(app_->storage.anotherDisk());
        QCOMPARE(app_->storage.goneText(), kOther + u'.');
        app_->downloads.fixProblem(kBebop, u"disk"_s);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kBebop, 1), u"En disco"_s, kDownloadTestTimeout);
        QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kBebop, 2), kLost + u'.', kDownloadTestTimeout);
        QTRY_VERIFY(!app_->storage.diskGone());
        QCOMPARE(refused(), QStringList{});
    }

    // A file system in memory is no disk, whatever there is in it: Linux has them where the disks
    // are mounted.
    void aTemporaryFileSystemIsNotOffered() {
        disk_->unplug(u"another disk"_s);
        disk_->set(u"memory"_s);
        FakeTransferEngine::writeBytes(pathOf(kBebop, 1), "video");
        app_->pages[kBebop]->download(3);
        QTRY_COMPARE_WITH_TIMEOUT(app_->problem(kBebop), kAway, kDownloadTestTimeout);
        QVERIFY(app_->action(kBebop) != u"Usar este disco"_s);
        QTRY_VERIFY(app_->storage.diskGone());
        QVERIFY(!app_->storage.anotherDisk());
        QVERIFY(!f_.manager->useDisk(f_.downloadsDir));
        QCOMPARE(volumes(), QStringList{u"disk"_s});
        QCOMPARE(filesNow(), QStringList{pathOf(kBebop, 1)});
    }

    // «Usar este disco» where a video of another disk is asked for: in the notice too.
    void theNoticeOfAnotherDiskNamesTheFile() {
        QSignalSpy replaced(&app_->library, &library::LibraryService::replaced);
        disk_->unplug(u"another disk"_s);
        FakeTransferEngine::writeBytes(pathOf(kBebop, 1), "what somebody else has");
        QCOMPARE(app_->says([&] { app_->pages[kBebop]->play(2); }), kOther + u'.');
        QTRY_VERIFY(!replaced.isEmpty());
        QCOMPARE(replaced.first().first().toString(), pathOf(kBebop, 2));
        replaced.clear();
        const auto trashed = app_->library.trashFiles(kBebop, {1, 2});
        QVERIFY(trashed);
        QCOMPARE(trashed->count, 0);
        QCOMPARE(trashed->kept, (std::map<library::Kept, int>{{library::Kept::Replaced, 2}}));
        QCOMPARE(replaced.size(), 1);
        QVERIFY(QFile::exists(pathOf(kBebop, 1)));
        // What went to the bin before its disk did does not come back to another one.
        disk_->plug();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Here,
                                  kDownloadTestTimeout);
        const auto binned = app_->library.trashFiles(kBebop, {1});
        QVERIFY(binned && binned->count == 1);
        disk_->unplug(u"another disk"_s);
        QVERIFY(!app_->library.restore(kBebop, binned->files));
        QCOMPARE(filesNow(), QStringList{});
        disk_->plug();
        QCOMPARE(*app_->library.restore(kBebop, binned->files), 1);
    }

    // Several works to the bin, one of them on a disk with another one in its place: what is
    // offered is to undo what did go.
    void whatWentToTheBinIsOfferedBackFirst() {
        QSignalSpy replaced(&app_->library, &library::LibraryService::replaced);
        const auto here = f_.root->filePath(u"here.mp4"_s);
        FakeTransferEngine::writeBytes(here, "video");
        QVERIFY(f_.library->removeEpisodeFile(kDandadan, 1, pathOf(kDandadan, 1)));
        QVERIFY(f_.library->setEpisodeFile(kDandadan, 1, here, 5));
        disk_->unplug(u"another disk"_s);
        using Works = QList<library::LibraryService::Numbers>;
        for (const auto& works :
             {Works{{kBebop, {1}}, {kDandadan, {1}}}, Works{{kDandadan, {1}}, {kBebop, {1}}}}) {
            const auto trashed = app_->library.trashFiles(works);
            const auto& moved = trashed.at(works.first().first == kDandadan ? 0 : 1);
            QVERIFY(moved && moved->count == 1);
            QCOMPARE(replaced.size(), 0);
            QCOMPARE(app_->library.restore(kDandadan, moved->files), 1);
        }
        QVERIFY(app_->library.trashFiles({{kBebop, {1}}, {kBebop, {2}}}).first());
        QCOMPARE(replaced.size(), 1); // once for all of them
    }

    // The same by the system's own answers: a disk, a copy of it with one video less, nothing, a
    // file system in memory, and the system's disk take turns at one place.
    void realDisksTakeTurns() {
        if (!mayMount()) {
            QSKIP("it makes disks and mounts them: only on a machine for tests");
        }
        const auto move = [](const QString& from, const QString& to, const QString& without = {}) {
            for (const auto& path : videosIn(from)) {
                const auto copy = to + path.sliced(from.size());
                if (without.isEmpty() || !path.contains(without)) {
                    QVERIFY(QDir().mkpath(QFileInfo(copy).absolutePath()));
                    QVERIFY(QFile::copy(path, copy));
                }
            }
        };
        stop();
        forgetDisks();
        // Beside the one init() fakes; not in memory, where the disk under the mount point is none.
        const bool memory = platform::volumeOf(f_.root->path()).temporary;
        const QTemporaryDir real(memory ? u"/var/tmp/animehub-XXXXXX"_s
                                        : f_.root->filePath(u"real-XXXXXX"_s));
        QVERIFY(real.isValid() && !platform::volumeOf(real.path()).temporary);
        RealDisks disks(real.path());
        const auto here = disks.place() + u"Anime"_s;
        const auto before = f_.downloadsDir;
        QVERIFY(disks.make(u"mine"_s));
        QVERIFY(disks.make(u"copy"_s));
        for (const auto& name : {u"mine"_s, u"copy"_s}) {
            QVERIFY(disks.put(name));
            move(before, here, name == u"copy" ? u"Dandadan"_s : QString());
        }
        QVERIFY(f_.library->relocateFiles(before, here));
        QVERIFY(f_.repository->relocate(before, here));
        f_.downloadsDir = here;
        f_.volumeOf = {};
        QVERIFY(disks.put(u"mine"_s));
        start();
        const auto becomes = [this](const QString& slug, double number, FileState state) {
            QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(slug, number)), state,
                                      kDownloadTestTimeout);
        };
        QTRY_COMPARE_WITH_TIMEOUT(volumes().size(), 1, kDownloadTestTimeout);
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));

        // The copy in its place: nothing of it goes to the bin, by the rule or by hand.
        disks.take();
        app_->library.verifyFilesAsync();
        becomes(kFrieren, 1, FileState::Away);
        QVERIFY(!f_.manager->useDisk(here));
        QVERIFY(disks.put(u"copy"_s));
        const auto copy = videosIn(here);
        QCOMPARE(copy.size(), 4);
        becomes(kFrieren, 1, FileState::Replaced);
        const auto first = pathOf(kFrieren, 1);
        for (const double number : {1, 2}) {
            QVERIFY(app_->library.markWatched(kFrieren, number));
        }
        QCOMPARE(app_->says([&] { app_->pages[kBebop]->trashFile(1); }), kOther + u'.');
        app_->pages[kBebop]->download(3);
        QTRY_COMPARE_WITH_TIMEOUT(app_->action(kBebop), u"Usar este disco"_s, kDownloadTestTimeout);
        QCOMPARE(videosIn(here), copy);
        QCOMPARE(volumes().size(), 1);

        // Back, what was watched goes, and what waited comes.
        QVERIFY(disks.put(u"mine"_s));
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kFrieren, 1).isEmpty(), kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});

        // Taken by the person's word, it is one more: what it lacks is missing.
        QVERIFY(disks.put(u"copy"_s));
        QVERIFY(QFile::exists(first));
        app_->library.verifyFilesAsync();
        becomes(kBebop, 1, FileState::Replaced);
        app_->pages[kBebop]->useDisk();
        becomes(kBebop, 1, FileState::Here);
        becomes(kDandadan, 1, FileState::Lost);
        QCOMPARE(volumes().size(), 2);
        QCOMPARE((*f_.library->entry(kDandadan))->downloadedEpisodes, 0);
        QCOMPARE(app_->pages[kDandadan]->missingCount(), 4);

        // Neither what is left without a disk nor a file system in memory is one to download to.
        disks.take();
#ifdef Q_OS_LINUX
        app_->library.verifyFilesAsync();
        becomes(kBebop, 1, FileState::Away);
        QVERIFY(!f_.manager->useDisk(here));
        QCOMPARE(QProcess::execute(u"mount"_s,
                                   {u"-t"_s, u"tmpfs"_s, u"tmpfs"_s, QDir(disks.place()).path()}),
                 0);
        FakeTransferEngine::writeBytes(pathOf(kBebop, 1), "video");
        app_->library.verifyFiles();
        QCOMPARE(app_->library.absence(pathOf(kBebop, 1)), FileState::Away);
        QVERIFY(!f_.manager->useDisk(here));
        QVERIFY(
            QTest::qWaitFor([&] { return QProcess::execute(u"umount"_s, {disks.place()}) == 0; }));
        // The system's disk with the folder and what it had is one that can be taken.
        move(before, here);
        app_->library.verifyFiles();
        QCOMPARE(app_->library.absence(pathOf(kBebop, 1)), FileState::Replaced);
        QCOMPARE(volumes().size(), 2);
        QVERIFY(f_.manager->useDisk(here));
        becomes(kBebop, 1, FileState::Here);
        QCOMPARE(volumes().size(), 3);
#endif
        QCOMPARE(refused(), QStringList{});
        stop();
    }

    // Undoing a cleaning whose disk goes halfway: what is left can still come back.
    // Nor does one take what another disk has with the same name.
    void aCleaningIsNotUndoneOnAnotherDisk() {
        const library::CleanupRules rules{.downloadDirectory = f_.downloadsDir,
                                          .queued = [](const QString&, double) { return false; }};
        library::StorageCleaner cleaner(app_->library);
        QVERIFY(app_->library.markWatched(kBebop, 1));
        QSignalSpy cleaned(&cleaner, &library::StorageCleaner::cleaned);
        cleaner.clean({pathOf(kBebop, 1)}, rules);
        QTRY_COMPARE_WITH_TIMEOUT(cleaned.size(), 1, kDownloadTestTimeout);
        const auto files = cleaned.first().first().value<library::Cleanup>().files;
        QCOMPARE(files.size(), 1);
        disk_->unplug(u"another disk"_s);
        QList<library::CleanedFile> left;
        connect(&cleaner, &library::StorageCleaner::restored, this,
                [&left](int, int, const QString&, const auto& rest) { left = rest; });
        cleaner.restore(files);
        QTRY_COMPARE_WITH_TIMEOUT(left.size(), 1, kDownloadTestTimeout);
        QCOMPARE(filesNow(), QStringList{});
        disk_->plug();
        cleaner.restore(left);
        QTRY_VERIFY_WITH_TIMEOUT(left.isEmpty(), kDownloadTestTimeout);
        QVERIFY(isThere(kBebop, 1));

        disk_->unplug(u"another disk"_s);
        FakeTransferEngine::writeBytes(pathOf(kBebop, 1), "video");
        const auto there = filesNow();
        cleaner.clean({pathOf(kBebop, 1)}, rules);
        QTRY_COMPARE_WITH_TIMEOUT(cleaned.size(), 2, kDownloadTestTimeout);
        const auto result = cleaned.last().first().value<library::Cleanup>();
        QCOMPARE(result.files.size(), 0);
        QVERIFY(result.kept.contains(library::Kept::Replaced));
        QCOMPARE(filesNow(), there);
    }

    // The first download to a folder has its disk from the beginning: gone half way, it waits for
    // it instead of making the folder in what is left there.
    void theFirstDownloadWaitsForTheDiskWhereItBegan() {
        stop();
        f_.downloadsDir = disk_->place() + u"/Other"_s;
        QVERIFY(QDir().mkpath(f_.downloadsDir));
        start();
        f_.engine->setAutoHold(16, 64);
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 3) &&
                                     f_.taskFor(kBebop, 3)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        stop();
        disk_->unplug(u"an empty mount point"_s);
        start();
        QTRY_COMPARE_WITH_TIMEOUT(app_->problem(kBebop), kAway, kDownloadTestTimeout);
        QCOMPARE(app_->downloads.lineLeftText(), QString()); // nothing of it goes by itself
        QVERIFY(!QDir(f_.downloadsDir).exists());
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Red zone: what JDownloader ends while the disk is not there is not moved to what has its
    // place: it waits, and is the library's once its own is back.
    void whatJDownloaderEndsWaitsForItsDisk_data() {
        FakeDisk::rows();
    }
    void whatJDownloaderEndsWaitsForItsDisk() {
        QFETCH(const QString, instead);
        f_.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
        const auto id = f_.taskFor(kBebop, 3)->id;
        const auto media = f_.taskOf(id)->engineDestination + u"/a.mp4"_s;
        FakeTransferEngine::writeBytes(media, "12345678");
        disk_->unplug(instead);
        FakeTransferEngine::writeBytes(media, "12345678"); // JDownloader makes its folder again
        const auto there = filesNow();
        jd.finished = true;
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskOf(id)->state, TaskState::Waiting, kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(id)->issue, downloads::TaskIssue::DiskAway);
        QCOMPARE(filesNow(), there);
        QVERIFY(pathOf(kBebop, 3).isEmpty());
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
        QCOMPARE(jd.submissions, 1);
    }

    // Red zone: a file of the same name and size on another disk is not the download that was left
    // half way on its own.
    void aStartDoesNotTakeAnotherDisksFileForItsDownload() {
        f_.engine->setAutoHold(16, 64);
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 3) &&
                                     f_.taskFor(kBebop, 3)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        f_.manager->pause(f_.taskFor(kBebop, 3)->id);
        const auto task = *f_.taskFor(kBebop, 3);
        QVERIFY(task.targetPath.endsWith(u".mp4"_s) && task.bytesTotal > 0);
        stop();
        disk_->unplug(u"another disk"_s);
        FakeTransferEngine::writeBytes(task.targetPath, QByteArray(task.bytesTotal, 'd'));
        start();
        QTRY_VERIFY_WITH_TIMEOUT(f_.manager->disks().ready(), kDownloadTestTimeout);
        QCOMPARE(f_.taskOf(task.id)->state, TaskState::Paused);
        QVERIFY(pathOf(kBebop, 3).isEmpty());
        disk_->plug();
        f_.manager->resume(task.id);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Red zone: paused on a disk, it does not go on from there on the one that replaced it, nor on
    // the first one once that is back.
    void aPausedDownloadStartsOnTheNewDisk() {
        const auto half = [this] {
            f_.engine->setAutoHold(16, 64);
            f_.manager->resume(f_.taskFor(kBebop, 3)->id);
            QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 3)->state, TaskState::Downloading,
                                      kDownloadTestTimeout);
            f_.manager->pause(f_.taskFor(kBebop, 3)->id);
        };
        f_.manager->setQueueRunning(false);
        app_->pages[kBebop]->download(3);
        f_.manager->pause(f_.taskFor(kBebop, 3)->id);
        f_.manager->setQueueRunning(true);
        half();
        const auto partial = f_.taskFor(kBebop, 3)->targetPath + u".mega"_s;
        QVERIFY(QFile::exists(partial));
        disk_->unplug(u"another disk"_s);
        app_->library.verifyFilesAsync();
        useTheOther();
        half();
        QVERIFY(QFile::exists(partial));
        // Both are its disks now.
        disk_->plug();
        QVERIFY(QFile::exists(partial));
        const auto id = f_.taskFor(kBebop, 3)->id;
        f_.engine->setAutoComplete(megaEncrypted());
        f_.manager->resume(id);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Its disk goes while the servers are asked for its links: nothing is made in what is left
    // there, by AnimeHub or by JDownloader, and it waits.
    void aDiskThatGoesWhileTheLinksAreAskedFor_data() {
        QTest::addColumn<bool>("jdownloader");
        QTest::newRow("AnimeHub") << false;
        QTest::newRow("JDownloader") << true;
    }
    void aDiskThatGoesWhileTheLinksAreAskedFor() {
        QFETCH(const bool, jdownloader);
        auto& jd = f_.jds.emplace_back();
        if (jdownloader) {
            f_.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
            jd.install(*f_.server);
        }
        bool gone = false;
        f_.server->route("POST", "/api/v1/anime/" + kBebop.toLatin1() + "/downloads/resolve",
                         [&](const HttpTestServer::Request&) {
                             if (!std::exchange(gone, true)) {
                                 disk_->unplug(u"an empty mount point"_s);
                             }
                             return HttpTestServer::Response{.body =
                                                                 resolution({{"MEGA", megaUrl()}})};
                         });
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 3)->issue == downloads::TaskIssue::DiskAway,
                                 kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kBebop, 3)->state, TaskState::Waiting);
        QCOMPARE(jd.submissions, 0);
        QVERIFY(QDir(disk_->place()).isEmpty());
    }

    // Its disk goes right when it ends: a half of the same name on another one is not it. Back, it
    // goes on.
    void aTransferThatEndsWithoutItsDisk() {
        f_.engine->setAutoHold(16, 64);
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(f_.engine->activeGids().size() == 1, kDownloadTestTimeout);
        const auto partial = f_.taskFor(kBebop, 3)->targetPath + u".mega"_s;
        disk_->unplug(u"another disk"_s);
        FakeTransferEngine::writeBytes(partial, megaEncrypted());
        const auto there = filesNow();
        f_.engine->complete(f_.engine->activeGids().first(), megaEncrypted());
        QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 3)->state, TaskState::Waiting,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.taskFor(kBebop, 3)->issue, downloads::TaskIssue::DiskAway);
        QCOMPARE(filesNow(), there);
        f_.engine->setAutoComplete(megaEncrypted());
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Nothing is asked of the servers for a disk that is not there, and what waits for it says so
    // whatever else the queue does.
    void whatWaitsForItsDiskAsksForNothing() {
        disk_->unplug(u"nothing"_s);
        const auto asked = f_.askedFor(kBebop);
        QVERIFY(f_.enqueueMany(kBebop, {3, 4}));
        const auto waits = [this](double number) {
            const auto task = f_.taskFor(kBebop, number);
            return task->state == TaskState::Waiting &&
                   task->issue == downloads::TaskIssue::DiskAway;
        };
        QTRY_VERIFY_WITH_TIMEOUT(waits(3) && waits(4), kDownloadTestTimeout);
        f_.manager->setQueueRunning(false);
        QVERIFY(f_.enqueueMany(kDandadan, {2})); // the queue is looked at again
        QVERIFY(waits(3) && waits(4));
        QCOMPARE(f_.askedFor(kBebop), asked);
    }

    // Left for later while it waited for its disk, and put back once the disk is there, it goes on.
    void whatWaitedForItsDiskIsPutBackInTheQueue() {
        disk_->unplug(u"an empty mount point"_s);
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        const auto id = f_.taskFor(kBebop, 3)->id;
        QTRY_COMPARE_WITH_TIMEOUT(app_->problem(kBebop), kAway, kDownloadTestTimeout);
        const auto before = *f_.manager->task(id);
        f_.manager->moveToLater({id});
        QVERIFY(f_.manager->task(id)->held);
        disk_->plug();
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->disks().file(pathOf(kBebop, 1)), FileState::Here,
                                  kDownloadTestTimeout);
        f_.manager->moveBack({before});
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Deleted for good with its disk away, a work leaves nothing that comes back with the disk:
    // neither what waited for it nor what its rule would bring.
    void aWorkDeletedWithItsDiskAwayDoesNotComeBack() {
        disk_->unplug(u"an empty mount point"_s);
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        QTRY_COMPARE_WITH_TIMEOUT(app_->problem(kBebop), kAway, kDownloadTestTimeout);
        QVERIFY(app_->model.removePersonal({kBebop, kFrieren}));
        QVERIFY(inLine().isEmpty());
        QTRY_VERIFY(refused().isEmpty());
        restartApp();
        disk_->plug();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kDandadan, 1)), FileState::Here,
                                  kDownloadTestTimeout);
        QCOMPARE(app_->keep.rule(kFrieren).episodes, 0);
        QVERIFY(inLine().isEmpty());
        QVERIFY(!isThere(kBebop, 3) && pathOf(kFrieren, 1).isEmpty());
    }

    // The page offers to delete what was watched when it is there to delete.
    void whatWasWatchedIsDeletedFromItsDisk() {
        auto& page = *app_->pages[kBebop];
        QVERIFY(app_->library.markWatched(kBebop, 1));
        QTRY_VERIFY(page.watchedOnDisk());
        disk_->unplug(u"another disk"_s);
        app_->library.verifyFilesAsync();
        QTRY_VERIFY_WITH_TIMEOUT(!page.watchedOnDisk(), kDownloadTestTimeout);
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(page.watchedOnDisk(), kDownloadTestTimeout);
    }

    // Nor are the unfinished downloads of another disk removed.
    void theLeftoversOfAnotherDiskStay() {
        const auto part = pathOf(kBebop, 1) + u".mega"_s;
        const auto sweep = [&] {
            FakeTransferEngine::writeBytes(part, "half");
            f_.manager->sweepLeftovers();
            util::pool().waitForDone();
            QCoreApplication::processEvents();
            return QFile::exists(part);
        };
        disk_->unplug(u"another disk"_s);
        QVERIFY(sweep());
        disk_->plug();
        QVERIFY(!sweep());
    }

    // A disk that answers with an error for one of its files does not say that it was deleted.
    void aFileThatCannotBeReadIsNotDeleted() {
#ifdef Q_OS_LINUX
        const auto path = pathOf(kFrieren, 2);
        const auto aside = f_.root->filePath(u"aside"_s);
        QVERIFY(QFile::rename(path, aside));
        std::filesystem::create_symlink(path.toStdString(), path.toStdString()); // to itself
        app_->library.verifyFilesAsync();
        QTRY_COMPARE(app_->library.absence(path), FileState::Unknown);
        app_->library.verifyFiles();
        QCOMPARE(app_->library.absence(path), FileState::Unknown);
        QTRY_COMPARE(app_->standing(kFrieren, 2), u"No se puede leer el archivo."_s);
        QCOMPARE(app_->says([&] { app_->pages[kFrieren]->play(2); }),
                 u"No se puede leer el archivo."_s);
        restartApp();
        QTRY_VERIFY_WITH_TIMEOUT(f_.manager->disks().ready(), kDownloadTestTimeout);
        app_->library.verifyFiles();
        QCOMPARE(pathOf(kFrieren, 2), path);
        QCOMPARE(refused(), QStringList{});
        QVERIFY(inLine().isEmpty());
        const auto trashed = app_->library.trashFiles(kFrieren, {2});
        QVERIFY(trashed && trashed->count == 0);
        QCOMPARE(pathOf(kFrieren, 2), path);
        // Watched meanwhile, it goes to the bin once it can be told that it is there.
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 1, .binWatched = true}));
        for (const double number : {1, 2, 3}) {
            QVERIFY(app_->library.markWatched(kFrieren, number));
        }
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kFrieren, 1).isEmpty(), kDownloadTestTimeout);
        QCOMPARE(pathOf(kFrieren, 2), path);
        QVERIFY(QFile::remove(path) && QFile::rename(aside, path));
        app_->library.verifyFiles();
        QCOMPARE(app_->library.absence(path), FileState::Here);
        app_->library.announce(kFrieren);
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kFrieren, 2).isEmpty(), kDownloadTestTimeout);
#else
        QSKIP("nothing here answers so without a disk that fails");
#endif
    }

    // Lost, a video is one that is missing: not in "Para ver", not on disk, among those to
    // download. On a disk that is away it is still the person's.
    void whatIsLostIsMissingEverywhere() {
        const auto takes = [this](const QString& slug) {
            const auto entry = f_.library->entry(slug);
            return std::tuple((*entry)->downloadedEpisodes, (*entry)->downloadedBytes > 0,
                              (*entry)->resumeOnDisk);
        };
        QTRY_COMPARE(app_->model.readyCount(), 3);
        disk_->unplug(u"another disk"_s);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Replaced,
                                  kDownloadTestTimeout);
        QCOMPARE(takes(kBebop), std::tuple(2, true, true));
        QTRY_VERIFY2(app_->storage.awayText().startsWith(u"5 episodios ("),
                     qPrintable(app_->storage.awayText()));
        QCOMPARE(app_->storage.episodesText(), u"0 episodios en disco"_s);
        QCOMPARE(app_->storage.rowCount(), 0);
        QTRY_COMPARE(app_->figure(kBebop, u"En disco"_s, u"action"_s), u"Usar este disco"_s);
        app_->library.verifyFiles();
        QCOMPARE(app_->model.readyCount(), 3);
        f_.manager->setQueueRunning(false);

        QVERIFY(f_.manager->useDisk(f_.downloadsDir));
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Lost,
                                  kDownloadTestTimeout);
        QCOMPARE(takes(kBebop), std::tuple(0, false, false));
        QTRY_COMPARE(app_->model.readyCount(), 0);
        QSignalSpy read(&app_->model, &app::LibraryModel::entriesChanged);
        app_->library.announce(kBebop); // read alone, and not with the rest
        QTRY_VERIFY(!read.isEmpty());
        QCOMPARE(app_->model.readyCount(), 0);
        QTRY_COMPARE(app_->storage.awayText(), QString());
        QCOMPARE(app_->storage.episodesText(), u"0 episodios en disco"_s);
        QCOMPARE(app_->pages[kBebop]->missingCount(), 4);
        QCOMPARE(app_->figure(kBebop, u"En disco"_s), QString());
        app_->model.downloadWorks({kBebop});
        QTRY_COMPARE(
            inLine(),
            (QList<Episode>{
                {kBebop, 1}, {kBebop, 2}, {kBebop, 3}, {kBebop, 4}, {kFrieren, 1}, {kFrieren, 2}}));
        QVERIFY(!pathOf(kBebop, 1).isEmpty()); // if its disk comes back
        disk_->plug();
        QTRY_COMPARE_WITH_TIMEOUT(app_->model.readyCount(), 3, kDownloadTestTimeout);
        QCOMPARE(takes(kBebop), std::tuple(2, true, true));
    }

    // A file of another disk with the name of one of the library is not it: nothing shows it, plays
    // it, drags it nor counts it, and everything says why.
    void aFileOfAnotherDiskIsNotTheLibrarys() {
        const auto files = filesNow();
        disk_->unplug(u"another disk"_s);
        for (const auto& path : files) {
            FakeTransferEngine::writeBytes(path, "another video");
        }
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kDandadan, 1)), FileState::Replaced,
                                  kDownloadTestTimeout);
        QVERIFY(!app_->library.isThere(pathOf(kDandadan, 1)));
        // Descargas.
        const auto row = [this] { return *App::row(app_->downloads.completed(), kDandadan); };
        QTRY_COMPARE_WITH_TIMEOUT(row().problemText, kOther, kDownloadTestTimeout);
        QCOMPARE(row().filesOnDisk, 0);
        QCOMPARE(row().diskText, QString());
        QCOMPARE(row().watchText, QString());
        QVERIFY(!row().hasFolder);
        QCOMPARE(app_->downloads.files(kDandadan, 0), QList<QUrl>{});
        const auto id = f_.taskFor(kDandadan, 1)->id;
        QCOMPARE(app_->says([&] { app_->downloads.play(id); }), kOther + u'.');
        QCOMPARE(app_->says([&] { app_->downloads.watchNext(kDandadan); }), QString());
        QCOMPARE(app_->says([&] { app_->downloads.showFile(id); }), kOther + u'.');
        QCOMPARE(app_->says([&] { app_->downloads.openSeriesFolder(kDandadan); }), kOther + u'.');
        QCOMPARE(app_->played, QStringList{});
        QCOMPARE(app_->shown, QStringList{});
        // The anime's page.
        auto& page = *app_->pages[kDandadan];
        QCOMPARE(page.episodes()->files(1), QList<QUrl>{});
        QCOMPARE(app_->says([&] { page.play(1); }), kOther + u'.');
        QCOMPARE(app_->says([&] { page.showFile(1); }), kOther + u'.');
        QCOMPARE(app_->says([&] { page.openFolder(); }), kOther + u'.');
        QCOMPARE(app_->played, QStringList{});
        QCOMPARE(app_->shown, QStringList{});
        // Almacenamiento.
        app_->storage.readDisk();
        QTRY_COMPARE(app_->storage.episodesText(), u"0 episodios en disco"_s);
        // Its own back, everything is as it was.
        disk_->plug();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kDandadan, 1)), FileState::Here,
                                  kDownloadTestTimeout);
        QTRY_COMPARE(app_->downloads.files(kDandadan, 0).size(), 1);
        QCoreApplication::processEvents();
        page.play(1);
        QCoreApplication::processEvents();
        page.showFile(1);
        QCoreApplication::processEvents();
        app_->downloads.showFile(id);
        QCOMPARE(app_->played, QStringList{pathOf(kDandadan, 1)});
        QCOMPARE(app_->shown, (QStringList{pathOf(kDandadan, 1), pathOf(kDandadan, 1)}));
    }

    // A disk that does not answer stops nothing: the pages go on, with what was known of it.
    void aDiskThatDoesNotAnswerDoesNotStopTheWindow() {
        QVERIFY(app_->library.markWatched(kBebop, 1));
        app_->keep.lookNow(
            kFrieren, [](const auto&) {}); // the rule may have the last download still to look at
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        app_->downloads.setWindowShown(false);
        app_->downloads.setWindowShown(true);
        app_->storage.setActive(true);
        app_->storage.readDisk();
        app_->library.verifyFilesAsync();
        library::StorageCleaner cleaner(app_->library);
        QSignalSpy cleaned(&cleaner, &library::StorageCleaner::cleaned);
        cleaner.clean({pathOf(kBebop, 1)},
                      {.downloadDirectory = f_.downloadsDir,
                       .queued = [](const QString&, double) { return false; }});
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            app_->library.announce(slug);
        }
        QTRY_VERIFY(disk_->waiting() > 0);
        const auto* row = App::row(app_->downloads.completed(), kDandadan);
        QVERIFY(row);
        QCOMPARE(row->filesOnDisk, 1);
        QVERIFY(cleaned.isEmpty());
        QCOMPARE(disk_->answer(), 0);
        QTRY_COMPARE(cleaned.size(), 1);
        QVERIFY(pathOf(kBebop, 1).isEmpty());
        QTRY_VERIFY(!app_->storage.diskGone());
    }

    // The download folder on another disk is told also when no video of the library is in it.
    void aFolderWithoutVideosHasItsDiskToo() {
        for (const auto& [slug, number] : all_) {
            QVERIFY(f_.library->clearEpisodeFile(slug, number));
        }
        app_->storage.setActive(true);
        QSignalSpy read(&app_->storage, &app::StorageView::changed);
        app_->storage.readDisk();
        QVERIFY(read.wait());
        QVERIFY(!app_->storage.diskGone());
        disk_->unplug(u"another disk"_s);
        app_->storage.readDisk();
        QTRY_VERIFY(app_->storage.diskGone());
        QVERIFY(app_->storage.anotherDisk());
        app_->storage.useDisk();
        QTRY_VERIFY(!app_->storage.diskGone());
    }

    // One without a name in the place of the disk is another disk, wherever the person looks, and
    // one press takes it. What was downloaded to it meanwhile is on it too.
    void aDiskWithoutANameIsTakenWhereverItIsOffered_data() {
        QTest::addColumn<QString>("where");
        for (const auto* where : {"Descargas", "Almacenamiento", "the anime's page"}) {
            QTest::newRow(where) << QString::fromUtf8(where);
        }
    }
    void aDiskWithoutANameIsTakenWhereverItIsOffered() {
        QFETCH(const QString, where);
        disk_->set({});
        app_->library.verifyFilesAsync();
        app_->storage.readDisk();
        const auto problem = [this] { // of what is there and of what is on its way
            const auto* row = App::row(app_->downloads.current(), kBebop);
            row = row ? row : App::row(app_->downloads.completed(), kBebop);
            return row ? row->problemText : QString();
        };
        QTRY_COMPARE(problem(), kOther);
        QTRY_VERIFY(app_->storage.anotherDisk());
        QCOMPARE(app_->standing(kBebop, 1), kOther + u'.');
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        QTRY_VERIFY_WITH_TIMEOUT(!pathOf(kBebop, 3).isEmpty(), kDownloadTestTimeout);
        if (where == u"Descargas") {
            app_->downloads.useDiskOf(pathOf(kBebop, 1));
        } else if (where == u"Almacenamiento") {
            app_->storage.useDisk();
        } else {
            app_->pages[kBebop]->useDisk();
        }
        QTRY_COMPARE(problem(), QString());
        QTRY_VERIFY(!app_->storage.diskGone());
        for (const auto& [slug, number] : all_) {
            QCOMPARE(app_->library.absence(pathOf(slug, number)), FileState::Here);
        }
        QCOMPARE(app_->library.absence(pathOf(kBebop, 3)), FileState::Here);
        disk_->set(u"disk"_s); // the old one still counts
        app_->library.verifyFilesAsync();
        app_->storage.readDisk();
        QTRY_VERIFY(!app_->storage.diskGone());
        QCOMPARE(app_->library.absence(pathOf(kBebop, 1)), FileState::Here);
    }

    // Two copies of an episode: the file of one that is on another disk does not go before the
    // other, which is there.
    void theCopyThatIsThereIsTheEpisodes() {
        const auto first = pathOf(kDandadan, 1);
        const auto second = f_.root->filePath(u"second.mp4"_s);
        FakeTransferEngine::writeBytes(second, "video");
        QVERIFY(f_.library->setEpisodeFile(kDandadan, 1, second, 5));
        QCOMPARE(pathOf(kDandadan, 1), first);
        disk_->unplug(u"another disk"_s);
        FakeTransferEngine::writeBytes(first, "another video");
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(pathOf(kDandadan, 1), second, kDownloadTestTimeout);
    }

    // On its own disk, the folder is what is missing.
    void aFolderThatWasDeletedIsNotOpened() {
        const auto gone = u"La carpeta ya no está en el disco."_s;
        QVERIFY(QDir(QFileInfo(pathOf(kDandadan, 1)).absolutePath()).removeRecursively());
        QCOMPARE(app_->says([&] { app_->downloads.openSeriesFolder(kDandadan); }), gone);
        QCOMPARE(app_->says([&] { app_->pages[kDandadan]->openFolder(); }), gone);
        QCOMPARE(app_->shown, QStringList{});
        app_->downloads.openSeriesFolder(u"none"_s);
        QCOMPARE(app_->shown, QStringList{});
        // Of one without videos, by the disk where they would go.
        auto& page = *app_->pages[kBebop];
        page.trashFile(1);
        page.trashFile(2);
        QTRY_VERIFY(pathOf(kBebop, 1).isEmpty() && pathOf(kBebop, 2).isEmpty());
        disk_->unplug(u"an empty mount point"_s);
        QCOMPARE(app_->says([&page] { page.openFolder(); }), kAway + u'.');
    }

    // A folder is opened as it is now, wherever the videos are: its disk may have gone since the
    // last time, and the one for the next videos be there.
    void aFolderIsOpenedAsItIsNow() {
        auto& page = *app_->pages[kBebop];
        const auto folder = QFileInfo(pathOf(kBebop, 1)).absolutePath();
        const auto ask_open = [&](auto act) {
            idle();
            app_->said.clear();
            const auto shown_before = app_->shown.size();
            act();
            if (!QTest::qWaitFor(
                    [&] { return app_->shown.size() > shown_before || !app_->said.isEmpty(); },
                    kDownloadTestTimeout)) {
                return QStringLiteral("<timeout>");
            }
            return app_->said.isEmpty() ? QString() : app_->said.last();
        };
        const auto open = [&] {
            app_->shown.clear();
            QStringList said{ask_open([&page] { page.openFolder(); })};
            said << ask_open([this] { app_->downloads.openSeriesFolder(kBebop); });
            return said;
        };
        QCOMPARE(open(), (QStringList{QString(), QString()}));
        QCOMPARE(app_->shown, (QStringList{folder, folder}));
        disk_->unplug(u"nothing"_s);
        QCOMPARE(ask_open([this] { app_->downloads.openSeriesFolder(kBebop); }), kAway + u'.');
        disk_->plug();
        QCOMPARE(open(), (QStringList{QString(), QString()}));
        disk_->unplug(u"nothing"_s);
        QCOMPARE(open(), (QStringList{kAway + u'.', kAway + u'.'}));
        QCOMPARE(app_->shown, QStringList{});

        const auto here = f_.root->filePath(u"here"_s);
        QVERIFY(QDir().mkpath(here));
        f_.downloadsDir = here;
        app_->settings.setDownloadDirectory(here);
        QCOMPARE(open().first(), kAway + u'.');
        const auto video = here + u"/%1/4.mp4"_s.arg(kBebop);
        FakeTransferEngine::writeBytes(video, "video");
        QVERIFY(f_.library->setEpisodeFile(kBebop, 4, video, 5));
        app_->library.announce(kBebop);
        QCOMPARE(open().first(), QString());
        QCOMPARE(app_->shown, QStringList{QFileInfo(video).absolutePath()});
    }

    // Red zone: undone while its disk is out, nothing comes back to what has its place, and it does
    // once it is in, whatever else was done and undone meanwhile.
    void anUndoWithoutItsDiskWaitsForThePerson_data() {
        QTest::addColumn<QString>("instead");
        QTest::addColumn<QString>("what");
        for (const auto* instead : {"another disk", "an empty mount point"}) {
            for (const auto* what : {"an episode", "a mark", "a series", "several series"}) {
                QTest::addRow("%s, %s", what, instead)
                    << QString::fromLatin1(instead) << QString::fromLatin1(what);
            }
        }
    }
    void anUndoWithoutItsDiskWaitsForThePerson() {
        QFETCH(const QString, instead);
        QFETCH(const QString, what);
        const auto slug = what == u"a mark" ? kFrieren : kBebop;
        const auto path = pathOf(slug, 1);
        auto& page = *app_->pages[slug];
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        const auto check = [&](auto& view, const std::function<void()>& act) {
            QSignalSpy undoable(&view, &std::remove_reference_t<decltype(view)>::undoable);
            auto& undos = app_->library.undos();
            QSignalSpy delayed(&undos, &library::WaitingUndos::delayed);
            QSignalSpy undone(&undos, &library::WaitingUndos::undone);
            act();
            QTRY_VERIFY(!QFile::exists(path));
            // Let any async KeepAhead binWatched callback finish updating `undoable` before
            // unplugging the disk and snapshotting the expected waiting undo text.
            idle();
            disk_->unplug(instead);
            const auto there = filesNow();
            const library::WaitingUndos::Waiting waiting{.text = undoable.last().first().toString(),
                                                         .why = stateWith(instead)};
            QCOMPARE(app_->says([&view] { view.undo(); }), QString());
            QCOMPARE(delayed.size(), 1);
            QCOMPARE(undos.last(), waiting);
            undos.tryLast();
            view.undo(); // it is no longer its last change
            QCOMPARE(undos.last(), waiting);
            // Another one, and its way back, are another matter.
            auto& other = *app_->pages[kDandadan];
            const auto before = f_.library->episode(kDandadan, 2);
            other.markWatched(2);
            QCOMPARE((*f_.library->episode(kDandadan, 2))->state, library::WatchState::Watched);
            other.undo();
            QCOMPARE((*f_.library->episode(kDandadan, 2))->state, (*before)->state);
            QCOMPARE(undos.last(), waiting);
            QCOMPARE(filesNow(), there);
            QCOMPARE(delayed.size(), 1);
            QCOMPARE(undone.size(), 0);
            disk_->plug();
            QTRY_COMPARE_WITH_TIMEOUT(undone.size(), 1, kDownloadTestTimeout);
            QCOMPARE(undone.first().first().toString(), waiting.text);
            QVERIFY(!undos.last());
            QVERIFY(isThere(slug, 1));
            QCOMPARE(pathOf(slug, 1), path);
            view.undo(); // nothing is left to undo
            undos.tryLast();
            QVERIFY(isThere(slug, 1));
            QCOMPARE(app_->said, QStringList{});
        };
        if (what == u"a series") {
            check(app_->downloads, [this] { app_->downloads.trashSeries(kBebop); });
            QTRY_VERIFY(App::row(app_->downloads.completed(), kBebop)); // with its row
        } else if (what == u"several series") {
            const auto other = pathOf(kDandadan, 1);
            const auto ids = f_.finishedIds(kBebop) + f_.finishedIds(kDandadan);
            check(app_->downloads, [&] { app_->downloads.trashEpisodes(ids); });
            QVERIFY(isThere(kDandadan, 1));
            QCOMPARE(pathOf(kDandadan, 1), other);
            for (const auto& slug : {kBebop, kDandadan}) {
                QTRY_VERIFY(App::row(app_->downloads.completed(), slug));
            }
        } else if (what == u"a mark") {
            check(page, [&page] { page.markWatchedThrough(2); });
            QCOMPARE((*f_.library->episode(slug, 1))->state, library::WatchState::Unwatched);
        } else {
            check(page, [&page] { page.trashFile(1); });
        }
    }

    // Several that wait: the last one is told with the count of others, and each can be given up;
    // what is, stays in the bin.
    void anUndoThatWaitsCanBeGivenUp() {
        auto& undos = app_->library.undos();
        QStringList paths;
        for (const auto& slug : {kBebop, kDandadan}) {
            paths.append(pathOf(slug, 1));
            app_->pages[slug]->trashFile(1);
        }
        disk_->unplug(u"another disk"_s);
        QSignalSpy told(&undos, &library::WaitingUndos::lastChanged);
        QCoreApplication::processEvents();
        app_->pages[kDandadan]->undo();
        QCOMPARE(told.size(), 1);
        QCOMPARE(undos.last()->count, 1);
        const auto single =
            app::display::undoWaits(undos.last()->why, undos.last()->text, undos.last()->count);
        QVERIFY(single.contains(u"Se deshará al volver el suyo · "_s));
        QVERIFY(!single.contains(u':'));
        QVERIFY(!single.contains(u"más en espera"_s));
        QCoreApplication::processEvents();
        app_->pages[kBebop]->undo();
        QCOMPARE(told.size(), 2); // count changed 1 -> 2 even with the same text
        QCOMPARE(undos.last()->count, 2);
        const auto several =
            app::display::undoWaits(undos.last()->why, undos.last()->text, undos.last()->count);
        QVERIFY(several.contains(u" · 1 más en espera"_s));
        QVERIFY(!several.contains(u':'));
        undos.giveUpLast(); // that of Bebop
        QCOMPARE(told.size(), 3);
        QVERIFY(undos.last());
        QCOMPARE(undos.last()->count, 1);
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 1), kDownloadTestTimeout);
        QTRY_VERIFY(!undos.last());
        undos.giveUpLast();
        QCOMPARE(told.size(), 4);
        QVERIFY(!QFile::exists(paths.first()));
        QVERIFY(QFile::exists(paths.last()));
    }

    // The video came back by itself, or by hand, before what was undone did it: there is nothing
    // to say of it.
    void whatIsBackAlreadyIsNotMissing() {
        auto& page = *app_->pages[kBebop];
        const auto path = pathOf(kBebop, 1);
        page.trashFile(1);
        QVERIFY(!QFile::exists(path));
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kBebop, 1, path, 5));
        QCOMPARE(app_->says([&page] { page.undo(); }), QString());
        page.trashFile(2);
        QVERIFY(QFile::remove(
            f_.root->filePath(u"bin-"_s + QFileInfo(path).fileName().replace(u"1"_s, u"2"_s))));
        QCOMPARE(app_->says([&page] { page.undo(); }), u"Un archivo ya no está en la Papelera."_s);
    }

    // The window waits for no disk that sleeps, whatever is asked for, and nothing is lost nor
    // done twice: each thing is done once it answers.
    void whatIsAskedForWaitsForItsDisk_data() {
        QTest::addColumn<QString>("what");
        for (const auto* what :
             {"play", "play of Descargas", "trash", "trash watched", "trash series", "show",
              "show of Descargas", "folder", "folder of Descargas", "undo", "undo of Descargas",
              "undo a mark", "download", "use the disk", "use the disk of Descargas",
              "use the disk of Almacenamiento", "clean"}) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }
    void whatIsAskedForWaitsForItsDisk() {
        QFETCH(const QString, what);
        auto& page = *app_->pages[kBebop];
        const auto path = pathOf(kBebop, 1);
        const auto id = [this] { return f_.taskFor(kBebop, 1)->id; };
        std::function<void()> act;
        std::function<bool()> done = [this] { return !app_->shown.isEmpty(); };
        if (what.startsWith(u"play")) {
            act = [&] { what == u"play" ? page.play(1) : app_->downloads.play(id()); };
            done = [this] { return app_->played.size() == 1; };
        } else if (what.startsWith(u"trash")) {
            if (what == u"trash watched") {
                QVERIFY(app_->library.markWatched(kBebop, 1));
                QTRY_COMPARE(page.episodes()->episode(1)->state, library::WatchState::Watched);
            }
            act = [&] {
                what == u"trash"           ? page.trashFile(1)
                : what == u"trash watched" ? page.trashWatched()
                                           : app_->downloads.trashSeries(kBebop);
                if (what == u"trash watched") { // the page goes on, and so does what is watched
                    QVERIFY(app_->library.markWatched(kBebop, 2));
                    page.open(kDandadan);
                }
            };
            done = [&] { return !QFile::exists(path); };
        } else if (what == u"show") {
            act = [&page] { page.showFile(1); };
        } else if (what == u"show of Descargas") {
            act = [&] { app_->downloads.showFile(id()); };
        } else if (what == u"folder") {
            act = [&page] { page.openFolder(); };
        } else if (what == u"folder of Descargas") {
            act = [this] { app_->downloads.openSeriesFolder(kBebop); };
        } else if (what == u"undo") {
            page.trashFile(1);
            QVERIFY(!QFile::exists(path));
            act = [&page] { page.undo(); };
            done = [&] { return isThere(kBebop, 1); };
        } else if (what == u"undo of Descargas") {
            app_->downloads.trashSeries(kBebop);
            QVERIFY(!QFile::exists(path));
            act = [this] { app_->downloads.undo(); };
            done = [&] { return isThere(kBebop, 1); };
        } else if (what == u"undo a mark") {
            QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
            idle();
            app_->pages[kFrieren]->markWatchedThrough(2);
            QTRY_VERIFY(!isThere(kFrieren, 1));
            act = [this] { app_->pages[kFrieren]->undo(); };
            done = [this] { return isThere(kFrieren, 1); };
        } else if (what == u"download") {
            act = [&page] { page.download(3); };
            done = [this] {
                return isThere(kBebop, 3) &&
                       std::ranges::count_if(f_.manager->tasks(), [](const auto& task) {
                           return task.slug == kBebop && task.number == 3;
                       }) == 1;
            };
        } else if (what == u"clean") {
            QVERIFY(app_->library.markWatched(kBebop, 1));
            app_->storage.clean({kBebop});
            app_->storage.confirm();
            QTRY_VERIFY(!app_->storage.busy() && !QFile::exists(path));
            act = [this] { app_->storage.undo(); };
            done = [&] { return isThere(kBebop, 1); };
        } else {
            disk_->unplug(u"another disk"_s);
            app_->library.verifyFilesAsync();
            app_->storage.readDisk();
            QTRY_COMPARE(app_->library.absence(path), FileState::Replaced);
            QTRY_VERIFY(app_->storage.anotherDisk());
            act = [&, what] {
                what == u"use the disk"                ? page.useDisk()
                : what == u"use the disk of Descargas" ? app_->downloads.useDiskOf(path)
                                                       : app_->storage.useDisk();
            };
            done = [this] { return volumes().size() == 2; };
        }
        QSignalSpy awaited(&f_.manager->disks().requests(), &library::DiskRequests::awaited);
        quiet(); // nothing of before asks the disk
        const auto there = filesNow();
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        act();
        QTRY_COMPARE(awaited.size(), 1);
        if (what != u"trash watched" && what != u"download") {
            act(); // a second press while waiting does nothing twice
        }
        QVERIFY(!done());
        QCOMPARE(filesNow(), there);
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(done(), kDownloadTestTimeout);
        QTRY_COMPARE(awaited.size(), 2);
        QCOMPARE(app_->said, QStringList{});
        if (what.startsWith(u"trash")) {
            QCOMPARE(QFile::exists(pathOf(kBebop, 2)), what != u"trash series");
        }
    }

    // Two asked for while the disk sleeps: the person changed their mind, and repeated clicks
    // spawn no extra threads.
    void theLastOneAskedForIsPlayed() {
        quiet();
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        for (int press = 0; press < 5; ++press) {
            app_->pages[kBebop]->play(1);
        }
        app_->pages[kDandadan]->play(1);
        QTRY_COMPARE(disk_->waiting(), 2);
        QCOMPARE(util::pool().activeThreadCount(), 2); // a click that is repeated takes no more
        QCOMPARE(disk_->answer(), 0);
        idle();
        QCOMPARE(app_->played, QStringList{pathOf(kDandadan, 1)});
    }

    // What goes to the bin or comes back from it is done for each one asked for, none in the place
    // of another.
    void everythingAskedForIsDone() {
        const QStringList paths{pathOf(kBebop, 1), pathOf(kDandadan, 1)};
        const auto there = [&paths] {
            return std::ranges::count_if(paths,
                                         [](const auto& path) { return QFile::exists(path); });
        };
        const auto asleep = [this](const std::function<void()>& act) {
            quiet();
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            act();
            QTRY_VERIFY(disk_->waiting() > 0);
            QCOMPARE(disk_->answer(), 0);
            idle();
        };
        auto& bebop = *app_->pages[kBebop];
        auto& dandadan = *app_->pages[kDandadan];
        asleep([&] {
            bebop.trashFile(1);
            dandadan.trashFile(1);
        });
        QCOMPARE(there(), 0);
        auto& undos = app_->library.undos();
        QSignalSpy delayed(&undos, &library::WaitingUndos::delayed);
        QSignalSpy undone(&undos, &library::WaitingUndos::undone);
        asleep([&] {
            bebop.undo();
            dandadan.undo();
            QCOMPARE(delayed.size(), 2);
            QVERIFY(undone.isEmpty()); // nothing says that it was taken back yet
        });
        QCOMPARE(undone.size(), 2);
        QCOMPARE(there(), 2);
        asleep([&] {
            app_->downloads.trashSeries(kBebop);
            app_->downloads.trashSeries(kDandadan);
        });
        QCOMPARE(there(), 0);
        undone.clear();
        delayed.clear();
        asleep([&] {
            app_->downloads.undo();
            QCOMPARE(delayed.size(), 1);
            QVERIFY(undone.isEmpty());
        });
        QCOMPARE(undone.size(), 1);
        QCOMPARE(there(), 1); // the last one
    }

    // Something else was done while an undo waited for an unplugged sleeping disk: that is the last
    // one now, and the waiting undo still comes back on its own once its disk is plugged back in.
    void anUndoWithoutItsDiskTakesNobodysPlace_data() {
        QTest::addColumn<bool>("onThePage");
        QTest::newRow("on the page") << true;
        QTest::newRow("in Descargas") << false;
    }
    void anUndoWithoutItsDiskTakesNobodysPlace() {
        QFETCH(const bool, onThePage);
        const auto path = pathOf(kBebop, 1);
        auto& page = *app_->pages[kBebop];
        auto& downloads = app_->downloads;
        const auto undo = [&] { onThePage ? page.undo() : downloads.undo(); };
        quiet();
        onThePage ? page.trashFile(1) : downloads.trashSeries(kBebop);
        quiet();
        QVERIFY(!QFile::exists(path));
        const auto listed = [&downloads] { return App::row(downloads.completed(), kDandadan); };
        QTRY_VERIFY(listed());
        disk_->unplug(u"an empty mount point"_s);
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        undo();
        onThePage ? page.setFavorite(true) : downloads.forgetSeries(kDandadan);
        QTRY_VERIFY(disk_->waiting() > 0);
        QCOMPARE(disk_->answer(), 0);
        idle();
        QVERIFY(app_->library.undos().last());
        undo();
        idle();
        if (onThePage) {
            QVERIFY(!page.favorite());
        } else {
            QTRY_VERIFY(listed());
        }
        QVERIFY(!QFile::exists(path));
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 1), kDownloadTestTimeout);
        QVERIFY(!app_->library.undos().last());
    }

    // Red zone: what was asked on the page of one anime acts on that anime and never on the next
    // one, and nobody who left is answered.
    void whatIsAskedOnAPageIsForItsAnime() {
        quiet();
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        auto& page = *app_->pages[kBebop];
        page.trashFile(1);
        page.play(2);
        page.open(kDandadan);
        QVERIFY(!page.hasFolder()); // nobody has said it of this one yet
        bool answered = false;
        {
            QObject who;
            app_->library.ask({.who = &who,
                               .what = u"left"_s,
                               .paths = {.files = {pathOf(kBebop, 2)}},
                               .act = [&answered] { answered = true; }});
        }
        QTRY_VERIFY(disk_->waiting() > 0);
        QCOMPARE(disk_->answer(), 0);
        idle();
        QVERIFY(!answered);
        QCOMPARE(app_->played, QStringList{pathOf(kBebop, 2)});
        QVERIFY(!isThere(kBebop, 1) && isThere(kBebop, 2) && isThere(kDandadan, 1));
        QVERIFY(!app_->said.contains(u"Añadido a la biblioteca"_s)); // it was there
        QTRY_VERIFY(page.hasFolder());
    }

    // A disk that is awake — even a spinning one taking 15 ms per seek — never shows
    // "Esperando al disco...".
    void aDiskThatIsAwakeIsNotWaitedFor_data() {
        QTest::addColumn<int>("seekMs");
        QTest::newRow("instant") << 0;
        QTest::newRow("spinning 15 ms") << 15;
    }
    void aDiskThatIsAwakeIsNotWaitedFor() {
        QFETCH(const int, seekMs);
        if (seekMs > 0) {
            stop();
            f_.diskPatience = {}; // real 8 ms window patience
            const auto real = disk_->volumeOf();
            f_.volumeOf = [real, seekMs](const QString& path) {
                if (QThread::currentThread() != qApp->thread()) {
                    QThread::msleep(seekMs);
                }
                return real(path);
            };
            start();
            quiet();
        }
        QSignalSpy awaited(&f_.manager->disks().requests(), &library::DiskRequests::awaited);
        QElapsedTimer turn;
        turn.start();
        app_->pages[kBebop]->play(1);
        const auto waited_ms = turn.elapsed();
        QTRY_COMPARE(app_->played.size(), 1);
        QTest::qWait(library::DiskRequests::kSaid.count() + 150);
        for (const auto& told : awaited) {
            QVERIFY(!told.first().toBool());
        }
        if (seekMs > 0) {
            QCOMPARE_LE(waited_ms, 50); // window yielded after ~8 ms instead of waiting for seek
        }
    }

    // However many wait for a disk that does not answer, the others are asked.
    void aDiskThatHangsLeavesRoomForTheOthers() {
        quiet();
        const auto hung = disk_->place() + u"/Hung"_s;
        QVERIFY(QDir().mkpath(hung));
        disk_->hang(hung);
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        QObject who;
        auto& requests = f_.manager->disks().requests();
        for (int each = 0; each < 63; ++each) {
            requests.ask(
                {.who = &who, .paths = {.files = {hung + u"/%1.mkv"_s.arg(each)}}, .act = [] {}});
        }
        bool awake = false;
        requests.ask({.who = &who, .paths = {.files = {pathOf(kBebop, 1)}}, .act = [&awake] {
                          awake = true;
                      }});
        QTRY_VERIFY(awake);
        QCOMPARE(disk_->waiting(), 63);
    }

    // Finished right before AnimeHub closed: nobody is asked for it again while its disk wakes up,
    // and another disk sleeping does not hold it back.
    void whatHadFinishedWaitsForItsDiskToSaySo_data() {
        QTest::addColumn<QString>("meanwhile");
        QTest::newRow("nothing else") << QString();
        QTest::newRow("only the disk of another download sleeps") << u"another"_s;
        QTest::newRow("AnimeHub closes") << u"closes"_s;
        QTest::newRow("handed over to JDownloader") << u"jdownloader"_s;
    }
    void whatHadFinishedWaitsForItsDiskToSaySo() {
        QFETCH(const QString, meanwhile);
        if (meanwhile == u"jdownloader") {
            quiet();
            auto& jd = f_.jds.emplace_back();
            f_.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
            jd.install(*f_.server);
            QVERIFY(f_.enqueueMany(kBebop, {3}));
            QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
            const auto jd_id = f_.taskFor(kBebop, 3)->id;
            stop();
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            start();
            QTRY_VERIFY(disk_->waiting() > 0);
            for (int turn = 0; turn < 5; ++turn) {
                QTest::qWait(5);
            }
            QCOMPARE(f_.manager->task(jd_id)->state, TaskState::Queued);
            QCOMPARE(disk_->answer(), 0);
            QTRY_COMPARE_WITH_TIMEOUT(f_.manager->task(jd_id)->state, TaskState::Downloading,
                                      kDownloadTestTimeout);
            return;
        }
        const auto id = f_.taskFor(kBebop, 1)->id;
        const auto asked = f_.askedFor(kBebop);
        const auto downloads = f_.downloadsDir;
        const auto other = f_.root->filePath(u"Other"_s);
        const bool another = meanwhile == u"another";
        if (another) {
            quiet();
            f_.manager->setQueueRunning(false);
            QVERIFY(QDir().mkpath(other));
            f_.downloadsDir = other;
            QVERIFY(f_.enqueueMany(kDandadan, {2}));
            f_.downloadsDir = downloads;
        }
        stop();
        QVERIFY(f_.database->run(u"UPDATE download SET state = 'queued' WHERE id = ?"_s, {id}));
        disk_->hang(another ? other : QString());
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        start();
        f_.manager->setQueueRunning(true);
        if (another) {
            QTRY_COMPARE_WITH_TIMEOUT(f_.manager->task(id)->state, TaskState::Completed,
                                      kDownloadTestTimeout);
            QCOMPARE(f_.askedFor(kBebop), asked);
            QCOMPARE(f_.taskFor(kDandadan, 2)->state, TaskState::Queued);
            QCOMPARE(disk_->answer(), 0);
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 2), kDownloadTestTimeout);
            return;
        }
        QTRY_VERIFY(disk_->waiting() > 0);
        QCOMPARE(f_.manager->task(id)->state, TaskState::Queued);
        if (meanwhile == u"closes") {
            f_.manager->shutdown([] {}, false);
            QCOMPARE(disk_->answer(), 0);
            idle();
            QCOMPARE(f_.manager->task(id)->state, TaskState::Queued);
            restartApp();
        }
        QCOMPARE(disk_->answer(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->task(id)->state, TaskState::Completed,
                                  kDownloadTestTimeout);
        QCOMPARE(f_.askedFor(kBebop), asked);
        QVERIFY(isThere(kBebop, 1));
    }

    // The disk goes to sleep between the turn of a download and its first byte.
    void aDiskThatSleepsWhileTheLinksAreAskedFor_data() {
        QTest::addColumn<QString>("meanwhile");
        QTest::newRow("it goes on") << QString();
        QTest::newRow("paused") << u"paused"_s;
        QTest::newRow("removed") << u"removed"_s;
        QTest::newRow("JDownloader") << u"jdownloader"_s;
    }
    void aDiskThatSleepsWhileTheLinksAreAskedFor() {
        QFETCH(const QString, meanwhile);
        const bool pauses = meanwhile == u"paused";
        const bool is_jd = meanwhile == u"jdownloader";
        quiet();
        auto& jd = f_.jds.emplace_back();
        if (is_jd) {
            f_.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
            jd.install(*f_.server);
        }
        const auto tasks = f_.manager->tasks().size();
        bool answered = false; // the server of the file, the last one that is asked
        QObject guard;
        connect(f_.network.get(), &QNetworkAccessManager::finished, &guard,
                [this, &answered, is_jd](const QNetworkReply* reply) {
                    const bool trigger = is_jd ? reply->url().path().endsWith(u"/downloads/resolve")
                                               : reply->url().path() == u"/cs";
                    if (trigger && !std::exchange(answered, true)) {
                        disk_->hang();
                    }
                });
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        const auto id = f_.taskFor(kBebop, 3)->id;
        QTRY_VERIFY_WITH_TIMEOUT(answered && disk_->waiting() > 0, kDownloadTestTimeout);
        QCOMPARE(f_.manager->task(id)->state, TaskState::Resolving);
        if (pauses) {
            f_.manager->pause(id);
        } else if (meanwhile == u"removed") {
            QCOMPARE(f_.manager->removeAll({id}).size(), 1);
        }
        const auto window = disk_->answer();
        idle();
        if (meanwhile == u"removed") { // nothing of it comes back
            QCOMPARE(f_.manager->tasks().size(), tasks);
            QVERIFY(!f_.manager->task(id) && !isThere(kBebop, 3));
            return;
        }
        if (pauses) {
            QCOMPARE(f_.manager->task(id)->state, TaskState::Paused);
            QVERIFY(!isThere(kBebop, 3));
            f_.manager->resume(id);
        } else {
            QCOMPARE(window, 0);
        }
        if (is_jd) {
            QTRY_VERIFY_WITH_TIMEOUT(jd.moved, kDownloadTestTimeout);
            FakeTransferEngine::writeBytes(f_.taskOf(id)->engineDestination + u"/a.mp4"_s,
                                           "12345678");
            jd.finished = true;
        }
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // The queue of a disk that sleeps waits for it, with AnimeHub just started or not.
    void theQueueWaitsForItsDiskOffTheWindow_data() {
        QTest::addColumn<bool>("starts");
        QTest::newRow("as AnimeHub starts") << true;
        QTest::newRow("resumed") << false;
    }
    void theQueueWaitsForItsDiskOffTheWindow() {
        QFETCH(const bool, starts);
        f_.manager->setQueueRunning(false);
        QVERIFY(f_.enqueueMany(kBebop, {3, 4}));
        QVERIFY(f_.enqueueMany(kDandadan, {2}));
        idle();
        if (starts) {
            stop();
        }
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        if (starts) {
            start();
        }
        f_.manager->setQueueRunning(true);
        QTRY_VERIFY(disk_->waiting() > 0);
        auto& disks = f_.manager->disks();
        const auto start_in = u"start in "_s + disks.placeOf(f_.downloadsDir);
        if (starts) {
            // While start() has not settled the disk, pump() does not ask for it again.
            QVERIFY(!disks.requests().waits(f_.manager.get(), start_in));
        } else {
            for (int again = 0; again < 3; ++again) { // asked once across both series folders
                f_.manager->setQueueRunning(false);
                f_.manager->setQueueRunning(true);
                QCOMPARE_LE(util::pool().activeThreadCount(), 1);
            }
            QVERIFY(disks.requests().waits(f_.manager.get(), start_in));
        }
        for (const double number : {3, 4}) {
            QCOMPARE(f_.taskFor(kBebop, number)->state, TaskState::Queued);
        }
        QCOMPARE(f_.taskFor(kDandadan, 2)->state, TaskState::Queued);
        QCOMPARE(disk_->answer(), 0);
        for (const double number : {3, 4}) {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, number), kDownloadTestTimeout);
        }
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 2), kDownloadTestTimeout);
    }

    // A mark is there at once, and what the rule does with it comes when the disk answers.
    void aMarkDoesNotWaitForTheDiskOfTheRule() {
        quiet();
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        auto& page = *app_->pages[kFrieren];
        QSignalSpy undoable(&page, &app::AnimeView::undoable);
        page.markWatched(1);
        QCOMPARE(undoable.size(), 1);
        QCOMPARE((*f_.library->episode(kFrieren, 1))->state, library::WatchState::Watched);
        QTRY_VERIFY(disk_->waiting() > 0);
        QVERIFY(!f_.taskFor(kFrieren, 3));
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
    }

    // Two marks while the disk sleeps: what they send to the bin comes back with the last one.
    void theLastMarkTakesBackWhatWentToTheBin() {
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        quiet();
        const auto first = pathOf(kFrieren, 1);
        auto& page = *app_->pages[kFrieren];
        QSignalSpy undoable(&page, &app::AnimeView::undoable);
        QSignalSpy binned(&app_->keep, &downloads::KeepAhead::binned);
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        page.markWatched(1);
        page.markWatched(2);
        QTRY_VERIFY(disk_->waiting() > 0);
        QCOMPARE(undoable.size(), 2);
        QCOMPARE(disk_->answer(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(undoable.size(), 3, kDownloadTestTimeout);
        QVERIFY(undoable.last().first().toString().contains(u"1 movido a la Papelera"));
        QVERIFY(!QFile::exists(first));
        QCOMPARE(binned.size(), 0);
        page.undo();
        QTRY_VERIFY(QFile::exists(first));
        QTRY_COMPARE(pathOf(kFrieren, 1), first);
    }

    // Something else has the place of the notice of the mark by then: the trip to the bin is told
    // apart, for its own to take it back.
    void aTripToTheBinThatNoNoticeTellsIsToldApart() {
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        quiet();
        const auto first = pathOf(kFrieren, 1);
        auto& page = *app_->pages[kFrieren];
        QSignalSpy binned(&app_->keep, &downloads::KeepAhead::binned);
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        page.markWatchedThrough(2);
        page.setFavorite(true);
        QTRY_VERIFY(disk_->waiting() > 0);
        QCOMPARE(disk_->answer(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(binned.size(), 1, kDownloadTestTimeout);
        QVERIFY(!QFile::exists(first));
        QVERIFY(app_->keep.takeUntold().size() == 1);
    }

    // Even when a disk is awake (not hung), user clicks, queue transitions, rule turns and bin
    // restores make zero volumeOf() calls on the UI thread.
    void noUiThreadDiskCallsOnAwakeOperations() {
        quiet();
        auto& bebop = *app_->pages[kBebop];
        auto& frieren = *app_->pages[kFrieren];
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        quiet();
        disk_->takeWindowCalls();

        bebop.play(1);
        QCOMPARE(disk_->takeWindowCalls(), 0);
        bebop.showFile(1);
        QCOMPARE(disk_->takeWindowCalls(), 0);
        bebop.openFolder();
        QCOMPARE(disk_->takeWindowCalls(), 0);
        bebop.trashFile(1);
        QTRY_VERIFY(!isThere(kBebop, 1));
        QCOMPARE(disk_->takeWindowCalls(), 0);
        bebop.undo();
        QTRY_VERIFY(isThere(kBebop, 1));
        QCOMPARE(disk_->takeWindowCalls(), 0);

        // Trash watched + undo.
        bebop.markWatched(1);
        QTRY_COMPARE(bebop.episodes()->episode(1)->state, library::WatchState::Watched);
        disk_->takeWindowCalls();
        bebop.trashWatched();
        QTRY_VERIFY(!isThere(kBebop, 1));
        QCOMPARE(disk_->takeWindowCalls(), 0);
        bebop.undo();
        QTRY_VERIFY(isThere(kBebop, 1));
        QCOMPARE(disk_->takeWindowCalls(), 0);

        // Descargas trashSeries + undo.
        app_->downloads.trashSeries(kBebop);
        QTRY_VERIFY(!isThere(kBebop, 1));
        QCOMPARE(disk_->takeWindowCalls(), 0);
        app_->downloads.undo();
        QTRY_VERIFY(isThere(kBebop, 1));
        QCOMPARE(disk_->takeWindowCalls(), 0);

        // Download start, pause, resume, finish, and leftover sweep.
        f_.engine->setAutoHold(16, 64);
        bebop.download(3);
        QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kBebop, 3) &&
                                     f_.taskFor(kBebop, 3)->state == TaskState::Downloading,
                                 kDownloadTestTimeout);
        QCOMPARE(disk_->takeWindowCalls(), 0);
        const auto id = f_.taskFor(kBebop, 3)->id;
        f_.manager->pause(id);
        QCOMPARE(disk_->takeWindowCalls(), 0);
        f_.engine->setAutoComplete(megaEncrypted());
        f_.manager->resume(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.engine->activeGids().size(), 1, kDownloadTestTimeout);
        QCOMPARE(disk_->takeWindowCalls(), 0);
        f_.engine->complete(f_.engine->activeGids().first(), megaEncrypted());
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
        quiet();
        QCOMPARE(disk_->takeWindowCalls(), 0);
        f_.manager->sweepLeftovers();
        idle();
        QCOMPARE(disk_->takeWindowCalls(), 0);

        // KeepAhead mark -> bin -> undo (and binning inside DiskRequests never leaves stale
        // FileState::Here that would write a bogus keep_ahead.away row).
        frieren.markWatchedThrough(2);
        QCOMPARE(refused(), QStringList{});
        QTRY_VERIFY_WITH_TIMEOUT(!isThere(kFrieren, 1) && isThere(kFrieren, 3),
                                 kDownloadTestTimeout);
        QCOMPARE(refused(), QStringList{});
        quiet();
        QCOMPARE(disk_->takeWindowCalls(), 0);
        frieren.undo();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 1), kDownloadTestTimeout);
        quiet();
        QCOMPARE(disk_->takeWindowCalls(), 0);

        // Accepting another disk via useDisk.
        disk_->unplug(u"another disk"_s);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(pathOf(kBebop, 1)), FileState::Replaced,
                                  kDownloadTestTimeout);
        quiet();
        disk_->takeWindowCalls();
        bebop.useDisk();
        QTRY_COMPARE_WITH_TIMEOUT(volumes().size(), 2, kDownloadTestTimeout);
        quiet();
        QCOMPARE(disk_->takeWindowCalls(), 0);
        disk_->plug();
    }

    // Replacing an already-tracked episode's path on another disk/folder or adding a second copy
    // to episode_file still prefetches every file off-thread before KeepAhead::fill()/bin() runs.
    void keepAheadPrefetchesReplacedAndSecondCopyFiles_data() {
        QTest::addColumn<QString>("kind");
        QTest::newRow("replaced path") << u"replaced"_s;
        QTest::newRow("second copy") << u"second-copy"_s;
    }
    void keepAheadPrefetchesReplacedAndSecondCopyFiles() {
        QFETCH(const QString, kind);
        quiet();
        auto& frieren = *app_->pages[kFrieren];
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        quiet();

        if (kind == u"replaced") {
            // (a1) Replace tracked episode 2's path onto another disk before KeepAhead::fill().
            const auto old_ep2 = pathOf(kFrieren, 2);
            const auto alt_dir = f_.root->filePath(u"other-disk"_s);
            QVERIFY(QDir().mkpath(alt_dir));
            const auto alt_ep2 = alt_dir + u"/ep2.mkv"_s;
            QVERIFY(QFile::copy(old_ep2, alt_ep2));
            QVERIFY(f_.library->removeEpisodeFile(kFrieren, 2, old_ep2));
            QVERIFY(f_.library->setEpisodeFile(kFrieren, 2, alt_ep2, QFileInfo(alt_ep2).size()));
            disk_->takeWindowCalls();
            app_->library.announce(kFrieren);
            frieren.markWatched(1);
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
            quiet();
            QCOMPARE(disk_->takeWindowCalls(), 0);

            // (a2) Replace tracked episode 1's path into a new folder before KeepAhead::bin().
            const auto old_ep1 = pathOf(kFrieren, 1);
            const auto moved_dir = f_.downloadsDir + u"/moved-ep1"_s;
            QVERIFY(QDir().mkpath(moved_dir));
            const auto moved_ep1 = moved_dir + u"/ep1.mkv"_s;
            QVERIFY(QFile::copy(old_ep1, moved_ep1));
            f_.manager->disks().learn({moved_ep1});
            quiet();
            QVERIFY(f_.library->removeEpisodeFile(kFrieren, 1, old_ep1));
            QVERIFY(
                f_.library->setEpisodeFile(kFrieren, 1, moved_ep1, QFileInfo(moved_ep1).size()));
            disk_->takeWindowCalls();
            app_->library.announce(kFrieren);
            frieren.markWatched(2);
            QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(moved_ep1), kDownloadTestTimeout);
            quiet();
            QCOMPARE(disk_->takeWindowCalls(), 0);
            return;
        }

        // (b) Add a second copy in episode_file for an already-tracked episode before bin().
        frieren.markWatched(1);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
        quiet();
        const auto ep1 = pathOf(kFrieren, 1);
        const auto copy_dir = f_.downloadsDir + u"/second-copy"_s;
        QVERIFY(QDir().mkpath(copy_dir));
        const auto copy_ep1 = copy_dir + u"/ep1-copy.mkv"_s;
        QVERIFY(QFile::copy(ep1, copy_ep1));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, copy_ep1, QFileInfo(copy_ep1).size()));
        app_->library.announce(kFrieren);
        quiet();
        disk_->takeWindowCalls();
        frieren.markWatched(2);
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(ep1) && !QFile::exists(copy_ep1),
                                 kDownloadTestTimeout);
        quiet();
        QCOMPARE(disk_->takeWindowCalls(), 0);
    }

    // Deferred bin() with two copies of an episode after unplug/plug (no intervening animeChanged)
    // still prefetches every episode_file copy off-thread before mayGo() runs.
    void deferredBinWithTwoCopiesMakesZeroUiDiskCalls() {
        quiet();
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        quiet();
        const auto ep1 = pathOf(kFrieren, 1);
        const auto copy_dir = f_.downloadsDir + u"/second-copy"_s;
        QVERIFY(QDir().mkpath(copy_dir));
        const auto copy_ep1 = copy_dir + u"/ep1-copy.mkv"_s;
        QVERIFY(QFile::copy(ep1, copy_ep1));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, copy_ep1, QFileInfo(copy_ep1).size()));
        app_->library.announce(kFrieren);
        quiet();

        disk_->unplug(u"an empty mount point"_s);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(ep1), FileState::Away,
                                  kDownloadTestTimeout);
        QVERIFY(app_->library.markWatched(kFrieren, 1));
        QVERIFY(app_->library.markWatched(kFrieren, 2));
        quiet();
        QVERIFY(!pathOf(kFrieren, 1).isEmpty());

        disk_->takeWindowCalls();
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kFrieren, 1).isEmpty() && !QFile::exists(ep1) &&
                                     !QFile::exists(copy_ep1),
                                 kDownloadTestTimeout);
        quiet();
        QCOMPARE(disk_->takeWindowCalls(), 0);
        QVERIFY(isThere(kFrieren, 2));
        QCOMPARE(refused(), QStringList{});
    }

    // Deferred bin() with a sleeping secondary copy folder waits off-thread when the main disk
    // returns instead of touching the hung folder on the UI thread.
    void deferredBinWithSleepingSecondaryCopyMakesZeroUiCallsToHungDisk() {
        quiet();
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        quiet();
        const auto ep1 = pathOf(kFrieren, 1);
        const auto copy_dir = f_.downloadsDir + u"/second-copy"_s;
        QVERIFY(QDir().mkpath(copy_dir));
        const auto copy_ep1 = copy_dir + u"/ep1-copy.mkv"_s;
        QVERIFY(QFile::copy(ep1, copy_ep1));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, copy_ep1, QFileInfo(copy_ep1).size()));
        app_->library.announce(kFrieren);
        quiet();

        disk_->unplug(u"an empty mount point"_s);
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(ep1), FileState::Away,
                                  kDownloadTestTimeout);
        QVERIFY(app_->library.markWatched(kFrieren, 1));
        QVERIFY(app_->library.markWatched(kFrieren, 2));
        quiet();
        QVERIFY(!pathOf(kFrieren, 1).isEmpty());

        disk_->plug();
        disk_->hang(copy_dir);
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        emit f_.manager->disks().changed();
        QTRY_VERIFY_WITH_TIMEOUT(disk_->waiting() > 0, kDownloadTestTimeout);
        for (int turn = 0; turn < 6; ++turn) {
            QCoreApplication::processEvents();
        }
        QVERIFY(QFile::exists(ep1) && QFile::exists(copy_ep1));
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(pathOf(kFrieren, 1).isEmpty() && !QFile::exists(ep1) &&
                                     !QFile::exists(copy_ep1),
                                 kDownloadTestTimeout);
        quiet();
    }

    // After verifyFilesAsync() marks a primary copy Away via absencesChanged() (no animeChanged),
    // applyBestLocation() falls back to a secondary copy on a sleeping disk without any UI-thread
    // calls to that hung disk during KeepAhead::fill().
    void applyBestLocationFallbackToSleepingCopyAfterAbsencesChanged() {
        quiet();
        const auto ep2_primary = pathOf(kFrieren, 2);
        const auto alt_dir = f_.root->filePath(u"other-disk"_s);
        QVERIFY(QDir().mkpath(alt_dir));
        const auto alt_ep2 = alt_dir + u"/ep2.mkv"_s;
        QVERIFY(QFile::copy(ep2_primary, alt_ep2));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 2, alt_ep2, QFileInfo(alt_ep2).size()));
        app_->library.announce(kFrieren);
        quiet();

        QSignalSpy absences(&app_->library, &library::LibraryService::absencesChanged);
        QSignalSpy anime_changed(&app_->library, &library::LibraryService::animeChanged);
        disk_->unplug(u"an empty mount point"_s);
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 3}));
        quiet();
        app_->library.verifyFilesAsync();
        QTRY_COMPARE_WITH_TIMEOUT(app_->library.absence(ep2_primary), FileState::Away,
                                  kDownloadTestTimeout);
        QVERIFY(!absences.isEmpty());
        QVERIFY(anime_changed.isEmpty());
        QCOMPARE(pathOf(kFrieren, 2), alt_ep2);
        quiet();

        disk_->takeWindowCalls();
        disk_->hang(alt_dir);
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        emit f_.manager->disks().changed();
        QTRY_VERIFY_WITH_TIMEOUT(disk_->waiting() > 0, kDownloadTestTimeout);
        for (int turn = 0; turn < 6; ++turn) {
            QCoreApplication::processEvents();
        }
        QCOMPARE(disk_->answer(), 0);
        quiet();
        QCOMPARE(disk_->takeWindowCalls(), 0);
        disk_->plug();
    }

    // Removing a secondary copy on a sleeping disk from SQLite replaces KeepAhead's tracked path
    // set cleanly in animeChanged so KeepAhead no longer waits on the removed disk.
    void removedSecondaryCopyDoesNotWedgeKeepAhead_data() {
        QTest::addColumn<bool>("settled");
        QTest::newRow("before look") << false;
        QTest::newRow("after snapshot") << true;
    }
    void removedSecondaryCopyDoesNotWedgeKeepAhead() {
        QFETCH(const bool, settled);
        quiet();
        const auto ep1 = pathOf(kFrieren, 1);
        const auto alt_dir = f_.root->filePath(u"other-disk"_s);
        QVERIFY(QDir().mkpath(alt_dir));
        const auto alt_ep1 = alt_dir + u"/ep1-copy.mkv"_s;
        QVERIFY(QFile::copy(ep1, alt_ep1));
        QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, alt_ep1, QFileInfo(alt_ep1).size()));
        app_->library.announce(kFrieren);
        if (settled) {
            quiet();
        }

        disk_->hang(alt_dir);
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        QVERIFY(f_.library->removeEpisodeFile(kFrieren, 1, alt_ep1));
        app_->library.announce(kFrieren);
        QVERIFY(app_->library.markWatched(kFrieren, 1));
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
        quiet();
        QCOMPARE(disk_->waiting(), 0);
        QCOMPARE(disk_->answer(), 0);
    }

    // Every UI-thread path that previously called into KnownDisks synchronously stays off the UI
    // thread while the disk sleeps: animeChanged (missGone), taskAdded (away), takeBack, kNoSpace,
    // KnownDisks::learn (symlink), and KeepAhead newly-due works while waiting.
    void sleepingDiskIsNeverTouchedOnUiThread() {
        quiet();
        // 1. animeChanged -> missGone.
        {
            const auto ep1 = pathOf(kFrieren, 1);
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            QVERIFY(f_.library->clearEpisodeFile(kFrieren, 1));
            app_->library.announce(kFrieren);
            for (int turn = 0; turn < 4; ++turn) {
                QCoreApplication::processEvents();
            }
            QCOMPARE(disk_->answer(), 0);
            idle();
            QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, ep1, QFileInfo(ep1).size()));
            app_->library.announce(kFrieren);
            idle();
        }

        // 2. taskAdded with away entry on hung disk while downloading to an awake disk.
        {
            const auto ep1 = pathOf(kFrieren, 1);
            const auto original = f_.downloadsDir;
            const auto awake_dir = f_.root->filePath(u"awake-b12"_s);
            QVERIFY(QDir().mkpath(awake_dir));
            disk_->unplug(u"an empty mount point"_s);
            QVERIFY(f_.library->clearEpisodeFile(kFrieren, 1));
            app_->library.announce(kFrieren);
            QTRY_VERIFY_WITH_TIMEOUT(!app_->keep.memory(kFrieren).away.isEmpty(),
                                     kDownloadTestTimeout);
            disk_->plug();
            idle();
            f_.manager->setQueueRunning(false);
            f_.downloadsDir = awake_dir;
            app_->settings.setDownloadDirectory(awake_dir);
            idle();
            disk_->hang(disk_->place());
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            app_->pages[kFrieren]->download(1);
            QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 1).has_value(), kDownloadTestTimeout);
            for (int turn = 0; turn < 4; ++turn) {
                QCoreApplication::processEvents();
            }
            QCOMPARE(disk_->answer(), 0);
            idle();
            f_.manager->cancelSeries(kFrieren);
            f_.downloadsDir = original;
            app_->settings.setDownloadDirectory(original);
            f_.manager->setQueueRunning(true);
            QVERIFY(f_.library->setEpisodeFile(kFrieren, 1, ep1, QFileInfo(ep1).size()));
            app_->library.announce(kFrieren);
            idle();
        }

        // 3. takeBack on a sleeping disk.
        {
            f_.manager->setQueueRunning(false);
            app_->pages[kFrieren]->markWatched(1);
            QTRY_VERIFY_WITH_TIMEOUT(f_.taskFor(kFrieren, 3).has_value(), kDownloadTestTimeout);
            idle();
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            app_->pages[kFrieren]->undo();
            for (int turn = 0; turn < 4; ++turn) {
                QCoreApplication::processEvents();
            }
            QCOMPARE(disk_->answer(), 0);
            QTRY_VERIFY_WITH_TIMEOUT(!f_.taskFor(kFrieren, 3).has_value(), kDownloadTestTimeout);
            f_.manager->setQueueRunning(true);
            idle();
        }

        // 4. transferFailed(kNoSpace) on a sleeping disk (with a discarded partial on it).
        {
            qint64 free_bytes = 1024LL * 1024 * 1024;
            f_.freeSpace = [&free_bytes](const QString&) { return free_bytes; };
            restartApp();
            quiet();
            f_.engine->setAutoHold(16, 64);
            QVERIFY(f_.enqueueMany(kDandadan, {2}));
            QTRY_VERIFY_WITH_TIMEOUT(f_.engine->activeGids().size() == 1, kDownloadTestTimeout);
            f_.manager->removeAll({f_.taskFor(kDandadan, 2)->id}); // leaves a discarded partial
            QVERIFY(f_.enqueueMany(kBebop, {3}));
            QTRY_VERIFY_WITH_TIMEOUT(f_.engine->activeGids().size() == 1, kDownloadTestTimeout);
            const auto gid = f_.engine->activeGids().first();
            idle();
            free_bytes = 0;
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            f_.engine->fail(gid, 9, u"not enough space"_s);
            QTRY_VERIFY_WITH_TIMEOUT(disk_->waiting() > 0, kDownloadTestTimeout);
            QCOMPARE(disk_->answer(), 0);
            QTRY_COMPARE_WITH_TIMEOUT(f_.taskFor(kBebop, 3)->state, TaskState::Failed,
                                      kDownloadTestTimeout);
            QCOMPARE(f_.taskFor(kBebop, 3)->issue, TaskIssue::NoSpace);
            f_.freeSpace = {};
            f_.manager->removeAll({f_.taskFor(kBebop, 3)->id});
            restartApp();
            quiet();
        }

        // 5. KnownDisks::learn() on a symlink pointing to a sleeping disk.
        {
            const auto local_dir = f_.root->filePath(u"links"_s);
            QVERIFY(QDir().mkpath(local_dir));
            const auto link = local_dir + u"/frieren1.mp4"_s;
            const auto target = pathOf(kFrieren, 1);
            std::error_code ec;
            std::filesystem::create_symlink(target.toStdString(), link.toStdString(), ec);
            if (!ec) {
                disk_->hang();
                const auto answer = qScopeGuard([this] { disk_->answer(); });
                f_.manager->disks().learn({link});
                QTRY_VERIFY(disk_->waiting() > 0);
                QCOMPARE(disk_->answer(), 0);
                idle();
            }
        }

        // 6. KeepAhead: newly-due work added while another waits is not pulled in unqueried.
        {
            QVERIFY(app_->keep.setRule(kBebop, {.episodes = 3}));
            quiet();
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            QVERIFY(app_->library.markWatched(kFrieren, 1));
            QTRY_VERIFY(disk_->waiting() > 0);
            QVERIFY(app_->library.markWatched(kBebop, 1));
            for (int turn = 0; turn < 4; ++turn) {
                QCoreApplication::processEvents();
            }
            QCOMPARE(disk_->answer(), 0);
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3) && isThere(kBebop, 4),
                                     kDownloadTestTimeout);
        }
    }

    // Navigating away from an openFolder() or cancelling a retrying WaitingUndo clears awaited().
    void staleOrCancelledWaitingRequestsClearIndicator() {
        quiet();
        QSignalSpy awaited(&f_.manager->disks().requests(), &library::DiskRequests::awaited);
        // 1. AnimeView::openFolder() cancelled on open(other).
        {
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            app_->pages[kBebop]->openFolder();
            QTRY_VERIFY(!awaited.isEmpty() && awaited.last().first().toBool());
            app_->pages[kBebop]->open(kDandadan);
            QTRY_VERIFY(!awaited.last().first().toBool());
            QCOMPARE(disk_->answer(), 0);
            idle();
            QVERIFY(app_->shown.isEmpty());
        }
        // 2. WaitingUndos::tryLast() cancelled by giveUpLast().
        {
            app_->pages[kDandadan]->trashFile(1);
            QTRY_VERIFY(!isThere(kDandadan, 1));
            disk_->unplug(u"an empty mount point"_s);
            app_->pages[kDandadan]->undo();
            QVERIFY(app_->library.undos().last());
            awaited.clear();
            disk_->hang();
            const auto answer = qScopeGuard([this] { disk_->answer(); });
            app_->library.undos().tryLast();
            QTRY_VERIFY(!awaited.isEmpty() && awaited.last().first().toBool());
            app_->library.undos().giveUpLast();
            QTRY_VERIFY(!awaited.last().first().toBool());
            QCOMPARE(disk_->answer(), 0);
            idle();
            disk_->plug();
        }
    }

    // Cross-view undo: once another view takes lastChange (forgetUndo()), a delayed KeepAhead
    // mark look does not clobber it with a stale undoable(), and sends the binned episodes apart.
    void delayedRuleDoesNotClobberAnotherViewsUndo() {
        QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
        quiet();
        const auto first = pathOf(kFrieren, 1);
        auto& page = *app_->pages[kFrieren];
        QSignalSpy undoable(&page, &app::AnimeView::undoable);
        QSignalSpy binned(&app_->keep, &downloads::KeepAhead::binned);
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        page.markWatchedThrough(2);
        QCOMPARE(undoable.size(), 1);
        QTRY_VERIFY(disk_->waiting() > 0);
        page.forgetUndo(); // simulating DownloadsView/UpNextView taking window.lastChange
        QCOMPARE(disk_->answer(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(binned.size(), 1, kDownloadTestTimeout);
        QCOMPARE(undoable.size(), 1); // never re-emitted over the newer view's undo
        QVERIFY(!QFile::exists(first));
        QCOMPARE(app_->keep.takeUntold().size(), 1);
    }

    // KeepAhead::disksChanged() retries a work whose disksOf(slug) changes while waiting.
    void ruleRetriesWhenDisksChangeWhileWaiting() {
        quiet();
        f_.manager->setQueueRunning(false);
        const auto other = f_.root->filePath(u"Other"_s);
        QVERIFY(QDir().mkpath(other));
        disk_->hang(disk_->place());
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        QVERIFY(app_->library.markWatched(kFrieren, 1));
        emit f_.manager->disks().changed();
        QTRY_VERIFY(disk_->waiting() > 0);
        // Change download directory while waiting so disksOf(kFrieren) drifts.
        f_.downloadsDir = other;
        app_->settings.setDownloadDirectory(other);
        QCOMPARE(disk_->answer(), 0);
        f_.manager->setQueueRunning(true);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
    }

    // A delayed waiting undo whose video is already back on disk says nothing (no bogus "Deshecho",
    // no missing-in-bin error, and no stray undoDeclined that would hide an unrelated toast).
    void delayedUndoAlreadyBackSaysNothing() {
        auto& undos = app_->library.undos();
        QSignalSpy undone(&undos, &library::WaitingUndos::undone);
        auto& page = *app_->pages[kBebop];
        QSignalSpy declined(&page, &app::AnimeView::undoDeclined);
        const auto path = pathOf(kBebop, 1);
        page.trashFile(1);
        QTRY_VERIFY(!QFile::exists(path));
        disk_->unplug(u"an empty mount point"_s);
        page.undo();
        QVERIFY(undos.last());
        // Plug back while hung, put the video back in place & DB before lookAgain answers.
        disk_->hang();
        disk_->plug();
        FakeTransferEngine::writeBytes(path, "video");
        QVERIFY(f_.library->setEpisodeFile(kBebop, 1, path, 5));
        app_->said.clear();
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!undos.last(), kDownloadTestTimeout);
        idle();
        QCOMPARE(undone.size(), 0);
        QCOMPARE(declined.size(), 0);
        QCOMPARE(app_->said, QStringList{});
    }

    // Each disk the rule asks is awake by then: that of a video, that of one it sent to the bin,
    // and that of the downloads for a work that has none.
    void theRuleAsksNoDiskThatSleeps_data() {
        QTest::addColumn<QString>("where");
        for (const auto* where : {"a video", "the bin", "the downloads"}) {
            QTest::newRow(where) << QString::fromLatin1(where);
        }
    }
    void theRuleAsksNoDiskThatSleeps() {
        QFETCH(const QString, where);
        quiet();
        f_.manager->setQueueRunning(false);
        const auto videos = QFileInfo(pathOf(kFrieren, 1)).absolutePath();
        if (where == u"the bin") {
            FakeTransferEngine::writeBytes(videos + u"/keep.txt"_s, "x");
            QVERIFY(app_->keep.setRule(kFrieren, {.episodes = 2, .binWatched = true}));
            app_->pages[kFrieren]->markWatchedThrough(2);
            idle();
            QVERIFY(app_->library.trashFiles(kFrieren, {2})); // the last one watched stays
            idle();
            QVERIFY(!isThere(kFrieren, 1) && !isThere(kFrieren, 2));
        } else if (where == u"the downloads") {
            QVERIFY(app_->library.trashFiles(kBebop, {1, 2}));
            idle();
        }
        disk_->hang(where == u"the downloads" ? f_.downloadsDir : videos);
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        if (where == u"the downloads") {
            QVERIFY(app_->keep.setRule(kBebop, {.episodes = 1}));
        } else if (where == u"the bin") {
            QVERIFY(app_->library.markUnwatched(kFrieren, 1));
        } else {
            QVERIFY(app_->library.markWatched(kFrieren, 1));
        }
        for (int turn = 0; turn < 8; ++turn) {
            QCoreApplication::processEvents();
        }
        QTRY_VERIFY(disk_->waiting() > 0);
        QCOMPARE(disk_->answer(), 0);
        idle();
    }

    // Two works on two disks: the rule on the awake one acts without touching the sleeping one.
    void theRuleOnOneDiskDoesNotWaitForAnother() {
        quiet();
        QVERIFY(app_->library.trashFiles(kDandadan, {1}));
        FakeDisk second(f_.root->filePath(u"second"_s));
        second.set(u"second"_s);
        stop();
        f_.volumeOf = [one = disk_->volumeOf(), two = second.volumeOf(),
                       place = second.place()](const QString& path) {
            return util::isInside(path, place) ? two(path) : one(path);
        };
        f_.downloadsDir = second.downloads();
        start();
        QVERIFY(f_.enqueueMany(kDandadan, {2}));
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 2), kDownloadTestTimeout);
        QVERIFY(app_->keep.setRule(kDandadan, {.episodes = 2}));
        quiet();
        // Frieren has videos on disk_ (sleeping); Dandadan is only on second (awake).
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        QVERIFY(app_->library.markWatched(kFrieren, 1));
        QVERIFY(app_->library.markWatched(kDandadan, 2));
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 3), kDownloadTestTimeout);
        QVERIFY(!f_.taskFor(kFrieren, 3));
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3), kDownloadTestTimeout);
    }

    // What the rule has to look at by itself waits too: turned on, or after a change.
    void theRuleWaitsForItsDiskOffTheWindow() {
        quiet();
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        QVERIFY(app_->library.markWatched(kFrieren, 1));
        QVERIFY(app_->keep.setRule(kBebop, {.episodes = 3}));
        QTRY_VERIFY(disk_->waiting() > 0);
        for (int turn = 0; turn < 4; ++turn) {
            QCoreApplication::processEvents();
        }
        QVERIFY(!f_.taskFor(kFrieren, 3) && !f_.taskFor(kBebop, 3));
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kFrieren, 3) && isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // The end of a download waits for its disk like the rest, and is still the person's to stop.
    void aDownloadEndsOnceItsDiskAnswers_data() {
        QTest::addColumn<QString>("meanwhile");
        QTest::addColumn<bool>("jdownloader");
        for (const auto* meanwhile : {"nothing", "pause", "cancel"}) {
            QTest::addRow("%s", meanwhile) << QString::fromLatin1(meanwhile) << false;
        }
        QTest::newRow("JDownloader") << u"nothing"_s << true;
        QTest::newRow("JDownloader, cancel") << u"cancel"_s << true;
    }
    void aDownloadEndsOnceItsDiskAnswers() {
        QFETCH(const QString, meanwhile);
        QFETCH(const bool, jdownloader);
        quiet();
        auto& jd = f_.jds.emplace_back();
        if (jdownloader) {
            f_.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
            jd.install(*f_.server);
        }
        f_.engine->setAutoHold(16, 64);
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(jdownloader ? jd.moved : f_.engine->activeGids().size() == 1,
                                 kDownloadTestTimeout);
        const auto id = f_.taskFor(kBebop, 3)->id;
        if (jdownloader) {
            FakeTransferEngine::writeBytes(f_.taskOf(id)->engineDestination + u"/a.mp4"_s,
                                           "12345678");
        }
        idle();
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        if (jdownloader) {
            jd.finished = true;
        } else {
            f_.engine->complete(f_.engine->activeGids().first(), megaEncrypted());
        }
        QTRY_VERIFY_WITH_TIMEOUT(disk_->waiting() > 0, kDownloadTestTimeout);
        QVERIFY(pathOf(kBebop, 3).isEmpty());
        if (meanwhile == u"pause") {
            f_.manager->pause(id);
            QCOMPARE(f_.taskOf(id)->state, TaskState::Paused);
        } else if (meanwhile == u"cancel") {
            app_->pages[kBebop]->cancelDownload(3);
            app_->pages[kBebop]->cancelDownload(3, true);
        }
        QCOMPARE(disk_->answer(), 0);
        if (meanwhile == u"nothing") {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
            return;
        }
        idle();
        QVERIFY(pathOf(kBebop, 3).isEmpty());
        if (meanwhile == u"cancel") {
            QTRY_VERIFY_WITH_TIMEOUT(!f_.taskFor(kBebop, 3) || !f_.taskFor(kBebop, 3)->active(),
                                     kDownloadTestTimeout);
            QVERIFY(pathOf(kBebop, 3).isEmpty());
            return;
        }
        QCOMPARE(f_.taskOf(id)->state, TaskState::Paused);
        f_.engine->setAutoComplete(megaEncrypted());
        f_.manager->resume(id);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Several that end while it sleeps leave their places to the next ones.
    void theQueueGoesOnOnceItsDiskAnswers() {
        quiet();
        f_.engine->setAutoHold(16, 64);
        QVERIFY(f_.enqueueMany(kDandadan, {2, 3, 4}));
        QVERIFY(f_.enqueueMany(kBebop, {3, 4}));
        QTRY_COMPARE_WITH_TIMEOUT(f_.engine->activeGids().size(), 2, kDownloadTestTimeout);
        idle();
        disk_->hang();
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        for (const auto& gid : f_.engine->activeGids()) {
            f_.engine->complete(gid, megaEncrypted());
        }
        f_.engine->setAutoComplete(megaEncrypted());
        QTRY_VERIFY_WITH_TIMEOUT(disk_->waiting() > 0, kDownloadTestTimeout);
        QCOMPARE(disk_->answer(), 0);
        for (const auto& [slug, number] :
             {Episode{kDandadan, 2}, Episode{kDandadan, 3}, Episode{kDandadan, 4},
              Episode{kBebop, 3}, Episode{kBebop, 4}}) {
            QTRY_VERIFY_WITH_TIMEOUT(isThere(slug, number), kDownloadTestTimeout);
        }
    }

    // One disk that does not answer keeps nothing of another one: neither the one that goes first
    // in the queue nor what was left of it.
    void aDiskThatDoesNotAnswerKeepsNoOther_data() {
        QTest::addColumn<QString>("when");
        for (const auto* when : {"in the queue", "at the start"}) {
            QTest::newRow(when) << QString::fromLatin1(when);
        }
    }
    void aDiskThatDoesNotAnswerKeepsNoOther() {
        QFETCH(const QString, when);
        quiet();
        f_.maxConcurrent = 1;
        f_.manager->setQueueRunning(false);
        const auto here = f_.downloadsDir;
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        f_.downloadsDir = f_.root->filePath(u"Another"_s);
        QVERIFY(QDir().mkpath(f_.downloadsDir));
        QVERIFY(f_.enqueueMany(kDandadan, {2, 3}));
        const auto other = f_.taskFor(kDandadan, 2)->id;
        QVERIFY(f_.taskOf(other)->targetPath.startsWith(f_.downloadsDir));
        idle();
        if (when == u"at the start") {
            stop();
        }
        disk_->hang(here);
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        if (when == u"at the start") {
            start();
        }
        f_.manager->setQueueRunning(true);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 2) && isThere(kDandadan, 3),
                                 kDownloadTestTimeout);
        QVERIFY(!isThere(kBebop, 3));
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Of two disks that were away, the one the person takes goes on, whatever the other one does.
    void whatWaitsForEachDiskGoesOnByItself() {
        quiet();
        FakeDisk second(f_.root->filePath(u"second"_s));
        second.set(u"second"_s);
        stop();
        f_.volumeOf = [one = disk_->volumeOf(), two = second.volumeOf(),
                       place = second.place()](const QString& path) {
            return util::isInside(path, place) ? two(path) : one(path);
        };
        f_.downloadsDir = second.downloads();
        start();
        QVERIFY(f_.enqueueMany(kDandadan, {2}));
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 2), kDownloadTestTimeout);
        quiet();
        second.unplug(u"another disk"_s);
        disk_->unplug(u"an empty mount point"_s);
        QVERIFY(f_.enqueueMany(kDandadan, {3}));
        f_.downloadsDir = disk_->downloads();
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        const auto waits = [this](const QString& slug) {
            const auto task = f_.taskFor(slug, 3);
            return task->state == TaskState::Waiting &&
                   task->issue == downloads::TaskIssue::DiskAway;
        };
        QTRY_VERIFY_WITH_TIMEOUT(waits(kDandadan) && waits(kBebop), kDownloadTestTimeout);
        idle();
        disk_->hang(disk_->place());
        const auto answer = qScopeGuard([this] { disk_->answer(); });
        QVERIFY(f_.manager->useDisk(second.downloads()));
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kDandadan, 3), kDownloadTestTimeout);
        QVERIFY(waits(kBebop));
        QCOMPARE(disk_->answer(), 0);
        disk_->plug();
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Almacenamiento, the first one to look, tells the rest: nothing counts as on disk.
    void whatAlmacenamientoMissesIsMissedEverywhere() {
        QTRY_COMPARE(app_->storage.episodesText(), u"5 episodios en disco"_s);
        disk_->unplug(u"an empty mount point"_s);
        app_->storage.readDisk();
        QTRY_VERIFY(app_->storage.diskGone());
        QTRY_COMPARE(app_->storage.episodesText(), u"0 episodios en disco"_s);
        QCOMPARE(app_->library.absence(pathOf(kBebop, 1)), FileState::Away);
    }

    // Copia de seguridad: what is on a disk that is not there is in its folder; the rest is not.
    void whatIsOnTheDiskIsNotMissingFromItsFolder() {
        QVERIFY(f_.library->setEpisodeFile(kDandadan, 2, f_.root->filePath(u"gone.mp4"_s), 5));
        stop();
        disk_->unplug(u"an empty mount point"_s);
        start();
        QTRY_COMPARE(app_->backup.missingEpisodes(), 1);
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

        // Whoever makes the folder there and chooses it has said it.
        QVERIFY(QDir().mkpath(f_.downloadsDir));
        app_->settings.setDownloadDirectory(app_->settings.downloadDirectory());
        QTRY_COMPARE_WITH_TIMEOUT(volumes(), (QStringList{u"disk"_s, u"system"_s}),
                                  kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(isThere(kBebop, 3), kDownloadTestTimeout);
    }

    // Whatever the person, the disk and JDownloader do, and in whatever order: nothing is written
    // on what has the place of the disk nor taken from it, nothing of the disk is lost, the queue
    // runs when the person says so, no episode is in it twice, and in the end everything arrives.
    void inWhateverOrder_data() {
        QTest::addColumn<uint>("seed");
        const uint seeds = std::max(4, qEnvironmentVariableIntValue("ANIMEHUB_WALKS"));
        for (uint seed = 1; seed <= seeds; ++seed) {
            QTest::addRow("%u", seed) << seed;
        }
    }
    void inWhateverOrder() {
        QFETCH(const uint, seed);
        QRandomGenerator dice(seed);
        const auto any = [&dice](qsizetype count) { return dice.bounded(int(count)); };
        auto& jd = f_.jds.emplace_back();
        jd.install(*f_.server);
        f_.downloadEngine = downloads::DownloadEngine::JDownloaderLocal;
        QVERIFY(f_.enqueueMany(kBebop, {3}));
        f_.downloadEngine = downloads::DownloadEngine::Native;
        const auto handed = [this] { return f_.taskFor(kBebop, 3); };
        const auto staging = handed()->engineDestination;
        QSet<Episode> asked{{kFrieren, 1}, {kFrieren, 2}, {kBebop, 1}, {kBebop, 2}, {kDandadan, 1}};
        bool runs = f_.manager->queueRunning();
        bool asleep = false;
        const auto wake = qScopeGuard([&] {
            if (asleep) {
                disk_->answer();
            }
        });
        std::optional<QStringList> decoys; // what is on another disk, or in the empty mount point
        QStringList kept = filesNow();
        QStringList done;
        const auto now = [&] {
            auto files = filesNow();
            files.removeIf([&](const QString& file) { return util::isInside(file, staging); });
            return files;
        };
        const auto told = [&] { return done.join(u", "_s); };
        for (int step = 0; step < 60; ++step) {
            const auto slug = QStringList{kBebop, kDandadan}.at(any(2));
            const double number = 1 + any(4);
            const auto task = f_.taskFor(slug, number);
            switch (any(12)) {
            case 0:
            case 1:
                if (asleep) {
                    QCOMPARE(disk_->answer(), 0);
                    asleep = false;
                    done.append(u"wake"_s);
                    idle();
                }
                if (!decoys) {
                    // Both are folders of one disk here: what is being written would follow.
                    idle();
                    kept = now();
                    const auto instead =
                        QStringList{u"another disk"_s, u"an empty mount point"_s, u"nothing"_s}.at(
                            any(3));
                    disk_->unplug(instead);
                    if (instead == u"another disk") {
                        for (const auto& file : std::as_const(kept)) {
                            FakeTransferEngine::writeBytes(file, "another video");
                        }
                    }
                    decoys = now();
                    done.append(instead);
                } else {
                    disk_->plug();
                    decoys.reset();
                    done.append(u"plug"_s);
                    for (const auto& file : std::as_const(kept)) {
                        QVERIFY2(QFile::exists(file), qPrintable(told()));
                    }
                }
                break;
            case 2:
            case 3:
                if (slug != kBebop || number != 3) {
                    done.append(u"download %1 %2"_s.arg(slug).arg(number));
                    app_->pages[slug]->download(number);
                    if (f_.taskFor(slug, number)) {
                        asked.insert({slug, number});
                    }
                }
                break;
            case 4:
                runs = !runs;
                f_.manager->setQueueRunning(runs);
                done.append(runs ? u"run"_s : u"stop"_s);
                break;
            case 5:
                if (task) {
                    done.append(u"pause %1 %2"_s.arg(slug).arg(number));
                    f_.manager->pause(task->id);
                }
                break;
            case 6:
                if (task) {
                    done.append(u"resume %1 %2"_s.arg(slug).arg(number));
                    f_.manager->resume(task->id);
                }
                break;
            case 7:
                if (task && any(2) == 0) {
                    done.append(u"first %1 %2"_s.arg(slug).arg(number));
                    f_.manager->forceTask(task->id);
                }
                break;
            case 8:
                done.append(u"restart"_s);
                restartApp();
                f_.manager->setQueueRunning(runs); // as the settings say
                break;
            case 9:
                if (jd.moved && !jd.finished) {
                    done.append(u"JDownloader ends"_s);
                    FakeTransferEngine::writeBytes(staging + u"/a.mp4"_s, "12345678");
                    jd.finished = true;
                }
                break;
            case 10:
            case 11:
                if (!asleep) {
                    idle();
                    disk_->hang();
                    asleep = true;
                    done.append(u"sleep"_s);
                } else {
                    QCOMPARE(disk_->answer(), 0);
                    asleep = false;
                    done.append(u"wake"_s);
                }
                break;
            }
            QTest::qWait(any(3) * 15);
            QCOMPARE(f_.manager->queueRunning(), runs);
            if (decoys && now() != *decoys) {
                QFAIL(qPrintable(done.join(u", "_s) + u"\nis: "_s + now().join(u", "_s) +
                                 u"\nwas: "_s + decoys->join(u", "_s)));
            }
            QSet<Episode> listed;
            for (const auto& each : f_.manager->tasks()) {
                if (each.state != TaskState::Cancelled) {
                    QVERIFY2(!listed.contains({each.slug, each.number}), qPrintable(told()));
                    listed.insert({each.slug, each.number});
                }
            }
            QVERIFY2(refused().isEmpty(), qPrintable(told()));
        }
        if (asleep) {
            QCOMPARE(disk_->answer(), 0);
            asleep = false;
        }
        if (decoys) {
            disk_->plug();
        }
        f_.manager->setQueueRunning(true);
        jd.finished = jd.moved;
        idle();
        for (const auto& each : f_.manager->tasks()) {
            f_.manager->resume(each.id);
            if (each.slug != kBebop || each.number != 3) {
                asked.insert({each.slug, each.number});
            }
        }
        const Episode by_jdownloader{kBebop, 3};
        for (const auto& [slug, number] : std::as_const(asked)) {
            const auto how = [&] {
                const auto task = f_.taskFor(slug, number);
                done.append(!task ? u"no task"_s
                                  : u"%1 %2 is %3 for %4: %5"_s.arg(slug)
                                        .arg(number)
                                        .arg(int(task->state))
                                        .arg(int(task->issue))
                                        .arg(task->issueDetail));
                return told();
            };
            QTRY_VERIFY2_WITH_TIMEOUT(isThere(slug, number), qPrintable(how()),
                                      kDownloadTestTimeout);
        }
        // What it left on what had the place of the disk is not the library's.
        jd.finished = jd.moved;
        QTRY_VERIFY2_WITH_TIMEOUT(isThere(by_jdownloader.first, by_jdownloader.second) ||
                                      !jd.finished || handed()->state == TaskState::Failed,
                                  qPrintable(told()), kDownloadTestTimeout);
    }

    // Seam (queue-away x jd-offline-cancel): pending JD cancel cleanup and legacy startup staging
    // cleanup route through DiskRequests off the UI thread and fail closed on a replaced disk.
    void pendingJdCancelAndLegacyStagingDropWaitOffThreadAndRespectReplacedDisk() {
        using downloads::DownloadEngine;
        using downloads::TaskState;

        // 1) finishPendingJdCancel on a sleeping disk waits via DiskRequests, then cleans on wake.
        auto jd_server = std::make_unique<HttpTestServer>();
        QVERIFY(jd_server->listen());
        const auto port = static_cast<quint16>(jd_server->url().port());
        auto& jd = f_.jds.emplace_back();
        jd.install(*jd_server);
        f_.downloadEngine = DownloadEngine::JDownloaderLocal;
        f_.jdEndpoint = jd_server->url();
        app_->pages[kBebop]->download(3);
        QTRY_VERIFY_WITH_TIMEOUT(jd.moved && f_.taskFor(kBebop, 3) &&
                                     f_.taskFor(kBebop, 3)->state == TaskState::Downloading &&
                                     !f_.taskFor(kBebop, 3)->engineLinkIds.isEmpty(),
                                 kDownloadTestTimeout);
        const auto id = f_.taskFor(kBebop, 3)->id;
        const auto staging = f_.taskOf(id)->engineDestination;
        QVERIFY(QFileInfo::exists(staging));

        // Windows TCP connect() to a closed loopback port retries SYN for ~2-15 s under CI load.
        jd_server.reset();
        f_.manager->cancel(id);
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 1, 2 * kDownloadTestTimeout);
        QVERIFY(QFileInfo::exists(staging));

        idle();
        disk_->hang();
        const auto wake_guard = qScopeGuard([this] { disk_->answer(); });
        (void)disk_->takeWindowCalls();
        jd_server = std::make_unique<HttpTestServer>();
        jd.install(*jd_server);
        QVERIFY(jd_server->listen(port));
        f_.manager->retryPendingJdCancels();
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        QTRY_VERIFY_WITH_TIMEOUT(disk_->waiting() > 0, kDownloadTestTimeout);
        QVERIFY(QFileInfo::exists(staging)); // never touched synchronously while disk sleeps
        QCOMPARE(disk_->takeWindowCalls(), 0);
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(staging), kDownloadTestTimeout);

        // 2) finishPendingJdCancel on a replaced disk never deletes the replacement disk's folder.
        const auto decoy_staging =
            QFileInfo(pathOf(kBebop, 1)).absolutePath() + u"/.jd-replaced-staging-test"_s;
        downloads::PendingJdCancel pending;
        pending.engine = DownloadEngine::JDownloaderLocal;
        pending.engineEndpoint = jd_server->url().toString();
        pending.engineJobId = 9001;
        pending.engineDestination = decoy_staging;
        pending.createdAt = QDateTime::currentDateTimeUtc();
        stop();
        QVERIFY(f_.repository->write({.addPendingJdCancels = {pending}}));
        disk_->unplug(u"another disk"_s);
        QVERIFY(QDir().mkpath(decoy_staging));
        FakeTransferEngine::writeBytes(decoy_staging + u"/keep.txt"_s, "other");
        start();
        QTRY_COMPARE_WITH_TIMEOUT(f_.manager->pendingJdCancelCount(), 0, kDownloadTestTimeout);
        idle();
        QVERIFY(QFileInfo::exists(decoy_staging + u"/keep.txt"_s));
        disk_->plug();

        // 3) Startup legacy self-heal (Failed + beingCancelled + engineJobId <= 0) routes through
        // DiskRequests after disks_.start() and waits off-thread when the disk sleeps.
        const auto legacy_staging =
            QFileInfo(pathOf(kBebop, 1)).absolutePath() + u"/.jd-legacy-staging-test"_s;
        QVERIFY(QDir().mkpath(legacy_staging));
        auto legacy = f_.repository->create(kBebop, 3, titleOf(kBebop), api::Audio::Sub,
                                            downloads::TaskOrigin::Manual,
                                            f_.episodePath(kBebop, 3) + u".mp4"_s);
        QVERIFY(legacy);
        legacy->state = TaskState::Failed;
        legacy->engine = DownloadEngine::JDownloaderLocal;
        legacy->engineEndpoint = jd_server->url().toString();
        legacy->engineJobId = 0;
        legacy->engineSubmission = u"legacy-sub"_s;
        legacy->enginePhase = u"cancelling"_s;
        legacy->engineDestination = legacy_staging;
        stop();
        QVERIFY(f_.repository->save(*legacy));
        disk_->hang();
        (void)disk_->takeWindowCalls();
        start();
        QTRY_VERIFY_WITH_TIMEOUT(disk_->waiting() > 0, kDownloadTestTimeout);
        QVERIFY(QFileInfo::exists(legacy_staging));
        QCOMPARE(disk_->takeWindowCalls(), 0);
        QCOMPARE(disk_->answer(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(legacy_staging), kDownloadTestTimeout);
    }

private:
    // As the page of an anime offers it.
    void useTheOther() {
        QTRY_COMPARE_WITH_TIMEOUT(app_->standing(kBebop, 1), kOther + u'.', kDownloadTestTimeout);
        app_->pages[kBebop]->useDisk();
    }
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
                                 u"LIKE 'mount/%' OR name LIKE 'video/%'"_s));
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
    // Nothing in the queue nor waiting for a disk.
    void quiet() {
        QTRY_VERIFY_WITH_TIMEOUT(inLine().isEmpty(), kDownloadTestTimeout);
        idle();
    }
    static void idle() {
        for (int turn = 0; turn < 3; ++turn) {
            QTRY_COMPARE(util::pool().activeThreadCount(), 0);
            QCoreApplication::processEvents();
        }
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

    [[nodiscard]] static QStringList videosIn(const QString& folder) {
        QStringList names;
        QDirIterator it(folder, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            names.append(it.next());
        }
        names.sort();
        return names;
    }
    // Those in the place of the disk.
    [[nodiscard]] QStringList filesNow() const {
        return videosIn(disk_->place());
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
