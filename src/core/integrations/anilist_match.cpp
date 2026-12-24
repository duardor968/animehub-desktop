#include "anilist_match.h"

#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <utility>

namespace animehub::integrations::anilist {
namespace {

constexpr qsizetype kMaxCandidates = 6;
constexpr double kLeastAlike = 0.35;
// From this many on, one episode more or less is a special counted apart, not another work.
constexpr int kLongSeries = 10;
constexpr int kMaxNumber = 20; // "Season 20": past it, a number is part of the title

// A title taken apart: "Youjo Senki II" and "Youjo Senki 2nd Season" are the same season of the
// same base, whatever their spaces and punctuation.
struct Key {
    QString base;
    int season = 1;
    int part = 1;
    bool operator==(const Key&) const = default;
};

int ordinal(const QString& word) {
    static const QHash<QString, int> kWords{
        {QStringLiteral("first"), 1},   {QStringLiteral("second"), 2},
        {QStringLiteral("third"), 3},   {QStringLiteral("fourth"), 4},
        {QStringLiteral("fifth"), 5},   {QStringLiteral("primera"), 1},
        {QStringLiteral("segunda"), 2}, {QStringLiteral("tercera"), 3},
        {QStringLiteral("cuarta"), 4},  {QStringLiteral("quinta"), 5}};
    static const QRegularExpression kNumbered(QStringLiteral("^(\\d{1,2})(?:st|nd|rd|th|a|ª)$"));
    if (const auto match = kNumbered.match(word); match.hasMatch()) {
        return match.captured(1).toInt();
    }
    return kWords.value(word);
}

int number(const QString& word) {
    bool ok = false;
    const int value = word.toInt(&ok);
    return ok && value >= 1 && value <= kMaxNumber ? value : 0;
}

// Only those that are not also a word or a letter of a title ("V", "X").
int roman(const QString& word) {
    static const QHash<QString, int> kNumerals{
        {QStringLiteral("ii"), 2}, {QStringLiteral("iii"), 3}, {QStringLiteral("iv"), 4},
        {QStringLiteral("vi"), 6}, {QStringLiteral("vii"), 7}, {QStringLiteral("viii"), 8},
        {QStringLiteral("ix"), 9}};
    return kNumerals.value(word);
}

QStringList wordsOf(const QString& title) {
    static const QRegularExpression kAccents(QStringLiteral("[\\x{0300}-\\x{036f}]"));
    static const QRegularExpression kApostrophes(QStringLiteral("['’‘`´]"));
    static const QRegularExpression kBroadcast(QStringLiteral("\\(tv\\)"));
    static const QRegularExpression kSeason(QStringLiteral("第\\s*(\\d+)\\s*期"));
    static const QRegularExpression kCour(QStringLiteral("第\\s*(\\d+)\\s*クール"));
    static const QRegularExpression kWord(QStringLiteral("[\\p{L}\\p{N}\\p{M}]+"));
    // Compatibility forms first: "Ⅱ", full-width letters and "：" read as their plain ones.
    auto text = title.normalized(QString::NormalizationForm_KD).toCaseFolded();
    text.remove(kAccents);
    text = text.normalized(QString::NormalizationForm_KC);
    text.remove(kApostrophes).remove(kBroadcast);
    text.replace(QChar(0x00d7), u'x');
    text.replace(kSeason, QStringLiteral(" season \\1 "));
    text.replace(kCour, QStringLiteral(" part \\1 "));
    QStringList words;
    for (auto it = kWord.globalMatch(text); it.hasNext();) {
        words.append(it.next().captured());
    }
    return words;
}

// The words that are neither the season nor the part, which go to `key`.
QStringList takeApart(const QString& title, Key& key) {
    static const QSet<QString> kSeasons{QStringLiteral("season"), QStringLiteral("temporada")};
    static const QSet<QString> kParts{QStringLiteral("part"), QStringLiteral("parte"),
                                      QStringLiteral("cour")};
    static const QSet<QString> kNumberedOnes{QStringLiteral("movie"), QStringLiteral("film"),
                                             QStringLiteral("pelicula"), QStringLiteral("vol"),
                                             QStringLiteral("no")};
    const auto words = wordsOf(title);
    QStringList rest;
    for (qsizetype i = 0; i < words.size(); ++i) {
        const auto& word = words.at(i);
        const auto following = i + 1 < words.size() ? words.at(i + 1) : QString();
        if (const int nth = ordinal(word); nth > 0) {
            if (kSeasons.contains(following)) {
                key.season = nth;
                ++i;
                continue;
            }
            if (kParts.contains(following)) {
                key.part = nth;
                ++i;
                continue;
            }
        }
        if (const int count = number(following); count > 0) {
            if (kSeasons.contains(word)) {
                key.season = count;
                ++i;
                continue;
            }
            if (kParts.contains(word)) {
                key.part = count;
                ++i;
                continue;
            }
        }
        if (word == u"zenpen") {
            key.part = 1; // the first half and the second one
            continue;
        }
        if (word == u"kouhen") {
            key.part = 2;
            continue;
        }
        if (i > 0 && key.season == 1) {
            if (const int numeral = roman(word); numeral > 0) {
                key.season = numeral;
                continue;
            }
            // "Youjo Senki 2".
            if (const int last = number(word); last > 1 && last < 10 && i + 1 == words.size() &&
                                               !kNumberedOnes.contains(words.at(i - 1))) {
                key.season = last;
                continue;
            }
        }
        rest.append(word);
    }
    return rest;
}

Key keyOf(const QString& title) {
    Key key;
    key.base = takeApart(title, key).join(QString());
    return key;
}

QList<Key> keysOf(const QStringList& titles) {
    QList<Key> keys;
    for (const auto& title : titles) {
        if (auto key = keyOf(title); !key.base.isEmpty() && !keys.contains(key)) {
            keys.append(std::move(key));
        }
    }
    return keys;
}

// How much two bases share, 0 to 1, by their pairs of letters.
double alike(const QString& one, const QString& other) {
    if (one == other) {
        return 1.0;
    }
    if (one.size() < 2 || other.size() < 2) {
        return 0.0;
    }
    QHash<QStringView, int> pairs;
    for (qsizetype i = 0; i + 1 < one.size(); ++i) {
        ++pairs[QStringView(one).mid(i, 2)];
    }
    int shared = 0;
    for (qsizetype i = 0; i + 1 < other.size(); ++i) {
        if (auto it = pairs.find(QStringView(other).mid(i, 2)); it != pairs.end() && *it > 0) {
            --*it;
            ++shared;
        }
    }
    return 2.0 * shared / static_cast<double>(one.size() + other.size() - 2);
}

QString formatOf(const QString& category) {
    static const QHash<QString, QString> kFormats{
        {QStringLiteral("TV Anime"), QStringLiteral("TV")},
        {QStringLiteral("Película"), QStringLiteral("MOVIE")},
        {QStringLiteral("OVA"), QStringLiteral("OVA")},
        {QStringLiteral("ONA"), QStringLiteral("ONA")},
        {QStringLiteral("Especial"), QStringLiteral("SPECIAL")}};
    return kFormats.value(category);
}

bool sameFormat(const Media& media, const QString& format) {
    return media.format == format || (format == u"TV" && media.format == u"TV_SHORT");
}

// A media next to the anime, once.
struct Compared {
    const Media* media = nullptr;
    QList<Key> keys;
    bool sameTitle = false; // with its season and part
    int years = -1;         // between them; -1: one is not known
    bool format = false;
    bool count = false;    // the same episodes
    bool possible = false; // the number of episodes does not say it is another one
    double score = 0;
};

Compared compare(const Title& work, const QList<Key>& ours, const Media& media) {
    Compared result{.media = &media, .keys = keysOf(media.names)};
    double title = 0;
    for (const auto& key : ours) {
        for (const auto& theirs : std::as_const(result.keys)) {
            result.sameTitle = result.sameTitle || key == theirs;
            double value = alike(key.base, theirs.base);
            value -= key.season == theirs.season ? 0.0 : 0.15;
            value -= key.part == theirs.part ? 0.0 : 0.1;
            title = std::max(title, value);
        }
    }
    if (work.startYear && media.year > 0) {
        result.years = std::abs(*work.startYear - media.year);
    }
    result.format = sameFormat(media, formatOf(work.category));
    const int count = work.episodeCount.value_or(0);
    if (!media.released) {
        result.possible = work.wholeEpisodes == 0 && !work.finished;
    } else if (media.episodes == 0 || count == 0) {
        result.possible = true;
    } else if (!work.finished) {
        // Here the count is what has aired so far.
        result.possible = media.episodes >= std::max(count, work.wholeEpisodes);
    } else {
        result.count = media.episodes == count || media.episodes == work.wholeEpisodes;
        result.possible =
            result.count || (count >= kLongSeries && std::abs(media.episodes - count) == 1);
    }
    result.score = 0.6 * title +
                   (result.years == 0   ? 0.15
                    : result.years == 1 ? 0.08
                                        : 0.0) +
                   (result.format ? 0.1 : 0.0) + (result.count ? 0.15 : 0.0);
    return result;
}

// The season `first` begins, when AniList splits it: `first` and its following parts, until their
// episodes add up to the anime's. Whole says whether they do.
struct Split {
    Candidate parts;
    bool whole = false;
};

Split splitFrom(const Title& work, const QList<Key>& ours, const Compared& first,
                const QList<Compared>& all) {
    Split split{.parts = {*first.media}};
    const int count = std::max(work.episodeCount.value_or(0), 0);
    if (!first.sameTitle || first.media->episodes == 0 || count <= first.media->episodes) {
        return split;
    }
    int total = first.media->episodes;
    for (int part = 2; part <= kMaxNumber; ++part) {
        const auto& last = split.parts.constLast();
        const auto next = std::ranges::find_if(all, [&](const Compared& other) {
            return other.media->released && other.media->format == first.media->format &&
                   other.media->year >= last.year && other.media->year <= last.year + 2 &&
                   std::ranges::any_of(other.keys, [&](const Key& key) {
                       return key.part == part && std::ranges::any_of(ours, [&](const Key& own) {
                                  return own.part == 1 && own.base == key.base &&
                                         own.season == key.season;
                              });
                   });
        });
        if (next == all.end() || next->media->episodes == 0) {
            return split;
        }
        const int before = total;
        total += next->media->episodes;
        split.parts.append(*next->media);
        split.whole = work.finished ? total == count || total == work.wholeEpisodes
                                    : before < count && count <= total;
        if (split.whole || total > count + 1) {
            return split;
        }
    }
    return split;
}

QStringList titlesOf(const Title& work) {
    QStringList titles{work.title};
    if (!work.alternativeTitle.isEmpty()) {
        titles.append(work.alternativeTitle);
    }
    return titles;
}

} // namespace

QString mediaFields() {
    return QStringLiteral("id title{romaji english native} synonyms format status episodes "
                          "startDate{year} siteUrl coverImage{medium}");
}

std::optional<Media> readMedia(const QJsonObject& object) {
    Media media;
    media.id = object.value(u"id").toInt();
    if (media.id <= 0) {
        return std::nullopt;
    }
    const auto titles = object.value(u"title").toObject();
    for (const auto* kind : {"romaji", "english", "native"}) {
        if (const auto name = titles.value(QLatin1StringView(kind)).toString(); !name.isEmpty()) {
            media.names.append(name);
        }
    }
    for (const auto& synonym : object.value(u"synonyms").toArray()) {
        media.names.append(synonym.toString());
    }
    media.title = media.names.value(0);
    media.format = object.value(u"format").toString();
    media.year = object.value(u"startDate").toObject().value(u"year").toInt();
    media.episodes = object.value(u"episodes").toInt();
    media.released = object.value(u"status").toString() != u"NOT_YET_RELEASED";
    const QUrl page(object.value(u"siteUrl").toString());
    if (page.scheme() == u"https") {
        media.page = page;
    }
    const QUrl poster(object.value(u"coverImage").toObject().value(u"medium").toString());
    if (poster.scheme() == u"https" || poster.scheme() == u"http") {
        media.poster = poster;
    }
    return media;
}

QStringList basesOf(const QStringList& titles) {
    QStringList bases;
    for (const auto& key : keysOf(titles)) {
        if (!bases.contains(key.base)) {
            bases.append(key.base);
        }
    }
    return bases;
}

Decision decide(const Title& work, const QList<Media>& found) {
    const auto ours = keysOf(titlesOf(work));
    QList<Compared> all;
    QSet<int> seen;
    for (const auto& media : found) {
        // A music video is never an anime of the catalog.
        if (media.format != u"MUSIC" && !seen.contains(media.id)) {
            seen.insert(media.id);
            all.append(compare(work, ours, media));
        }
    }
    std::ranges::stable_sort(all, std::ranges::greater{}, &Compared::score);

    // The same title is not enough: every kind of proof has to fit, and only one may fit.
    QList<const Compared*> exact;
    QList<const Compared*> almost;
    for (const auto& one : std::as_const(all)) {
        if (!one.sameTitle || !one.possible) {
            continue;
        }
        if (one.years == 0 && one.format) {
            exact.append(&one);
        } else if (one.years <= 1 && (one.count || (one.format && one.years >= 0))) {
            almost.append(&one);
        }
    }
    if (exact.size() > 1) {
        const auto counted = std::ranges::count_if(exact, &Compared::count);
        if (counted == 1) {
            exact.removeIf([](const Compared* one) { return !one->count; });
        }
    }
    const auto& fitting = exact.isEmpty() ? almost : exact;

    Decision decision;
    const Compared* chosen = fitting.size() == 1 ? fitting.first() : nullptr;
    QSet<int> listed;
    if (chosen != nullptr) {
        decision.sure = true;
        decision.candidates.append({*chosen->media});
        listed.insert(chosen->media->id);
    } else {
        QList<Candidate> whole;
        QList<Candidate> partial;
        for (const auto& one : std::as_const(all)) {
            if (one.sameTitle && one.years <= 1) {
                auto split = splitFrom(work, ours, one, all);
                if (split.parts.size() > 1) {
                    (split.whole ? whole : partial).append(std::move(split.parts));
                }
            }
        }
        decision.sure = whole.size() == 1 && fitting.isEmpty();
        decision.candidates = whole + partial;
    }
    for (const auto& one : std::as_const(all)) {
        if (decision.candidates.size() >= kMaxCandidates) {
            break;
        }
        if (!listed.contains(one.media->id) && one.score >= kLeastAlike) {
            decision.candidates.append({*one.media});
        }
    }
    return decision;
}

QStringList searchesFor(const Title& work) {
    auto searches = titlesOf(work);
    for (const auto& title : titlesOf(work)) {
        Key key;
        const auto rest = takeApart(title, key).join(u' ');
        if ((key.season > 1 || key.part > 1) && !rest.isEmpty() && !searches.contains(rest)) {
            searches.append(rest);
        }
    }
    return searches;
}

} // namespace animehub::integrations::anilist
