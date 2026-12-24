#include "app/display.h"
#include "app/storage_view.h"

#include "library_test_support.h"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTest>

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

    void show() {
        model =
            std::make_unique<app::LibraryModel>(*fixture.service, *fixture.manager, *fixture.api);
        view = std::make_unique<StorageView>(
            *fixture.service, *model, *fixture.manager, [this] { return fixture.downloads; },
            nullptr,
            [](const QString&) {
                return StorageView::Disk{.free = 25 * kGigabyte, .total = 100 * kGigabyte};
            });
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
        for (const auto& slug : {kA, kB}) {
            page.view->clean({slug});
            page.view->confirm();
            QVERIFY(undoable.wait());
            QCOMPARE(page.view->undoText(), undoable.last().first().toString());
        }
        fixture.keep(kB, 2);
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
