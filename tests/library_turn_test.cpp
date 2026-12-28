#include "app/library_turn.h"
#include "backup/restore.h"
#include "platform/file_lock.h"
#include "platform/file_use.h"

#include <QApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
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
#include <sys/stat.h>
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
        QCOMPARE(app::takeLibrary(lock, start, {.starting = 1h}), Turn::Mine);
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

    void aStartWhileTheFolderIsUpdatedWaitsForTheUpdater_data() {
        QTest::addColumn<QString>("installs"); // the version of the plan
        QTest::addColumn<QString>("leaves");   // the version in the folder once it ends
        QTest::addColumn<bool>("ends");
        QTest::addColumn<Turn>("turn");
        const auto mine = QStringLiteral("1.0.0");
        const auto other = QStringLiteral("0.7.1");
        QTest::newRow("the new one") << mine << mine << true << Turn::Mine;
        QTest::newRow("it goes back") << mine << other << true << Turn::Elsewhere;
        QTest::newRow("it goes back, held by this one")
            << mine << other << false << Turn::Elsewhere;
        QTest::newRow("the one before")
            << QStringLiteral("1.0.1") << QStringLiteral("1.0.1") << true << Turn::Again;
    }
    void aStartWhileTheFolderIsUpdatedWaitsForTheUpdater() {
        QFETCH(QString, installs);
        QFETCH(QString, leaves);
        QFETCH(bool, ends);
        QFETCH(Turn, turn);
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto helper = install + QStringLiteral("/.update/AnimeHubUpdater-run.exe");
        const auto token = QStringLiteral("turn-test-%1").arg(QCoreApplication::applicationPid());
        write(install + QStringLiteral("/.update/plan.json"),
              QJsonDocument(QJsonObject{{QStringLiteral("newVersion"), installs},
                                        {QStringLiteral("verifyToken"), token}})
                  .toJson());
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), helper));
        Another updater(data_, helper);
        QVERIFY(updater.does("updating"));
        const auto name = (QStringLiteral("Local\\AnimeHubUpdateHealthy_") + token).toStdWString();
        const HANDLE healthy = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
        QVERIFY(healthy != nullptr);
        bool open = false;
        QTimer::singleShot(600ms, this, [&] {
            open = !isFree(); // before the updater ends nobody has it
            write(install + QStringLiteral("/installed-manifest.json"),
                  QJsonDocument(QJsonObject{{QStringLiteral("schemaVersion"), 1},
                                            {QStringLiteral("version"), leaves},
                                            {QStringLiteral("releaseSeq"), 1},
                                            {QStringLiteral("files"), QJsonObject()}})
                      .toJson());
            if (ends) {
                updater.tell("exit");
            }
        });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start), turn);
        QVERIFY(!open);
        const bool told = WaitForSingleObject(healthy, 0) == WAIT_OBJECT_0;
        CloseHandle(healthy);
        QCOMPARE(told, installs == u"1.0.0");
        QCOMPARE(start.updated, turn == Turn::Mine);
        QCOMPARE(isFree(), turn != Turn::Mine);
        // One that came back before the updater was told to end would wait here in vain.
        QVERIFY(ends ? updater.ends() : updater.runs());
    }
    // As AnimeHub closes: at the end of the update nobody is started.
    void anUpdateThatStartsNobodyIsWaitedFor() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        const auto helper = install + QStringLiteral("/.update/AnimeHubUpdater-run.exe");
        write(install + QStringLiteral("/.update/plan.json"),
              R"({"newVersion":"1.0.0","verifyToken":"nobody"})");
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), helper));
        Another updater(data_, helper);
        QVERIFY(updater.does("updating"));
        QTimer::singleShot(900ms, this, [&updater] { updater.tell("exit"); });
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start, {.updating = 300ms}), Turn::Mine);
        QVERIFY(!start.updated);
    }
    // A plan that nobody applies was left by an update that was cut short.
    void anUpdateThatWasCutShortIsNotWaitedFor() {
        const auto install = temp_->filePath(QStringLiteral("install"));
        write(install + QStringLiteral("/.update/plan.json"), R"({"newVersion":"1.0.1"})");
        FileLock lock(app::lockPath(data_));
        auto start = opened();
        start.installFolder = install;
        QCOMPARE(app::takeLibrary(lock, start), Turn::Mine);
        QVERIFY(!start.updated);
    }
#endif
};

int main(int argc, char** argv) {
    if (argc > 2 && std::string_view(argv[1]) == "--another") {
        return beAnother(argc, argv);
    }
    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));
    LibraryTurnTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "library_turn_test.moc"
