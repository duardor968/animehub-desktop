#include "download_test_support.h"
#include "downloads/leftovers.h"
#include "folder_link.h"

#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <utility>

using namespace animehub;
using namespace animehub::downloads;
using namespace animehub::testing;
using namespace Qt::StringLiterals;

// What a cut transfer or decryption left goes at the next start, and nothing else does.
class LeftoversTest final : public QObject {
    Q_OBJECT

    // Out of the queue, with the search for its partial files over: one made meanwhile would be
    // taken for what it left.
    void cancelled() {
        f_.manager->cancelSeries(kFrieren);
        QTRY_VERIFY_WITH_TIMEOUT(f_.repository->abandoned()->isEmpty(), kDownloadTestTimeout);
    }

    FakeDownloadFixture f_;

private slots:
    void init() {
        f_.init();
        f_.manager->setQueueRunning(false);
    }

    void cleanup() {
        f_.cleanup();
    }

    void whatAnInterruptedDownloadLeftGoes() {
        const QStringList left{
            file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.aXbQzR"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.mega"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.mega.aria2"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 02.mkv.part"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 02.mkv.part.aria2"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 12.5.mp4.part"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 12.5.mp4.part.aria2"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 03 (2).mp4.KLmnoP"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 04.mp4.bcdfgh"_s),
            file(u"cowboy-bebop/Cowboy Bebop - 01.mp4.QwErTy"_s)}; // a folder of 0.6
        const auto video = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4"_s, "whole video");
        // Beside its finished video, a copy cut half-way is the beginning of it.
        const auto cut = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.zYxWvU"_s, "whole");
        QVERIFY(QFile::remove(left.first()));
        QCOMPARE(sweep(), left.size()); // the removed one, and `cut` in its place
        for (const auto& path : left) {
            QVERIFY2(!QFile::exists(path), qPrintable(path));
        }
        QVERIFY(!QFile::exists(cut));
        QVERIFY(QFile::exists(video));
        // The folder that held nothing else goes with it.
        QVERIFY(!QFileInfo::exists(f_.downloadsDir + u"/cowboy-bebop"_s));
        QVERIFY(QFileInfo::exists(f_.downloadsDir + u"/Sousou no Frieren"_s));
        QCOMPARE(sweep(), 0);
    }

    // aria2 writes its control file under another name first: ended right then, that is its trace.
    void whatAria2WasSavingGoesWithItsPartialFile() {
        const QStringList left{
            file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part.aria2__temp"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 02.mp4.mega"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 02.mp4.mega.aria2"_s),
            file(u"Sousou no Frieren/Sousou no Frieren - 02.mp4.mega.aria2__temp"_s)};
        QCOMPARE(sweep(), left.size());
        QVERIFY(!QFileInfo::exists(f_.downloadsDir + u"/Sousou no Frieren"_s));
    }

    // Red zone: the person's files, JDownloader's and other programs'.
    void whatIsNotAnimeHubsStays_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("beside"); // the video next to it, when there is one
        const auto row = [](const char* what, const QString& name, const QByteArray& beside = {}) {
            QTest::newRow(what) << name << beside;
        };
        const auto episode = u"Sousou no Frieren/Sousou no Frieren - 01"_s;
        row("a video", episode + u".mp4"_s);
        row("subtitles", episode + u".ass"_s);
        row("a copy by hand", episode + u".mp4.backup"_s, "a video longer than the copy");
        row("a copy by hand, alone", episode + u".mp4.backup"_s);
        row("a copy by hand, capitalised", episode + u".mp4.Backup"_s);
        row("a copy by hand, in capitals", episode + u".mp4.BACKUP"_s);
        row("a file of five letters", episode + u".mp4.aXbQz"_s);
        row("a file with digits", episode + u".mp4.aXb9zR"_s);
        row("random letters over another video", episode + u".mp4.aXbQzR"_s,
            "a video longer than the copy");
        row("a renamed partial", u"Sousou no Frieren/Frieren 01.mp4.part"_s);
        row("another title's in its folder", u"Sousou no Frieren/Cowboy Bebop - 01.mp4.part"_s);
        row("a partial of a second copy", episode + u" (2).mp4.part"_s);
        row("a browser's download", episode + u".mp4.crdownload"_s);
        row("aria2's of another program", episode + u".torrent.aria2"_s);
        row("what aria2 was saving for another program", episode + u".torrent.aria2__temp"_s);
        row("a folder AnimeHub did not make", u"Mis series/Sousou no Frieren - 01.mp4.part"_s);
        row("the download folder itself", u"Sousou no Frieren - 01.mp4.part"_s);
        row("JDownloader's folder", u"Sousou no Frieren/.jd-1/Sousou no Frieren - 01.mp4.part"_s);
        row("a folder inside", u"Sousou no Frieren/Extras/Sousou no Frieren - 01.mp4.part"_s);
    }
    void whatIsNotAnimeHubsStays() {
        QFETCH(QString, name);
        QFETCH(QByteArray, beside);
        const auto path = file(name, "its own bytes");
        if (!beside.isEmpty()) {
            file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4"_s, beside);
        }
        QCOMPARE(sweep(), 0);
        QVERIFY(QFile::exists(path));
    }

    // Red zone: a series moved to another disk behind a link. What it leads to, and the link, are
    // the person's; both ways to a folder, the work's name and the queue's record.
    void aFolderBehindALinkStaysWhole() {
        const auto real = f_.root->filePath(u"Other disk/Frieren"_s);
        QVERIFY(QDir().mkpath(real));
        QVERIFY(QDir().mkpath(f_.downloadsDir));
        const auto link = f_.downloadsDir + u"/Sousou no Frieren"_s;
        QVERIFY(linkFolder(real, link));
        QVERIFY(f_.enqueueMany(kFrieren, {2}));
        cancelled(); // its record
        const auto partial = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part"_s);
        file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part.aria2"_s);
        QCOMPARE(sweep(), 0);
        QVERIFY(QFile::exists(partial));
        QVERIFY(QFileInfo::exists(real + u"/Sousou no Frieren - 01.mp4.part"_s));

        // The link stays with nothing behind it, too.
        QVERIFY(QFile::remove(partial));
        QVERIFY(QFile::remove(partial + u".aria2"_s));
        QCOMPARE(sweep(), 0);
        QVERIFY(QFileInfo(link).isDir());
    }

    // Of a download to a folder that is no longer the one of downloads, nobody asks to tidy up.
    void anotherFolderStays() {
        const auto other = f_.root->filePath(u"Before"_s);
        const auto now = std::exchange(f_.downloadsDir, other);
        QVERIFY(f_.enqueueMany(kFrieren, {1}));
        cancelled();
        const auto partial = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part"_s);
        file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part.aria2"_s);
        f_.downloadsDir = now;
        QCOMPARE(sweep(), 0);
        QVERIFY(QFile::exists(partial));
    }

    // Red zone: a name is not enough. Another program's partial with the name of an episode stays;
    // with its record or aria2's control file, it is a transfer of ours.
    void aPartialWithoutATraceOfOursStays() {
        QVERIFY(f_.enqueueMany(kFrieren, {3}));
        cancelled();
        const auto foreign = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part"_s);
        const auto other = file(u"Sousou no Frieren/Sousou no Frieren - 02.mp4.mega"_s);
        const auto recorded = file(u"Sousou no Frieren/Sousou no Frieren - 03.mp4.mega"_s);
        QCOMPARE(sweep(), 1);
        QVERIFY(!QFile::exists(recorded));
        QVERIFY(QFile::exists(foreign) && QFile::exists(other));
        file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.part.aria2"_s);
        QCOMPARE(sweep(), 2);
        QVERIFY(!QFile::exists(foreign));
        QVERIFY(QFile::exists(other));
    }

    void aFileInUseStays() {
        const auto path = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.aXbQzR"_s);
        QFile open(path);
        QVERIFY(open.open(QIODevice::ReadWrite));
        QCOMPARE(sweep(), 0);
        QVERIFY(QFile::exists(path));
        open.close();
        QCOMPARE(sweep(), 1);
    }

    // Red zone: what a download in the queue goes on from.
    void aDownloadInTheQueueKeepsItsPartialFiles() {
        QVERIFY(f_.enqueueMany(kFrieren, {1, 2, 3}));
        const auto id = f_.taskFor(kFrieren, 2)->id;
        f_.manager->pause(id);
        QList<QString> kept;
        for (const auto* number : {"01", "02", "03"}) {
            const auto base =
                u"Sousou no Frieren/Sousou no Frieren - "_s + QLatin1StringView(number);
            kept.append(file(base + u".mp4.mega"_s));
            kept.append(file(base + u".mp4.mega.aria2"_s));
        }
        const auto copy = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.aXbQzR"_s);
        const auto other = file(u"Sousou no Frieren/Sousou no Frieren - 04.mp4.mega"_s);
        file(u"Sousou no Frieren/Sousou no Frieren - 04.mp4.mega.aria2"_s);
        QCOMPARE(sweep(), 3); // a decryption always starts again
        QVERIFY(!QFile::exists(copy));
        QVERIFY(!QFile::exists(other));
        for (const auto& path : kept) {
            QVERIFY2(QFile::exists(path), qPrintable(path));
        }
    }

    void anEpisodeQueuedWhileTheDiskIsReadKeepsThem() {
        QVERIFY(f_.enqueueMany(kFrieren, {2})); // the folder is the series'
        const auto path = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.mega"_s);
        QSignalSpy swept(f_.manager.get(), &DownloadManager::leftoversSwept);
        f_.manager->sweepLeftovers();
        QVERIFY(f_.enqueueMany(kFrieren, {1})); // before its answer is read
        QTRY_COMPARE_WITH_TIMEOUT(swept.size(), 1, kDownloadTestTimeout);
        QCOMPARE(swept.first().first().toInt(), 0);
        QVERIFY(QFile::exists(path));
    }

    void aProfileWithoutTransfersRemovesNothing() {
        const auto path = file(u"Sousou no Frieren/Sousou no Frieren - 01.mp4.mega"_s);
        f_.restart(false);
        QSignalSpy swept(f_.manager.get(), &DownloadManager::leftoversSwept);
        f_.manager->sweepLeftovers();
        QVERIFY(!swept.wait(50));
        QVERIFY(QFile::exists(path));
    }

    // The copy a real decryption cut half-way leaves, by its real name.
    void theNameOfARealDecryptionIsRecognised() {
        const auto video =
            QDir(f_.downloadsDir).filePath(u"Sousou no Frieren/Sousou no Frieren - 01.mp4"_s);
        for (int attempt = 0; attempt < 50; ++attempt) {
            QVERIFY(QDir().mkpath(QFileInfo(video).absolutePath()));
            QString left;
            {
                QSaveFile copy(video);
                QVERIFY(copy.open(QIODevice::WriteOnly));
                const auto names = QFileInfo(video).dir().entryList(QDir::Files);
                if (names.isEmpty()) {
                    QSKIP("This system gives the copy no name: a cut one leaves nothing.");
                }
                QCOMPARE(names.size(), 1);
                left = QFileInfo(video).dir().filePath(names.first());
                copy.cancelWriting();
                QVERIFY(!copy.commit());
            }
            FakeTransferEngine::writeBytes(left, "half");
            const auto letters = left.sliced(left.lastIndexOf(u'.') + 1);
            // One in thousands reads as a word: it stays, which costs only its room.
            const bool word =
                letters.sliced(1) == letters.sliced(1).toLower() || letters == letters.toUpper();
            if (!word) {
                QCOMPARE(sweep(), 1);
            }
            QFile::remove(left);
        }
    }

private:
    QString file(const QString& name, const QByteArray& bytes = "x") {
        const auto path = QDir(f_.downloadsDir).filePath(name);
        FakeTransferEngine::writeBytes(path, bytes);
        return path;
    }

    int sweep() {
        QSignalSpy swept(f_.manager.get(), &DownloadManager::leftoversSwept);
        f_.manager->sweepLeftovers();
        return swept.wait(kDownloadTestTimeout) ? swept.first().first().toInt() : -1;
    }
};

QTEST_GUILESS_MAIN(LeftoversTest)
#include "leftovers_test.moc"
