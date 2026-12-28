#include "app/notice_posters.h"
#include "app/notices.h"
#include "app/tray_notifier.h"
#include "http_test_server.h"
#include "library/library_repository.h"

#include <QApplication>
#include <QBuffer>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QNetworkProxy>
#include <QPainter>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <tuple>

using namespace animehub;
using namespace animehub::app;
using namespace std::chrono_literals;
using downloads::Task;
using downloads::TaskIssue;
using platform::Notice;

namespace {

const auto kFrieren = QStringLiteral("sousou-no-frieren");
const auto kDandadan = QStringLiteral("dandadan");
const auto kFilm = QStringLiteral("suzume");

QByteArray png(int width, int height) {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QPainter(&image).fillRect(0, 0, width, height / 2, Qt::red);
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return data;
}

Task task(const QString& slug, const QString& title, double number) {
    Task task;
    task.slug = slug;
    task.animeTitle = title;
    task.number = number;
    return task;
}

QStringList labels(const Notice& notice) {
    QStringList labels;
    for (const auto& action : notice.actions) {
        labels.append(action.label);
    }
    return labels;
}

// What a notice, or its button, opens: "anime sousou-no-frieren", "download dandadan 4 5".
QString opens(const QString& text) {
    const auto target = NoticeTarget::parse(text);
    if (!target) {
        return QStringLiteral("nothing");
    }
    auto words = QStringList{text.section(u'=', 1).section(u'&', 0, 0)};
    for (const auto& item : target->items) {
        words.append(item.slug);
        for (const auto number : item.numbers) {
            words.append(QString::number(number));
        }
    }
    return words.join(u' ');
}

} // namespace

class NoticesTest final : public QObject {
    Q_OBJECT

private:
    // The library with two series and a film, and what the window shows.
    struct World {
        QTemporaryDir folder;
        std::unique_ptr<storage::Database> database;
        std::unique_ptr<library::LibraryRepository> library;
        QSet<QString> downloading;
        Notices::Screen screen;
        QList<Notice> shown;
        Notices::Wanted wanted;
        bool late_posters = false; // each waits for the test to give it
        QList<std::function<void(const QString&)>> posters;
        std::unique_ptr<Notices> notices;

        World() {
            database = std::move(
                *storage::Database::open(folder.filePath(QStringLiteral("library.sqlite3"))));
            library = std::make_unique<library::LibraryRepository>(*database);
            add(kFrieren, QStringLiteral("Sousou no Frieren"), 28);
            add(kDandadan, QStringLiteral("Dandadan"), 12);
            add(kFilm, QStringLiteral("Suzume"), 1);
            notices = std::make_unique<Notices>(Notices::Sources{
                .library = *library,
                .downloading = [this](const QString& slug) { return downloading.contains(slug); },
                .screen = [this] { return screen; },
                .poster =
                    [this](const QUrl& url, std::function<void(const QString&)> done) {
                        if (late_posters) {
                            posters.append(std::move(done));
                        } else {
                            done(url.fileName());
                        }
                    },
                .show = [this](const Notice& notice) { shown.append(notice); },
                .wanted = [this] { return wanted; }});
            notices->setTiming({.quiet = 1ms});
        }

        void add(const QString& slug, const QString& title, int count) {
            library::AnimeRecord record;
            record.slug = slug;
            record.title = title;
            record.episodeCount = count;
            record.posterUrl = QUrl(QStringLiteral("https://media.test/%1.webp").arg(slug));
            QVERIFY(library->saveSnapshot(record));
            QVERIFY(library->setInLibrary(slug, true));
        }

        void put(const QString& slug, double number) {
            QVERIFY(library->setEpisodeFile(
                slug, number, folder.filePath(QStringLiteral("%1-%2.mp4").arg(slug).arg(number)),
                1000));
        }

        // The one notice there is after `count` in all.
        Notice last(qsizetype count = 1) {
            [&] { QTRY_COMPARE(shown.size(), count); }();
            return shown.value(count - 1);
        }
        // What was gathered has been told, or left untold.
        void settle() {
            QTRY_VERIFY(!notices->gathering());
        }
    };

private slots:
    void targetsSurviveAsText() {
        NoticeTarget target{.kind = NoticeTarget::Kind::Download,
                            .items = {{QStringLiteral("a&b=c +ñ/%"), {1, 12.5}}, {kDandadan, {3}}}};
        const auto again = NoticeTarget::parse(target.text());
        QVERIFY(again);
        QCOMPARE(again->kind, NoticeTarget::Kind::Download);
        QCOMPARE(again->items.size(), 2);
        QCOMPARE(again->items.at(0).slug, QStringLiteral("a&b=c +ñ/%"));
        QCOMPARE(again->items.at(0).numbers, (QList<double>{1, 12.5}));
        QCOMPARE(again->items.at(1).slug, kDandadan);
        QCOMPARE(again->items.at(1).numbers, QList<double>{3});
    }

    void targetsThatDoNotNameWhatTheyNeedAreRefused() {
        for (const auto* text :
             {"", "x", "open=", "open=format-disk", "anime=dandadan", "open=play",
              "open=play&anime=dandadan", "open=play&anime=dandadan&ep=x", "open=anime",
              "open=anime&anime=", "open=download&ep=3", "open=retry",
              "open=download&anime=a&ep=1&anime=b"}) {
            QVERIFY2(!NoticeTarget::parse(QString::fromLatin1(text)), text);
        }
        QVERIFY(NoticeTarget::parse(QStringLiteral("open=window")));
    }

    void aNewEpisodeOffersToDownloadIt() {
        World world;
        world.notices->episodesOut(kFrieren, {12}, false);
        const auto notice = world.last();
        QCOMPARE(notice.title, QStringLiteral("Sousou no Frieren"));
        QCOMPARE(notice.text, QStringLiteral("Episodio 12 disponible"));
        QCOMPARE(notice.image, QStringLiteral("sousou-no-frieren.webp"));
        QCOMPARE(opens(notice.target), QStringLiteral("anime sousou-no-frieren"));
        QCOMPARE(labels(notice), QStringList{QStringLiteral("Descargar")});
        QCOMPARE(opens(notice.actions.first().target),
                 QStringLiteral("download sousou-no-frieren 12"));
    }

    void aNewEpisodeOnDiskOffersToWatchIt() {
        World world;
        world.put(kFrieren, 12);
        world.notices->episodesOut(kFrieren, {12}, false);
        const auto notice = world.last();
        QCOMPARE(labels(notice), QStringList{QStringLiteral("Ver ep. 12")});
        QCOMPARE(opens(notice.actions.first().target), QStringLiteral("play sousou-no-frieren 12"));
    }

    void anEpisodeThatDownloadsByItselfSaysSo() {
        World world;
        world.notices->episodesOut(kFrieren, {12}, true);
        const auto notice = world.last();
        QCOMPARE(notice.text,
                 QStringLiteral("Episodio 12 disponible. Se descargará automáticamente."));
        QVERIFY(notice.actions.isEmpty());

        // Its download takes the place of that notice.
        world.put(kFrieren, 12);
        world.notices->downloadCompleted(task(kFrieren, QStringLiteral("Sousou no Frieren"), 12));
        const auto done = world.last(2);
        QCOMPARE(done.tag, notice.tag);
        QCOMPARE(done.text, QStringLiteral("Episodio 12 descargado"));
        QCOMPARE(labels(done),
                 (QStringList{QStringLiteral("Ver ep. 12"), QStringLiteral("Abrir la carpeta")}));
        QCOMPARE(opens(done.actions.at(0).target), QStringLiteral("play sousou-no-frieren 12"));
        QCOMPARE(opens(done.actions.at(1).target), QStringLiteral("reveal sousou-no-frieren 12"));
    }

    void episodesAreCountedInWords() {
        World world;
        world.notices->episodesOut(kFrieren, {12, 11}, false);
        QCOMPARE(world.last(1).text, QStringLiteral("Episodios 11 y 12 disponibles"));
        world.notices->episodesOut(kFrieren, {10, 11, 12.5}, false);
        QCOMPARE(world.last(2).text, QStringLiteral("Episodios 10, 11 y 12,5 disponibles"));
        world.notices->episodesOut(kFrieren, {1, 2, 3, 4}, false);
        QCOMPARE(world.last(3).text, QStringLiteral("4 episodios disponibles"));
        world.notices->episodesOut(kFilm, {1}, false);
        QCOMPARE(world.last(4).text, QStringLiteral("Disponible"));
        world.put(kFilm, 1);
        world.notices->downloadCompleted(task(kFilm, QStringLiteral("Suzume"), 1));
        QCOMPARE(world.last(5).text, QStringLiteral("Descargado"));
        QCOMPARE(labels(world.last(5)).first(), QStringLiteral("Ver"));
    }

    void whatComesAtOnceMakesOneNotice() {
        World world;
        world.notices->episodesOut(kFrieren, {12}, false);
        world.notices->episodesOut(kDandadan, {4}, false);
        world.notices->episodesOut(kDandadan, {5}, false);
        world.notices->episodesOut(kFilm, {1}, true);
        const auto notice = world.last();
        QCOMPARE(notice.title, QStringLiteral("4 episodios nuevos"));
        QCOMPARE(notice.text, QStringLiteral("Sousou no Frieren ep. 12 · Dandadan (2) · Suzume"));
        QCOMPARE(opens(notice.target), QStringLiteral("library"));
        QCOMPARE(labels(notice), QStringList{QStringLiteral("Descargar todo (3)")});
        QCOMPARE(opens(notice.actions.first().target),
                 QStringLiteral("download sousou-no-frieren 12 dandadan 4 5"));
        world.settle();
        QCOMPARE(world.shown.size(), 1);
    }

    void tenAtOnceNameTwo() {
        World world;
        for (int i = 0; i < 10; ++i) {
            const auto slug = QStringLiteral("serie-%1").arg(i);
            world.add(slug, QStringLiteral("Serie %1").arg(i), 12);
            world.notices->episodesOut(slug, {3}, false);
        }
        const auto notice = world.last();
        QCOMPARE(notice.title, QStringLiteral("10 episodios nuevos"));
        QCOMPARE(notice.text, QStringLiteral("Serie 0 ep. 3 · Serie 1 ep. 3 y 8 más"));
        world.settle();
        QCOMPARE(world.shown.size(), 1);
    }

    void eachNoticeOpensItsOwn() {
        World world;
        world.notices->episodesOut(kFrieren, {12}, false);
        const auto first = world.last(1);
        world.notices->episodesOut(kDandadan, {5}, false);
        const auto second = world.last(2);
        QVERIFY(first.tag != second.tag);
        QCOMPARE(opens(first.target), QStringLiteral("anime sousou-no-frieren"));
        QCOMPARE(opens(second.target), QStringLiteral("anime dandadan"));
    }

    void aSeriesTellsItsFirstDownloadAndThenAllOfThem() {
        World world;
        world.downloading = {kDandadan};
        const auto finish = [&world](double number) {
            world.put(kDandadan, number);
            world.notices->downloadCompleted(task(kDandadan, QStringLiteral("Dandadan"), number));
        };
        finish(1);
        QCOMPARE(world.last(1).text, QStringLiteral("Episodio 1 descargado"));
        finish(2);
        world.notices->downloadsChanged();
        world.settle();
        QCOMPARE(world.shown.size(), 1);
        finish(3);
        finish(4);
        world.settle();
        QCOMPARE(world.shown.size(), 1);

        // The last one is cancelled instead of finishing.
        world.downloading.clear();
        world.notices->downloadsChanged();
        const auto all = world.last(2);
        QCOMPARE(all.tag, world.shown.first().tag);
        QCOMPARE(all.text, QStringLiteral("4 episodios descargados"));
        QCOMPARE(labels(all).first(), QStringLiteral("Ver ep. 1"));
        world.settle();
        QCOMPARE(world.shown.size(), 2);
    }

    void afterABatchItOffersTheEpisodeThePersonGoesOnWith() {
        World world;
        QVERIFY(world.library->setWatchedThrough(kDandadan, 3));
        for (const double number : {3, 4, 5}) {
            world.put(kDandadan, number);
            world.notices->downloadCompleted(task(kDandadan, QStringLiteral("Dandadan"), number));
        }
        QCOMPARE(labels(world.last()).first(), QStringLiteral("Ver ep. 4"));
    }

    void downloadsOfSeveralSeriesAreOne() {
        World world;
        world.put(kFrieren, 12);
        world.put(kDandadan, 5);
        world.notices->downloadCompleted(task(kFrieren, QStringLiteral("Sousou no Frieren"), 12));
        world.notices->downloadCompleted(task(kDandadan, QStringLiteral("Dandadan"), 5));
        const auto notice = world.last();
        QCOMPARE(notice.title, QStringLiteral("2 episodios descargados"));
        QCOMPARE(notice.text, QStringLiteral("Dandadan ep. 5 · Sousou no Frieren ep. 12"));
        QCOMPARE(opens(notice.target), QStringLiteral("downloads"));
        QCOMPARE(labels(notice), QStringList{QStringLiteral("Abrir la carpeta")});
    }

    void aFailureSaysWhyAndOffersWhatHelps() {
        World world;
        auto failed = task(kFrieren, QStringLiteral("Sousou no Frieren"), 12);
        failed.issue = TaskIssue::NoSpace;
        world.notices->downloadFailed(failed);
        const auto notice = world.last(1);
        QCOMPARE(notice.title, QStringLiteral("Sousou no Frieren"));
        QCOMPARE(notice.text, QStringLiteral("No se pudo descargar el episodio 12. No queda "
                                             "espacio en el disco."));
        QCOMPARE(opens(notice.target), QStringLiteral("downloads"));
        QCOMPARE(labels(notice), QStringList{QStringLiteral("Reintentar")});
        QCOMPARE(opens(notice.actions.first().target), QStringLiteral("retry sousou-no-frieren"));

        // Nobody has it: trying again does nothing.
        failed.issue = TaskIssue::NoSource;
        world.notices->downloadFailed(failed);
        QVERIFY(world.last(2).actions.isEmpty());
    }

    void aFailureDoesNotHideWhatFinished() {
        World world;
        world.put(kDandadan, 1);
        world.notices->downloadCompleted(task(kDandadan, QStringLiteral("Dandadan"), 1));
        auto failed = task(kDandadan, QStringLiteral("Dandadan"), 2);
        failed.issue = TaskIssue::SourceRemoved;
        world.notices->downloadFailed(failed);
        world.last(2);
        QVERIFY(world.shown.at(0).tag != world.shown.at(1).tag);
        // The anime's page tells both.
        const auto told = world.notices->toldBy(QStringLiteral("anime/") + kDandadan);
        QVERIFY(told.contains(world.shown.at(0).tag));
        QVERIFY(told.contains(world.shown.at(1).tag));
    }

    void severalFailuresAreOne() {
        World world;
        for (const double number : {1, 2}) {
            auto failed = task(kDandadan, QStringLiteral("Dandadan"), number);
            failed.issue = TaskIssue::NoSpace;
            world.notices->downloadFailed(failed);
        }
        const auto notice = world.last();
        QCOMPARE(notice.title, QStringLiteral("2 descargas con error"));
        QCOMPARE(notice.text, QStringLiteral("Dandadan (2). No queda espacio en el disco."));
        QCOMPARE(labels(notice), QStringList{QStringLiteral("Reintentar fallidos")});
        QCOMPARE(opens(notice.actions.first().target), QStringLiteral("retry dandadan"));
    }

    void jdownloaderOutOfReachIsOneNoticeOfItsOwn() {
        World world;
        for (const double number : {1, 2}) {
            auto failed = task(kDandadan, QStringLiteral("Dandadan"), number);
            failed.engine = downloads::DownloadEngine::JDownloaderLocal;
            failed.issue = TaskIssue::Engine;
            failed.issueDetail = QStringLiteral("JDownloader no responde en este equipo.");
            world.notices->downloadFailed(failed);
        }
        auto other = task(kFrieren, QStringLiteral("Sousou no Frieren"), 12);
        other.issue = TaskIssue::SourceRemoved;
        world.notices->downloadFailed(other);
        world.last(2);
        QCOMPARE(world.shown.at(0).title, QStringLiteral("Sin conexión con JDownloader"));
        QCOMPARE(
            world.shown.at(0).text,
            QStringLiteral("2 episodios sin descargar. JDownloader no responde en este equipo."));
        QCOMPARE(opens(world.shown.at(0).actions.first().target), QStringLiteral("retry dandadan"));
        QCOMPARE(world.shown.at(1).title, QStringLiteral("Sousou no Frieren"));
    }

    void whatIsOnScreenMakesNoNotice() {
        World world;
        const auto frieren = QStringLiteral("Sousou no Frieren");
        world.screen = {.active = true, .place = QStringLiteral("anime/") + kFrieren};
        world.notices->episodesOut(kFrieren, {12}, false);
        world.notices->downloadCompleted(task(kFrieren, frieren, 11));
        auto failed = task(kFrieren, frieren, 10);
        failed.issue = TaskIssue::NoSpace;
        world.notices->downloadFailed(failed);
        world.settle();
        world.screen.place = QStringLiteral("downloads");
        world.notices->downloadCompleted(task(kFrieren, frieren, 11));
        world.notices->downloadFailed(failed);
        world.settle();
        world.screen.place = QStringLiteral("library");
        world.notices->episodesOut(kFrieren, {12}, false);
        world.notices->episodesOut(kDandadan, {5}, false);
        world.notices->animeAdded({kFilm});
        world.notices->updateReady(QStringLiteral("1.0.1"), true);
        world.settle();
        world.settle();
        QVERIFY(world.shown.isEmpty());
    }

    void theLibrarysHomeTellsOneEpisodeAsItTellsSeveral() {
        World world;
        world.screen = {.active = true, .place = QStringLiteral("library")};
        world.notices->episodesOut(kFrieren, {12}, false);
        world.settle();
        QVERIFY(world.shown.isEmpty());
    }

    // What was shown while the window was elsewhere goes once the window tells it.
    void eachPlaceTakesAwayWhatItTells() {
        World world;
        const auto frieren = QStringLiteral("anime/") + kFrieren;
        const auto dandadan = QStringLiteral("anime/") + kDandadan;
        world.notices->episodesOut(kFrieren, {12}, false);
        world.last(1);
        QVERIFY(!world.notices->toldBy(QStringLiteral("downloads")).contains(frieren));
        QVERIFY(world.notices->toldBy(QStringLiteral("library")).contains(frieren));

        world.notices->downloadCompleted(task(kDandadan, QStringLiteral("Dandadan"), 4));
        world.last(2);
        QVERIFY(!world.notices->toldBy(QStringLiteral("library")).contains(dandadan));
        QVERIFY(world.notices->toldBy(QStringLiteral("downloads")).contains(dandadan));

        auto failed = task(kFrieren, QStringLiteral("Sousou no Frieren"), 5);
        failed.issue = TaskIssue::NoSource;
        world.notices->downloadFailed(failed);
        world.last(3);
        QVERIFY(world.notices->toldBy(QStringLiteral("downloads"))
                    .contains(QStringLiteral("failed/") + kFrieren));
        QVERIFY(world.notices->toldBy(QString()).isEmpty());
    }

    void aPosterThatComesLateDoesNotBringBackWhatWasSeenOrOvertaken() {
        World world;
        world.late_posters = true;
        world.notices->episodesOut(kFrieren, {12}, false);
        QTRY_COMPARE(world.posters.size(), 1);
        world.notices->downloadCompleted(task(kFrieren, QStringLiteral("Sousou no Frieren"), 12));
        QTRY_COMPARE(world.posters.size(), 2);
        world.posters.at(1)(QStringLiteral("b.png")); // the later one is ready first
        world.posters.at(0)(QStringLiteral("a.png"));
        QCOMPARE(world.shown.size(), 1);
        QCOMPARE(world.shown.first().text, QStringLiteral("Episodio 12 descargado"));

        world.notices->episodesOut(kDandadan, {4}, false);
        QTRY_COMPARE(world.posters.size(), 3);
        // Its page came in front.
        QCOMPARE(world.notices->toldBy(QStringLiteral("anime/") + kDandadan).size(), 2);
        world.posters.at(2)(QStringLiteral("c.png"));
        QCOMPARE(world.shown.size(), 1);
    }

    void anEpisodeIsToldAsItEndedWithinTheWait() {
        {
            World world;
            world.put(kFrieren, 12);
            world.notices->episodesOut(kFrieren, {12}, true);
            world.notices->downloadCompleted(
                task(kFrieren, QStringLiteral("Sousou no Frieren"), 12));
            world.settle();
            QCOMPARE(world.shown.size(), 1);
            QCOMPARE(world.shown.first().text, QStringLiteral("Episodio 12 descargado"));
        }
        auto failed = task(kFrieren, QStringLiteral("Sousou no Frieren"), 12);
        failed.issue = TaskIssue::NoSource;
        {
            World world;
            world.notices->episodesOut(kFrieren, {12}, true);
            world.notices->downloadFailed(failed);
            world.notices->downloadFailed(failed);
            world.settle();
            QCOMPARE(world.shown.size(), 1);
            QVERIFY(world.shown.first().text.startsWith(
                QStringLiteral("No se pudo descargar el episodio 12.")));
        }
        {
            World world;
            world.notices->downloadFailed(failed);
            world.notices->downloadCompleted(
                task(kFrieren, QStringLiteral("Sousou no Frieren"), 12)); // tried again
            world.settle();
            QCOMPARE(world.shown.size(), 1);
            QCOMPARE(world.shown.first().text, QStringLiteral("Episodio 12 descargado"));
        }
    }

    // Each kind goes by its own setting; what fails, what comes to the library by itself and what
    // is new of AnimeHub go by neither.
    void eachKindIsToldOnlyWhileItIsWanted_data() {
        QTest::addColumn<bool>("episodes");
        QTest::addColumn<bool>("downloads");
        QTest::newRow("both") << true << true;
        QTest::newRow("no episodes") << false << true;
        QTest::newRow("no downloads") << true << false;
        QTest::newRow("neither") << false << false;
    }
    void eachKindIsToldOnlyWhileItIsWanted() {
        QFETCH(bool, episodes);
        QFETCH(bool, downloads);
        World world;
        world.wanted = {.episodes = episodes, .downloads = downloads};
        auto failed = task(kFilm, QStringLiteral("Suzume"), 1);
        failed.issue = TaskIssue::NoSource;
        world.notices->episodesOut(kFrieren, {12}, false);
        world.notices->downloadCompleted(task(kDandadan, QStringLiteral("Dandadan"), 3));
        world.notices->downloadFailed(failed);
        world.notices->animeAdded({kDandadan});
        world.notices->updateAvailable(QStringLiteral("1.1.0"), false);
        world.settle();
        QStringList told;
        for (const auto& notice : world.shown) {
            told.append(notice.text);
        }
        QStringList expected{QStringLiteral("Ya se puede descargar.")};
        if (episodes) {
            expected.append(QStringLiteral("Episodio 12 disponible"));
        }
        expected.append(QStringLiteral("Añadido a la biblioteca"));
        if (downloads) {
            expected.append(QStringLiteral("Episodio 3 descargado"));
        }
        QCOMPARE(told.mid(0, expected.size()), expected);
        QCOMPARE(told.size(), expected.size() + 1);
        QVERIFY(told.last().startsWith(QStringLiteral("No se pudo descargar. ")));
    }

    // One that came out and is already here: with the downloads off it is still told that it came
    // out, and with the episodes off, that it is here.
    void anEpisodeOvertakenByAKindThatIsOffIsNotLost() {
        for (const bool downloads : {false, true}) {
            World world;
            world.wanted = {.episodes = !downloads, .downloads = downloads};
            world.put(kFrieren, 12);
            world.notices->episodesOut(kFrieren, {12}, true);
            world.notices->downloadCompleted(
                task(kFrieren, QStringLiteral("Sousou no Frieren"), 12));
            world.settle();
            QCOMPARE(world.shown.size(), 1);
            QCOMPARE(world.shown.first().text, downloads
                                                   ? QStringLiteral("Episodio 12 descargado")
                                                   : QStringLiteral("Episodio 12 disponible"));
        }
    }

    void severalFailuresNameAFilmByItsTitle() {
        World world;
        for (const auto& [slug, title, number] :
             {std::tuple{kFilm, QStringLiteral("Suzume"), 1.0},
              std::tuple{kDandadan, QStringLiteral("Dandadan"), 4.0}}) {
            auto failed = task(slug, title, number);
            failed.issue = TaskIssue::NoSource;
            world.notices->downloadFailed(failed);
        }
        QVERIFY(world.last().text.startsWith(QStringLiteral("Dandadan ep. 4 · Suzume. ")));
    }

    void theSamePlaceBehindAnotherWindowDoes() {
        World world;
        world.screen = {.active = false, .place = QStringLiteral("anime/") + kFrieren};
        world.notices->episodesOut(kFrieren, {12}, false);
        QCOMPARE(world.last().title, QStringLiteral("Sousou no Frieren"));
    }

    void anAnimeAddedByItselfNamesItsFranchise() {
        World world;
        world.notices->animeAdded({kFrieren});
        QCOMPARE(world.last(1).text, QStringLiteral("Añadido a la biblioteca"));
        QVERIFY(world.library->createFranchise(QStringLiteral("Dan Da Dan"), {kDandadan}));
        world.notices->animeAdded({kDandadan});
        QCOMPARE(world.last(2).text,
                 QStringLiteral("Añadido a la biblioteca · Franquicia Dan Da Dan"));
        QCOMPARE(opens(world.last(2).target), QStringLiteral("anime dandadan"));
        world.notices->animeAdded({kDandadan, kFrieren});
        QCOMPARE(world.last(3).title, QStringLiteral("2 animes añadidos a la biblioteca"));
        QCOMPARE(world.last(3).text, QStringLiteral("Dandadan · Sousou no Frieren"));
        world.notices->animeAdded({QStringLiteral("unknown")});
        world.settle();
        QCOMPARE(world.shown.size(), 3);
    }

    void anUpdateSaysWhenItInstalls() {
        World world;
        world.notices->updateReady(QStringLiteral("1.0.1"), true);
        QCOMPARE(world.last(1).title, QStringLiteral("AnimeHub 1.0.1 está lista"));
        QCOMPARE(world.last(1).text, QStringLiteral("Se instalará al salir de AnimeHub."));
        QCOMPARE(labels(world.last(1)), QStringList{QStringLiteral("Actualizar a 1.0.1")});
        QCOMPARE(opens(world.last(1).actions.first().target), QStringLiteral("apply-update"));
        world.notices->updateAvailable(QStringLiteral("2.0.0"), true);
        QCOMPARE(opens(world.last(2).target), QStringLiteral("about"));
        QVERIFY(world.last(2).actions.isEmpty());
    }

    // Events that never stop coming do not hold the notice back.
    void theWaitHasAnEnd() {
        World world;
        world.notices->setTiming({.quiet = 1h, .longest = 1ms});
        world.notices->episodesOut(kFrieren, {12}, false);
        QCOMPARE(world.last().title, QStringLiteral("Sousou no Frieren"));
    }

    void quittingForgetsWhatWasGathered() {
        World world;
        world.notices->episodesOut(kFrieren, {12}, false);
        world.notices->clear();
        world.settle();
        QVERIFY(world.shown.isEmpty());
    }

    void aPosterComesFromTheWindowsImageCache() {
        QTemporaryDir folder;
        const auto images = folder.filePath(QStringLiteral("images"));
        const QUrl url(QStringLiteral("http://127.0.0.1:9/poster.png")); // nobody answers there
        {
            QNetworkDiskCache cache;
            cache.setCacheDirectory(images);
            QNetworkCacheMetaData data;
            data.setUrl(url);
            data.setSaveToDisk(true);
            data.setRawHeaders({{"content-type", "image/png"}});
            auto* device = cache.prepare(data);
            QVERIFY(device);
            device->write(png(400, 600));
            cache.insert(device);
        }
        QNetworkAccessManager network;
        network.setProxy(QNetworkProxy::NoProxy);
        NoticePosters posters(network, images, folder.filePath(QStringLiteral("notices")));
        QString file;
        posters.fetch(url, [&file](const QString& found) { file = found; });
        QTRY_VERIFY(!file.isEmpty());
        const QImage square(file);
        QCOMPARE(square.size(), QSize(192, 192));
        QCOMPARE(square.pixelColor(96, 5), QColor(Qt::red)); // its upper part
        QVERIFY(QFileInfo(file).size() < 200 * 1024);

        // Again, without the cache: the file is there already.
        QVERIFY(QDir(images).removeRecursively());
        QString again;
        posters.fetch(url, [&again](const QString& found) { again = found; });
        QTRY_COMPARE(again, file);
    }

    void aPosterThatIsNotCachedIsDownloadedAndOneThatFailsLeavesTheNoticeWithout() {
        testing::HttpTestServer server;
        QVERIFY(server.listen());
        server.file("/poster.png", png(300, 450));
        QTemporaryDir folder;
        QNetworkAccessManager network;
        network.setProxy(QNetworkProxy::NoProxy);
        NoticePosters posters(network, folder.filePath(QStringLiteral("images")),
                              folder.filePath(QStringLiteral("notices")));
        QString file;
        posters.fetch(server.url(QStringLiteral("/poster.png")),
                      [&file](const QString& found) { file = found; });
        QTRY_VERIFY(!file.isEmpty());
        QCOMPARE(QImage(file).size(), QSize(192, 192));

        bool answered = false;
        posters.fetch(server.url(QStringLiteral("/missing.png")), [&](const QString& found) {
            answered = true;
            file = found;
        });
        QTRY_VERIFY(answered);
        QVERIFY(file.isEmpty());
    }

    void aBalloonOpensWhatItSays() {
        QSystemTrayIcon tray;
        TrayNotifier balloons(tray, {});
        QSignalSpy opened(&balloons, &platform::Notifier::activated);
        QVERIFY(balloons.show({.tag = QStringLiteral("a"), .target = QStringLiteral("first")}));
        QVERIFY(balloons.show({.tag = QStringLiteral("b"), .target = QStringLiteral("second")}));
        emit tray.messageClicked(); // the second one still waits
        QCOMPARE(opened.takeFirst().first().toString(), QStringLiteral("first"));
    }

    void forgottenBalloonsAreNotShown() {
        QSystemTrayIcon tray;
        TrayNotifier balloons(tray, {});
        QSignalSpy opened(&balloons, &platform::Notifier::activated);
        QVERIFY(balloons.show({.tag = QStringLiteral("a"), .target = QStringLiteral("first")}));
        QVERIFY(balloons.show({.tag = QStringLiteral("b"), .target = QStringLiteral("second")}));
        balloons.clear(); // the person turned notices off
        QVERIFY(balloons.show({.tag = QStringLiteral("c"), .target = QStringLiteral("third")}));
        const auto on_screen = [&] {
            emit tray.messageClicked();
            return opened.takeLast().first().toString();
        };
        QTRY_VERIFY(on_screen() != u"first");
        QCOMPARE(on_screen(), QStringLiteral("third"));
    }
};

QTEST_MAIN(NoticesTest)
#include "notices_test.moc"
