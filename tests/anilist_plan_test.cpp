#include "integrations/anilist_plan.h"
#include "integrations/anilist_sign_in.h"

#include <QSignalSpy>
#include <QTest>

using namespace animehub::integrations::anilist;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

// What is told and what is not, and how the browser comes back: the parts without a network.
class AniListPlanTest final : public QObject {
    Q_OBJECT

private slots:
    void episodesAsAniListCountsThem_data() {
        QTest::addColumn<int>("first");
        QTest::addColumn<int>("last");
        QTest::addColumn<int>("watched"); // -1: none
        QTest::addColumn<int>("there");   // its episodes; 0: not known
        QTest::addColumn<bool>("finished");
        QTest::addColumn<int>("progress"); // -1: nothing can be said
        QTest::newRow("plain") << 1 << 12 << 5 << 12 << true << 5;
        QTest::newRow("none") << 1 << 12 << -1 << 12 << true << 0;
        QTest::newRow("prologue apart") << 0 << 12 << 5 << 12 << true << 5;
        QTest::newRow("prologue counted") << 0 << 12 << 5 << 13 << true << 6;
        QTest::newRow("prologue, still airing") << 0 << 12 << 5 << 13 << false << 5;
        QTest::newRow("only the prologue") << 0 << 12 << 0 << 12 << true << 0;
        QTest::newRow("only the prologue is out") << 0 << 0 << 0 << 12 << false << 0;
        QTest::newRow("a film numbered 0") << 0 << 0 << 0 << 1 << true << 1;
        QTest::newRow("goes on from the first season") << 13 << 24 << 15 << 12 << true << 3;
        QTest::newRow("goes on, airing") << 13 << 13 << 13 << 12 << false << 1;
        QTest::newRow("goes on, not known there") << 13 << 16 << 14 << 0 << false << 2;
        QTest::newRow("goes on, one more than there") << 25 << 37 << 25 << 12 << true << 1;
        QTest::newRow("counted on there too") << 25 << 37 << 25 << 50 << true << 1;
        QTest::newRow("everything, one more than there") << 1 << 14 << 14 << 13 << true << 13;
        QTest::newRow("past the last one there") << 1 << 24 << 13 << 12 << true << -1;
        QTest::newRow("past it, airing") << 1 << 14 << 14 << 12 << false << -1;
        QTest::newRow("not known there") << 1 << 14 << 14 << 0 << true << 14;
    }

    void episodesAsAniListCountsThem() {
        QFETCH(int, first);
        QFETCH(int, last);
        QFETCH(int, watched);
        QFETCH(int, there);
        QFETCH(bool, finished);
        QFETCH(int, progress);
        LocalWork work;
        work.title.finished = finished;
        work.firstNumber = first;
        work.lastNumber = last;
        if (watched >= 0) {
            work.watchedThrough = watched;
        }
        QCOMPARE(progressOf(work, {{.id = 1, .episodes = there}}).value_or(-1), progress);
    }

    // The browser is only opened when it can come back, and nothing is left behind.
    void browserComesBack() {
        int claims = 0;
        int releases = 0;
        bool can = false;
        SignIn sign_in({.clientId = u"4321"_s,
                        .claim =
                            [&] {
                                ++claims;
                                return can;
                            },
                        .release = [&] { ++releases; }});
        QSignalSpy authorized(&sign_in, &SignIn::authorized);
        QSignalSpy denied(&sign_in, &SignIn::denied);
        QCOMPARE(sign_in.page(), QUrl(u"https://anilist.co/api/v2/oauth/authorize?client_id=4321&"
                                      u"response_type=token"_s));
        QVERIFY(!sign_in.start());
        QVERIFY(!sign_in.isActive());
        QCOMPARE(releases, 0);

        const auto address =
            u"animehub://anilist#access_token=head.body.sig-_n&token_type=Bearer&expires_in=1"_s;
        sign_in.returned(address); // nobody asked for it
        QCOMPARE(authorized.count(), 0);
        can = true;
        QVERIFY(sign_in.start());
        sign_in.returned(u"animehub://anilist"_s);
        sign_in.returned(u"animehub://anilist#access_token=nonsense"_s);
        QVERIFY(sign_in.isActive());
        QCOMPARE(releases, 0);
        sign_in.returned(address);
        QCOMPARE(authorized.count(), 1);
        QCOMPARE(authorized.first().first().toByteArray(), "head.body.sig-_n");
        QVERIFY(!sign_in.isActive());
        QCOMPARE(releases, 1);
        sign_in.returned(address);
        QCOMPARE(authorized.count(), 1);

        QVERIFY(sign_in.start());
        sign_in.returned(u"animehub://anilist/?error=access_denied#state="_s);
        QCOMPARE(denied.count(), 1);
        QCOMPARE(releases, 2);
        QCOMPARE(claims, 3);
        QVERIFY(sign_in.start());
        sign_in.stop();
        sign_in.stop();
        QCOMPARE(releases, 3);
    }

    void nobodyComesBack() {
        int releases = 0;
        {
            SignIn sign_in({.clientId = u"1"_s, .patience = 30ms, .release = [&] { ++releases; }});
            QSignalSpy expired(&sign_in, &SignIn::expired);
            QVERIFY(sign_in.start());
            QTRY_COMPARE(expired.count(), 1);
            QVERIFY(!sign_in.isActive());
            QCOMPARE(releases, 1);
            QVERIFY(sign_in.start());
        }
        QCOMPARE(releases, 2); // closed halfway
    }

    void whatIsPasted() {
        QCOMPARE(SignIn::tokenIn(u" head.body.sig \n"_s), "head.body.sig");
        QCOMPARE(SignIn::tokenIn(u"animehub://anilist/#token_type=Bearer&access_token=a.b.c"_s),
                 "a.b.c");
        QVERIFY(!SignIn::tokenIn(u"https://anilist.co/home"_s));
        QVERIFY(!SignIn::tokenIn({}));
    }
};

QTEST_GUILESS_MAIN(AniListPlanTest)
#include "anilist_plan_test.moc"
