#include "app/library_turn.h"
#include "backup/restore.h"
#include "platform/file_lock.h"
#include "platform/file_use.h"
#include "update/ahpack.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <cstdio>
#include <iostream>
#include <string>
#include <thread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace animehub;
using namespace std::chrono_literals;
using app::StartRequest;
using app::Turn;
using platform::FileLock;

namespace {

void say(const QByteArray& line) {
    std::fwrite(line.constData(), 1, static_cast<std::size_t>(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

// Another AnimeHub, in its own process, doing one by one what the test tells it to.
int beAnother(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto data = app.arguments().at(2);
    FileLock lock(app::lockPath(data));
    QFile library(backup::libraryPath(data));
    QLocalServer server;
    QObject::connect(&server, &QLocalServer::newConnection, &app, [&] {
        while (auto* socket = server.nextPendingConnection()) {
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [&, socket] {
                const auto message = socket->readAll();
                say("got " + message.trimmed());
                if (message.contains("quit")) {
                    server.close();
                }
            });
        }
    });
    const auto obey = [&](const std::string& order) {
        if (order == "lock") {
            say(lock.take() == FileLock::Take::Taken ? "done" : "no lock");
            return;
        }
        if (order == "open") {
            say(library.open(QIODevice::ReadWrite) ? "done" : "no library");
            return;
        }
        if (order == "listen") {
            QLocalServer::removeServer(app::instanceName(data));
            say(server.listen(app::instanceName(data)) ? "done" : "no server");
            return;
        }
        if (order == "start") {
            StartRequest start{.data = data,
                               .installFolder = QCoreApplication::applicationDirPath()};
            say(app::takeLibrary(lock, start) == Turn::Mine ? "mine" : "elsewhere");
            return;
        }
#ifdef Q_OS_WIN
        if (order == "show") { // off the screen and without a button in the taskbar
            CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"AnimeHub",
                            WS_POPUP | WS_VISIBLE, -32000, -32000, 10, 10, nullptr, nullptr,
                            nullptr, nullptr);
        }
#endif
        if (order == "exit") {
            QCoreApplication::quit();
        }
        say("done");
        if (order == "hang") {
            std::this_thread::sleep_for(1h);
        }
    };
    std::thread orders([&] {
        std::string order;
        while (std::getline(std::cin, order)) {
            if (!order.empty() && order.back() == '\r') {
                order.pop_back();
            }
            QMetaObject::invokeMethod(&app, [&obey, order] { obey(order); }, Qt::QueuedConnection);
        }
        std::_Exit(0); // the test is gone, however it ended: hung or not, so is this one
    });
    orders.detach();
    const int code = QCoreApplication::exec();
    std::fflush(stdout);
    std::_Exit(code);
}

class Another {
public:
    explicit Another(const QString& data, const QString& program = {}) {
        process_.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        process_.start(program.isEmpty() ? QCoreApplication::applicationFilePath() : program,
                       {QStringLiteral("--another"), data});
    }
    ~Another() {
        process_.kill();
        process_.waitForFinished();
    }
    Another(const Another&) = delete;
    Another& operator=(const Another&) = delete;

    void tell(const QByteArray& order) {
        process_.write(order + '\n');
    }
    bool does(const QByteArray& order) {
        tell(order);
        return hears("done");
    }
    // Whether its next line is this one.
    bool hears(const QByteArray& line) {
        while (!process_.canReadLine()) {
            if (!process_.waitForReadyRead(20'000)) {
                return false;
            }
        }
        const auto read = process_.readLine().trimmed();
        if (read != line) {
            qWarning("heard «%s»", read.constData());
        }
        return read == line;
    }
    bool ends() {
        return process_.state() == QProcess::NotRunning || process_.waitForFinished(20'000);
    }
    [[nodiscard]] bool runs() const {
        return process_.state() == QProcess::Running;
    }
    void kill() {
        process_.kill();
    }

private:
    QProcess process_;
};

#ifdef Q_OS_WIN
// In the place of the updater, or of the program that opens AnimeHub once an update ends: writes
// what it is asked.
int beTheUpdater(int argc, char** argv, const QString& name) {
    const QCoreApplication app(argc, argv);
    QSaveFile asked(QCoreApplication::applicationDirPath() + u'/' + name);
    const auto order = QCoreApplication::arguments().sliced(1).join(u'\n').toUtf8();
    return asked.open(QIODevice::WriteOnly) && asked.write(order) == order.size() && asked.commit()
               ? 0
               : 1;
}

// The message that the system shows for an AnimeHub that has ended.
HWND systemMessage() {
    const auto box = FindWindowW(L"#32770", L"AnimeHub");
    return box != nullptr && IsWindowVisible(box) != FALSE ? box : nullptr;
}
#endif

void write(const QString& path, const QByteArray& content) {
    QFile file(path);
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly) &&
            file.write(content) == content.size());
}

// Presses a button of the dialog that a wait shows, once there is one; what it says goes to `said`.
void answer(const QString& button, QString* said, QObject* context) {
    auto* look = new QTimer(context);
    QObject::connect(look, &QTimer::timeout, look, [look, button, said] {
        const auto windows = QApplication::topLevelWidgets();
        for (auto* window : windows) {
            auto* box = qobject_cast<QMessageBox*>(window);
            if (box == nullptr || !box->isVisible()) {
                continue;
            }
            *said = box->text() + u'\n' + box->informativeText();
            const auto buttons = box->buttons();
            for (auto* candidate : buttons) {
                *said += u'\n' + candidate->text();
                if (candidate->text() == button) {
                    look->stop();
                    QTimer::singleShot(0, candidate, &QAbstractButton::click);
                }
            }
            return;
        }
    });
    look->start(20ms);
}

} // namespace

class LibraryTurnTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> temp_;
    QString data_;

    [[nodiscard]] StartRequest opened() const {
        return {.data = data_, .message = app::kShowMessage, .asks = true};
    }
    // Whether anybody could take the library now.
    [[nodiscard]] bool isFree() const {
        FileLock lock(app::lockPath(data_));
        return lock.take() == FileLock::Take::Taken;
    }

private slots:
    void init() {
        temp_ = std::make_unique<QTemporaryDir>();
        QVERIFY(temp_->isValid());
        data_ = temp_->filePath(QStringLiteral("data"));
        write(backup::libraryPath(data_), "library");
    }

    void theLockIsFreeAsSoonAsItsProcessEnds() {
        Another first(data_);
        QVERIFY(first.does("lock"));
        FileLock lock(app::lockPath(data_));
        QCOMPARE(lock.take(), FileLock::Take::Busy);
        first.kill();
        QVERIFY(first.ends());
        QTRY_COMPARE(lock.take(), FileLock::Take::Taken);
        QCOMPARE(lock.take(), FileLock::Take::Taken);
        QVERIFY(!isFree());
        lock.release();
        QVERIFY(isFree());
    }

    void aLockThatCannotBeMadeIsNotATakenOne() {
        FileLock lock(temp_->filePath(QStringLiteral("nowhere/animehub.lock")));
        QCOMPARE(lock.take(), FileLock::Take::Failed);
        QVERIFY(!lock.error().isEmpty());
        StartRequest start{.data = temp_->filePath(QStringLiteral("nowhere")),
                           .message = app::kShowMessage};
        QCOMPARE(app::takeLibrary(lock, start), Turn::Failed);
    }

#ifndef Q_OS_WIN
    void aLockThatRootLeftIsAsGood() {
        write(app::lockPath(data_), {});
        QVERIFY(QFile::setPermissions(app::lockPath(data_), QFileDevice::ReadOwner));
        FileLock lock(app::lockPath(data_));
        QCOMPARE(lock.take(), FileLock::Take::Taken);
        QVERIFY(!isFree());
    }
    // Whatever that account keeps from the others in the rest of its files.
    void theLockIsForEveryAccount() {
        const auto mode = [this] {
            struct stat file{};
            return ::stat(QFile::encodeName(app::lockPath(data_)).constData(), &file) == 0
                       ? int(file.st_mode & 0777)
                       : -1;
        };
        const auto before = ::umask(0027);
        FileLock lock(app::lockPath(data_));
        const auto taken = lock.take();
        ::umask(before);
        QCOMPARE(taken, FileLock::Take::Taken);
        QCOMPARE(mode(), 0666);
        // One made before the lock was for everybody.
        lock.release();
        QCOMPARE(::chmod(QFile::encodeName(app::lockPath(data_)).constData(), 0644), 0);
        QCOMPARE(lock.take(), FileLock::Take::Taken);
        QCOMPARE(mode(), 0666);
    }
    // Left by another account in a shared folder, it would open to all of them a file of this one.
    void aLinkIsNoLock() {
        const auto own = temp_->filePath(QStringLiteral("own"));
        write(own, "private");
        QCOMPARE(::chmod(QFile::encodeName(own).constData(), 0600), 0);
        QVERIFY(QFile::link(own, app::lockPath(data_)));
        FileLock lock(app::lockPath(data_));
        QCOMPARE(lock.take(), FileLock::Take::Failed);
        QVERIFY(!lock.error().isEmpty());
        struct stat file{};
        QCOMPARE(::stat(QFile::encodeName(own).constData(), &file), 0);
        QCOMPARE(file.st_mode & 0777, 0600U);
    }
    // In a folder like /tmp the system refuses to open it as a new file, and a folder of the
    // network locks nothing for who cannot write.
    void theLockOfAnotherAccountIsWrittenInAFolderLikeTmp() {
        const auto path = QFile::encodeName(app::lockPath(data_));
        write(app::lockPath(data_), {});
        if (::chown(path.constData(), 65534, 65534) != 0) {
            QSKIP("only root can give a file away");
        }
        QCOMPARE(::chmod(path.constData(), 0666), 0);
        QCOMPARE(::chmod(QFile::encodeName(data_).constData(), 01777), 0);
        FileLock lock(app::lockPath(data_));
        QCOMPARE(lock.take(), FileLock::Take::Taken);
        const auto files = QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::Files);
        int how = -1;
        for (const auto& file : files) {
            if (QFile::symLinkTarget(QStringLiteral("/proc/self/fd/") + file) ==
                app::lockPath(data_)) {
                how = ::fcntl(file.toInt(), F_GETFL);
            }
        }
        QCOMPARE(how & O_ACCMODE, O_RDWR);
    }
#endif

    void aSecondStartWaitsForTheFirstToListen() {
        Another first(data_);
        QVERIFY(first.does("lock"));
        QTimer::singleShot(400ms, this, [&first] { first.tell("listen"); });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
        QVERIFY(first.hears("done"));
        QVERIFY(first.hears("got show"));
        first.kill();
        QVERIFY(first.ends());
        QTRY_VERIFY(isFree()); // the second one never had it
    }

    void aSecondStartOpensWhatTheFirstLeaves() {
        Another first(data_);
        QVERIFY(first.does("lock"));
        QTimer::singleShot(400ms, this, [&first] { first.tell("exit"); });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(!isFree());
    }

    void theOneThatListensIsToldWhatTheStartWasFor_data() {
        QTest::addColumn<QByteArray>("message");
        QTest::addColumn<QByteArray>("heard");
        QTest::newRow("quit") << app::kQuitMessage << QByteArray("got quit");
        QTest::newRow("sign-in") << app::kSignInMessage + "animehub://anilist#a=b\n"
                                 << QByteArray("got sign-in animehub://anilist#a=b");
    }
    void theOneThatListensIsToldWhatTheStartWasFor() {
        QFETCH(QByteArray, message);
        QFETCH(QByteArray, heard);
        Another first(data_);
        QVERIFY(first.does("lock"));
        QVERIFY(first.does("listen"));
        FileLock lock(app::lockPath(data_));
        StartRequest start{.data = data_, .message = message};
        QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
        QVERIFY(first.hears(heard));
    }

    // The versions before 1.0 have no lock.
    void anEarlierVersionThatIsOpenGoesOn() {
        Another earlier(data_);
        QVERIFY(earlier.does("open"));
        QVERIFY(earlier.does("listen"));
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
        QVERIFY(earlier.hears("got show"));
        QVERIFY(isFree());
    }

    // It does not listen any more, but it still writes in the library.
    void anEarlierVersionThatIsLeavingIsWaitedFor() {
        Another earlier(data_);
        QVERIFY(earlier.does("open"));
        bool left = false;
        QTimer::singleShot(600ms, this, [&] {
            left = true;
            earlier.tell("exit");
        });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(left);
        QVERIFY(!platform::isFileInUse(backup::libraryPath(data_)));
    }

    void afterAnUpdateTheEarlierVersionLeaves() {
        Another earlier(data_);
        QVERIFY(earlier.does("open"));
        QVERIFY(earlier.does("listen"));
        bool left = false;
        QTimer::singleShot(800ms, this, [&] {
            left = true;
            earlier.tell("exit");
        });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.updated = true;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(left);
        QVERIFY(earlier.hears("got quit"));
        QVERIFY(!platform::isFileInUse(backup::libraryPath(data_)));
        QVERIFY(!isFree());
    }

    // As one that waits for a folder in a computer that is off.
    void anEarlierVersionThatDoesNotAnswerIsAskedAbout() {
        Another earlier(data_);
        QVERIFY(earlier.does("open"));
        QVERIFY(earlier.does("listen"));
        QVERIFY(earlier.does("hang"));
        FileLock lock(app::lockPath(data_));
        const app::TurnLimits limits{.leaving = 300ms};
        QString said;
        QObject context;
        answer(QStringLiteral("Cancelar"), &said, &context);
        auto start = opened();
        start.updated = true;
        QCOMPARE(app::takeLibrary(lock, start, limits), Turn::Elsewhere);
        QVERIFY2(said.startsWith(QStringLiteral("La versión anterior de AnimeHub sigue abierta.\n"
                                                "AnimeHub 1.0.0 se abrirá")),
                 qPrintable(said));
        QVERIFY(earlier.runs());

        answer(QStringLiteral("Forzar cierre"), &said, &context);
        auto again = opened();
        again.updated = true;
        QCOMPARE(app::takeLibrary(lock, again, limits), Turn::Mine);
        QVERIFY(earlier.ends());
    }

    void theOneWithTheLibraryThatDoesNotAnswerIsAskedAbout() {
        Another first(data_);
        QVERIFY(first.does("lock"));
        QVERIFY(first.does("hang"));
        FileLock lock(app::lockPath(data_));
        const app::TurnLimits limits{.starting = 300ms};
        // Nobody to ask: it gives up, and the library is still the other's.
        StartRequest hidden{.data = data_};
        QCOMPARE(app::takeLibrary(lock, hidden, limits), Turn::Elsewhere);
        QString said;
        QObject context;
        answer(QStringLiteral("Forzar cierre"), &said, &context);
        auto start = opened();
        QCOMPARE(app::takeLibrary(lock, start, limits), Turn::Mine);
        QVERIFY2(said.startsWith(QStringLiteral("AnimeHub ya está abierto, pero no responde.")),
                 qPrintable(said));
        QVERIFY(first.ends());
    }

    // No process of AnimeHub that can be seen has it: this one leaves itself out.
    void theOneOfAnotherAccountCannotBeForced() {
        FileLock other(app::lockPath(data_));
        QCOMPARE(other.take(), FileLock::Take::Taken);
        FileLock lock(app::lockPath(data_));
        QString said;
        QObject context;
        answer(QStringLiteral("Cancelar"), &said, &context);
        auto start = opened();
        QCOMPARE(app::takeLibrary(lock, start, {.starting = 300ms}), Turn::Elsewhere);
        QVERIFY2(said.startsWith(QStringLiteral("AnimeHub está abierto con esta biblioteca en "
                                                "otra cuenta o en otro equipo.")) &&
                     !said.contains(QStringLiteral("Forzar cierre")),
                 qPrintable(said));
    }

    // The dialog goes by itself when there is nothing left to wait for.
    void theDialogGoesWithTheWait() {
        Another first(data_);
        QVERIFY(first.does("lock"));
        FileLock lock(app::lockPath(data_));
        QTimer look;
        connect(&look, &QTimer::timeout, this, [&] {
            const auto windows = QApplication::topLevelWidgets();
            for (const auto* window : windows) {
                if (window->isVisible()) {
                    look.stop();
                    first.tell("listen");
                    return;
                }
            }
        });
        look.start(20ms);
        auto start = opened();
        QCOMPARE(app::takeLibrary(lock, start, {.starting = 300ms}), Turn::Elsewhere);
        QVERIFY(first.hears("done"));
        QVERIFY(first.hears("got show"));
        const auto windows = QApplication::topLevelWidgets();
        QVERIFY(std::ranges::none_of(windows, [](const QWidget* w) { return w->isVisible(); }));
    }

    // Asked for once the library is this one's, and before anything opens it.
    void anUpdateLeftReadyIsPutFirst() {
        QString version = QStringLiteral("1.0.1");
        int asked = 0;
        auto start = opened();
        start.installFolder = temp_->filePath(QStringLiteral("install"));
        start.putUpdate = [&]() -> std::optional<QString> {
            ++asked;
            return isFree() || version.isEmpty() ? std::nullopt : std::optional(version);
        };
#ifdef Q_OS_WIN
        write(start.installFolder + QStringLiteral("/.update/plan.json"), "{}");
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(),
                            start.installFolder + QStringLiteral("/AnimeHubUpdater.exe")));
#endif
        {
            FileLock lock(app::lockPath(data_));
            QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
            QVERIFY(isFree());
        }
        QCOMPARE(asked, 1);
#ifdef Q_OS_WIN
        QFile order(start.installFolder + QStringLiteral("/.update/asked.txt"));
        QTRY_VERIFY(order.exists());
        QVERIFY(order.open(QIODevice::ReadOnly));
        QVERIFY(order.readAll().startsWith("--open-once-updated\n1.0.1\n"));
#endif
        // The one that the updater starts is the new one. What the updater has still to go back
        // with stays: it is not known yet whether this one is well.
        const auto plan = start.installFolder + QStringLiteral("/.update/plan.json");
        const QByteArray with_copies = R"({"newVersion":"1.0.1","dbBackupPath":"a"})";
        write(plan, with_copies);
        start.updated = true;
        {
            FileLock lock(app::lockPath(data_));
            QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        }
        QCOMPARE(asked, 1);
        QFile there(plan);
        QVERIFY(there.open(QIODevice::ReadOnly));
        QCOMPARE(there.readAll(), with_copies);
        there.close();
        QVERIFY(there.remove());
        // Nothing to put.
        start.updated = false;
        version.clear();
        FileLock lock(app::lockPath(data_));
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QCOMPARE(asked, 2);
    }

#ifdef Q_OS_WIN
    void aCopyThatTheUpdaterMovedAsideIsWaitedFor() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto aside = install + QStringLiteral("/.update/backup");
        QVERIFY(QDir().mkpath(aside));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(),
                            aside + QStringLiteral("/AnimeHub.exe")));
        // It has just been opened: it neither has the library nor listens yet.
        Another earlier(data_, aside + QStringLiteral("/AnimeHub.exe"));
        QVERIFY(earlier.does("starting"));
        bool left = false;
        QTimer::singleShot(600ms, this, [&] {
            left = true;
            earlier.tell("exit");
        });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(left);
        QVERIFY(!QFileInfo::exists(aside));
    }

    void aCopyThatTheUpdaterMovedAsideIsToldToQuit_data() {
        QTest::addColumn<QByteArray>("has");
        QTest::addColumn<bool>("updated");
        QTest::newRow("before 1.0, by the icon") << QByteArray("open") << false;
        QTest::newRow("with the lock, by the updater") << QByteArray("lock") << true;
        QTest::newRow("with the lock, by the icon") << QByteArray("lock") << false;
    }
    void aCopyThatTheUpdaterMovedAsideIsToldToQuit() {
        QFETCH(QByteArray, has);
        QFETCH(bool, updated);
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto aside = install + QStringLiteral("/.update/backup");
        QVERIFY(QDir().mkpath(aside));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(),
                            aside + QStringLiteral("/AnimeHub.exe")));
        Another earlier(data_, aside + QStringLiteral("/AnimeHub.exe"));
        QVERIFY(earlier.does(has));
        QVERIFY(earlier.does("listen"));
        QTimer::singleShot(600ms, this, [&earlier] { earlier.tell("exit"); });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        start.updated = updated;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(earlier.hears("got quit"));
    }

    // The new version has the library already, and the one before is still leaving.
    void theNewOneBesideACopyMovedAsideGoesOn() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto aside = install + QStringLiteral("/.update/backup");
        QVERIFY(QDir().mkpath(aside));
        const auto program = QStringLiteral("/AnimeHub.exe");
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), aside + program));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), install + program));
        Another earlier(data_, aside + program);
        QVERIFY(earlier.does("show"));
        Another first(data_, install + program);
        QVERIFY(first.does("lock"));
        QVERIFY(first.does("listen"));
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
        QVERIFY(first.hears("got show"));
    }

    // It has another profile, or could not open the library and says so: 0.7.1 opened twice.
    void aCopyWithAWindowAndWithoutTheLibraryIsNotWaitedFor() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto aside = install + QStringLiteral("/.update/backup");
        QVERIFY(QDir().mkpath(aside));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(),
                            aside + QStringLiteral("/AnimeHub.exe")));
        Another earlier(data_, aside + QStringLiteral("/AnimeHub.exe"));
        QVERIFY(earlier.does("show"));
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        // With its limit out of reach: the test would not end.
        bool asked = false; // the updater would find it in its way
        start.putUpdate = [&asked]() -> std::optional<QString> {
            asked = true;
            return std::nullopt;
        };
        QCOMPARE(app::takeLibrary(lock, start, {.starting = 1h}), Turn::Mine);
        QVERIFY(!asked);
        QVERIFY(earlier.runs());
        earlier.tell("exit");
        QVERIFY(earlier.ends());
        lock.release();
        // What it did not let be removed goes at the next start.
        QVERIFY(QFileInfo::exists(aside));
        auto next = opened();
        next.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, next), Turn::Mine);
        QVERIFY(!QFileInfo::exists(aside));
    }

    // Opened just before the updater changed it, it gets here once that has ended. The new version,
    // with the lock, waits for it to leave, and does not listen yet.
    void aStartMovedAsideGivesWayToTheOneInItsPlace_data() {
        QTest::addColumn<bool>("taken");
        QTest::addColumn<QByteArray>("there");
        QTest::addColumn<QString>("opens");
        const auto next = QStringLiteral("1.0.1");
        QTest::newRow("the new one has the lock") << true << QByteArray("1.0.1") << next;
        QTest::newRow("before the new one") << false << QByteArray("1.0.1") << next;
        // Which does not know what this one was opened with.
        QTest::newRow("the one before is back")
            << true << QByteArray("0.9.0") << QStringLiteral("1.0.0");
    }
    void aStartMovedAsideGivesWayToTheOneInItsPlace() {
        QFETCH(bool, taken);
        QFETCH(QByteArray, there);
        QFETCH(QString, opens);
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto program = install + QStringLiteral("/AnimeHub.exe");
        const auto running = install + QStringLiteral("/.update/backup/running");
        const auto self = QCoreApplication::applicationFilePath();
        write(install + QStringLiteral("/installed-manifest.json"),
              R"({"schemaVersion":1,"version":")" + there + R"("})");
        QVERIFY(QFile::copy(self, install + QStringLiteral("/AnimeHubUpdater.exe")));
        QVERIFY(QFile::copy(self, program));
        Another late(data_, program);
        QVERIFY(late.does("starting"));
        QVERIFY(QDir().mkpath(running));
        QVERIFY(QFile::rename(program, running + QStringLiteral("/AnimeHub.exe")));
        FileLock lock(app::lockPath(data_));
        QVERIFY(!taken || lock.take() == FileLock::Take::Taken);
        late.tell("start");
        QVERIFY(late.hears("elsewhere"));
        QVERIFY(taken || isFree());
        const auto asked = install + QStringLiteral("/.update/asked.txt");
        QTRY_VERIFY(QFileInfo::exists(asked));
        QFile file(asked);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(file.readAll()).split(u'\n').value(1), opens);
    }

    // It ends at once, with the updater still at work, and has AnimeHub opened later: as long as it
    // waited, the updater could not put back the files that it has loaded.
    void aStartWhileTheFolderIsUpdatedIsLeftForLater_data() {
        QTest::addColumn<bool>("asks");
        QTest::addColumn<bool>("possible");
        QTest::addColumn<QStringList>("options");
        QTest::addColumn<QStringList>("extra");
        QTest::addColumn<QString>("installs");
        const QStringList quiet(QStringLiteral("--quiet"));
        const QStringList hidden(QStringLiteral("--tray"));
        const auto mine = QStringLiteral("1.0.0");
        const auto next = QStringLiteral("1.0.1");
        QTest::newRow("the one before") << true << true << QStringList() << QStringList() << next;
        QTest::newRow("the new one") << true << true << QStringList() << QStringList() << mine;
        QTest::newRow("with the computer") << false << true << quiet << hidden << next;
        QTest::newRow("without the program that does it")
            << true << false << QStringList() << QStringList() << next;
    }
    void aStartWhileTheFolderIsUpdatedIsLeftForLater() {
        QFETCH(bool, asks);
        QFETCH(bool, possible);
        QFETCH(QStringList, options);
        QFETCH(QStringList, extra);
        QFETCH(QString, installs);
        const auto token = QStringLiteral("turn-test-%1").arg(QCoreApplication::applicationPid());
        const auto name = (QStringLiteral("Local\\AnimeHubUpdateHealthy_") + token).toStdWString();
        const HANDLE healthy = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
        QVERIFY(healthy != nullptr);
        const auto close = qScopeGuard([healthy] { CloseHandle(healthy); });
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto self = QCoreApplication::applicationFilePath();
        write(install + QStringLiteral("/.update/plan.json"),
              QStringLiteral(R"({"newVersion":"%1","verifyToken":"%2"})")
                  .arg(installs, token)
                  .toUtf8());
        QVERIFY(QFile::copy(self, install + QStringLiteral("/.update/AnimeHubUpdater-run.exe")));
        QVERIFY(!possible || QFile::copy(self, install + QStringLiteral("/AnimeHubUpdater.exe")));
        Another updater(data_, install + QStringLiteral("/.update/AnimeHubUpdater-run.exe"));
        QVERIFY(updater.does("updating"));
        QVERIFY(systemMessage() == nullptr);
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        start.asks = asks;
        QElapsedTimer took;
        took.start();
        QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
        QVERIFY2(took.durationElapsed() < 2500ms, qPrintable(QString::number(took.elapsed())));
        QVERIFY(updater.runs());
        QVERIFY(isFree());
        QCOMPARE(WaitForSingleObject(healthy, 0) == WAIT_OBJECT_0, installs == u"1.0.0");
        const auto asked = install + QStringLiteral("/.update/asked.txt");
        if (!possible) {
            QTRY_VERIFY(systemMessage() != nullptr);
            PostMessageW(systemMessage(), WM_CLOSE, 0, 0);
            QTRY_VERIFY(systemMessage() == nullptr);
            QVERIFY(!QFileInfo::exists(asked));
            return;
        }
        QTRY_VERIFY(QFileInfo::exists(asked));
        QFile file(asked);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto own = backup::restartArguments(QCoreApplication::arguments().sliced(1));
        QCOMPARE(QString::fromUtf8(file.readAll()).split(u'\n'),
                 QStringList({QStringLiteral("--open-once-updated"), installs}) + options +
                     QStringList(QStringLiteral("--")) + own + extra);
    }
    // The one with the library closes, and the update that it had ready begins.
    void aStartThatWaitedForTheOneThatUpdatesIsLeftForLater() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto self = QCoreApplication::applicationFilePath();
        const auto helper = install + QStringLiteral("/.update/AnimeHubUpdater-run.exe");
        write(install + QStringLiteral("/.update/plan.json"), R"({"newVersion":"1.0.1"})");
        QVERIFY(QFile::copy(self, helper));
        QVERIFY(QFile::copy(self, install + QStringLiteral("/AnimeHubUpdater.exe")));
        Another first(data_);
        QVERIFY(first.does("lock"));
        std::unique_ptr<Another> updater;
        QTimer::singleShot(400ms, this, [&] {
            updater = std::make_unique<Another>(data_, helper);
            QVERIFY(updater->does("updating"));
            first.tell("exit");
        });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
        QVERIFY(updater);
        QTRY_VERIFY(QFileInfo::exists(install + QStringLiteral("/.update/asked.txt")));
        QTRY_VERIFY(isFree());
    }
    // Were it to end too, nobody would open AnimeHub.
    void theOneTheUpdaterStartsOpens() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto helper = install + QStringLiteral("/.update/AnimeHubUpdater-run.exe");
        write(install + QStringLiteral("/.update/plan.json"), R"({"newVersion":"1.0.0"})");
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), helper));
        Another updater(data_, helper);
        QVERIFY(updater.does("updating"));
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        start.updated = true;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(updater.runs());
    }
    // A plan that nobody applies was left by an update that was cut short: it is ended now, and
    // AnimeHub opened later.
    void anUpdateThatWasCutShortIsEndedFirst_data() {
        QTest::addColumn<bool>("asks");
        QTest::newRow("by the icon") << true;
        QTest::newRow("with the computer") << false;
    }
    void anUpdateThatWasCutShortIsEndedFirst() {
        QFETCH(bool, asks);
        const auto again = qScopeGuard([] { qunsetenv("ANIMEHUB_UPDATE_RESUMED"); });
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto plan = install + QStringLiteral("/.update/plan.json");
        const auto kept = install + QStringLiteral("/.update/backup/one.dll");
        write(plan,
              QJsonDocument(QJsonObject{{QStringLiteral("oldVersion"), QStringLiteral("1.0.0")},
                                        {QStringLiteral("newVersion"), QStringLiteral("1.0.1")},
                                        { QStringLiteral("installDir"),
                                          install }})
                  .toJson());
        write(kept, "old");
        const auto updater = install + QStringLiteral("/AnimeHubUpdater.exe");
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), updater));
        const auto hash = update::computeFileSha256(updater);
        QVERIFY(hash);
        write(install + QStringLiteral("/installed-manifest.json"),
              R"({"schemaVersion":1,"version":"1.0.0","files":{"AnimeHubUpdater.exe":{"sha256":")" +
                  *hash + R"("}}})");
        const auto read = [&install](const QString& name) {
            QFile file(install + QStringLiteral("/.update/") + name);
            return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).split(u'\n')
                                                  : QStringList();
        };
        auto start = opened();
        start.installFolder = install;
        start.asks = asks;
        {
            FileLock lock(app::lockPath(data_));
            QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
            QVERIFY(isFree());
        }
        const auto hidden = asks ? QStringList() : QStringList(QStringLiteral("--tray"));
        QTRY_COMPARE(read(QStringLiteral("applied.txt")),
                     (QStringList{QStringLiteral("--apply"), plan, QStringLiteral("--resume")}) +
                         hidden);
        QTRY_VERIFY(!read(QStringLiteral("asked.txt")).isEmpty());
        const auto asked = read(QStringLiteral("asked.txt"));
        QCOMPARE(asked.first(2),
                 (QStringList{QStringLiteral("--open-once-updated"), QStringLiteral("1.0.1")}));
        QCOMPARE(asked.contains(QStringLiteral("--quiet")), !asks);
        QCOMPARE(asked.last() == u"--tray", !asks);
        QVERIFY(QFileInfo::exists(plan) && QFileInfo::exists(kept));

        // It did not end it: AnimeHub opens as it is, and keeps the files of before.
        FileLock lock(app::lockPath(data_));
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(QFileInfo::exists(plan) && QFileInfo::exists(kept));
    }
    // The one that has the library runs from the same folder.
    void anUpdateThatWasCutShortWaitsForTheOneThatIsOpen() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto plan = install + QStringLiteral("/.update/plan.json");
        write(plan,
              QJsonDocument(QJsonObject{{QStringLiteral("newVersion"), QStringLiteral("1.0.0")},
                                        { QStringLiteral("installDir"),
                                          install }})
                  .toJson());
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(),
                            install + QStringLiteral("/AnimeHubUpdater.exe")));
        Another first(data_);
        QVERIFY(first.does("lock"));
        QVERIFY(first.does("listen"));
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Elsewhere);
        QVERIFY(first.hears("got show"));
        QVERIFY(!qEnvironmentVariableIsSet("ANIMEHUB_UPDATE_RESUMED"));
        QVERIFY(QFileInfo::exists(plan));
    }
    // Whoever installed this version has done with it since.
    void anUpdateOfAnotherVersionIsForgotten() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto plan = install + QStringLiteral("/.update/plan.json");
        write(plan, R"({"newVersion":"1.0.1"})");
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(!QFileInfo::exists(plan));
    }
#endif
};

int main(int argc, char** argv) {
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));
    if (argc > 2 && std::string_view(argv[1]) == "--another") {
        return beAnother(argc, argv);
    }
#ifdef Q_OS_WIN
    if (argc > 2 && std::string_view(argv[1]) == "--open-once-updated") {
        return beTheUpdater(argc, argv, QStringLiteral("asked.txt"));
    }
    if (argc > 2 && std::string_view(argv[1]) == "--apply") {
        return beTheUpdater(argc, argv, QStringLiteral("applied.txt"));
    }
#endif
    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    LibraryTurnTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "library_turn_test.moc"
