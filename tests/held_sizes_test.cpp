#include "downloads/held_sizes.h"

#include "support/sized_videos.h"

#include <QSignalSpy>
#include <QTest>

using namespace animehub;
using namespace animehub::testing;
using Answer = downloads::HeldSizes::Answer;
using Place = SizedVideos::Place;

// How much what is left for later takes: asked of its servers only while somebody looks, and never
// downloading any of it.
class HeldSizesTest final : public QObject {
    Q_OBJECT

    FakeDownloadFixture f_;
    std::unique_ptr<SizedVideos> videos_;
    std::unique_ptr<downloads::HeldSizes> sizes_;

    void leave(const QString& slug, const QList<double>& numbers) {
        QVERIFY(
            f_.manager->enqueueMany(slug, numbers, titleOf(slug), downloads::TaskOrigin::Manual));
    }
    [[nodiscard]] downloads::Task task(const QString& slug, double number) const {
        return f_.manager->activeTaskFor(slug, number).value_or(downloads::Task{});
    }
    [[nodiscard]] Answer answer(const QString& slug, double number) const {
        return sizes_->answer(task(slug, number));
    }

private slots:
    void init() {
        f_.init();
        f_.enqueueStartsQueue = false;
        videos_ = std::make_unique<SizedVideos>(f_);
        videos_->serve();
        sizes_ =
            std::make_unique<downloads::HeldSizes>(*f_.manager, *f_.api, *f_.mega, *f_.pixeldrain);
    }
    void cleanup() {
        sizes_.reset();
        f_.cleanup();
        videos_.reset();
    }

    // One request for each series, whatever its episodes, and nothing at all with nobody looking.
    void nothingIsAskedUntilSomebodyLooks() {
        videos_->put(kFrieren, {1, 2, 3}, {Place::Mega});
        videos_->put(kBebop, {1}, {Place::Pixeldrain});
        leave(kFrieren, {1, 2, 3});
        leave(kBebop, {1});
        QTest::qWait(50);
        QCOMPARE(f_.server->requests().size(), 0);
        QCOMPARE(answer(kFrieren, 1), Answer::Pending);

        sizes_->setLooking(true);
        QTRY_COMPARE(answer(kBebop, 1), Answer::Sized);
        for (const auto number : {1, 2, 3}) {
            QCOMPARE(answer(kFrieren, number), Answer::Sized);
            QCOMPARE(task(kFrieren, number).bytesTotal, 300'000'000);
        }
        QCOMPARE(task(kBebop, 1).bytesTotal, 200'000'000);
        QCOMPARE(videos_->asked.size(), 2);
        QCOMPARE(videos_->requests("/cs"), 3);
        QCOMPARE(f_.manager->heldCount(), 4); // still there, and nothing of it on the disk
        QCOMPARE(f_.engine->addCount(), 0);

        // A size stays, also after a restart: it is not asked for again.
        sizes_.reset();
        f_.restart();
        sizes_ =
            std::make_unique<downloads::HeldSizes>(*f_.manager, *f_.api, *f_.mega, *f_.pixeldrain);
        sizes_->setLooking(true);
        QTest::qWait(50);
        QCOMPARE(answer(kFrieren, 2), Answer::Sized);
        QCOMPARE(videos_->asked.size(), 2);

        // One that comes while it is on view is looked for; once it is not, no more.
        videos_->put(kDandadan, {1, 2}, {Place::Mega});
        leave(kDandadan, {1});
        QTRY_COMPARE(answer(kDandadan, 1), Answer::Sized);
        sizes_->setLooking(false);
        leave(kDandadan, {2});
        QTest::qWait(50);
        QCOMPARE(answer(kDandadan, 2), Answer::Pending);
        QCOMPARE(videos_->asked.size(), 3);
    }

    // The next server answers for the one that does not have it; one that says no size leaves it
    // without, and none at all is what the person has to know.
    void eachServerIsAskedInTurn() {
        videos_->put(kFrieren, {1}, {Place::MegaGone, Place::Pixeldrain});
        videos_->put(kFrieren, {2}, {Place::MegaGone, Place::Mp4Upload});
        videos_->put(kFrieren, {3}, {Place::MegaGone});
        leave(kFrieren, {1, 2, 3, 4});
        sizes_->setLooking(true);
        QTRY_COMPARE(answer(kFrieren, 3), Answer::Missing);
        QCOMPARE(answer(kFrieren, 1), Answer::Sized);
        QCOMPARE(task(kFrieren, 1).bytesTotal, 200'000'000);
        QCOMPARE(answer(kFrieren, 2), Answer::Unsized);
        QCOMPARE(answer(kFrieren, 4), Answer::Missing); // nobody has it
        QCOMPARE(videos_->asked.size(), 1);
        QVERIFY(!videos_->asked.first().contains(u"refresh"));

        // Looked for again, the API does not answer from what it knew.
        videos_->put(kFrieren, {4}, {Place::Mega});
        sizes_->lookAgain({task(kFrieren, 3).id, task(kFrieren, 4).id});
        QTRY_COMPARE(answer(kFrieren, 4), Answer::Sized);
        QCOMPARE(answer(kFrieren, 3), Answer::Missing);
        QCOMPARE(videos_->asked.size(), 2);
        QVERIFY(videos_->asked.last().value(u"refresh").toBool());
        QCOMPARE(videos_->asked.last().value(u"episodeNumbers").toArray().size(), 2);
    }

    // The order is the person's.
    void theFirstServerIsTheirs() {
        f_.providers = {api::Provider::Pixeldrain, api::Provider::Mega};
        videos_->put(kFrieren, {1}, {Place::Mega, Place::Pixeldrain});
        leave(kFrieren, {1});
        sizes_->setLooking(true);
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Sized);
        QCOMPARE(task(kFrieren, 1).bytesTotal, 200'000'000);
        QCOMPARE(videos_->requests("/cs"), 0);
    }

    // No answer is not an absence: nothing is told of the episode, and it is tried later.
    void withoutNetworkNothingIsDecided() {
        videos_->put(kFrieren, {1, 2}, {Place::Mega});
        leave(kFrieren, {1, 2});
        videos_->apiStatus = 503;
        sizes_->setLooking(true);
        QTRY_VERIFY(sizes_->offline());
        QCOMPARE(answer(kFrieren, 1), Answer::Pending);
        QTest::qWait(50);
        QCOMPARE(videos_->asked.size(), 1); // not over and over

        videos_->apiStatus = 200;
        videos_->megaStatus = 503;
        sizes_->lookAgain({});
        QTRY_VERIFY(videos_->requests("/cs") > 0);
        QTRY_VERIFY_WITH_TIMEOUT(sizes_->offline(), 20'000); // MEGA is asked a few times
        QCOMPARE(answer(kFrieren, 1), Answer::Pending);
    }

    // Other servers may have what these did not.
    void otherServersAreAskedAgain() {
        f_.providers = {api::Provider::Mega};
        videos_->put(kFrieren, {1}, {Place::MegaGone, Place::Pixeldrain});
        videos_->put(kFrieren, {2}, {Place::Mega});
        leave(kFrieren, {1, 2});
        sizes_->setLooking(true);
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Missing);
        QTRY_COMPARE(answer(kFrieren, 2), Answer::Sized);
        f_.providers = {};
        sizes_->serversChanged();
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Missing);
        f_.providers = {api::Provider::Mega, api::Provider::Pixeldrain};
        sizes_->serversChanged();
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Sized);
        QCOMPARE(task(kFrieren, 1).bytesTotal, 200'000'000);
        QTRY_COMPARE(answer(kFrieren, 2), Answer::Sized);

        // A size that is known says nothing of the servers there are now, one after another.
        f_.providers = {api::Provider::Pixeldrain};
        sizes_->serversChanged();
        QCOMPARE(answer(kFrieren, 2), Answer::Pending);
        QTRY_COMPARE(answer(kFrieren, 2), Answer::Missing);
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Sized);
        QCOMPARE(task(kFrieren, 2).bytesTotal, 300'000'000);
        // Looked for again, it is not taken for found.
        sizes_->lookAgain({task(kFrieren, 2).id});
        QCOMPARE(answer(kFrieren, 2), Answer::Pending);
        QTRY_COMPARE(answer(kFrieren, 2), Answer::Missing);
        f_.providers = {api::Provider::Mega};
        sizes_->serversChanged();
        QTRY_COMPARE(answer(kFrieren, 2), Answer::Sized);
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Missing);
        // At another server it takes what that one says.
        videos_->put(kFrieren, {2}, {Place::Pixeldrain});
        f_.providers = {api::Provider::Pixeldrain};
        sizes_->serversChanged();
        QTRY_COMPARE(answer(kFrieren, 2), Answer::Sized);
        QCOMPARE(task(kFrieren, 2).bytesTotal, 200'000'000);

        // Changed while they are being asked, what they answer does not count.
        f_.providers = {api::Provider::Mega};
        videos_->put(kBebop, {1}, {Place::MegaGone, Place::Pixeldrain});
        leave(kBebop, {1});
        QCOMPARE(answer(kBebop, 1), Answer::Pending);
        f_.providers = {api::Provider::Pixeldrain};
        sizes_->serversChanged();
        QTRY_COMPARE(answer(kBebop, 1), Answer::Sized);

        // Not even the size it gives.
        f_.providers = {api::Provider::Mega};
        videos_->put(kDandadan, {1}, {Place::Mega});
        QSignalSpy linked(sizes_.get(), &downloads::HeldSizes::changed);
        leave(kDandadan, {1});
        QVERIFY(linked.wait()); // and MEGA is asked for it
        f_.providers = {api::Provider::Pixeldrain};
        sizes_->serversChanged();
        QTRY_COMPARE(task(kDandadan, 1).bytesTotal, 300'000'000);
        QTRY_COMPARE(answer(kDandadan, 1), Answer::Missing);
    }

    // The answer that comes once it has started, or is out, says nothing of it if it is left for
    // later again.
    void anAnswerThatComesLateIsForgotten() {
        videos_->put(kFrieren, {1}, {Place::MegaGone});
        leave(kFrieren, {1});
        const auto first = task(kFrieren, 1);
        sizes_->setLooking(true); // asked
        const auto out = f_.manager->removeAll({first.id});
        QSignalSpy answered(sizes_.get(), &downloads::HeldSizes::changed);
        QVERIFY(answered.wait());
        QCOMPARE(videos_->asked.size(), 1);
        videos_->put(kFrieren, {1}, {Place::Mega});
        QCOMPARE(f_.manager->putBack(out), 1);
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Sized);

        // So does the one of its server.
        videos_->put(kBebop, {1}, {Place::MegaGone});
        QSignalSpy linked(sizes_.get(), &downloads::HeldSizes::changed);
        leave(kBebop, {1});
        QVERIFY(linked.wait());
        const auto gone = f_.manager->removeAll({task(kBebop, 1).id});
        QVERIFY(linked.wait());
        videos_->put(kBebop, {1}, {Place::Mega});
        QCOMPARE(f_.manager->putBack(gone), 1);
        QTRY_COMPARE(answer(kBebop, 1), Answer::Sized);
    }

    // Started or taken out while it is asked for, it is not looked at any more.
    void whatLeavesIsForgotten() {
        videos_->put(kFrieren, {1, 2}, {Place::MegaGone});
        leave(kFrieren, {1, 2});
        sizes_->setLooking(true);
        QTRY_COMPARE(answer(kFrieren, 2), Answer::Missing);
        const auto first = task(kFrieren, 1);
        const auto out = f_.manager->removeAll({first.id});
        QCOMPARE(sizes_->answer(first), Answer::Pending);
        videos_->put(kFrieren, {1}, {Place::Mega});
        QCOMPARE(f_.manager->putBack(out), 1);
        QTRY_COMPARE(answer(kFrieren, 1), Answer::Sized);
    }
};

QTEST_MAIN(HeldSizesTest)
#include "held_sizes_test.moc"
