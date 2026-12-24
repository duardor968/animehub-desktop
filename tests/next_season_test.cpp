#include "library/next_season.h"

#include "library_test_support.h"

#include <QTest>

using namespace animehub;
using api::AnimeStatus;
using library::NextSeason;
using library::StoryWork;
using testing::LibraryFixture;

namespace {

const auto kFirst = QStringLiteral("first");

// A story by hand: who follows whom, and what each work is.
struct Story {
    QHash<QString, QStringList> follows;
    QHash<QString, StoryWork> works;

    StoryWork& add(const QString& slug, int year, AnimeStatus status = AnimeStatus::Finished,
                   int episodes = 12, int watched = 0) {
        auto& work = works[slug];
        work = {.slug = slug,
                .title = slug,
                .status = status,
                .startYear = year,
                .episodeCount = episodes,
                .inLibrary = true,
                .synced = true,
                .knownEpisodes = episodes,
                .watchedEpisodes = watched};
        return work;
    }
    void follow(const QString& slug, const QString& next) {
        follows[slug].append(next);
    }
    [[nodiscard]] std::optional<NextSeason> next(bool from_archive = false) const {
        return library::nextSeason(kFirst, from_archive, [this](const QString& slug) {
            QList<StoryWork> found;
            for (const auto& name : follows.value(slug)) {
                found.append(works.value(name));
            }
            return found;
        });
    }
    // Its slug, with "?" when it cannot be watched yet; empty without one.
    [[nodiscard]] QString said(bool from_archive = false) const {
        const auto found = next(from_archive);
        return !found ? QString()
                      : found->work.slug + (found->available ? QString() : QStringLiteral("?"));
    }
};

} // namespace

// What to watch after a finished work, by the shapes real relations have.
class NextSeasonTest : public QObject {
    Q_OBJECT
private slots:
    void theOnlySequel() {
        Story story;
        QCOMPARE(story.said(), QString());
        story.add(QStringLiteral("second"), 2024);
        story.follow(kFirst, QStringLiteral("second"));
        QCOMPARE(story.said(), QStringLiteral("second"));
    }

    // A film and a series follow the same season (Kimetsu no Yaiba): the one that came first.
    void twoSequels() {
        Story story;
        story.add(QStringLiteral("series"), 2021);
        story.add(QStringLiteral("film"), 2020, AnimeStatus::Finished, 1);
        story.follow(kFirst, QStringLiteral("series"));
        story.follow(kFirst, QStringLiteral("film"));
        QCOMPARE(story.said(), QStringLiteral("film"));
        // The one under way, though it came later.
        story.works[QStringLiteral("series")].watchedEpisodes = 3;
        QCOMPARE(story.said(), QStringLiteral("series"));
        // The film seen, the series; both seen, nothing.
        story.works[QStringLiteral("series")].watchedEpisodes = 0;
        story.works[QStringLiteral("film")].watchedEpisodes = 1;
        QCOMPARE(story.said(), QStringLiteral("series"));
        story.works[QStringLiteral("series")].watchedEpisodes = 12;
        QCOMPARE(story.said(), QString());
    }

    // Of the same year and with a relation between them, in its order and not by name.
    void twoSequelsOfOneYear() {
        Story story;
        story.add(QStringLiteral("a-part-2"), 2024);
        story.add(QStringLiteral("part-1"), 2024);
        story.follow(kFirst, QStringLiteral("a-part-2"));
        story.follow(kFirst, QStringLiteral("part-1"));
        story.follow(QStringLiteral("part-1"), QStringLiteral("a-part-2"));
        QCOMPARE(story.said(), QStringLiteral("part-1"));
    }

    // season 1 → film → season 2: the film, and once seen, the season after it.
    void aFilmBetweenSeasons() {
        Story story;
        story.add(QStringLiteral("film"), 2022, AnimeStatus::Finished, 1);
        story.add(QStringLiteral("second"), 2023);
        story.follow(kFirst, QStringLiteral("film"));
        story.follow(QStringLiteral("film"), QStringLiteral("second"));
        QCOMPARE(story.said(), QStringLiteral("film"));
        story.works[QStringLiteral("film")].watchedEpisodes = 1;
        QCOMPARE(story.said(), QStringLiteral("second"));
    }

    void notStartedYet() {
        Story story;
        story.add(QStringLiteral("second"), 2027, AnimeStatus::Upcoming, 0);
        story.follow(kFirst, QStringLiteral("second"));
        QCOMPARE(story.said(), QStringLiteral("second?"));
        // Something to watch now is before something announced.
        story.add(QStringLiteral("film"), 2028, AnimeStatus::Finished, 1);
        story.follow(kFirst, QStringLiteral("film"));
        QCOMPARE(story.said(), QStringLiteral("film"));
    }

    // It airs, but its first episode is not here: said, not offered.
    void airingWithoutEpisodes() {
        Story story;
        auto& second = story.add(QStringLiteral("second"), 2026, AnimeStatus::Airing, 0);
        story.follow(kFirst, QStringLiteral("second"));
        QCOMPARE(story.said(), QStringLiteral("second?"));
        // Its list was never read (not in the library): by its status, it has some.
        second.synced = false;
        QCOMPARE(story.said(), QStringLiteral("second"));
    }

    void upToDateWithAnAiringOne() {
        Story story;
        story.add(QStringLiteral("second"), 2026, AnimeStatus::Airing, 4, 4);
        story.follow(kFirst, QStringLiteral("second"));
        QCOMPARE(story.said(), QString());
        story.works[QStringLiteral("second")].knownEpisodes = 5;
        QCOMPARE(story.said(), QStringLiteral("second"));
    }

    void setAside() {
        Story story;
        auto& second = story.add(QStringLiteral("second"), 2024);
        story.add(QStringLiteral("third"), 2025);
        story.follow(kFirst, QStringLiteral("second"));
        story.follow(QStringLiteral("second"), QStringLiteral("third"));
        second.archived = true;
        QCOMPARE(story.said(), QString());
        QCOMPARE(story.said(true), QStringLiteral("second"));
        second.archived = false;
        second.excluded = true; // taken out of the library by hand
        QCOMPARE(story.said(), QString());
        QCOMPARE(story.said(true), QString());
    }

    void aCircleEnds() {
        Story story;
        story.add(kFirst, 2020, AnimeStatus::Finished, 12, 12);
        story.add(QStringLiteral("second"), 2021, AnimeStatus::Finished, 12, 12);
        story.follow(kFirst, QStringLiteral("second"));
        story.follow(QStringLiteral("second"), kFirst);
        story.follow(QStringLiteral("second"), QStringLiteral("second"));
        QCOMPARE(story.said(), QString());
    }

    // What the library stores gives the same, whichever side states the relation.
    void fromTheLibrary() {
        LibraryFixture fixture;
        auto& repo = *fixture.repo;
        QVERIFY(fixture.add(QStringLiteral("s1"), QStringLiteral("S1"), 2, 2));
        QVERIFY(fixture.add(QStringLiteral("s2"), QStringLiteral("S2"), 2));
        const auto relate = [&fixture](const char* from, const char* to, const char* kind) {
            return fixture.db
                ->run(
                    QStringLiteral("INSERT OR REPLACE INTO anime_relation(source_slug, "
                                   "target_slug, kind) VALUES (?, ?, ?)"),
                    {QString::fromLatin1(from), QString::fromLatin1(to), QString::fromLatin1(kind)})
                .has_value();
        };
        QCOMPARE(repo.sequelsOf(QStringLiteral("s1"))->size(), 0);
        QVERIFY(relate("s2", "s1", "PREQUEL"));
        QCOMPARE(repo.sequelsOf(QStringLiteral("s1"))->first().slug, QStringLiteral("s2"));
        QVERIFY(relate("s1", "s2", "SEQUEL"));
        const auto sequels = repo.sequelsOf(QStringLiteral("s1"));
        QCOMPARE(sequels->size(), 1);
        QVERIFY(sequels->first().inLibrary && sequels->first().synced);
        QCOMPARE(sequels->first().knownEpisodes, 2);
        const auto links = repo.sequelLinks();
        QVERIFY(links);
        QCOMPARE(links->sequels.value(QStringLiteral("s1")), QStringList{QStringLiteral("s2")});
        QVERIFY(links->outside.isEmpty());
        QVERIFY(repo.removePersonalRecord(QStringLiteral("s2")));
        const auto after = repo.sequelLinks();
        QVERIFY(after->outside.value(QStringLiteral("s2")).excluded);
    }
};

QTEST_GUILESS_MAIN(NextSeasonTest)
#include "next_season_test.moc"
