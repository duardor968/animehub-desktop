#include "integrations/anilist_match.h"

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace animehub::integrations::anilist;
using namespace Qt::StringLiterals;

namespace {

// What AniList answered to these searches on 2026-12-23, asked by hand (fixtures/anilist).
class Searches {
public:
    Searches() {
        QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/anilist/searches.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            qFatal("missing fixture");
        }
        const auto root = QJsonDocument::fromJson(file.readAll()).object();
        for (const auto& value : root.value(u"media").toArray()) {
            if (const auto media = readMedia(value.toObject())) {
                media_.insert(media->id, *media);
            }
        }
        // AniList takes capitals and small letters alike.
        for (const auto& [text, ids] : root.value(u"searches").toObject().asKeyValueRange()) {
            searches_.insert(text.toString().toCaseFolded(), ids.toArray());
        }
    }

    // As the service does: one search after another until the answer is sure.
    [[nodiscard]] Decision decideFor(const Title& work) const {
        QList<Media> found;
        Decision decision;
        for (const auto& search : searchesFor(work)) {
            for (const auto& id : searches_.value(search.toCaseFolded())) {
                found.append(media_.value(id.toInt()));
            }
            decision = decide(work, found);
            if (decision.sure) {
                break;
            }
        }
        return decision;
    }

private:
    QHash<int, Media> media_;
    QHash<QString, QJsonArray> searches_;
};

Title tv(const QString& title, int year, int episodes, const QString& other = {}) {
    return {.title = title,
            .alternativeTitle = other,
            .category = u"TV Anime"_s,
            .startYear = year,
            .episodeCount = episodes,
            .wholeEpisodes = episodes,
            .finished = true};
}

Title as(const QString& category, Title title) {
    title.category = category;
    return title;
}

QList<int> idsOf(const Candidate& parts) {
    QList<int> ids;
    for (const auto& media : parts) {
        ids.append(media.id);
    }
    return ids;
}

Media media(int id, const QString& title, int year, int episodes, const QString& format = u"TV"_s) {
    return {.id = id,
            .title = title,
            .names = {title},
            .format = format,
            .year = year,
            .episodes = episodes};
}

} // namespace

class AniListMatchTest final : public QObject {
    Q_OBJECT

private slots:
    // Animes as this app's catalog names them, next to what AniList has.
    void realWorks_data() {
        QTest::addColumn<Title>("work");
        QTest::addColumn<bool>("sure");
        QTest::addColumn<QList<int>>("ids"); // of the first candidate; empty: none at all

        using Ids = QList<int>;
        // One season here, two there.
        auto prologue = tv(u"Mushoku Tensei II: Isekai Ittara Honki Dasu"_s, 2023, 24);
        prologue.wholeEpisodes = 25; // from 0 to 24
        QTest::newRow("split season") << tv(u"Mushoku Tensei: Isekai Ittara Honki Dasu"_s, 2021, 23)
                                      << true << Ids{108465, 127720};
        QTest::newRow("split season with a prologue") << prologue << true << Ids{146065, 166873};
        QTest::newRow("split second season")
            << tv(u"Re:Zero kara Hajimeru Isekai Seikatsu 2nd Season"_s, 2020, 25) << true
            << Ids{108632, 119661};
        QTest::newRow("split within a year")
            << tv(u"Tensei shitara Slime Datta Ken 2nd Season"_s, 2021, 24) << true
            << Ids{108511, 116742};
        QTest::newRow("split without a season number")
            << tv(u"Dr. Stone: New World"_s, 2023, 22) << true << Ids{131518, 162670};
        QTest::newRow("split web series, found by its other title")
            << as(u"ONA"_s, tv(u"JoJo no Kimyou na Bouken Part 6: Stone Ocean"_s, 2021, 38,
                               u"JoJo's Bizarre Adventure: Stone Ocean"_s))
            << true << Ids{131942, 146722};
        QTest::newRow("two halves of an ending")
            << as(u"Especial"_s,
                  tv(u"Shingeki no Kyojin: The Final Season - Kanketsu-hen"_s, 2023, 2))
            << true << Ids{146984, 162314};
        // Split here too: each half is its own.
        QTest::newRow("first half on its own")
            << tv(u"Shingeki no Kyojin: The Final Season"_s, 2020, 16) << true << Ids{110277};
        QTest::newRow("a season that has a second part")
            << tv(u"Shingeki no Kyojin Season 3"_s, 2018, 12) << true << Ids{99147};
        QTest::newRow("part in the title")
            << tv(u"Jujutsu Kaisen: Shimetsu Kaiyuu - Zenpen"_s, 2026, 12) << true << Ids{172463};
        // The same title.
        QTest::newRow("second season told by a question mark")
            << tv(u"Kaguya-sama wa Kokurasetai? Tensai-tachi no Renai Zunousen"_s, 2020, 12) << true
            << Ids{112641};
        QTest::newRow("film and series of the same title")
            << tv(u"Kimetsu no Yaiba: Mugen Ressha-hen"_s, 2021, 7) << true << Ids{129874};
        QTest::newRow("remake") << tv(u"Hunter x Hunter (2011)"_s, 2011, 148) << true << Ids{11061};
        // Seasons written in other ways.
        QTest::newRow("roman numeral") << tv(u"Youjo Senki II"_s, 2026, 12) << true << Ids{135865};
        QTest::newRow("plain second season")
            << tv(u"Kanojo, Okarishimasu 2nd Season"_s, 2022, 12) << true << Ids{124410};
        QTest::newRow("season in Spanish, found without it")
            << as(u"ONA"_s, tv(u"Scissor Seven Temporada 2"_s, 2019, 10,
                               u"Scissor Seven: The Strongest Hairstylist"_s))
            << true << Ids{113290};
        QTest::newRow("season known by a synonym")
            << tv(u"Kingdom 2nd Season"_s, 2013, 39) << true << Ids{17389};
        // Films, OVAs and other formats.
        QTest::newRow("OVA") << as(u"OVA"_s, tv(u"Shingeki no Kyojin OVA"_s, 2013, 3)) << true
                             << Ids{18397};
        QTest::newRow("film, found by its other title")
            << as(u"Película"_s, tv(u"Ansatsu Kyoushitsu Movie: Minna no Jikan"_s, 2026, 1,
                                    u"Assassination Classroom the Movie: Our Time"_s))
            << true << Ids{198373};
        QTest::newRow("another format and year, same episodes")
            << as(u"Película"_s,
                  tv(u"Kaguya-sama wa Kokurasetai: First Kiss wa Owaranai"_s, 2022, 4))
            << true << Ids{151384};
        QTest::newRow("web series there")
            << tv(u"Tensei shitara Ken deshita"_s, 2022, 12) << true << Ids{139587};
        QTest::newRow("a common word") << tv(u"Another"_s, 2012, 12) << true << Ids{11111};
        QTest::newRow("a special counted apart")
            << tv(u"Kobayashi-san Chi no Maid Dragon"_s, 2017, 14) << true << Ids{21776};
        auto unknown = tv(u"Mashle"_s, 2023, 0);
        unknown.episodeCount.reset();
        QTest::newRow("episodes not known") << unknown << true << Ids{151801};
        // For the person to say.
        QTest::newRow("episodes that do not add up")
            << tv(u"ReLIFE"_s, 2016, 19) << false << Ids{21049};
        QTest::newRow("extras counted together")
            << as(u"ONA"_s, tv(u"Scissor Seven"_s, 2018, 14)) << false << Ids{107912};
        auto recap = tv(u"Re:Zero kara Hajimeru Isekai Seikatsu: Shin Henshuu-ban"_s, 2020, 13,
                        u"Re：ゼロから始める異世界生活新編集版"_s);
        QTest::newRow("not there") << recap << false << Ids{};
    }

    void realWorks() {
        QFETCH(Title, work);
        QFETCH(bool, sure);
        QFETCH(QList<int>, ids);
        const auto decision = Searches().decideFor(work);
        QCOMPARE(decision.sure, sure);
        QCOMPARE(decision.candidates.isEmpty(), ids.isEmpty());
        if (!ids.isEmpty()) {
            QCOMPARE(idsOf(decision.candidates.first()), ids);
        }
        QVERIFY(decision.candidates.size() <= 6);
    }

    // Two works of the same title are told apart by their year, or by nothing.
    void sameTitleTwice() {
        const QList<Media> both{media(1, u"Kaguya-sama"_s, 2019, 12),
                                media(2, u"Kaguya-sama?"_s, 2020, 12)};
        auto work = tv(u"Kaguya-sama"_s, 2019, 12);
        auto decision = decide(work, both);
        QVERIFY(decision.sure);
        QCOMPARE(decision.candidates.first().first().id, 1);
        work.startYear = 2020;
        decision = decide(work, both);
        QVERIFY(decision.sure);
        QCOMPARE(decision.candidates.first().first().id, 2);
        // Without a year, or with a year between both, nobody can say.
        work.startYear.reset();
        QVERIFY(!decide(work, both).sure);
        QCOMPARE(decide(work, both).candidates.size(), 2);
        work.startYear = 2015;
        QVERIFY(!decide(work, both).sure);
    }

    void neverSureOfAnotherSeason() {
        const auto second = tv(u"Kingdom 2nd Season"_s, 2013, 39);
        QVERIFY(!decide(second, {media(1, u"Kingdom"_s, 2013, 39)}).sure);
        QVERIFY(!decide(tv(u"Kingdom"_s, 2013, 39), {media(1, u"Kingdom II"_s, 2013, 39)}).sure);
        // The same title and year, and another number of episodes.
        QVERIFY(!decide(tv(u"Kingdom"_s, 2013, 39), {media(1, u"Kingdom"_s, 2013, 12)}).sure);
        // Not released there, watched here: another one.
        auto announced = media(1, u"Kingdom"_s, 2013, 0);
        announced.released = false;
        QVERIFY(!decide(tv(u"Kingdom"_s, 2013, 39), {announced}).sure);
    }

    // While it airs, the count here is what has come out so far.
    void airing() {
        auto work = tv(u"Gensou Suikoden"_s, 2026, 4);
        work.finished = false;
        QVERIFY(decide(work, {media(1, u"Gensou Suikoden"_s, 2026, 12)}).sure);
        QVERIFY(decide(work, {media(1, u"Gensou Suikoden"_s, 2026, 0)}).sure);
        QVERIFY(!decide(work, {media(1, u"Gensou Suikoden"_s, 2026, 3)}).sure);
        // Its second half has begun, and it is still one season here.
        work.episodeCount = work.wholeEpisodes = 14;
        const auto decision = decide(work, {media(1, u"Gensou Suikoden"_s, 2026, 12),
                                            media(2, u"Gensou Suikoden Part 2"_s, 2026, 12)});
        QVERIFY(decision.sure);
        QCOMPARE(idsOf(decision.candidates.first()), (QList<int>{1, 2}));
    }

    void nothingToGoBy() {
        QVERIFY(decide(tv({}, 2020, 12), {}).candidates.isEmpty());
        QVERIFY(!decide(tv(u"！？"_s, 2020, 12), {media(1, u"…"_s, 2020, 12)}).sure);
        QVERIFY(!readMedia({}).has_value());
        QVERIFY(!readMedia({{u"id"_s, u"12"_s}}).has_value());
        const auto bare = readMedia({{u"id"_s, 12}});
        QVERIFY(bare && bare->title.isEmpty() && bare->episodes == 0 && bare->poster.isEmpty());
        const auto poster = [](const QString& url) {
            return readMedia({{u"id"_s, 12}, {u"coverImage"_s, QJsonObject{{u"medium"_s, url}}}})
                ->poster;
        };
        QCOMPARE(poster(u"https://s4.anilist.co/a.jpg"_s), QUrl(u"https://s4.anilist.co/a.jpg"_s));
        QVERIFY(poster(u"file:///C:/a.jpg"_s).isEmpty());
    }
};

QTEST_GUILESS_MAIN(AniListMatchTest)
#include "anilist_match_test.moc"
