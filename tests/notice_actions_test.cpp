#include "app/notice_actions.h"

#include "download_test_support.h"

#include <QTest>

using namespace animehub;
using namespace animehub::app;
using namespace animehub::testing;
using namespace Qt::StringLiterals;
using downloads::TaskState;
using Kind = NoticeTarget::Kind;

// Clicks on notices with the real library and download queue, most of them after the reason of
// the notice is gone. The window starts out of sight, as in the tray or when Windows starts
// AnimeHub for the click: what a click does has to be seen from there.
class NoticeActionsTest final : public QObject {
    Q_OBJECT

private:
    FakeDownloadFixture f_;
    QStringList seen_;     // what the person got to see, in order
    QStringList followed_; // the works it started
    bool folder_there_ = true;
    bool update_ready_ = true;
    std::expected<void, QString> playback_;
    library::FileState absence_ = library::FileState::Deleted; // of a file that is not there

    void click(Kind kind, const QList<NoticeTarget::Episodes>& items = {}, bool confirm = false) {
        seen_.clear();
        followed_.clear();
        const auto see = [this](const QString& what) {
            return [this, what] { seen_.append(what); };
        };
        library::LibraryService library(*f_.library, *f_.api);
        DownloadRequests requests(*f_.manager, library);
        QObject::connect(&requests, &DownloadRequests::told, &requests,
                         [this](const QString& text, const QString&, const QString&, bool problem) {
                             if (problem) {
                                 seen_.append(text);
                             }
                         });
        NoticeActions(
            {.library = *f_.library,
             .downloads = *f_.manager,
             .requests = requests,
             .showWindow = see(u"window"_s),
             .showAnime = [this](const QString& slug) { seen_.append(u"anime "_s + slug); },
             .showLibrary = see(u"library"_s),
             .showDownloads = see(u"downloads"_s),
             .showUpdates = see(u"updates"_s),
             .say = [this](const QString& text, bool /*problem*/) { seen_.append(text); },
             .play =
                 [this](const library::LibraryEntry& anime, const library::EpisodeRecord& episode) {
                     if (playback_) {
                         seen_.append(u"play %1 %2"_s.arg(anime.slug).arg(episode.number));
                     }
                     return playback_;
                 },
             .follow = [this](const QString& slug) { followed_.append(slug); },
             .reveal = [this](const QString& file) { seen_.append(u"reveal "_s + file); },
             .openFolder =
                 [this] {
                     if (folder_there_) {
                         seen_.append(u"folder"_s);
                     }
                     return folder_there_ ? QString() : u"El disco no está conectado."_s;
                 },
             .applyUpdate =
                 [this] {
                     if (update_ready_) {
                         seen_.append(u"restart"_s);
                     }
                     return update_ready_;
                 },
             .downloadUpdate = [this] { return update_ready_; },
             .missed =
                 [this](const QString& file) {
                     return absence_ == library::FileState::Deleted && QFile::exists(file)
                                ? library::FileState::Here
                                : absence_;
                 }})
            .run(NoticeTarget{.kind = kind, .items = items}.text());
        if (confirm) {
            QVERIFY(followed_.isEmpty());
            requests.confirm(); // the actions lived for the click alone
        }
    }

    QString put(const QString& slug, double number) {
        const auto path = f_.root->filePath(u"%1-%2.mp4"_s.arg(slug).arg(number));
        QFile file(path);
        [&] {
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(f_.library->setEpisodeFile(slug, number, path, 1));
        }();
        return path;
    }

    void fail(const QString& slug, double number) {
        f_.resolveTo(resolution({}), slug);
        QVERIFY(f_.manager->enqueue(slug, number, titleOf(slug), downloads::TaskOrigin::Manual));
        QTRY_COMPARE(f_.taskFor(slug, number)->state, TaskState::Failed);
    }

private slots:
    void init() {
        f_.init();
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            QVERIFY(f_.library->setInLibrary(slug, true));
        }
        folder_there_ = true;
        update_ready_ = true;
        playback_ = {};
        absence_ = library::FileState::Deleted;
    }

    void cleanup() {
        f_.cleanup();
    }

    void aNoticeOpensItsPage() {
        click(Kind::Window);
        QCOMPARE(seen_, QStringList{u"window"_s});
        click(Kind::Anime, {{kFrieren, {}}});
        QCOMPARE(seen_, QStringList{u"anime "_s + kFrieren});
        click(Kind::Library);
        QCOMPARE(seen_, QStringList{u"library"_s});
        click(Kind::Downloads);
        QCOMPARE(seen_, QStringList{u"downloads"_s});
        click(Kind::About);
        QCOMPARE(seen_, QStringList{u"updates"_s});
    }

    void watchingPlaysOrSaysWhyNot() {
        const auto file = put(kFrieren, 12);
        click(Kind::Play, {{kFrieren, {12}}});
        QCOMPARE(seen_, QStringList{u"play "_s + kFrieren + u" 12"_s});
        click(Kind::Reveal, {{kFrieren, {12}}});
        QCOMPARE(seen_, QStringList{u"reveal "_s + file});

        QVERIFY(QFile::remove(file));
        const QStringList gone{u"anime "_s + kFrieren, u"El archivo ya no está en el disco."_s};
        click(Kind::Reveal, {{kFrieren, {12}}});
        QCOMPARE(seen_, gone);
        playback_ = std::unexpected(u"El archivo ya no está en el disco."_s);
        click(Kind::Play, {{kFrieren, {12}}});
        QCOMPARE(seen_, gone);
        QVERIFY(f_.library->clearEpisodeFile(kFrieren, 12)); // and AnimeHub noticed
        click(Kind::Play, {{kFrieren, {12}}});
        QCOMPARE(seen_, gone);
        click(Kind::Play, {{u"unknown"_s, {1}}});
        QCOMPARE(seen_,
                 (QStringList{u"anime unknown"_s, u"Este anime ya no está en la biblioteca."_s}));
    }

    void downloadingGoesOnByItself() {
        click(Kind::Download, {{kFrieren, {11, 12}}, {kBebop, {1}}});
        QVERIFY(seen_.isEmpty());
        QCOMPARE(f_.manager->tasks().size(), 3);              // each end makes a notice
        QCOMPARE(followed_, (QStringList{kFrieren, kBebop})); // downloading one starts it

        click(Kind::Download, {{kFrieren, {12}}});
        QCOMPARE(seen_, (QStringList{u"downloads"_s, u"El episodio ya está en la cola"_s}));
        click(Kind::Download, {{kFrieren, {11, 12}}});
        QCOMPARE(seen_, (QStringList{u"downloads"_s, u"Los episodios ya están en la cola"_s}));
        QCOMPARE(f_.manager->tasks().size(), 3);
    }

    void downloadingManyIsAskedFirstAndDoneOnceConfirmed() {
        QList<double> many;
        for (int number = 1; number <= DownloadRequests::kConfirmFrom; ++number) {
            many.append(number);
        }
        click(Kind::Download, {{kFrieren, many}});
        QVERIFY(f_.manager->tasks().isEmpty());
        QVERIFY(followed_.isEmpty());
        click(Kind::Download, {{kFrieren, many}}, true);
        QCOMPARE(f_.manager->tasks().size(), many.size());
        QCOMPARE(followed_, QStringList{kFrieren});
    }

    void downloadingWhatIsAlreadyThereSaysSo() {
        const auto file = put(kFrieren, 12);
        put(kBebop, 1);
        click(Kind::Download, {{kFrieren, {12}}});
        QCOMPARE(seen_, (QStringList{u"anime "_s + kFrieren, u"El episodio ya está descargado"_s}));
        click(Kind::Download, {{kFrieren, {12}}, {kBebop, {1}}});
        QCOMPARE(seen_, (QStringList{u"downloads"_s, u"Los episodios ya están descargados"_s}));
        QVERIFY(f_.library->setInLibrary(kBebop, false));
        click(Kind::Download, {{kFrieren, {12}}, {kBebop, {1}}});
        QCOMPARE(seen_, (QStringList{u"downloads"_s, u"No queda nada por descargar"_s}));
        QVERIFY(f_.manager->tasks().isEmpty());

        QVERIFY(QFile::remove(file)); // deleted behind AnimeHub's back
        click(Kind::Download, {{kFrieren, {12}}});
        QVERIFY(seen_.isEmpty());
        QCOMPARE(f_.manager->tasks().size(), 1);
    }

    // On a disk that is not there it is not downloaded again: it comes back with it.
    void anEpisodeWithItsDiskAwaySaysSo_data() {
        QTest::addColumn<library::FileState>("state");
        QTest::addColumn<QString>("away");
        QTest::newRow("nothing") << library::FileState::Away << u"El disco no está conectado."_s;
        QTest::newRow("another one")
            << library::FileState::Replaced << u"En esa carpeta hay otro disco."_s;
    }
    void anEpisodeWithItsDiskAwaySaysSo() {
        QFETCH(const library::FileState, state);
        QFETCH(const QString, away);
        for (const auto& file : {put(kFrieren, 12), put(kBebop, 1)}) {
            // The other disk has one of the same name.
            QVERIFY(state == library::FileState::Replaced || QFile::remove(file));
        }
        absence_ = state;
        click(Kind::Reveal, {{kFrieren, {12}}});
        QCOMPARE(seen_, (QStringList{u"anime "_s + kFrieren, away}));
        click(Kind::Download, {{kFrieren, {12}}});
        QCOMPARE(seen_, (QStringList{u"anime "_s + kFrieren, away}));
        click(Kind::Download, {{kFrieren, {12}}, {kBebop, {1}}});
        QCOMPARE(seen_, (QStringList{u"downloads"_s, away}));
        QVERIFY(f_.manager->tasks().isEmpty());

        // The next one, which it does not have, is.
        click(Kind::Download, {{kFrieren, {12, 13}}});
        QVERIFY(seen_.isEmpty());
        QCOMPARE(f_.listed(), (QList<Episode>{{kFrieren, 13}}));

        // One nobody can tell is downloaded by who asks for it.
        absence_ = library::FileState::Lost;
        click(Kind::Reveal, {{kBebop, {1}}});
        QCOMPARE(seen_,
                 (QStringList{u"anime "_s + kBebop, u"El archivo no está en su carpeta."_s}));
        click(Kind::Download, {{kBebop, {1}}});
        QCOMPARE(f_.manager->tasks().size(), 2);
    }

    void downloadingOfAnAnimeThatLeftTheLibrarySaysSo() {
        QVERIFY(f_.library->setInLibrary(kFrieren, false));
        for (const auto& slug : {kFrieren, u"unknown"_s}) {
            click(Kind::Download, {{slug, {12}}});
            QCOMPARE(seen_, (QStringList{u"anime "_s + slug,
                                         u"Este anime ya no está en la biblioteca."_s}));
        }
        click(Kind::Download, {{kFrieren, {12}}, {u"unknown"_s, {1}}});
        QCOMPARE(seen_,
                 (QStringList{u"downloads"_s, u"Estos animes ya no están en la biblioteca."_s}));
        QVERIFY(f_.manager->tasks().isEmpty());
    }

    void downloadingWithTheQueueStoppedShowsIt() {
        f_.manager->setQueueRunning(false);
        click(Kind::Download, {{kFrieren, {12}}});
        QCOMPARE(seen_, QStringList{u"downloads"_s});
        QCOMPARE(f_.taskFor(kFrieren, 12)->state, TaskState::Queued);
        click(Kind::Download, {{kFrieren, {12}}}); // again
        QCOMPARE(seen_, QStringList{u"downloads"_s});
    }

    void downloadingForLaterShowsItAndLeavesTheQueueRunning() {
        f_.enqueueStartsQueue = false;
        click(Kind::Download, {{kFrieren, {12}}});
        QCOMPARE(seen_, QStringList{u"downloads"_s});
        QVERIFY(f_.taskFor(kFrieren, 12)->held);
        QVERIFY(f_.manager->queueRunning());
        click(Kind::Download, {{kFrieren, {12}}}); // again
        QCOMPARE(seen_, QStringList{u"downloads"_s});
        QCOMPARE(f_.manager->heldCount(), 1);
    }

    void aDownloadThatCannotStartSaysWhy() {
        f_.restart(false);
        click(Kind::Download, {{kFrieren, {12}}});
        QCOMPARE(seen_.size(), 2);
        QCOMPARE(seen_.first(), u"downloads"_s);
        QVERIFY(!seen_.last().isEmpty());
    }

    void tryingAgainGoesOnByItself() {
        fail(kFrieren, 12);
        click(Kind::Retry, {{kFrieren, {}}});
        QVERIFY(seen_.isEmpty());
        QVERIFY(f_.taskFor(kFrieren, 12)->state != TaskState::Failed);
    }

    void tryingAgainWithNothingFailedSaysSo() {
        click(Kind::Retry, {{kFrieren, {}}});
        QCOMPARE(seen_, (QStringList{u"anime "_s + kFrieren, u"No quedan descargas con error"_s}));
        click(Kind::Retry, {{kFrieren, {}}, {kBebop, {}}});
        QCOMPARE(seen_, (QStringList{u"downloads"_s, u"No quedan descargas con error"_s}));
        fail(kFrieren, 12);
        f_.manager->cancelSeries(kFrieren);
        click(Kind::Retry, {{kFrieren, {}}});
        QCOMPARE(seen_, (QStringList{u"anime "_s + kFrieren, u"No quedan descargas con error"_s}));
    }

    void tryingAgainWithTheQueueStoppedShowsIt() {
        fail(kFrieren, 12);
        f_.manager->setQueueRunning(false);
        click(Kind::Retry, {{kFrieren, {}}});
        QCOMPARE(seen_, QStringList{u"downloads"_s});
        QCOMPARE(f_.taskFor(kFrieren, 12)->state, TaskState::Queued);
    }

    void tryingAgainWhatCannotBeShowsIt() {
        fail(kFrieren, 12);
        f_.restart(false); // nothing moves in this profile
        click(Kind::Retry, {{kFrieren, {}}});
        QCOMPARE(seen_, QStringList{u"downloads"_s});
    }

    void theFolderOrWhyItDoesNotOpen() {
        click(Kind::Folder);
        QCOMPARE(seen_, QStringList{u"folder"_s});
        folder_there_ = false; // on a drive that is not plugged in
        click(Kind::Folder);
        QCOMPARE(seen_, (QStringList{u"downloads"_s, u"El disco no está conectado."_s}));
    }

    void anUpdateThatIsNoLongerThereShowsWhatThereIs() {
        click(Kind::ApplyUpdate);
        QCOMPARE(seen_, QStringList{u"restart"_s});
        click(Kind::DownloadUpdate);
        QVERIFY(seen_.isEmpty()); // its end makes a notice
        update_ready_ = false;
        for (const auto kind : {Kind::ApplyUpdate, Kind::DownloadUpdate}) {
            click(kind);
            QCOMPARE(seen_, QStringList{u"updates"_s});
        }
    }
};

QTEST_GUILESS_MAIN(NoticeActionsTest)
#include "notice_actions_test.moc"
