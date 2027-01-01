#include "app/display.h"
#include "app/storage_view.h"

#include "library_dump.h"
#include "library_test_support.h"
#include "patient.h"
#include "util/file_names.h"

#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTest>

#include <atomic>

using namespace animehub;
using app::StorageView;
using testing::LibraryFixture;

namespace {

const auto kA = QStringLiteral("a");
const auto kB = QStringLiteral("b");
constexpr qint64 kGigabyte = 1'000'000'000;

struct Page {
    LibraryFixture fixture;
    std::unique_ptr<app::LibraryModel> model;
    std::unique_ptr<StorageView> view;

    void show(StorageView::ReadDisk disk = [](const QString&) {
        return StorageView::Disk{.free = 25 * kGigabyte, .total = 100 * kGigabyte};
    }) {
        model =
            std::make_unique<app::LibraryModel>(*fixture.service, *fixture.manager, *fixture.api);
        view = std::make_unique<StorageView>(
            *fixture.service, *model, *fixture.manager, [this] { return fixture.downloads; },
            nullptr, std::move(disk));
        view->setActive(true);
    }
    [[nodiscard]] QStringList order() const {
        QStringList slugs;
        for (int row = 0; row < view->rowCount(); ++row) {
            slugs.append(view->data(view->index(row), StorageView::SlugRole).toString());
        }
        return slugs;
    }
    [[nodiscard]] QVariant at(int row, int role) const {
        return view->data(view->index(row), role);
    }
};

} // namespace

class StorageViewTest : public QObject {
    Q_OBJECT
private slots:
    void saysWhatEachAnimeTakes() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Zeta"), 3, 2));
        QVERIFY(fixture.add(kB, QStringLiteral("Alfa"), 1, 1));
        fixture.keep(kA, 1, {}, 1000);
        fixture.keep(kA, 3, {}, 5000);
        fixture.keep(kB, 1, {}, 4000);
        page.show();
        QCOMPARE(page.order(), (QStringList{kA, kB})); // the largest first
        QCOMPARE(page.at(0, StorageView::SizeTextRole).toString(), app::display::bytes(6000));
        QCOMPARE(page.at(0, StorageView::EpisodesTextRole).toString(),
                 QStringLiteral("2 episodios · 1 visto"));
        QCOMPARE(page.at(0, StorageView::RecoverableCountRole).toInt(), 1);
        QCOMPARE(page.at(0, StorageView::ShareRole).toDouble(), 1.0);
        QCOMPARE(page.at(0, StorageView::RecoverableShareRole).toDouble(), 1000.0 / 6000.0);
        QCOMPARE(page.at(1, StorageView::ShareRole).toDouble(), 4000.0 / 6000.0);
        QCOMPARE(page.view->totalText(), app::display::bytes(10'000));
        QCOMPARE(page.view->episodesText(), QStringLiteral("3 episodios en disco"));
        QCOMPARE(page.view->recoverableText(), app::display::bytes(5000));
        page.view->setSort(StorageView::Sort::Recoverable);
        QCOMPARE(page.order(), (QStringList{kB, kA}));
        page.view->setSort(StorageView::Sort::Title);
        QCOMPARE(page.order(), (QStringList{kB, kA}));
        page.view->setSort(StorageView::Sort::LastWatched);
        QCOMPARE(page.order().size(), 2);
        QTRY_VERIFY(!page.view->diskText().isEmpty());
        QCOMPARE(page.view->diskText(), app::display::bytes(25 * kGigabyte) +
                                            QStringLiteral(" libres de ") +
                                            app::display::bytes(100 * kGigabyte));
        QCOMPARE_LT(std::abs(page.view->diskOtherShare() + page.view->diskShare() - 0.75), 1e-9);
        QCOMPARE(page.view->diskOwnText(), app::display::bytes(10'000));
        QCOMPARE(page.view->diskOtherText(), app::display::bytes((75 * kGigabyte) - 10'000));
        QCOMPARE(page.view->elsewhereText(), QString());
        QVERIFY(!page.view->diskGone());
    }

    // The bar is of one disk: what is on another one is in the total and not in the bar.
    void tellsDisksApart() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 0));
        fixture.keep(kA, 1, {}, 6'000'000);
        fixture.keep(kA, 2, fixture.root.filePath(QStringLiteral("Other")), 4'000'000);
        page.show([&fixture](const QString& folder) {
            return StorageView::Disk{.free = 50'000'000,
                                     .total = 100'000'000,
                                     .root = util::isInside(folder, fixture.downloads)
                                                 ? fixture.downloads
                                                 : fixture.root.path()};
        });
        QTRY_VERIFY(!page.view->diskText().isEmpty());
        QCOMPARE(page.view->totalText(), app::display::bytes(10'000'000));
        QCOMPARE(page.view->diskOwnText(), app::display::bytes(6'000'000));
        QCOMPARE(page.view->diskOtherText(), app::display::bytes(44'000'000));
        QCOMPARE(page.view->elsewhereText(), QStringLiteral("4,0 MB en otros discos"));
        QCOMPARE(page.view->diskShare(), 0.06);
    }

    // A disk that hangs from a folder of the one of the downloads, as Linux mounts them and Windows
    // can: under it by name, and another one. Asked once for each folder.
    void tellsADiskInsideAnotherApart() {
        Page page;
        auto& fixture = page.fixture;
        const auto mounted = QDir(fixture.downloads).filePath(QStringLiteral("mounted"));
        const auto beside = QDir(fixture.downloads).filePath(QStringLiteral("mounted too"));
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 4, 0));
        fixture.keep(kA, 1, {}, 6'000'000);
        fixture.keep(kA, 2, mounted, 3'000'000);
        fixture.keep(kA, 3, mounted, 1'000'000);
        fixture.keep(kA, 4, beside, 2'000'000);
        std::atomic_int asked = 0;
        page.show([&](const QString& folder) {
            ++asked;
            return StorageView::Disk{.free = 50'000'000,
                                     .total = 100'000'000,
                                     .root = util::isInside(folder, mounted) ? mounted
                                                                             : fixture.root.path()};
        });
        QTRY_VERIFY(!page.view->diskText().isEmpty());
        QCOMPARE(page.view->diskOwnText(), app::display::bytes(8'000'000));
        QCOMPARE(page.view->elsewhereText(), QStringLiteral("4,0 MB en otros discos"));
        QCOMPARE(page.view->diskShare(), 0.08);
        QCOMPARE(asked, 1 + 3); // the downloads, and the three folders of the files
    }

    // One that was missing left the library, and is back: it counts at once, without waiting for
    // the disk to be read again.
    void whatComesBackCountsAtOnce() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        page.show();
        const auto again = [&page] {
            page.view->setActive(false);
            page.view->setActive(true);
            return page.view->episodesText();
        };
        QVERIFY(QFile::remove(path));
        page.view->readDisk();
        QTRY_COMPARE(page.view->episodesText(), QStringLiteral("0 episodios en disco"));
        QVERIFY(fixture.repo->removeEpisodeFile(kA, 1, path));
        QCOMPARE(again(), QStringLiteral("0 episodios en disco"));
        QCOMPARE(fixture.keep(kA, 1), path);
        QCOMPARE(again(), QStringLiteral("1 episodio en disco"));
    }

    // The disk was taken out: no figures of another one, and nothing moves.
    void saysThatTheDiskIsGone() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        fixture.keep(kA, 1);
        QVERIFY(QDir().rename(fixture.downloads, fixture.downloads + u'x'));
        page.show();
        QTRY_VERIFY(page.view->diskGone());
        QVERIFY(page.view->diskText().isEmpty() && page.view->diskOwnText().isEmpty());
        QCOMPARE(page.view->diskShare() + page.view->diskOtherShare(), 0.0);
        QSignalSpy said(page.view.get(), &StorageView::message);
        page.view->clean({kA});
        page.view->confirm();
        QVERIFY(said.wait());
        QCOMPARE(said.first().first().toString(),
                 QStringLiteral("No se movió nada a la Papelera: los archivos no están en su "
                                "carpeta."));
        QVERIFY(QDir().rename(fixture.downloads + u'x', fixture.downloads));
        page.view->readDisk();
        QTRY_VERIFY(!page.view->diskGone());
        QVERIFY(!page.view->diskText().isEmpty());
    }

    // The folder was changed while the disk of the old one had yet to answer: what it says then is
    // of no use.
    void theDiskOfTheOldFolderAnswersLate() {
        Page page;
        auto& fixture = page.fixture;
        const auto before = fixture.downloads;
        const auto now = fixture.root.filePath(QStringLiteral("now"));
        QVERIFY(QDir().mkpath(before) && QDir().mkpath(now));
        QSemaphore answers;
        std::atomic_int asked = 0;
        std::atomic_int answered = 0;
        const auto let_go = qScopeGuard([&] { answers.release(); });
        page.show([&](const QString& folder) {
            const bool old = util::isInside(folder, before);
            if (old) {
                ++asked;
                answers.acquire();
            }
            ++answered;
            return StorageView::Disk{.free = (old ? 1 : 2) * kGigabyte, .total = 100 * kGigabyte};
        });
        QTRY_COMPARE(asked, 1);
        fixture.downloads = now;
        page.view->readDisk();
        QTRY_VERIFY(!page.view->diskText().isEmpty());
        const auto text = page.view->diskText();
        answers.release();
        QTRY_COMPARE(answered, 2);
        QTest::qWait(50);
        QCOMPARE(page.view->diskText(), text);
    }

    // A work on another disk of its own, replaced: that says nothing of the disk of the downloads.
    void theDiskOfAWorkIsNotThatOfTheDownloads() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto file = fixture.keep(kA, 1);
        fixture.service->setWhereabouts({.asker = [file] {
            return [file](const QString& path) {
                return path == file ? library::FileState::Replaced : library::FileState::Here;
            };
        }});
        page.show();
        QTRY_VERIFY(!page.view->diskText().isEmpty());
        QVERIFY(!page.view->diskGone());
    }

    // Deleted or moved by hand: only what is on the disk counts, until it is back.
    void countsWhatIsThere() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        QVERIFY(fixture.add(kB, QStringLiteral("Bnime"), 1, 1));
        const auto a1 = fixture.keep(kA, 1, {}, 1000);
        fixture.keep(kA, 2, {}, 2000);
        const auto b1 = fixture.keep(kB, 1, {}, 4000);
        QVERIFY(QFile::rename(a1, a1 + u'x') && QFile::rename(b1, b1 + u'x'));
        page.show();
        QTRY_COMPARE(page.order(), QStringList{kA});
        QCOMPARE(page.view->totalText(), app::display::bytes(2000));
        QCOMPARE(page.view->episodesText(), QStringLiteral("1 episodio en disco"));
        QCOMPARE(page.view->recoverableCount(), 1);
        QTRY_COMPARE(page.view->diskOwnText(), app::display::bytes(2000));
        page.view->cleanAll();
        QCOMPARE(page.view->pending().value(QStringLiteral("items")).toList().size(), 1);
        page.view->dismiss();
        QVERIFY(QFile::rename(a1 + u'x', a1) && QFile::rename(b1 + u'x', b1));
        page.view->readDisk();
        QTRY_COMPARE(page.order(), (QStringList{kB, kA}));
        QTRY_COMPARE(page.view->totalText(), app::display::bytes(7000)); // read again
    }

    // Two copies of an episode are one episode that takes what both do, here, in the question, in
    // the bin and back.
    void countsAnEpisodeOfTwoCopiesOnce() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 1));
        const auto other = fixture.root.filePath(QStringLiteral("Other"));
        const QStringList copies{
            fixture.keep(kA, 1, {}, 1000),
            fixture.keep(kA, 1, QDir(fixture.downloads).filePath(QStringLiteral("again")), 2000)};
        fixture.keep(kA, 1, other, 4000);
        fixture.keep(kA, 1, other + QStringLiteral(" too"), 8000);
        fixture.keep(kA, 2, {}, 16'000);
        page.show();
        QCOMPARE(page.view->episodesText(), QStringLiteral("2 episodios en disco"));
        QCOMPARE(page.view->totalText(), app::display::bytes(31'000));
        QCOMPARE(page.at(0, StorageView::EpisodesTextRole).toString(),
                 QStringLiteral("2 episodios · 1 visto"));
        QCOMPARE(page.at(0, StorageView::SizeTextRole).toString(), app::display::bytes(31'000));
        QCOMPARE(page.at(0, StorageView::RecoverableCountRole).toInt(), 1);
        QCOMPARE(page.view->recoverableCount(), 1);
        QCOMPARE(page.view->recoverableText(), app::display::bytes(3000));
        const auto stay = QStringLiteral("Se quedan en disco: 1 fuera de la carpeta de descargas.");
        QCOMPARE(page.view->keptText(), stay);

        page.view->cleanAll();
        const auto pending = page.view->pending();
        QCOMPARE(pending.value(QStringLiteral("question")).toString(),
                 QStringLiteral("¿Mover a la Papelera el episodio visto de Anime?"));
        QVERIFY(pending.value(QStringLiteral("detail"))
                    .toString()
                    .startsWith(QStringLiteral("Ocupa ") + app::display::bytes(3000)));
        QCOMPARE(pending.value(QStringLiteral("kept")).toString(), stay);
        QCOMPARE(pending.value(QStringLiteral("items"))
                     .toList()
                     .first()
                     .toMap()
                     .value(QStringLiteral("detail"))
                     .toString(),
                 QStringLiteral("1 episodio · ") + app::display::bytes(3000));
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        const auto before = testing::everythingIn(*fixture.db);
        page.view->confirm();
        QVERIFY(undoable.wait());
        QCOMPARE(undoable.first().first().toString(),
                 QStringLiteral("1 episodio en la Papelera · ") + app::display::bytes(3000));
        QVERIFY(!QFile::exists(copies[0]) && !QFile::exists(copies[1]));
        QCOMPARE(page.view->episodesText(), QStringLiteral("2 episodios en disco"));

        QSignalSpy said(page.view.get(), &StorageView::message);
        page.view->undo();
        QVERIFY(said.wait());
        QCOMPARE(said.first().first().toString(), QStringLiteral("1 episodio recuperado"));
        QVERIFY(QFile::exists(copies[0]) && QFile::exists(copies[1]));
        QCOMPARE(page.view->totalText(), app::display::bytes(31'000));
        COMPARE_LIBRARY(testing::everythingIn(*fixture.db), before);
    }

    // Undone while its disk sleeps, a cleaning comes back whatever is cleaned meanwhile, and that
    // one stays: also when it is still under way.
    void anUndoIsOfItsOwnCleaning_data() {
        QTest::addColumn<bool>("ended");
        QTest::newRow("the other one has ended") << true;
        QTest::newRow("the other one goes on") << false;
    }
    void anUndoIsOfItsOwnCleaning() {
        QFETCH(const bool, ended);
        testing::SleepingDisk disk;
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        QVERIFY(fixture.add(kB, QStringLiteral("Otro"), 1, 1));
        const auto first = fixture.keep(kA, 1, {}, 1000);
        const auto second = fixture.keep(kB, 1, {}, 2000);
        fixture.service->setWhereabouts(disk.whereabouts());
        page.show();
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        page.view->clean({kA});
        page.view->confirm();
        QVERIFY(undoable.wait());
        disk.sleep();
        page.view->undo();
        QCOMPARE(page.view->undoText(), QString());
        page.view->clean({kB});
        page.view->confirm();
        QVERIFY(page.view->busy());
        if (ended) {
            QVERIFY(undoable.wait());
        }
        disk.wake();
        QTRY_VERIFY(QFile::exists(first) && !page.view->busy());
        QTRY_COMPARE(undoable.size(), 2);
        QVERIFY(!QFile::exists(second));
        QCOMPARE(page.view->undoText(), undoable.last().first().toString());
        page.view->undo();
        QTRY_VERIFY(QFile::exists(second) && !page.view->busy());
    }

    // Stopped, going or coming back: what moved stays moved, and the rest is still to be undone.
    void stopsHalfway() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 4, 4));
        QStringList files;
        for (int number = 1; number <= 4; ++number) {
            files.append(fixture.keep(kA, number, {}, 2000));
        }
        const auto there = [&files] {
            return std::ranges::count_if(files,
                                         [](const auto& file) { return QFile::exists(file); });
        };
        page.show();
        page.view->clean({kA});
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        const auto before = testing::everythingIn(*fixture.db);
        page.view->confirm();
        QCOMPARE(page.view->activityText(), QStringLiteral("Moviendo a la Papelera…"));
        QCOMPARE(page.view->progress(), 0.0);
        const auto half = QObject::connect(page.view.get(), &StorageView::busyChanged, [&page] {
            if (page.view->busyText() == QStringLiteral("2 de 4")) {
                page.view->stop();
            }
        });
        QVERIFY(undoable.wait());
        QCOMPARE(there(), 2);
        QVERIFY(
            undoable.first().first().toString().startsWith(QStringLiteral("2 episodios en la")));
        QCOMPARE(page.view->activityText(), QString());
        QObject::disconnect(half);

        QObject::connect(page.view.get(), &StorageView::busyChanged, [&page] {
            if (page.view->busyText() == QStringLiteral("1 de 2")) {
                page.view->stop();
            }
        });
        QSignalSpy said(page.view.get(), &StorageView::message);
        page.view->undo();
        QCOMPARE(page.view->activityText(), QStringLiteral("Recuperando de la Papelera…"));
        QVERIFY(said.wait());
        QCOMPARE(said.first().first().toString(), QStringLiteral("1 episodio recuperado"));
        QCOMPARE(there(), 3);
        QCOMPARE(page.view->undoText(),
                 QStringLiteral("1 episodio en la Papelera · ") + app::display::bytes(2000));
        page.view->undo();
        QVERIFY(said.wait());
        QCOMPARE(there(), 4);
        QCOMPARE(page.view->undoText(), QString());
        COMPARE_LIBRARY(testing::everythingIn(*fixture.db), before);
    }

    // Asks with what goes and what stays, moves exactly that, and undoes it.
    void cleansAfterSayingWhat() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 3, 2));
        QVERIFY(fixture.add(kB, QStringLiteral("Bnime"), 2, 2));
        const auto a1 = fixture.keep(kA, 1);
        const auto a3 = fixture.keep(kA, 3);
        const auto b1 = fixture.keep(kB, 1);
        const auto b2 = fixture.keep(kB, 2, fixture.root.filePath(QStringLiteral("Other")));
        page.show();
        page.view->clean({kA});
        QCOMPARE(page.view->pending().value(QStringLiteral("question")).toString(),
                 QStringLiteral("¿Mover a la Papelera el episodio visto de Anime?"));
        QCOMPARE(page.view->pending().value(QStringLiteral("kept")).toString(), QString());
        QCOMPARE(page.view->keptText(),
                 QStringLiteral("Se quedan en disco: 1 fuera de la carpeta de descargas."));
        page.view->dismiss();
        QVERIFY(page.view->pending().isEmpty());
        page.view->confirm(); // nothing was asked: nothing goes
        QVERIFY(!page.view->busy() && QFile::exists(a1));

        page.view->cleanAll();
        const auto pending = page.view->pending();
        QCOMPARE(pending.value(QStringLiteral("question")).toString(),
                 QStringLiteral("¿Mover a la Papelera los 2 episodios vistos de 2 animes?"));
        QVERIFY(pending.value(QStringLiteral("detail"))
                    .toString()
                    .contains(QStringLiteral("al vaciar la Papelera")));
        QCOMPARE(pending.value(QStringLiteral("kept")).toString(),
                 QStringLiteral("Se quedan en disco: 1 fuera de la carpeta de descargas."));
        QCOMPARE(pending.value(QStringLiteral("items")).toList().size(), 2);
        // Watched while the question was open: not said, so not moved.
        QVERIFY(fixture.repo->setWatchState(kA, 3, library::WatchState::Watched));
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        page.view->confirm();
        QVERIFY(page.view->busy());
        QVERIFY(undoable.wait());
        QVERIFY(!page.view->busy());
        QVERIFY(undoable.first().first().toString().startsWith(
            QStringLiteral("2 episodios en la Papelera · ")));
        QVERIFY(!QFile::exists(a1) && !QFile::exists(b1));
        QVERIFY(QFile::exists(a3) && QFile::exists(b2));

        QSignalSpy said(page.view.get(), &StorageView::message);
        page.view->undo();
        QVERIFY(said.wait());
        QCOMPARE(said.first().first().toString(), QStringLiteral("2 episodios recuperados"));
        QVERIFY(QFile::exists(a1) && QFile::exists(b1));
        page.view->undo(); // once
        QVERIFY(!page.view->busy());
    }

    // Undoing a cleanup whose video is already back in the library says nothing.
    void undoAlreadyBackSaysNothing() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto a1 = fixture.keep(kA, 1);
        page.show();
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        page.view->cleanAll();
        page.view->confirm();
        QVERIFY(undoable.wait());
        QVERIFY(!QFile::exists(a1));

        // Put the video back on disk and in the library before undoing.
        fixture.keep(kA, 1);
        QSignalSpy said(page.view.get(), &StorageView::message);
        page.view->undo();
        QTRY_VERIFY(!page.view->busy());
        QTest::qWait(50);
        QCOMPARE(said.size(), 0);
        QVERIFY(QFile::exists(a1));
    }

    // When some files stayed on disk, the toast says so, while the stored undo summary keeps only
    // what went to the bin (so a waiting-undo notice never nests a kept-files clause).
    void undoSummaryOmitsKeptClause() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        const auto a1 = fixture.keep(kA, 1);
        const auto a2 = fixture.keep(kA, 2);
        fixture.open_files = {a2};
        page.show();
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        page.view->cleanAll();
        page.view->confirm();
        QVERIFY(undoable.wait());
        QVERIFY(!QFile::exists(a1));
        QVERIFY(QFile::exists(a2));
        const auto toast = undoable.first().first().toString();
        QVERIFY(toast.contains(QStringLiteral("Se quedan en disco")));
        QVERIFY(!page.view->undoText().contains(QStringLiteral("Se quedan")));
        QVERIFY(!page.view->undoText().contains(u':'));
        QCOMPARE(page.view->undoText(),
                 QStringLiteral("1 episodio en la Papelera · ") + app::display::bytes(1000));
    }

    // Each cleanup keeps its undo, the last one first; and why the bin did not take a file is said.
    void undoesEachCleanup() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        QVERIFY(fixture.add(kB, QStringLiteral("Bnime"), 2, 2));
        const auto a1 = fixture.keep(kA, 1);
        const auto b1 = fixture.keep(kB, 1);
        page.show();
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        QSignalSpy said(page.view.get(), &StorageView::message);
        const auto before = testing::everythingIn(*fixture.db);
        for (const auto& slug : {kA, kB}) {
            page.view->clean({slug});
            page.view->confirm();
            QVERIFY(undoable.wait());
            QCOMPARE(page.view->undoText(), undoable.last().first().toString());
        }
        fixture.keep(kB, 2);
        // And something else since, that stays as it is.
        QVERIFY(fixture.repo->setFlag(kA, library::Flag::Favorite, true));
        QVERIFY(fixture.repo->setWatchState(kB, 1, library::WatchState::Unwatched));
        const auto since = testing::everythingIn(*fixture.db);
        fixture.bin_answer = std::unexpected(platform::TrashProblem::TooBig);
        page.view->clean({kB});
        page.view->confirm();
        QVERIFY(said.wait());
        QCOMPARE(said.takeFirst().first().toString(),
                 QStringLiteral("No se movió nada a la Papelera: 1 no cabe en la Papelera."));

        page.view->undo();
        QVERIFY(said.wait());
        QVERIFY(QFile::exists(b1) && !QFile::exists(a1));
        page.view->undo();
        QVERIFY(said.wait());
        QVERIFY(QFile::exists(a1));
        QCOMPARE(page.view->undoText(), QString());
        auto all = since;
        for (const auto& row : before) {
            if (row.startsWith(u"media_file ") || row.startsWith(u"episode_file ")) {
                all.append(row);
            }
        }
        const auto none = QStringLiteral("file_path=null file_size=null source_episode_id=");
        for (const auto& [id, path] :
             {std::pair(QStringLiteral("a1"), a1), {QStringLiteral("b1"), b1}}) {
            all.replaceInStrings(
                none + id,
                QStringLiteral("file_path=%1 file_size=1000 source_episode_id=%2").arg(path, id));
        }
        auto now = testing::everythingIn(*fixture.db);
        now.sort();
        all.sort();
        COMPARE_LIBRARY(now, all);
    }

    void cleansOnlyTheChosenOnes() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        QVERIFY(fixture.add(kB, QStringLiteral("Bnime"), 1, 1));
        const auto a1 = fixture.keep(kA, 1);
        const auto b1 = fixture.keep(kB, 1);
        page.show();
        page.view->select(kB, true);
        QCOMPARE(page.view->selectedCount(), 1);
        QCOMPARE(page.view->selectedRecoverable(), 1);
        page.view->cleanSelected();
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        page.view->confirm();
        QVERIFY(undoable.wait());
        QVERIFY(QFile::exists(a1) && !QFile::exists(b1));
        QCOMPARE(page.view->selectedCount(), 0);
        QCOMPARE(page.order(), QStringList{kA});
    }

    // One with nothing watched cannot be chosen, nor by choosing all; and one chosen that has
    // nothing left to move is chosen no more.
    void onlyWhatHasSomethingToMoveCanBeChosen() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        QVERIFY(fixture.add(kB, QStringLiteral("Bnime"), 1, 0));
        fixture.keep(kA, 1);
        fixture.keep(kB, 1);
        page.show();
        QCOMPARE(page.view->rowCount(), 2);
        QCOMPARE(page.view->selectableCount(), 1);
        page.view->select(kB, true);
        QCOMPARE(page.view->selectedCount(), 0);
        page.view->selectAll(true);
        QCOMPARE(page.view->selectedCount(), 1);
        QVERIFY(!page.view->selectedText().isEmpty());

        QVERIFY(fixture.service->markUnwatched(kA, 1));
        QTRY_COMPARE(page.view->selectableCount(), 0);
        QCOMPARE(page.view->selectedCount(), 0);
        page.view->selectAll(true);
        QCOMPARE(page.view->selectedCount(), 0);
    }

    // Another folder for the downloads moves nothing: it says what stays in the one before.
    void saysWhatStaysInTheFolderBefore() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 5, 0));
        const auto before = fixture.downloads;
        const auto said = [&](const QString& what) {
            return what + QDir::toNativeSeparators(before);
        };
        page.show();
        QCOMPARE(page.view->leftIn(before), QString());
        fixture.keep(kA, 1);
        QCOMPARE(page.view->leftIn(before), said(QStringLiteral("1 episodio sigue en ")));
        fixture.keep(kA, 2);
        QVERIFY(fixture.manager->enqueue(kA, 3, QStringLiteral("Anime"),
                                         animehub::downloads::TaskOrigin::Manual));
        QCOMPARE(page.view->leftIn(before),
                 said(QStringLiteral("2 episodios y 1 descarga sin terminar siguen en ")));
        QCOMPARE(page.view->leftIn(before + QStringLiteral("/other")), QString());

        // With no episode in it yet, what is queued still counts.
        Page queued;
        QVERIFY(queued.fixture.add(kA, QStringLiteral("Anime"), 5, 0));
        QVERIFY(queued.fixture.manager->enqueue(kA, 1, QStringLiteral("Anime"),
                                                animehub::downloads::TaskOrigin::Manual));
        queued.show();
        const auto folder = queued.fixture.downloads;
        QCOMPARE(queued.view->leftIn(folder), QStringLiteral("1 descarga sin terminar sigue en ") +
                                                  QDir::toNativeSeparators(folder));
    }

    // What is free is said with the page of the disk closed too.
    void readsWhatIsFreeWithThePageClosed() {
        Page page;
        page.show();
        page.view->setActive(false);
        QTRY_VERIFY(!page.view->freeText().isEmpty());
        QSignalSpy told(page.view.get(), &StorageView::freeTextChanged);
        page.view->readDisk();
        QVERIFY(told.wait());
        QCOMPARE(page.view->freeText(),
                 app::display::bytes(25 * kGigabyte) + QStringLiteral(" libres"));
    }

    void saysWhyNothingCanGo() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 2));
        const auto path = fixture.keep(kA, 1);
        QVERIFY(fixture.repo->setEpisodeFile(kA, 2, path, 1000));
        page.show();
        QCOMPARE(page.view->recoverableCount(), 0);
        QSignalSpy said(page.view.get(), &StorageView::message);
        page.view->cleanAll();
        QVERIFY(page.view->pending().isEmpty());
        QCOMPARE(said.first().first().toString(),
                 QStringLiteral("Los episodios vistos se quedan en disco: 1 con varios episodios "
                                "en un archivo."));
    }

    // Another copy of one that is watched: only what is in the queue keeps the one there is.
    void whatWaitsForLaterCanGo() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 1, 1));
        const auto path = fixture.keep(kA, 1);
        fixture.manager->setQueueRunning(false);
        QVERIFY(fixture.manager->enqueue(kA, 1, QStringLiteral("Anime"),
                                         downloads::TaskOrigin::Manual));
        const auto id = fixture.manager->activeTaskFor(kA, 1)->id;
        page.show();
        QCOMPARE(page.view->recoverableCount(), 0);
        fixture.manager->moveToLater({id});
        QTRY_COMPARE(page.view->recoverableCount(), 1);
        fixture.manager->release({id});
        QTRY_COMPARE(page.view->recoverableCount(), 0);
        fixture.manager->moveToLater({id});
        QTRY_COMPARE(page.view->recoverableCount(), 1);
        page.view->cleanAll();
        QSignalSpy undoable(page.view.get(), &StorageView::undoable);
        page.view->confirm();
        QVERIFY(undoable.wait());
        QVERIFY(!QFile::exists(path));
        QCOMPARE(fixture.manager->heldCount(), 1);
    }

    // It follows the library while it is on view, and reads nothing while it is not.
    void followsTheLibraryOnlyOnView() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.add(kA, QStringLiteral("Anime"), 2, 0));
        fixture.keep(kA, 1);
        page.show();
        QCOMPARE(page.view->recoverableCount(), 0);
        QVERIFY(fixture.service->markWatched(kA, 1));
        QTRY_COMPARE(page.view->recoverableCount(), 1);
        page.view->setActive(false);
        QSignalSpy changed(page.view.get(), &StorageView::changed);
        QSignalSpy read(page.model.get(), &app::LibraryModel::entriesChanged);
        QVERIFY(fixture.service->markUnwatched(kA, 1));
        QVERIFY(read.wait());
        QTest::qWait(150); // more than its delay
        QCOMPARE(changed.size(), 0);
        page.view->setActive(true);
        QCOMPARE(page.view->recoverableCount(), 0);
    }

    void aThousandAnime() {
        Page page;
        auto& fixture = page.fixture;
        QVERIFY(fixture.db->run(QStringLiteral("PRAGMA synchronous = OFF")));
        for (int i = 0; i < 1000; ++i) {
            const auto slug = QStringLiteral("anime-%1").arg(i);
            QVERIFY(fixture.add(slug, QStringLiteral("Anime %1").arg(i), 4, 2));
            for (int number = 1; number <= 4; ++number) {
                QVERIFY(fixture.repo->setEpisodeFile(
                    slug, number,
                    fixture.downloads + QStringLiteral("/%1/%2.mp4").arg(slug).arg(number),
                    300'000'000));
            }
        }
        QElapsedTimer clock;
        page.model =
            std::make_unique<app::LibraryModel>(*fixture.service, *fixture.manager, *fixture.api);
        page.view = std::make_unique<StorageView>(*fixture.service, *page.model, *fixture.manager,
                                                  [&fixture] { return fixture.downloads; });
        clock.start();
        page.view->setActive(true);
        const auto opened = clock.nsecsElapsed();
        QCOMPARE(page.view->rowCount(), 1000);
        QCOMPARE(page.view->recoverableCount(), 2000);
        clock.restart();
        page.view->setSort(StorageView::Sort::Title);
        const auto sorted = clock.nsecsElapsed();
        // By what their number is worth: 2 before 10.
        for (int i = 0; i < 1000; ++i) {
            QCOMPARE(page.at(i, StorageView::SlugRole).toString(),
                     QStringLiteral("anime-%1").arg(i));
        }
        clock.restart();
        page.view->cleanAll();
        const auto asked = clock.nsecsElapsed();
        QCOMPARE(page.view->pending().value(QStringLiteral("items")).toList().size(), 1000);
        qInfo("1000 anime, 4000 files: open %.1f ms, sort %.1f ms, ask %.1f ms", opened / 1e6,
              sorted / 1e6, asked / 1e6);
    }
};

QTEST_GUILESS_MAIN(StorageViewTest)
#include "storage_view_test.moc"
