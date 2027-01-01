#include "library/disk_requests.h"
#include "util/in_pool.h"

#include <QMutex>
#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <QWaitCondition>

using namespace animehub;
using library::DiskRequests;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

namespace {

// Disks by the folder that is theirs: those that sleep answer when they are told to.
class Disks {
public:
    void sleep(const QString& folder) {
        const QMutexLocker lock(&mutex_);
        asleep_.insert(folder);
    }
    void wake(const QString& folder) {
        const QMutexLocker lock(&mutex_);
        asleep_.remove(folder);
        woken_.wakeAll();
    }
    [[nodiscard]] QStringList looks() const {
        const QMutexLocker lock(&mutex_);
        return looks_;
    }
    [[nodiscard]] bool sleeps() const {
        const QMutexLocker lock(&mutex_);
        return waiting_ > 0;
    }
    DiskRequests::Look lookAt(const DiskRequests::Paths& paths) {
        return [this, paths] {
            {
                const QMutexLocker lock(&mutex_);
                looks_.append(paths.folders.join(u'+'));
                ++waiting_;
                while (std::ranges::any_of(paths.folders, [this](const QString& folder) {
                    return asleep_.contains(folder);
                })) {
                    woken_.wait(&mutex_);
                }
                --waiting_;
            }
            return [this](const std::function<void()>& act) {
                if (act) {
                    ++depth;
                    act();
                    --depth;
                }
                return true;
            };
        };
    }

    int depth = 0; // what runs with what was found

private:
    mutable QMutex mutex_;
    QWaitCondition woken_;
    QSet<QString> asleep_;
    QStringList looks_;
    int waiting_ = 0;
};

} // namespace

class DiskRequestsTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<Disks> disks_;
    std::unique_ptr<DiskRequests> requests_;
    std::unique_ptr<QObject> who_;
    QList<std::chrono::nanoseconds> waited_; // what the window gave each time
    std::chrono::milliseconds takes_{0};     // how long the window has waited when it is answered
    QStringList done_;
    QString known_; // the disk that what runs now has found

    // That one, that appends its name when it is done.
    DiskRequests::Request request(const QString& name, const QString& disk = u"a"_s) {
        return {.who = who_.get(), .paths = {.folders = {disk}}, .act = [this, name] {
                    QCOMPARE(QThread::currentThread(), thread());
                    QVERIFY(disks_->depth > 0);
                    done_.append(name);
                }};
    }
    // Nothing is on its way any more, but for what sleeps.
    void turns() {
        for (int turn = 0; turn < 5; ++turn) {
            QTest::qWait(1);
        }
    }

private slots:
    void init() {
        disks_ = std::make_unique<Disks>();
        who_ = std::make_unique<QObject>();
        waited_.clear();
        done_.clear();
        known_.clear();
        takes_ = 0ms;
        requests_ = std::make_unique<DiskRequests>(
            [this](const auto& paths) { return disks_->lookAt(paths); },
            [this](const auto& paths) { return paths.folders.contains(known_); },
            [this](QSemaphore& answered, std::chrono::nanoseconds at_most) {
                waited_.append(at_most);
                QThread::sleep(takes_);
                while (!answered.tryAcquire(1, 1)) {
                    if (disks_->sleeps()) {
                        return false;
                    }
                }
                return true;
            });
    }
    void cleanup() {
        for (const auto& disk : {u"a"_s, u"b"_s, u"c"_s}) {
            disks_->wake(disk);
        }
        requests_.reset();
        util::pool().waitForDone();
    }

    void aDiskThatIsAwakeTakesNoTurn() {
        QVERIFY(requests_->ask(request(u"one"_s)));
        QCOMPARE(done_, QStringList{u"one"_s});
        QCOMPARE(disks_->looks(), QStringList{u"a"_s});
        turns();
        QCOMPARE(done_, QStringList{u"one"_s});
        QCOMPARE(disks_->depth, 0);
    }

    void oneThatSleepsIsWaitedForHere() {
        disks_->sleep(u"a"_s);
        QVERIFY(!requests_->ask(request(u"one"_s)));
        turns();
        QCOMPARE(done_, QStringList{});
        // Another disk is not kept by it.
        QVERIFY(requests_->ask(request(u"other"_s, u"b"_s)));
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, (QStringList{u"other"_s, u"one"_s}));
    }

    // What it was asked for is no more, or whoever asked: it is not done.
    void whatNoLongerStandsIsNotDone() {
        disks_->sleep(u"a"_s);
        bool stands = true;
        auto one = request(u"one"_s);
        one.stands = [&stands] { return stands; };
        auto two = request(u"two"_s);
        two.stands = [&stands] { return !stands; };
        QObject other;
        auto three = request(u"three"_s);
        three.who = &other;
        requests_->ask(three);
        requests_->ask(one);
        requests_->ask(two);
        who_.reset();
        stands = false;
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, QStringList{u"three"_s});
        who_ = std::make_unique<QObject>();
        one.who = two.who = who_.get();
        requests_->ask(one);
        requests_->ask(two);
        QCOMPARE(done_, (QStringList{u"three"_s, u"two"_s}));
    }

    // Of what has a name the last one counts, by whoever asked for it; the rest, each one.
    void theLastOfItsNameIsDone() {
        disks_->sleep(u"a"_s);
        QObject other;
        const auto named = [this](const QString& name, const QString& disk = u"a"_s) {
            auto one = request(name, disk);
            one.what = u"play"_s;
            return one;
        };
        requests_->ask(named(u"first"_s));
        auto others = named(u"other's"_s);
        others.who = &other;
        requests_->ask(others);
        requests_->ask(request(u"each"_s));
        requests_->ask(request(u"one"_s));
        requests_->ask(named(u"second"_s));
        QVERIFY(requests_->waits(who_.get(), u"play"_s) && requests_->waits(&other, u"play"_s));
        QVERIFY(!requests_->waits(this, u"play"_s));
        QVERIFY(!requests_->waits(who_.get(), u"none"_s));
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, (QStringList{u"other's"_s, u"each"_s, u"one"_s, u"second"_s}));
        QVERIFY(!requests_->waits(who_.get(), u"play"_s));

        // One that is done at once takes the place of the one that waited.
        disks_->sleep(u"a"_s);
        done_.clear();
        requests_->ask(named(u"asleep"_s));
        turns(); // on a loaded computer it may have taken the patience of this one
        QVERIFY(requests_->ask(named(u"awake"_s, u"b"_s)));
        disks_->wake(u"a"_s);
        turns();
        QCOMPARE(done_, QStringList{u"awake"_s});
    }

    // What one asks for while the rest of its own disk still has to be done is done too: that look
    // was given already.
    void whatIsAskedMeanwhileIsDoneToo() {
        disks_->sleep(u"a"_s);
        auto first = request(u"first"_s);
        first.act = [this] {
            done_.append(u"first"_s);
            requests_->ask(request(u"asked by it"_s));
        };
        requests_->ask(first);
        requests_->ask(request(u"second"_s));
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, (QStringList{u"first"_s, u"asked by it"_s, u"second"_s}));
    }

    // In a line, each one waits for the one before, and its disk is asked when its turn comes.
    void aLineGoesInOrder() {
        disks_->sleep(u"a"_s);
        const auto in_line = [this](const QString& name, const QString& disk) {
            auto one = request(name, disk);
            one.line = u"line"_s;
            return one;
        };
        requests_->ask(in_line(u"one"_s, u"a"_s));
        QVERIFY(!requests_->ask(in_line(u"two"_s, u"b"_s)));
        QVERIFY(!requests_->ask(in_line(u"three"_s, u"b"_s)));
        turns();
        QCOMPARE(disks_->looks(), QStringList{u"a"_s});
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, (QStringList{u"one"_s, u"two"_s, u"three"_s}));
        QCOMPARE(disks_->looks(), (QStringList{u"a"_s, u"b"_s, u"b"_s}));
    }

    // The first of a line is replaced, or whoever asked for it is gone: the line goes on.
    void aLineLosesItsFirst_data() {
        QTest::addColumn<bool>("gone");
        QTest::newRow("replaced") << false;
        QTest::newRow("gone") << true;
    }
    void aLineLosesItsFirst() {
        QFETCH(const bool, gone);
        disks_->sleep(u"a"_s);
        auto other = std::make_unique<QObject>();
        auto first = request(u"first"_s);
        first.who = other.get();
        first.what = u"name"_s;
        first.line = u"line"_s;
        requests_->ask(first);
        auto next = request(u"next"_s, u"b"_s);
        next.line = u"line"_s;
        requests_->ask(next);
        if (gone) {
            other.reset();
        } else {
            auto again = request(u"again"_s, u"b"_s);
            again.who = other.get();
            again.what = u"name"_s;
            requests_->ask(again);
        }
        QTRY_VERIFY(done_.contains(u"next"_s));
        QCOMPARE(done_.contains(u"again"_s), !gone);
        QVERIFY(!done_.contains(u"first"_s));
    }

    // However many disks are asked in a turn, the window gives them one measure; and none to one
    // that is being waited for already.
    void theWindowWaitsOnceInATurn() {
        takes_ = 3ms;
        for (int count = 0; count < 8; ++count) {
            requests_->ask(request(u"one"_s));
        }
        QVERIFY(!waited_.isEmpty() && waited_.size() <= 3);
        QCOMPARE(waited_.first(), std::chrono::nanoseconds(DiskRequests::kPatience));
        QCOMPARE_LE(waited_.value(1, waited_.first()),
                    waited_.first() - (waited_.size() > 1 ? 3ms : 0ms));
        QTRY_COMPARE(done_.size(), 8);
        waited_.clear();
        requests_->ask(request(u"one"_s));
        QCOMPARE(waited_, QList<std::chrono::nanoseconds>{DiskRequests::kPatience});

        turns();
        waited_.clear();
        disks_->sleep(u"a"_s);
        requests_->ask(request(u"asleep"_s));
        turns();
        auto file = request(u"a file of it"_s);
        file.paths = {.files = {u"a/1.mp4"_s}, .folders = {u"b"_s}};
        requests_->ask(file);
        turns();
        QCOMPARE(waited_.size(), 1);
        requests_->ask(request(u"other"_s, u"c"_s));
        QCOMPARE(waited_.size(), 2);
    }

    // The same disks are asked once for all that wait for them.
    void theSameLookServesAll() {
        disks_->sleep(u"a"_s);
        for (int count = 0; count < 5; ++count) {
            requests_->ask(request(QString::number(count)));
        }
        turns();
        QCOMPARE(disks_->looks(), QStringList{u"a"_s});
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, (QStringList{u"0"_s, u"1"_s, u"2"_s, u"3"_s, u"4"_s}));
    }

    // A repeated named request reuses the in-flight look and does not make the window wait twice.
    void aReplacedRequestSharesItsLook() {
        disks_->sleep(u"a"_s);
        for (int count = 0; count < 5; ++count) {
            auto one = request(QString::number(count));
            one.what = u"play"_s;
            QVERIFY(!requests_->ask(std::move(one)));
        }
        turns();
        QCOMPARE(disks_->looks(), QStringList{u"a"_s});
        QCOMPARE(waited_.size(), 1);
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, QStringList{u"4"_s});

        // One whose requester is already gone is ignored.
        auto gone = request(u"gone"_s);
        gone.who = nullptr;
        QVERIFY(requests_->ask(std::move(gone)));
        QCOMPARE(done_, QStringList{u"4"_s});
    }

    // A look whose disk knowledge changed before it answered asks again off-thread.
    void aStaleLookAsksAgain() {
        bool stale = true;
        int looks = 0;
        DiskRequests fresh(
            [&looks, &stale](const auto&) {
                return [&looks, &stale] {
                    ++looks;
                    const bool outdated = std::exchange(stale, false);
                    return [outdated](const std::function<void()>& act) {
                        if (outdated) {
                            return false;
                        }
                        if (act) {
                            act();
                        }
                        return true;
                    };
                };
            },
            [](const auto&) { return false; },
            [](QSemaphore&, std::chrono::nanoseconds) { return false; });
        bool ran = false;
        QVERIFY(!fresh.ask(
            {.who = who_.get(), .paths = {.folders = {u"a"_s}}, .act = [&ran] { ran = true; }}));
        QTRY_VERIFY(ran);
        QCOMPARE(looks, 2);
    }

    // What is done asks for something else, in the place of one that waits too.
    void whatIsDoneAsksForMore() {
        disks_->sleep(u"a"_s);
        auto one = request(u"one"_s);
        one.act = [this] {
            done_.append(u"one"_s);
            auto more = request(u"more"_s, u"b"_s);
            more.what = u"name"_s;
            QVERIFY(requests_->ask(more));
        };
        requests_->ask(one);
        auto two = request(u"two"_s);
        two.what = u"name"_s;
        requests_->ask(two);
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_.size(), 2);
        turns();
        QCOMPARE(done_, (QStringList{u"one"_s, u"more"_s}));
    }

    // What was found for what runs now is not looked for again: it is done at once, but in its
    // line.
    void whatIsKnownIsNotLookedFor() {
        known_ = u"a"_s;
        auto one = request(u"one"_s);
        one.act = [this] { done_.append(u"one"_s); };
        disks_->sleep(u"b"_s);
        auto first = request(u"first"_s, u"b"_s);
        first.what = u"name"_s;
        requests_->ask(first);
        one.what = first.what;
        QVERIFY(requests_->ask(one));
        QVERIFY(!requests_->waits(who_.get(), first.what)); // in its place
        one.stands = [] { return false; };
        QVERIFY(requests_->ask(one));
        QCOMPARE(done_, QStringList{u"one"_s});
        first.line = u"line"_s;
        requests_->ask(first);
        auto next = request(u"next"_s);
        next.line = first.line;
        QVERIFY(!requests_->ask(next));
        QTRY_COMPARE(disks_->looks(), QStringList{u"b"_s});
        disks_->wake(u"b"_s);
        QTRY_COMPARE(done_, (QStringList{u"one"_s, u"first"_s, u"next"_s}));
    }

    // AnimeHub closes: what waits is not done, and nobody is told that it waits.
    void whatWaitsIsDropped() {
        QSignalSpy awaited(requests_.get(), &DiskRequests::awaited);
        disks_->sleep(u"a"_s);
        auto one = request(u"one"_s);
        one.asked = true;
        requests_->ask(one);
        QTRY_COMPARE(awaited.size(), 1);
        requests_->drop();
        QCOMPARE(awaited.size(), 2);
        disks_->wake(u"a"_s);
        turns();
        QCOMPARE(done_, QStringList{});
    }

    // The person is told that a disk is waited for only when it takes long, while there is
    // something of theirs that waits.
    void thePersonIsTold() {
        QSignalSpy awaited(requests_.get(), &DiskRequests::awaited);
        const auto asked = [this](const QString& disk, QObject* who) {
            auto one = request(u"asked"_s, disk);
            one.asked = true;
            one.who = who;
            return one;
        };
        disks_->sleep(u"a"_s);
        disks_->sleep(u"b"_s);
        requests_->ask(request(u"nobody's"_s));
        QTest::qWait(DiskRequests::kSaid + 50ms);
        QCOMPARE(awaited.size(), 0);
        auto other = std::make_unique<QObject>();
        QElapsedTimer since;
        since.start();
        requests_->ask(asked(u"a"_s, who_.get()));
        requests_->ask(asked(u"b"_s, other.get()));
        QTRY_COMPARE(awaited.size(), 1);
        QCOMPARE_GE(since.durationElapsed(), DiskRequests::kSaid);
        QVERIFY(awaited.last().first().toBool());
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_.size(), 2);
        QCOMPARE(awaited.size(), 1); // the other one still waits
        other.reset();
        QCOMPARE(awaited.size(), 2);
        QVERIFY(!awaited.last().first().toBool());

        // One that does not take long, though another did before it: each one has its time.
        disks_->sleep(u"a"_s);
        requests_->ask(asked(u"a"_s, who_.get()));
        disks_->sleep(u"c"_s);
        requests_->ask(asked(u"c"_s, who_.get()));
        disks_->wake(u"a"_s);
        disks_->wake(u"c"_s);
        QTRY_COMPARE(done_.size(), 4);
        QTest::qWait(DiskRequests::kSaid + 50ms);
        QCOMPARE(awaited.size(), 2);
    }

    // Empty paths run immediately without reusing a sleeping round or dropping act().
    void emptyPathsStillRunAndDoNotReuseSleepingRound() {
        disks_->sleep(u"a"_s);
        requests_->ask(request(u"asleep"_s, u"a"_s));
        bool ran = false;
        QVERIFY(requests_->ask(
            {.who = who_.get(), .what = u"empty"_s, .paths = {}, .act = [&ran] { ran = true; }}));
        QVERIFY(ran);
        QCOMPARE(disks_->looks(), QStringList{u"a"_s});
        disks_->wake(u"a"_s);
        QTRY_COMPARE(done_, QStringList{u"asleep"_s});
    }

    // Cancelling or invalidating an asked request clears awaited() while the disk is still asleep.
    void aCancelledOrDeadRequestStopsWaiting() {
        QSignalSpy awaited(requests_.get(), &DiskRequests::awaited);
        disks_->sleep(u"a"_s);
        auto one = request(u"one"_s, u"a"_s);
        one.what = u"openFolder"_s;
        one.asked = true;
        requests_->ask(one);
        QTRY_COMPARE(awaited.size(), 1);
        QVERIFY(awaited.last().first().toBool());
        requests_->cancel(who_.get(), u"openFolder"_s);
        QCOMPARE(awaited.size(), 2);
        QVERIFY(!awaited.last().first().toBool());
        disks_->wake(u"a"_s);
        turns();
        QCOMPARE(done_, QStringList{});

        // A request whose stands() turns false stops waiting as soon as tell() rechecks.
        disks_->sleep(u"a"_s);
        bool stands = true;
        auto two = request(u"two"_s, u"a"_s);
        two.asked = true;
        two.stands = [&stands] { return stands; };
        requests_->ask(two);
        QTRY_COMPARE(awaited.size(), 3);
        QVERIFY(awaited.last().first().toBool());
        stands = false;
        auto other = std::make_unique<QObject>();
        auto ping = request(u"ping"_s, u"a"_s);
        ping.who = other.get();
        requests_->ask(ping);
        other.reset();
        QCOMPARE(awaited.size(), 4);
        QVERIFY(!awaited.last().first().toBool());
        disks_->wake(u"a"_s);
        turns();
        QCOMPARE(done_, QStringList{});
    }
};

QTEST_GUILESS_MAIN(DiskRequestsTest)
#include "disk_requests_test.moc"
