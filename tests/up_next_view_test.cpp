#include "app/up_next_view.h"

#include "support/library_test_support.h"
#include "support/patient.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTest>

#include <memory>

using namespace animehub;
using app::DownloadRequests;
using app::UpNextView;
using downloads::TaskState;
using library::WatchState;
using testing::LibraryFixture;

namespace {

const auto kFrieren = QStringLiteral("frieren");
const auto kDandadan = QStringLiteral("dandadan");
const auto kFilm = QStringLiteral("film");

} // namespace

// The playlist as its shelf and its page show it, and what its buttons do.
class UpNextViewTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<LibraryFixture> f_;
    std::unique_ptr<playback::Player> player_;
    std::unique_ptr<UpNextView> view_;
    QStringList started_; // the arguments of the last player
    QStringList said_;

    void open() {
        view_ = std::make_unique<UpNextView>(*f_->service, *f_->manager, *player_);
        connect(view_.get(), &UpNextView::message, this,
                [this](const QString& text) { said_.append(text); });
    }

    [[nodiscard]] QVariant read(int row, UpNextView::Role role) const {
        return view_->index(row).data(role);
    }
    // One line a row: "frieren 1 · Quedan 12 min [play]".
    [[nodiscard]] QStringList rows() const {
        QStringList rows;
        for (int row = 0; row < view_->rowCount(); ++row) {
            rows.append(QStringLiteral("%1 %2 · %3 [%4]")
                            .arg(read(row, UpNextView::SlugRole).toString(),
                                 QString::number(read(row, UpNextView::NumberRole).toDouble()),
                                 read(row, UpNextView::DetailRole).toString(),
                                 read(row, UpNextView::ActionRole).toString()));
        }
        return rows;
    }
    // "frieren1 dandadan4".
    [[nodiscard]] QString order() const {
        QStringList order;
        for (int row = 0; row < view_->rowCount(); ++row) {
            order.append(read(row, UpNextView::SlugRole).toString() +
                         QString::number(read(row, UpNextView::NumberRole).toDouble()));
        }
        return order.join(u' ');
    }
    [[nodiscard]] QString savedOrder() const {
        QStringList order;
        const auto stored = f_->repo->upNext().episodes();
        for (const auto& episode : *stored) {
            order.append(episode.key.slug + QString::number(episode.key.number));
        }
        return order.join(u' ');
    }
    // What the player was given, by its file's name.
    [[nodiscard]] QStringList played() const {
        QStringList files;
        for (const auto& argument : started_) {
            if (!argument.startsWith(u'-')) {
                files.append(QFileInfo(argument).completeBaseName());
            }
        }
        return files;
    }
    std::optional<downloads::Task> addTask(const QString& slug, double number, TaskState state,
                                           qint64 done = 0, qint64 total = 0) {
        auto task =
            f_->queue->create(slug, number, slug, api::Audio::Sub, downloads::TaskOrigin::Manual,
                              QDir(f_->downloads).filePath(slug + QString::number(number)),
                              downloads::DownloadEngine::Native, {});
        if (!task) {
            return std::nullopt;
        }
        task->state = state;
        task->bytesDone = done;
        task->bytesTotal = total;
        return f_->queue->save(*task) ? std::optional(*task) : std::nullopt;
    }

private slots:
    void init() {
        f_ = std::make_unique<LibraryFixture>();
        QVERIFY(f_->add(kFrieren, QStringLiteral("Frieren"), 12));
        QVERIFY(f_->add(kDandadan, QStringLiteral("Dandadan"), 12));
        QVERIFY(f_->add(kFilm, QStringLiteral("La película"), 1));
        player_ = std::make_unique<playback::Player>(
            *f_->repo,
            [this] {
                return playback::PlayerSettings{
                    .kind = playback::PlayerKind::Bundled,
                    .mpvExecutable = QStringLiteral("mpv"),
                    .configDirectory = f_->root.filePath(QStringLiteral("mpv")),
                    .startMpv = [this](const QString&, const QStringList& arguments) {
                        started_ = arguments;
                        return true;
                    }};
            },
            [](const QString&) { return false; });
        started_.clear();
        said_.clear();
        open();
    }

    void cleanup() {
        view_.reset();
        player_.reset();
        f_.reset();
    }

    void startsEmpty() {
        QCOMPARE(view_->rowCount(), 0);
        QVERIFY(!view_->playable());
        QCOMPARE(view_->blocked(), QString());
        QCOMPARE(view_->totalText(), QString());
        view_->play();
        view_->clear();
        view_->undo();
        QVERIFY(started_.isEmpty());
        QCOMPARE(view_->rowCount(), 0);
    }

    void addsMovesAndTakesBack() {
        QVERIFY(!f_->keep(kFrieren, 1).isEmpty());
        QSignalSpy undoable(view_.get(), &UpNextView::undoable);
        QSignalSpy count(view_.get(), &UpNextView::countChanged);
        view_->append(kFrieren, {1});
        QCOMPARE(undoable.last().first().toString(),
                 QStringLiteral("Episodio 1 añadido a la lista de reproducción"));
        QCOMPARE(count.size(), 1);
        view_->append(kDandadan, {4});
        view_->playNext(kFilm, {1});
        QCOMPARE(undoable.last().first().toString(),
                 QStringLiteral("Se reproducirá a continuación"));
        QCOMPARE(order(), QStringLiteral("film1 frieren1 dandadan4"));
        QCOMPARE(savedOrder(), order());
        QVERIFY(view_->rowOf(kDandadan, 4) >= 0);
        QVERIFY(view_->rowOf(kDandadan, 5) < 0);
        view_->undo();
        view_->undo(); // once
        QCOMPARE(order(), QStringLiteral("frieren1 dandadan4"));

        view_->append(kFilm, {1});
        view_->playNext(kFilm, {1}); // there already: it moves
        QCOMPARE(order(), QStringLiteral("film1 frieren1 dandadan4"));
        view_->undo();
        QCOMPARE(order(), QStringLiteral("frieren1 dandadan4 film1"));

        QSignalSpy moved(view_.get(), &QAbstractItemModel::rowsMoved);
        QSignalSpy changed(view_.get(), &QAbstractItemModel::dataChanged);
        QSignalSpy reset(view_.get(), &QAbstractItemModel::modelReset);
        view_->move(0, 2);
        QCOMPARE(order(), QStringLiteral("dandadan4 film1 frieren1"));
        view_->move(2, 1);
        QCOMPARE(order(), QStringLiteral("dandadan4 frieren1 film1"));
        QCOMPARE(savedOrder(), order());
        for (const auto& [from, to] : {std::pair(-1, 0), std::pair(0, 3), std::pair(1, 1)}) {
            view_->move(from, to);
        }
        QCOMPARE(order(), QStringLiteral("dandadan4 frieren1 film1"));
        QCOMPARE(moved.size(), 2);
        QCOMPARE(changed.size(), 0);
        QCOMPARE(reset.size(), 0);

        QSignalSpy quietly(view_.get(), &UpNextView::quietlyUndoable);
        view_->move(0, 2);
        QCOMPARE(quietly.size(), 1);
        QCOMPARE(quietly.first().first().toString(),
                 QStringLiteral("Episodio 4 movido en la lista de reproducción"));
        view_->undo();
        QCOMPARE(order(), QStringLiteral("dandadan4 frieren1 film1"));
        QCOMPARE(savedOrder(), order());

        view_->remove(1);
        QCOMPARE(undoable.last().first().toString(),
                 QStringLiteral("Episodio 1 quitado de la lista de reproducción"));
        QCOMPARE(savedOrder(), QStringLiteral("dandadan4 film1"));
        view_->undo();
        QCOMPARE(order(), QStringLiteral("dandadan4 frieren1 film1"));
        view_->clear();
        QCOMPARE(view_->rowCount(), 0);
        QCOMPARE(undoable.last().first().toString(),
                 QStringLiteral("Lista de reproducción vaciada"));
        view_->undo();
        QCOMPARE(order(), QStringLiteral("dandadan4 frieren1 film1"));
        QCOMPARE(savedOrder(), order());
        open(); // another day
        QCOMPARE(order(), QStringLiteral("dandadan4 frieren1 film1"));
        QCOMPARE(said_, QStringList());
    }

    // What was put in it, or moved, and has been watched since does not come back, and nothing is
    // said to have; of several, those still there go.
    void whatHasLeftIsNotTakenBack() {
        const QSignalSpy declined(view_.get(), &UpNextView::undoDeclined);
        const auto watched = [this](double number, const QString& left) {
            QVERIFY(f_->service->markWatched(kFrieren, number));
            QTRY_COMPARE(order(), left);
            view_->undo();
            QCOMPARE(order(), savedOrder());
        };
        view_->append(kDandadan, {4});
        view_->append(kFrieren, {1});
        watched(1, QStringLiteral("dandadan4"));
        QCOMPARE(declined.size(), 1);
        QCOMPARE(order(), QStringLiteral("dandadan4"));

        view_->append(kFrieren, {2});
        view_->move(1, 0);
        watched(2, QStringLiteral("dandadan4"));
        QCOMPARE(declined.size(), 2);
        QCOMPARE(order(), QStringLiteral("dandadan4"));

        view_->append(kFrieren, {3});
        view_->playNext(kFrieren, {3}); // there already: it moves
        watched(3, QStringLiteral("dandadan4"));
        QCOMPARE(declined.size(), 3);
        QCOMPARE(order(), QStringLiteral("dandadan4"));

        view_->append(kFrieren, {4, 5});
        watched(4, QStringLiteral("dandadan4 frieren5"));
        QCOMPARE(declined.size(), 3);
        QCOMPARE(order(), QStringLiteral("dandadan4"));
        QCOMPARE(said_, QStringList());
    }

    // One of a work that is not in the library brings it, as marking it does.
    void keepsItsWorkInTheLibrary() {
        library::AnimeRecord seen;
        seen.slug = QStringLiteral("seen");
        seen.title = QStringLiteral("Visto en el catálogo");
        QVERIFY(f_->service->remember(seen));
        view_->append(seen.slug, {3});
        QVERIFY((**f_->repo->anime(seen.slug)).inLibrary);
        QCOMPARE(rows(), QStringList{QStringLiteral("seen 3 · Sin descargar [download]")});
        view_->append(QStringLiteral("nobody"), {1});
        QCOMPARE(view_->rowCount(), 1);
        QCOMPARE(said_, QStringList{QStringLiteral("No se pudo guardar la lista de reproducción")});

        // Taken back, it is out of both.
        view_->removeEpisode(seen.slug, 3);
        QVERIFY(f_->service->remove(seen.slug));
        view_->playNext(seen.slug, {3});
        view_->undo();
        QCOMPARE(view_->rowCount(), 0);
        QVERIFY(!(**f_->repo->anime(seen.slug)).inLibrary);
    }

    // Put away, a work takes its episodes with it; back in the library, they are where they were.
    void leavesWithItsWork() {
        view_->append(kFrieren, {1});
        view_->append(kDandadan, {4});
        view_->append(kFrieren, {2});
        QVERIFY(f_->service->archive(kFrieren, true));
        QTRY_COMPARE(order(), QStringLiteral("dandadan4"));
        QVERIFY(f_->service->archive(kFrieren, false));
        QTRY_COMPARE(order(), QStringLiteral("frieren1 dandadan4 frieren2"));

        // One added from the archive brings its work back with it, and undone, puts it away again.
        QVERIFY(f_->service->archive(kFrieren, true));
        QTRY_COMPARE(order(), QStringLiteral("dandadan4"));
        view_->playNext(kFrieren, {3});
        QCOMPARE(order(), QStringLiteral("frieren3 frieren1 dandadan4 frieren2"));
        view_->undo();
        QTRY_COMPARE(order(), QStringLiteral("dandadan4"));
        QVERIFY((**f_->repo->anime(kFrieren)).archived);

        QVERIFY(f_->service->remove(kDandadan));
        QTRY_COMPARE(order(), QString());
    }

    // Watched or halfway, wherever it was played from, the rows follow; and only them.
    void followsWhatIsWatched() {
        for (const int number : {1, 2}) {
            QVERIFY(!f_->keep(kFrieren, number).isEmpty());
        }
        QVERIFY(!f_->keep(kFilm, 1).isEmpty());
        view_->append(kFrieren, {1});
        view_->append(kFilm, {1});
        view_->append(kFrieren, {2});
        QCOMPARE(rows(), (QStringList{QStringLiteral("frieren 1 ·  [play]"),
                                      QStringLiteral("film 1 ·  [play]"),
                                      QStringLiteral("frieren 2 ·  [play]")}));
        QCOMPARE(read(0, UpNextView::LabelRole).toString(), QStringLiteral("Episodio 1"));
        QCOMPARE(read(0, UpNextView::CaptionRole).toString(), QStringLiteral("Ep. 1"));
        QCOMPARE(read(1, UpNextView::LabelRole).toString(), QString());
        QCOMPARE(view_->totalText(), QStringLiteral("Queda ≈ 1 h 12 min"));

        QSignalSpy changed(view_.get(), &QAbstractItemModel::dataChanged);
        QSignalSpy removed(view_.get(), &QAbstractItemModel::rowsRemoved);
        QVERIFY(f_->repo->setWatchState(kFrieren, 1, WatchState::Watching, 720'000, 1'440'000));
        f_->service->announce(kFrieren);
        QTRY_COMPARE(rows().first(), QStringLiteral("frieren 1 · Quedan 12 min [play]"));
        QCOMPARE(read(0, UpNextView::CaptionRole).toString(),
                 QStringLiteral("Ep. 1 · quedan 12 min"));
        QCOMPARE(read(0, UpNextView::ProgressRole).toDouble(), 0.5);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(changed.first().first().toModelIndex().row(), 0);
        QCOMPARE(view_->totalText(), QStringLiteral("Queda ≈ 1 h"));

        QVERIFY(f_->service->markWatched(kFrieren, 1));
        QTRY_COMPARE(order(), QStringLiteral("film1 frieren2"));
        QCOMPARE(removed.size(), 1);
        QVERIFY(f_->service->remove(kFilm));
        QTRY_COMPARE(order(), QStringLiteral("frieren2"));
        QVERIFY(f_->repo->setWatchState(kFrieren, 2, WatchState::Watching, 60'000, 1'440'000));
        f_->service->announce(kFrieren);
        QTRY_COMPARE(view_->totalText(), QStringLiteral("Quedan 23 min"));
    }

    // Each row says why it does not play, and gives the way out; none stops the others.
    void saysWhatAnEpisodeWithoutItsFileNeeds() {
        QVERIFY(addTask(kDandadan, 1, TaskState::Downloading, 45, 100));
        QVERIFY(addTask(kDandadan, 2, TaskState::Paused, 30, 100));
        QVERIFY(addTask(kDandadan, 3, TaskState::Failed));
        QVERIFY(addTask(kDandadan, 4, TaskState::Queued));
        f_->manager->start(false);
        const auto gone = f_->keep(kFrieren, 1);
        for (const double number : {1., 2., 3., 4., 5.}) {
            view_->append(kDandadan, {number});
        }
        view_->append(kFrieren, {1});
        QVERIFY(view_->playable());
        QCOMPARE(view_->blocked(), QString());
        QVERIFY(QFile::remove(gone));
        view_->setActive(true); // the page opens, and looks at the disk
        QTRY_VERIFY(!view_->playable());
        const auto rows = this->rows();
        QCOMPARE(rows.at(0), QStringLiteral("dandadan 1 · Descargando · 45 % [pause]"));
        QCOMPARE(rows.at(1), QStringLiteral("dandadan 2 · En pausa · 30 % [resume]"));
        QVERIFY2(rows.at(2).startsWith(QStringLiteral("dandadan 3 · No se pudo descargar")) &&
                     rows.at(2).endsWith(QStringLiteral("[retry]")),
                 qPrintable(rows.at(2)));
        QCOMPARE(rows.at(3), QStringLiteral("dandadan 4 · En cola [pause]"));
        QCOMPARE(rows.at(4), QStringLiteral("dandadan 5 · Sin descargar [download]"));
        QCOMPARE(rows.at(5),
                 QStringLiteral("frieren 1 · El archivo no está en su carpeta [download]"));
        QCOMPARE(read(4, UpNextView::ActionTextRole).toString(), QStringLiteral("Descargar"));
        QCOMPARE(read(5, UpNextView::ActionTextRole).toString(),
                 QStringLiteral("Volver a descargar"));
        QCOMPARE(read(0, UpNextView::ProgressRole).toDouble(), 0.45);
        QVERIFY(read(5, UpNextView::ProblemRole).toBool());
        QVERIFY(read(2, UpNextView::ProblemRole).toBool());
        QVERIFY(!read(4, UpNextView::ProblemRole).toBool());
        QCOMPARE(view_->missingCount(), 2);
        QCOMPARE(view_->blocked(), QStringLiteral("Aún se están descargando"));
        view_->play();
        view_->playFrom(0);
        QVERIFY(started_.isEmpty());
        QCOMPARE(said_.last(), QStringLiteral("El archivo ya no está en el disco."));

        // Downloaded, it joins without being asked.
        QVERIFY(!f_->keep(kDandadan, 5).isEmpty());
        f_->service->announce(kDandadan);
        QTRY_VERIFY(view_->playable());
        view_->play();
        QCOMPARE(played(), QStringList{QStringLiteral("dandadan-5")});
    }

    // Taken off the list while its disk sleeps, it is not played, nor what has its place.
    void whatLeavesTheListWhileItsDiskSleepsIsNotPlayed() {
        testing::SleepingDisk disk;
        QVERIFY(!f_->keep(kFrieren, 1).isEmpty() && !f_->keep(kFrieren, 2).isEmpty());
        view_->append(kFrieren, {1, 2});
        f_->service->setWhereabouts(disk.whereabouts());
        const auto answers = [&disk] {
            disk.wake();
            util::pool().waitForDone();
            QCoreApplication::processEvents();
        };
        disk.sleep();
        view_->playFrom(0);
        view_->removeEpisode(kFrieren, 1);
        QTRY_COMPARE(order(), QStringLiteral("frieren2"));
        answers();
        QVERIFY(started_.isEmpty());
        disk.sleep();
        view_->play(); // the first one there is by then
        QVERIFY(started_.isEmpty());
        answers();
        QTRY_COMPARE(played(), QStringList{QStringLiteral("frieren-2")});
        f_->service->setWhereabouts({});
    }

    // Its disk is not there: it was not deleted.
    void whatIsOnADiskThatIsNotThereSaysSo() {
        const auto first = f_->keep(kFrieren, 1);
        QVERIFY(!first.isEmpty() && !f_->keep(kFrieren, 2).isEmpty());
        view_->append(kFrieren, {1, 2});
        f_->service->setWhereabouts({.of = [&first](const QString& path) {
            return path == first ? library::FileState::Away : library::FileState::Lost;
        }});
        view_->play();
        QVERIFY(started_.isEmpty());
        QCOMPARE(said_.last(), QStringLiteral("El disco no está conectado."));
    }

    void whyNothingPlays() {
        view_->append(kDandadan, {1});
        QCOMPARE(view_->blocked(), QStringLiteral("Ningún episodio está descargado"));
        // Left for later, nothing of it is on its way.
        f_->starts = false;
        QVERIFY(f_->manager->enqueue(kDandadan, 1, kDandadan, downloads::TaskOrigin::Manual));
        QTRY_COMPARE(rows().first(), QStringLiteral("dandadan 1 · En Descargas [start]"));
        QCOMPARE(view_->blocked(), QStringLiteral("Ningún episodio está descargado"));
        view_->remove(0);
        QCOMPARE(view_->blocked(), QString());
        const auto gone = f_->keep(kFrieren, 1);
        view_->append(kFrieren, {1});
        QVERIFY(QFile::remove(gone));
        view_->play(); // it sees it now
        QVERIFY(started_.isEmpty());
        QTRY_COMPARE(view_->blocked(), QStringLiteral("Los archivos no están"));
        // Back, as an external disk is: looked at again, it plays.
        QVERIFY(!f_->keep(kFrieren, 1).isEmpty());
        view_->setActive(true);
        QTRY_VERIFY(view_->playable());
    }

    void downloadsWhatIsMissing() {
        f_->manager->setQueueRunning(false);
        const auto gone = f_->keep(kFrieren, 1);
        view_->append(kFrieren, {1});
        view_->append(kDandadan, {4});
        view_->append(kFrieren, {2});
        QVERIFY(QFile::remove(gone));
        view_->setActive(true);
        QTRY_COMPARE(view_->missingCount(), 3);
        QSignalSpy told(view_->requests(), &DownloadRequests::told);
        view_->act(1);
        QCOMPARE(told.last().at(1).toString(), QStringLiteral("Reanudar cola"));
        QCOMPARE(rows().at(1), QStringLiteral("dandadan 4 · En cola [pause]"));
        QCOMPARE(view_->missingCount(), 2);
        view_->downloadMissing();
        QTRY_COMPARE(rows(), (QStringList{QStringLiteral("frieren 1 · En cola [pause]"),
                                          QStringLiteral("dandadan 4 · En cola [pause]"),
                                          QStringLiteral("frieren 2 · En cola [pause]")}));
        view_->act(1);
        QTRY_COMPARE(rows().at(1), QStringLiteral("dandadan 4 · En pausa [resume]"));
        // Its download is gone: it says so again.
        f_->manager->removeAll({f_->manager->activeTaskFor(kDandadan, 4)->id});
        QTRY_COMPARE(rows().at(1), QStringLiteral("dandadan 4 · Sin descargar [download]"));
        // The new file takes the place of the one that was not there, at once.
        f_->manager->removeAll({f_->manager->activeTaskFor(kFrieren, 1)->id});
        QVERIFY(!f_->keep(kFrieren, 1).isEmpty());
        f_->service->announce(kFrieren);
        QTRY_COMPARE(rows().at(0), QStringLiteral("frieren 1 ·  [play]"));
    }

    // For later: held, with the queue as it was, and its row offers to start it.
    void whatIsDownloadedForLaterIsHeld() {
        f_->starts = false;
        view_->append(kDandadan, {4});
        view_->append(kFrieren, {2});
        view_->setActive(true);
        QTRY_COMPARE(view_->missingCount(), 2);
        QSignalSpy told(view_->requests(), &DownloadRequests::told);
        view_->act(0);
        view_->downloadMissing();
        QCOMPARE(told.size(), 2);
        QTRY_COMPARE(rows(), (QStringList{QStringLiteral("dandadan 4 · En Descargas [start]"),
                                          QStringLiteral("frieren 2 · En Descargas [start]")}));
        QCOMPARE(f_->manager->heldCount(), 2);
        QVERIFY(f_->manager->queueRunning());
        view_->act(0);
        QCOMPARE(f_->manager->heldCount(), 1);
    }

    // From the first or from any: the player gets it and what is after it, each at its minute.
    void playsFromAnyRow() {
        for (const int number : {1, 2}) {
            QVERIFY(!f_->keep(kFrieren, number).isEmpty());
        }
        QVERIFY(!f_->keep(kFilm, 1).isEmpty());
        QVERIFY(!f_->keep(kDandadan, 5).isEmpty()); // on disk, and not in the list
        QVERIFY(f_->repo->setWatchState(kFrieren, 1, WatchState::Watching, 600'000, 1'440'000));
        QVERIFY(f_->repo->setWatchState(kFilm, 1, WatchState::Watching, 90'000, 1'440'000));
        QVERIFY(f_->repo->setWatchLater(kFilm, true));
        view_->append(kDandadan, {4}); // without its file
        view_->append(kFrieren, {1});
        view_->append(kFilm, {1});
        view_->append(kDandadan, {6});
        view_->append(kFrieren, {2});
        view_->play();
        QCOMPARE(played(), (QStringList{QStringLiteral("frieren-1"), QStringLiteral("film-1"),
                                        QStringLiteral("frieren-2")}));
        QCOMPARE(started_.filter(QStringLiteral("--start=")),
                 (QStringList{QStringLiteral("--start=600.0"), QStringLiteral("--start=90.0")}));
        QCOMPARE(started_.filter(QStringLiteral("--force-media-title=")),
                 (QStringList{QStringLiteral("--force-media-title=Frieren · Episodio 1"),
                              QStringLiteral("--force-media-title=La película"),
                              QStringLiteral("--force-media-title=Frieren · Episodio 2")}));
        QCOMPARE(order(), QStringLiteral("dandadan4 frieren1 film1 dandadan6 frieren2"));
        view_->act(2);
        QCOMPARE(played(), (QStringList{QStringLiteral("film-1"), QStringLiteral("frieren-2")}));
        QVERIFY(!(**f_->repo->anime(kFilm)).watchLater); // started, it is followed
        QCOMPARE(said_, QStringList());
    }

    // Two in one file, played from the second: the first is watched with it, the rest is not.
    void whatItsFileHoldsIsWatchedWithIt() {
        const auto file = f_->keep(kFrieren, 1);
        QVERIFY(f_->repo->importEpisodeFile(kDandadan, 2, file, 5, false));
        QVERIFY(!f_->keep(kFilm, 1).isEmpty());
        view_->append(kFilm, {1});
        view_->append(kFrieren, {1});
        view_->append(kDandadan, {2});
        playback::Player system(
            *f_->repo,
            [] { return playback::PlayerSettings{.kind = playback::PlayerKind::System}; },
            [](const QString&) { return true; });
        UpNextView view(*f_->service, *f_->manager, system);
        view.playFrom(2);
        QTRY_COMPARE((**f_->repo->episode(kDandadan, 2)).state, library::WatchState::Watched);
        QCOMPARE((**f_->repo->episode(kFrieren, 1)).state, library::WatchState::Watched);
        QCOMPARE((**f_->repo->episode(kFilm, 1)).state, library::WatchState::Unwatched);
        QCOMPARE(savedOrder(), QStringLiteral("film1"));
    }

    // 500 episodes: read at once, and a move changes one row and nothing else.
    void takesFiveHundredEpisodes() {
        QVERIFY(f_->add(QStringLiteral("long"), QStringLiteral("Una serie larga"), 500));
        for (int number = 1; number <= 500; ++number) {
            QVERIFY(
                f_->repo->upNext().put({.slug = QStringLiteral("long"), .number = double(number)},
                                       library::UpNext::Place::Last));
        }
        QElapsedTimer timer;
        timer.start();
        open();
        const auto opened = timer.nsecsElapsed() / 1000;
        QCOMPARE(view_->rowCount(), 500);
        QSignalSpy moved(view_.get(), &QAbstractItemModel::rowsMoved);
        QSignalSpy changed(view_.get(), &QAbstractItemModel::dataChanged);
        QSignalSpy removed(view_.get(), &QAbstractItemModel::rowsRemoved);
        QSignalSpy inserted(view_.get(), &QAbstractItemModel::rowsInserted);
        qint64 slowest = 0;
        for (const auto& [from, to] : {std::pair(499, 0), std::pair(0, 499), std::pair(250, 100)}) {
            timer.restart();
            view_->move(from, to);
            slowest = std::max(slowest, timer.nsecsElapsed() / 1000);
        }
        QCOMPARE(moved.size(), 3);
        // The one at the start asked to be the last is one row too, not the other 499.
        timer.restart();
        view_->append(QStringLiteral("long"), {read(0, UpNextView::NumberRole).toDouble()});
        const auto put = timer.nsecsElapsed() / 1000;
        QCOMPARE(moved.size(), 4);
        QCOMPARE(changed.size() + removed.size() + inserted.size(), 0);
        QCOMPARE(savedOrder(), order());
        qInfo("500: read in %lld us, slowest move %lld us, put last %lld us", opened, slowest, put);
    }
};

QTEST_GUILESS_MAIN(UpNextViewTest)
#include "up_next_view_test.moc"
