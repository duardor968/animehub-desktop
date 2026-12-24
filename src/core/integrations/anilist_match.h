#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_MATCH_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_MATCH_H

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <optional>

// Which work of AniList an anime of the library is, told from titles, year, format and episodes.
namespace animehub::integrations::anilist {

struct Media {
    int id = 0;
    QString title;     // as its page reads
    QStringList names; // every title and synonym, for matching only
    QString format;    // "TV", "MOVIE"…
    int year = 0;      // 0: not known
    int episodes = 0;  // 0: not known
    bool released = true;
    QUrl page;
    QUrl poster; // small
};

// The fields readMedia() needs, for a query.
[[nodiscard]] QString mediaFields();
[[nodiscard]] std::optional<Media> readMedia(const QJsonObject& object);

// What the library knows of an anime.
struct Title {
    QString title;
    QString alternativeTitle;
    QString category; // "TV Anime", "Película"…
    std::optional<int> startYear;
    std::optional<int> episodeCount;
    int wholeEpisodes = 0; // stored ones with a whole number, a prologue numbered 0 included
    bool finished = false;
};

// One answer to "which one is it": a work of AniList, or the consecutive ones a season is split
// into there while it is a single one here ("Part 2", "Cour 2").
using Candidate = QList<Media>;

struct Decision {
    // The first candidate is the anime, without a doubt: same title and season, and a year,
    // format and number of episodes that leave no other.
    bool sure = false;
    QList<Candidate> candidates; // the most alike first
};

[[nodiscard]] Decision decide(const Title& work, const QList<Media>& found);

// The titles without season, part, spaces nor punctuation: only works that share one can be the
// same, which spares comparing a whole list with a whole library.
[[nodiscard]] QStringList basesOf(const QStringList& titles);

// What to search for, the most telling first: the title, the other one and, for a later season,
// the title without it.
[[nodiscard]] QStringList searchesFor(const Title& work);

} // namespace animehub::integrations::anilist

#endif // ANIMEHUB_CORE_INTEGRATIONS_ANILIST_MATCH_H
