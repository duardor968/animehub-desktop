#include "util/in_pool.h"

#include <QCoreApplication>
#include <QProcess>
#include <QSemaphore>
#include <QTest>
#include <QThread>

#include <cstring>

using namespace animehub;

class InPoolTest : public QObject {
    Q_OBJECT
private slots:
    void theAnswerComesToWhoAsked() {
        QObject receiver;
        QThread* thread = nullptr;
        int answer = 0;
        util::inPool(
            &receiver, [] { return QThread::currentThread(); },
            [&](QThread* worker) {
                thread = worker;
                answer = 7;
                QCOMPARE(QThread::currentThread(), receiver.thread());
            });
        QTRY_COMPARE(answer, 7);
        QVERIFY(thread != receiver.thread());
    }

    // This program again, that ends with a disk that never answers.
    void nobodyWaitsForWhatNeverAnswers() {
        QProcess program;
        program.start(QCoreApplication::applicationFilePath(), {QStringLiteral("stuck")});
        const bool ended = program.waitForFinished(10'000);
        if (!ended) {
            program.kill();
            program.waitForFinished();
        }
        QVERIFY(ended);
        QCOMPARE(program.exitStatus(), QProcess::NormalExit);
        QCOMPARE(program.exitCode(), 5);
    }
};

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    if (argc == 2 && std::strcmp(argv[1], "stuck") == 0) {
        QSemaphore reading;
        QObject receiver;
        util::inPool(
            &receiver,
            [&reading] {
                reading.release();
                QSemaphore().acquire();
                return 0;
            },
            [](int) {});
        reading.acquire();
        return 5;
    }
    InPoolTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "in_pool_test.moc"
