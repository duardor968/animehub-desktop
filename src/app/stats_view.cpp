#include "stats_view.h"

#include "display.h"
#include "util/in_pool.h"
#include "util/title_order.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHash>
#include <QLocale>
#include <QMetaObject>
#include <QNetworkDiskCache>
#include <QPainter>
#include <QPainterPath>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextLayout>
#include <QThreadPool>

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <tuple>
#include <utility>

namespace animehub::app {
namespace {

using library::Statistics;

constexpr int kRefreshDelayMs = 250; // a playback says something every few seconds
constexpr int kTopWorks = 10;
constexpr int kTopOfYear = 5;
// Up to two years go by months; more, by years.
constexpr int kMostMonths = 24;
constexpr qint64 kHourMs = 60LL * 60 * 1000;

const QLocale& spanish() {
    static const QLocale kSpanish(QLocale::Spanish, QLocale::Spain);
    return kSpanish;
}

// "Dic", "Lun": as the head of a bar.
QString shortName(QString name) {
    if (name.endsWith(u'.')) {
        name.chop(1);
    }
    name[0] = name[0].toUpper();
    return name;
}

QString monthName(const QDate& day) {
    auto name = spanish().standaloneMonthName(day.month(), QLocale::LongFormat);
    name[0] = name[0].toUpper();
    return name;
}

// "21 dic", with its year when it is not this one.
QString shortDate(const QDate& day, const QDate& today) {
    return display::date(day.startOfDay(), today);
}

QString animes(int count) {
    return count == 1 ? QStringLiteral("1 anime")
                      : display::count(count) + QStringLiteral(" animes");
}

QString streakText(int days) {
    return days == 1 ? QStringLiteral("1 día") : display::count(days) + QStringLiteral(" días");
}

// The bars of `days`, each from a start to the next one.
struct Span {
    QDate from;
    QDate to; // included
    QString label;
    QString name;
};

QVariantList barsOf(const QList<Span>& spans, const QList<Statistics::Day>& days,
                    const QDate& today) {
    struct Sum {
        qint64 watchedMs = 0;
        int episodes = 0;
    };
    QList<Sum> sums(spans.size());
    qint64 most_time = 0;
    int most_episodes = 0;
    auto day = days.cbegin();
    for (qsizetype i = 0; i < spans.size(); ++i) {
        for (; day != days.cend() && day->date <= spans.at(i).to; ++day) {
            sums[i].watchedMs += day->watchedMs;
            sums[i].episodes += day->episodes;
        }
        most_time = std::max(most_time, sums[i].watchedMs);
        most_episodes = std::max(most_episodes, sums[i].episodes);
    }
    const auto share = [](auto value, auto most) {
        return most > 0 ? static_cast<double>(value) / static_cast<double>(most) : 0.0;
    };
    QVariantList bars;
    for (qsizetype i = 0; i < spans.size(); ++i) {
        const auto& span = spans.at(i);
        const auto& sum = sums.at(i);
        bars.append(
            QVariantMap{{QStringLiteral("label"), span.label},
                        {QStringLiteral("name"), span.name},
                        {QStringLiteral("watchedMs"), sum.watchedMs},
                        {QStringLiteral("episodes"), sum.episodes},
                        {QStringLiteral("timeText"), display::duration(sum.watchedMs)},
                        {QStringLiteral("episodesText"), display::episodes(sum.episodes)},
                        {QStringLiteral("timeShare"), share(sum.watchedMs, most_time)},
                        {QStringLiteral("episodeShare"), share(sum.episodes, most_episodes)},
                        {QStringLiteral("current"), span.from <= today && today <= span.to},
                        {QStringLiteral("future"), span.from > today}});
    }
    return bars;
}

QList<Span> daySpans(const QDate& from, const QDate& to, bool by_weekday) {
    QList<Span> spans;
    for (auto day = from; day <= to; day = day.addDays(1)) {
        const auto weekday = spanish().dayName(day.dayOfWeek(), QLocale::ShortFormat);
        auto name = spanish().dayName(day.dayOfWeek());
        name[0] = name[0].toUpper();
        spans.append({.from = day,
                      .to = day,
                      .label = by_weekday ? shortName(weekday) : QString::number(day.day()),
                      .name = name + QStringLiteral(", ") + shortDate(day, day)});
    }
    return spans;
}

QList<Span> monthSpans(const QDate& from, const QDate& to) {
    QList<Span> spans;
    for (QDate month(from.year(), from.month(), 1); month <= to; month = month.addMonths(1)) {
        spans.append(
            {.from = month,
             .to = month.addMonths(1).addDays(-1),
             .label = shortName(spanish().standaloneMonthName(month.month(), QLocale::ShortFormat)),
             .name = monthName(month) + QStringLiteral(" de ") + QString::number(month.year())});
    }
    return spans;
}

QList<Span> yearSpans(const QDate& from, const QDate& to) {
    QList<Span> spans;
    for (int year = from.year(); year <= to.year(); ++year) {
        spans.append({.from = QDate(year, 1, 1),
                      .to = QDate(year, 12, 31),
                      .label = QString::number(year),
                      .name = QString::number(year)});
    }
    return spans;
}

// The time told of what was played and what nobody timed: an estimate of hours has no minutes.
qint64 toldMs(qint64 watched_ms, qint64 estimated_ms) {
    const qint64 total = watched_ms + estimated_ms;
    return estimated_ms > 0 && total >= 10 * kHourMs ? (total + kHourMs / 2) / kHourMs * kHourMs
                                                     : total;
}

// "24 h 17 min", or "≈ 30 h" when nobody timed all of it.
QString timeText(qint64 watched_ms, qint64 estimated_ms) {
    if (watched_ms + estimated_ms <= 0) {
        return {}; // played some other time
    }
    return (estimated_ms > 0 ? QStringLiteral("≈ ") : QString()) +
           display::duration(toldMs(watched_ms, estimated_ms));
}

// A week against the one before it: "1 h 20 min más que la semana pasada". One still going on is
// not told to be less: what the last one was, "La semana pasada, 6 h". The figures are those each
// week shows, so that they add up; with nothing before there is nothing to compare.
struct Weeks {
    bool goesOn = false;

    [[nodiscard]] QString compare(qint64 now, qint64 before, const auto& text,
                                  const QString& before_text) const {
        if (before <= 0) {
            return {};
        }
        const auto name =
            goesOn ? QStringLiteral("la semana pasada") : QStringLiteral("la anterior");
        if (now == before) {
            return QStringLiteral("Lo mismo que ") + name;
        }
        if (now > before) {
            return text(now - before) + QStringLiteral(" más que ") + name;
        }
        return goesOn ? QStringLiteral("La semana pasada, ") + before_text
                      : text(before - now) + QStringLiteral(" menos que ") + name;
    }
};

struct Genre {
    QString name;
    qint64 watchedMs = 0;
    qint64 estimatedMs = 0;
    int episodes = 0;
    int works = 0;

    [[nodiscard]] qint64 timeMs() const {
        return watchedMs + estimatedMs;
    }
};

// The one with the most time first.
QList<Genre> genresOf(const Statistics& statistics) {
    QHash<QString, qsizetype> known;
    QList<Genre> genres;
    for (const auto& work : statistics.works) {
        for (const auto& name : work.genres) {
            const auto found = known.constFind(name);
            const auto at = found != known.cend() ? *found : genres.size();
            if (at == genres.size()) {
                known.insert(name, at);
                genres.append({.name = name});
            }
            auto& genre = genres[at];
            genre.watchedMs += work.watchedMs;
            genre.estimatedMs += work.estimatedMs;
            genre.episodes += work.episodes;
            ++genre.works;
        }
    }
    std::ranges::sort(genres, [](const Genre& a, const Genre& b) {
        return a.timeMs() != b.timeMs() ? a.timeMs() > b.timeMs()
                                        : util::compareTitles(a.name, b.name) < 0;
    });
    return genres;
}

QVariantList worksOf(const Statistics& statistics, int most) {
    QVariantList works;
    for (const auto& work :
         statistics.works.first(std::min<qsizetype>(most, statistics.works.size()))) {
        works.append(
            QVariantMap{{QStringLiteral("slug"), work.slug},
                        {QStringLiteral("title"), work.title},
                        {QStringLiteral("posterUrl"), work.posterUrl},
                        {QStringLiteral("timeText"), timeText(work.watchedMs, work.estimatedMs)},
                        {QStringLiteral("episodesText"),
                         work.episodes > 0 ? display::episodes(work.episodes) : QString()}});
    }
    return works;
}

// Days in a row: the longest run, and the one that is still alive on `today`.
struct Streaks {
    int longest = 0;
    int current = 0;
};

Streaks streaksOf(const QList<QDate>& days, const QDate& today) {
    Streaks streaks;
    int run = 0;
    QDate last;
    for (const auto& day : days) {
        run = last.isValid() && last.addDays(1) == day ? run + 1 : 1;
        last = day;
        streaks.longest = std::max(streaks.longest, run);
    }
    // Not watching yet today does not end it.
    if (last.isValid() && last >= today.addDays(-1)) {
        streaks.current = run;
    }
    return streaks;
}

QVariantMap figure(const QString& key, const QString& caption, const QString& value,
                   const QString& detail = {}) {
    return {{QStringLiteral("key"), key},
            {QStringLiteral("caption"), caption},
            {QStringLiteral("value"), value},
            {QStringLiteral("detail"), detail}};
}

QVariantMap highlight(const QString& key, const QString& caption, const QString& value,
                      const QString& detail = {}, const Statistics::Work* work = nullptr) {
    auto map = figure(key, caption, value, detail);
    map.insert(QStringLiteral("slug"), work ? work->slug : QString());
    map.insert(QStringLiteral("posterUrl"), work ? work->posterUrl : QUrl());
    return map;
}

QString workDetail(const Statistics::Work& work) {
    QStringList parts;
    if (work.episodes > 0) {
        parts.append(display::episodes(work.episodes));
    }
    if (const auto time = timeText(work.watchedMs, work.estimatedMs); !time.isEmpty()) {
        parts.append(time);
    }
    return parts.join(QStringLiteral(" · "));
}

// What is worth telling of `year`: a most and a longest need something to be compared with.
QVariantList highlightsOf(const Statistics& statistics, const QVariantList& months,
                          const QDate& today) {
    QVariantList told;
    const auto& works = statistics.works;
    if (statistics.watchedMs + statistics.estimatedMs > 0) {
        told.append(highlight(QStringLiteral("time"), QStringLiteral("Tiempo"),
                              timeText(statistics.watchedMs, statistics.estimatedMs)));
    }
    if (statistics.episodes > 0) {
        // Those of the whole year, as below: one left halfway is of an anime too.
        told.append(
            highlight(QStringLiteral("episodes"), QStringLiteral("Episodios"),
                      display::count(statistics.episodes),
                      works.size() > 1 ? animes(static_cast<int>(works.size())) : QString()));
    }
    if (statistics.finishedWorks > 0) {
        told.append(highlight(QStringLiteral("finished"), QStringLiteral("Animes terminados"),
                              display::count(statistics.finishedWorks)));
    }
    if (works.size() > 1) {
        told.append(highlight(QStringLiteral("top"), QStringLiteral("Lo más visto"),
                              works.first().title, workDetail(works.first()), &works.first()));
    }
    if (const auto genres = genresOf(statistics);
        works.size() > 2 && !genres.isEmpty() && genres.first().works > 1) {
        told.append(highlight(QStringLiteral("genre"), QStringLiteral("Género más visto"),
                              genres.first().name,
                              QStringLiteral("%1 de %2")
                                  .arg(display::count(genres.first().works),
                                       animes(static_cast<int>(works.size())))));
    }
    const auto time_of = [](const QVariant& bar) {
        return bar.toMap().value(QStringLiteral("watchedMs")).toLongLong();
    };
    if (std::ranges::count_if(months, [&](const QVariant& bar) { return time_of(bar) > 0; }) > 1) {
        const auto most = std::ranges::max_element(months, {}, time_of);
        const auto name = most->toMap().value(QStringLiteral("name")).toString();
        told.append(highlight(QStringLiteral("month"), QStringLiteral("Mes con más tiempo"),
                              name.first(name.indexOf(u' ')), display::duration(time_of(*most))));
    }
    QList<QDate> played;
    const Statistics::Day* longest = nullptr;
    for (const auto& day : statistics.days) {
        if (!day.played) {
            continue;
        }
        played.append(day.date);
        if (!longest || day.watchedMs > longest->watchedMs) {
            longest = &day;
        }
    }
    if (played.size() > 2 && longest->watchedMs >= kHourMs) {
        told.append(highlight(QStringLiteral("day"), QStringLiteral("Día con más tiempo"),
                              shortDate(longest->date, longest->date),
                              display::duration(longest->watchedMs)));
    }
    if (const auto streaks = streaksOf(played, today); streaks.longest > 2) {
        told.append(highlight(QStringLiteral("streak"), QStringLiteral("Racha más larga"),
                              streakText(streaks.longest)));
    }
    const auto scored = std::ranges::max_element(
        works, {}, [](const Statistics::Work& work) { return work.score.value_or(0); });
    if (std::ranges::count_if(
            works, [](const Statistics::Work& work) { return work.score.has_value(); }) > 1) {
        told.append(highlight(QStringLiteral("score"), QStringLiteral("Mejor puntuado"),
                              scored->title, QStringLiteral("%1 de 10").arg(*scored->score),
                              &*scored));
    }
    if (statistics.first) {
        const auto first =
            std::ranges::find(works, statistics.first->slug, &Statistics::Work::slug);
        if (first != works.end()) {
            told.append(highlight(
                QStringLiteral("first"), QStringLiteral("El primero del año"), first->title,
                shortDate(statistics.first->date, statistics.first->date), &*first));
        }
    }
    return told;
}

} // namespace

StatsView::StatsView(library::LibraryService& library, QObject* parent,
                     std::function<QDate()> today)
    : QObject(parent), library_(library), now_(std::move(today)), today_(now_()) {
    start_ = startOf(today_);
    refresh_timer_.setSingleShot(true);
    refresh_timer_.setInterval(kRefreshDelayMs);
    connect(&refresh_timer_, &QTimer::timeout, this, &StatsView::refresh);
    connect(&library_, &library::LibraryService::animeChanged, this, &StatsView::later);
    connect(&library_, &library::LibraryService::listChanged, this, &StatsView::later);
    connect(&library_, &library::LibraryService::historyChanged, this, &StatsView::later);
    connect(&day_, &DayWatch::changed, this, &StatsView::refresh);
}

void StatsView::later() {
    if (active_ && !refresh_timer_.isActive()) {
        refresh_timer_.start();
    }
}

void StatsView::setActive(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    day_.setActive(active);
    if (active) {
        refresh();
    } else {
        refresh_timer_.stop();
    }
    emit activeChanged();
}

void StatsView::setPeriod(Period period) {
    // A saved value from another version falls back to the week.
    if (period < Period::Week || period > Period::All) {
        period = Period::Week;
    }
    if (period_ == period) {
        return;
    }
    period_ = period;
    start_ = startOf(now_());
    emit periodChanged();
    if (active_) {
        refresh();
    }
}

void StatsView::showCurrent(Period period) {
    setPeriod(period);
    if (const auto start = startOf(now_()); start_ != start) {
        start_ = start;
        if (active_) {
            refresh();
        }
    }
}

QDate StatsView::startOf(const QDate& day) const {
    switch (period_) {
    case Period::Week:
        return day.addDays(1 - day.dayOfWeek());
    case Period::Month:
        return {day.year(), day.month(), 1};
    case Period::Year:
    case Period::All:
        break;
    }
    return {day.year(), 1, 1};
}

QDate StatsView::stepped(const QDate& start, int by) const {
    switch (period_) {
    case Period::Week:
        return start.addDays(7LL * by);
    case Period::Month:
        return start.addMonths(by);
    case Period::Year:
        return start.addYears(by);
    case Period::All:
        break;
    }
    return start;
}

QDate StatsView::last() const {
    return stepped(start_, 1).addDays(-1);
}

void StatsView::previous() {
    if (hasPrevious()) {
        step(-1);
    }
}

void StatsView::next() {
    if (hasNext()) {
        step(1);
    }
}

void StatsView::step(int by) {
    start_ = stepped(start_, by);
    refresh();
}

bool StatsView::hasPrevious() const {
    return period_ != Period::All && first_day_.isValid() && first_day_ < start_;
}

bool StatsView::hasNext() const {
    return period_ != Period::All && last() < today_;
}

struct StatsView::Answer {
    Statistics statistics;
    QDate firstDay;
    QList<QDate> playedDays;
    std::optional<library::History::Totals> weekBefore; // of a week
    bool empty = false;
};

void StatsView::refresh() {
    refresh_timer_.stop();
    const auto now = now_();
    // At midnight, the week on view goes on being this one; another one is called by how far it is.
    const bool new_day = now != today_;
    if (new_day) {
        if (start_ == startOf(today_)) {
            start_ = startOf(now);
        }
        today_ = now;
    }
    // What is on view is read again while something plays: that is not loading.
    const bool was_loading = loading_;
    loading_ = shown_ != std::pair(period_, start_);
    const bool all = period_ == Period::All;
    const auto from = all ? QDate() : start_;
    const auto to = all ? QDate() : last();
    library_.repository().history().ask<Answer>(
        this,
        [from, to, week = period_ == Period::Week](
            const library::History& history) -> storage::Stored<Answer> {
            auto statistics = history.statistics(from, to);
            if (!statistics) {
                return std::unexpected(statistics.error());
            }
            std::optional<library::History::Totals> before;
            if (week) {
                const auto last = history.totals(from.addDays(-7), from.addDays(-1));
                if (!last) {
                    return std::unexpected(last.error());
                }
                before = *last;
            }
            const auto first_day = history.firstDay();
            if (!first_day) {
                return std::unexpected(first_day.error());
            }
            auto played = history.playedDays();
            if (!played) {
                return std::unexpected(played.error());
            }
            bool empty = false;
            if (!first_day->isValid()) { // there may be episodes watched nobody knows when
                const auto ever = history.statistics();
                if (!ever) {
                    return std::unexpected(ever.error());
                }
                empty = ever->episodes == 0;
            }
            return Answer{.statistics = std::move(*statistics),
                          .firstDay = *first_day,
                          .playedDays = std::move(*played),
                          .weekBefore = before,
                          .empty = empty};
        },
        [this, request = ++request_](const storage::Stored<Answer>& answer) {
            if (request != request_) {
                return;
            }
            const auto on_view = [this] {
                return std::tuple(loading_, first_day_, empty_, period_empty_, figures_, bars_,
                                  genres_, works_);
            };
            const auto before = on_view();
            loading_ = false;
            if (answer) {
                show(*answer);
            } else {
                qWarning("statistics: %s", qPrintable(answer.error().message));
                // The figures on view are not those of the period asked for: back to theirs.
                if (shown_.second.isValid() && shown_ != std::pair(period_, start_)) {
                    std::tie(period_, start_) = shown_;
                    emit periodChanged();
                }
                emit message(display::storageError(answer.error().message), true);
            }
            if (before != on_view()) {
                emit changed();
            }
        });
    if (loading_ || was_loading || new_day) {
        emit changed();
    }
}

void StatsView::show(const Answer& answer) {
    const auto& statistics = answer.statistics;
    shown_ = std::pair(period_, start_);
    first_day_ = answer.firstDay;
    empty_ = answer.empty;
    period_empty_ = statistics.episodes == 0 && statistics.watchedMs == 0;

    const auto undated = [](int count) {
        return count > 0 ? display::count(count) + QStringLiteral(" sin fecha") : QString();
    };
    const auto time = timeText(statistics.watchedMs, statistics.estimatedMs);
    const auto streaks = streaksOf(answer.playedDays, today_);
    QString time_detail;
    auto episodes_detail = undated(statistics.undatedEpisodes);
    if (const auto& before = answer.weekBefore) {
        const Weeks weeks{.goesOn = last() >= today_};
        const auto minutes = [](const auto& week) {
            return (toldMs(week.watchedMs, week.estimatedMs) + 30'000) / 60'000;
        };
        time_detail = weeks.compare(
            minutes(statistics), minutes(*before),
            [](qint64 more) { return display::duration(more * 60'000); },
            timeText(before->watchedMs, before->estimatedMs));
        const auto count = [](qint64 episodes) { return display::count(episodes); };
        episodes_detail =
            weeks.compare(statistics.episodes, before->episodes, count, count(before->episodes));
    }
    figures_ = {figure(QStringLiteral("time"), QStringLiteral("Tiempo"),
                       time.isEmpty() ? display::duration(0) : time, time_detail),
                figure(QStringLiteral("episodes"), QStringLiteral("Episodios"),
                       display::count(statistics.episodes), episodes_detail),
                figure(QStringLiteral("finished"), QStringLiteral("Animes terminados"),
                       display::count(statistics.finishedWorks), undated(statistics.undatedWorks))};
    // It is of today: a period that ended before has none.
    if (period_ == Period::All || last() >= today_) {
        figures_.append(figure(QStringLiteral("streak"), QStringLiteral("Racha actual"),
                               streakText(streaks.current),
                               streaks.longest > streaks.current
                                   ? QStringLiteral("La más larga, ") + streakText(streaks.longest)
                                   : QString()));
    }

    QList<Span> spans;
    bars_caption_.clear();
    switch (period_) {
    case Period::Week:
    case Period::Month:
        spans = daySpans(start_, last(), period_ == Period::Week);
        bars_caption_ = QStringLiteral("Por día");
        break;
    case Period::Year:
        spans = monthSpans(start_, last());
        bars_caption_ = QStringLiteral("Por mes");
        break;
    case Period::All:
        if (statistics.days.isEmpty()) {
            break;
        }
        const auto from = statistics.days.first().date;
        const auto to = std::max(today_, statistics.days.last().date);
        const int months = (to.year() - from.year()) * 12 + to.month() - from.month() + 1;
        const bool by_month = months <= kMostMonths;
        spans = by_month ? monthSpans(from, to) : yearSpans(from, to);
        bars_caption_ = by_month ? QStringLiteral("Por mes") : QStringLiteral("Por año");
        break;
    }
    bars_ = barsOf(spans, statistics.days, today_);

    genres_.clear();
    const auto genres = genresOf(statistics);
    const auto most = genres.isEmpty() ? 0 : genres.first().timeMs();
    for (const auto& genre : genres) {
        genres_.append(QVariantMap{
            {QStringLiteral("name"), genre.name},
            // Without «≈»: the total over them says it, and explains it.
            {QStringLiteral("timeText"),
             genre.timeMs() > 0 ? display::duration(toldMs(genre.watchedMs, genre.estimatedMs))
                                : QString()},
            {QStringLiteral("episodesText"), display::episodes(genre.episodes)},
            {QStringLiteral("share"),
             most > 0 ? static_cast<double>(genre.timeMs()) / static_cast<double>(most) : 0.0}});
    }
    works_ = worksOf(statistics, kTopWorks);
}

QString StatsView::periodText() const {
    switch (period_) {
    case Period::Week: {
        const auto current = startOf(today_);
        if (start_ == current) {
            return QStringLiteral("Esta semana");
        }
        if (start_ == current.addDays(-7)) {
            return QStringLiteral("La semana pasada");
        }
        const auto end = last();
        return (start_.month() == end.month() ? QString::number(start_.day())
                                              : shortDate(start_, end)) +
               QStringLiteral(" – ") + shortDate(end, today_);
    }
    case Period::Month:
        return start_.year() == today_.year()
                   ? monthName(start_)
                   : monthName(start_) + QStringLiteral(" de ") + QString::number(start_.year());
    case Period::Year:
        return QString::number(start_.year());
    case Period::All:
        break;
    }
    return QStringLiteral("Todo");
}

YearView::YearView(library::LibraryService& library, QString poster_cache,
                   std::function<void(const QImage&)> copy, QObject* parent)
    : QObject(parent), library_(library), poster_cache_(std::move(poster_cache)),
      copy_(std::move(copy)), today_(QDate::currentDate()),
      alive_(std::make_shared<YearView*>(this)) {
    refresh_timer_.setSingleShot(true);
    refresh_timer_.setInterval(kRefreshDelayMs);
    connect(&refresh_timer_, &QTimer::timeout, this, &YearView::refresh);
    connect(&library_, &library::LibraryService::animeChanged, this, &YearView::later);
    connect(&library_, &library::LibraryService::listChanged, this, &YearView::later);
    connect(&library_, &library::LibraryService::historyChanged, this, &YearView::later);
    connect(&day_, &DayWatch::changed, this, &YearView::refresh);
}

YearView::~YearView() {
    alive_.reset();
}

void YearView::later() {
    if (active_ && !refresh_timer_.isActive()) {
        refresh_timer_.start();
    }
}

void YearView::setActive(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    day_.setActive(active);
    if (active) {
        refresh();
    } else {
        refresh_timer_.stop();
        dropImage();
    }
    emit activeChanged();
}

void YearView::setYear(int year) {
    if (year_ == year || !years_.contains(year)) {
        return;
    }
    year_ = year;
    dropImage();
    refresh();
}

namespace {

int offeredYear(const QDate& first_day, const QDate& today) {
    const int now = today.year();
    return today.month() == 12 || !first_day.isValid() || first_day.year() >= now ? now : now - 1;
}

} // namespace

int YearView::offered() const {
    return offeredYear(library_.repository().history().firstDay().value_or(QDate()),
                       QDate::currentDate());
}

struct YearView::Answer {
    Statistics statistics;
    int year = 0;
    int firstYear = 0;
};

void YearView::refresh() {
    refresh_timer_.stop();
    today_ = QDate::currentDate();
    const bool was_loading = loading_;
    loading_ = shown_ == 0 || shown_ != year_;
    library_.repository().history().ask<Answer>(
        this,
        [asked = year_,
         today = today_](const library::History& history) -> storage::Stored<Answer> {
            const int now = today.year();
            const auto first_day = history.firstDay();
            if (!first_day) {
                return std::unexpected(first_day.error());
            }
            const int first_year = first_day->isValid() ? std::min(first_day->year(), now) : now;
            const auto read = [&](int year) {
                return history.statistics(QDate(year, 1, 1), QDate(year, 12, 31));
            };
            int year =
                asked > 0 ? std::clamp(asked, first_year, now) : offeredYear(*first_day, today);
            auto statistics = read(year);
            while (asked == 0 && year > first_year && statistics && statistics->episodes == 0 &&
                   statistics->watchedMs == 0) {
                statistics = read(--year);
            }
            if (!statistics) {
                return std::unexpected(statistics.error());
            }
            return Answer{
                .statistics = std::move(*statistics), .year = year, .firstYear = first_year};
        },
        [this, request = ++request_](storage::Stored<Answer> answer) {
            if (request != request_) {
                return;
            }
            const auto on_view = [this] {
                return std::tuple(loading_, year_, years_, empty(), highlights_, works_, art_url_,
                                  months_);
            };
            const auto before = on_view();
            loading_ = false;
            if (answer) {
                show(std::move(*answer));
            } else {
                qWarning("year in review: %s", qPrintable(answer.error().message));
                year_ = shown_; // what is on view is not of the year asked for
                emit message(display::storageError(answer.error().message), true);
            }
            if (before == on_view()) {
                return;
            }
            // The image is of what is on view: drawn again, as it was.
            const bool drawn = image_busy_ || imageReady();
            dropImage();
            emit changed();
            if (drawn) {
                prepareImage(image_light_);
            }
        });
    if (loading_ || was_loading) {
        emit changed();
    }
}

void YearView::show(Answer answer) {
    statistics_ = std::move(answer.statistics);
    year_ = shown_ = answer.year;
    years_.clear();
    for (int year = today_.year(); year >= answer.firstYear; --year) {
        years_.append(year);
    }
    months_ =
        barsOf(monthSpans(QDate(year_, 1, 1), QDate(year_, 12, 31)), statistics_.days, today_);
    works_ = worksOf(statistics_, kTopOfYear);
    const auto pictured = std::ranges::find_if(statistics_.works, [](const Statistics::Work& work) {
        return !work.backdropUrl.isEmpty();
    });
    art_url_ = pictured != statistics_.works.cend() ? pictured->backdropUrl : QUrl();
    highlights_ = highlightsOf(statistics_, months_, today_);
}

QUrl YearView::suggestedFile() const {
    const QDir pictures(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation));
    return QUrl::fromLocalFile(pictures.filePath(
        QStringLiteral("AnimeHub %1.png").arg(year_ > 0 ? year_ : today_.year())));
}

void YearView::dropImage() {
    ++image_request_; // one still being drawn no longer counts
    if (image_.isNull() && !image_busy_) {
        return;
    }
    image_ = {};
    image_url_ = {};
    image_busy_ = false;
    emit imageChanged();
}

namespace {

// The pictures as the images' disk cache has them, and nothing from the network. The page's own
// loader goes on using that folder meanwhile: this only reads.
void readPictures(YearCard& card, const QString& cache_directory) {
    if (cache_directory.isEmpty() || !QFileInfo(cache_directory).isDir()) {
        return;
    }
    QNetworkDiskCache cache;
    cache.setCacheDirectory(cache_directory);
    for (auto& work : card.works) {
        const std::unique_ptr<QIODevice> file(cache.data(work.posterUrl));
        if (file) {
            work.poster.loadFromData(file->readAll());
        }
    }
    if (const std::unique_ptr<QIODevice> file(cache.data(card.artUrl)); file) {
        card.art.loadFromData(file->readAll());
    }
}

} // namespace

void YearView::prepareImage(bool light) {
    if (loading_ || empty()) {
        return;
    }
    dropImage();
    image_light_ = light;
    YearCard card{.year = year_, .artUrl = art_url_};
    const QStringList figures{QStringLiteral("time"), QStringLiteral("episodes"),
                              QStringLiteral("finished")};
    const QStringList facts{QStringLiteral("genre"), QStringLiteral("month"),
                            QStringLiteral("streak")};
    for (const auto& item : std::as_const(highlights_)) {
        const auto told = item.toMap();
        const auto key = told.value(QStringLiteral("key")).toString();
        auto& list = figures.contains(key) ? card.figures : card.facts;
        if (figures.contains(key) || facts.contains(key)) {
            list.append({told.value(QStringLiteral("caption")).toString(),
                         told.value(QStringLiteral("value")).toString()});
        }
    }
    for (const auto& work :
         statistics_.works.first(std::min<qsizetype>(4, statistics_.works.size()))) {
        // What they are ordered by.
        const auto time = timeText(work.watchedMs, work.estimatedMs);
        card.works.append({.title = work.title,
                           .detail = time.isEmpty() ? display::episodes(work.episodes) : time,
                           .posterUrl = work.posterUrl});
    }
    image_busy_ = true;
    emit imageChanged();
    QThreadPool::globalInstance()->start(
        [card = std::move(card), cache = poster_cache_, family = QGuiApplication::font().family(),
         light, request = image_request_, alive = std::weak_ptr<YearView*>(alive_)]() mutable {
            readPictures(card, cache);
            const auto image = drawYearCard(card, family, light);
            // For the page, half its size.
            QByteArray png;
            QBuffer buffer(&png);
            buffer.open(QIODevice::WriteOnly);
            image.scaledToWidth(image.width() / 2, Qt::SmoothTransformation).save(&buffer, "PNG");
            const QUrl url(QStringLiteral("data:image/png;base64,") +
                           QString::fromLatin1(png.toBase64()));
            QMetaObject::invokeMethod(QCoreApplication::instance(), [alive, image, url, request] {
                const auto view = alive.lock();
                if (!view || (*view)->image_request_ != request) {
                    return;
                }
                (*view)->image_busy_ = false;
                (*view)->image_ = image;
                (*view)->image_url_ = url;
                emit(*view)->imageChanged();
            });
        });
}

void YearView::saveImage(const QUrl& file) {
    if (image_.isNull() || !file.isLocalFile()) {
        return;
    }
    auto path = file.toLocalFile();
    if (QFileInfo(path).suffix().compare(QLatin1StringView("png"), Qt::CaseInsensitive) != 0) {
        path += QStringLiteral(".png");
    }
    util::pool().start([image = image_, path, alive = std::weak_ptr<YearView*>(alive_)] {
        QSaveFile target(path);
        const bool saved =
            target.open(QIODevice::WriteOnly) && image.save(&target, "PNG") && target.commit();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [alive, saved] {
            if (const auto view = alive.lock()) {
                emit(*view)->message(saved ? QStringLiteral("Imagen guardada")
                                           : QStringLiteral("No se pudo guardar la imagen. "
                                                            "Elige otra carpeta."),
                                     !saved);
            }
        });
    });
}

void YearView::copyImage() {
    if (image_.isNull() || !copy_) {
        return;
    }
    copy_(image_);
    emit message(QStringLiteral("Imagen copiada"), false);
}

namespace {

struct Palette {
    QColor canvas;
    QColor raised;
    QColor stroke;
    QColor ink;
    QColor muted;
};

// `text` in up to `lines` lines of `width`, the last one cut with "…".
QStringList linesOf(const QString& text, const QFont& font, qreal width, int lines) {
    const QFontMetricsF metrics(font);
    QTextLayout layout(text, font);
    layout.beginLayout();
    QStringList parts;
    while (parts.size() < lines) {
        auto line = layout.createLine();
        if (!line.isValid()) {
            break;
        }
        line.setLineWidth(width);
        const bool last = parts.size() + 1 == lines;
        parts.append(
            last ? metrics.elidedText(text.sliced(line.textStart()), Qt::ElideRight, width)
                 : metrics.elidedText(text.sliced(line.textStart(), line.textLength()).trimmed(),
                                      Qt::ElideRight, width));
    }
    layout.endLayout();
    return parts;
}

// Draws them; returns where they end.
qreal drawLines(QPainter& painter, const QString& text, const QPointF& at, qreal width, int lines) {
    const QFontMetricsF metrics(painter.font());
    qreal y = at.y();
    for (const auto& part : linesOf(text, painter.font(), width, lines)) {
        painter.drawText(QPointF(at.x(), y + metrics.ascent()), part);
        y += metrics.lineSpacing();
    }
    return y;
}

} // namespace

QImage drawYearCard(const YearCard& card, const QString& font_family, bool light) {
    constexpr int kWidth = 1080;
    constexpr int kLeast = 1080; // a square, with little to tell
    constexpr int kMargin = 72;
    constexpr int kInner = kWidth - 2 * kMargin;
    constexpr int kGap = 24;
    constexpr int kFactHeight = 76;
    constexpr int kFiguresTop = 212;
    const auto colors = light ? Palette{.canvas = QColor(0xf6, 0xf6, 0xf8),
                                        .raised = QColor(0xe2, 0xe2, 0xe7),
                                        .stroke = QColor(0xdc, 0xdc, 0xe0),
                                        .ink = QColor(0x18, 0x18, 0x1b),
                                        .muted = QColor(0x46, 0x46, 0x4d)}
                              : Palette{.canvas = QColor(0x0a, 0x0a, 0x0b),
                                        .raised = QColor(0x1b, 0x1b, 0x1e),
                                        .stroke = QColor(0x28, 0x28, 0x2b),
                                        .ink = QColor(0xf4, 0xf4, 0xf5),
                                        .muted = QColor(0xb4, 0xb4, 0xb8)};
    const auto font = [&](int pixels, QFont::Weight weight = QFont::Normal) {
        QFont made(font_family);
        made.setPixelSize(pixels);
        made.setWeight(weight);
        return made;
    };
    // Three or four posters fill the width, each over its words; one or two, with them beside.
    const auto columns = std::max<int>(1, static_cast<int>(card.works.size()));
    const bool beside = columns < 3;
    const int column = (kInner - (columns - 1) * kGap) / columns;
    const int poster_width = columns == 1 ? 296 : columns == 2 ? 236 : column;
    const int poster_height = poster_width * 142 / 100;
    const int posters_top = 420;
    const int posters_end =
        card.works.isEmpty() ? posters_top : posters_top + poster_height + (beside ? 48 : 150);
    const int facts_end = posters_end + static_cast<int>(card.facts.size()) * kFactHeight;
    const int height = std::max(kLeast, facts_end + 64 + 56 + kMargin);

    QImage image(kWidth, height, QImage::Format_RGB32);
    image.fill(colors.canvas);
    QPainter painter(&image);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing |
                           QPainter::SmoothPixmapTransform);

    if (!card.art.isNull()) {
        // As on the page: it dissolves into the canvas, more under the words, at the left.
        const QRectF place(0, 0, kWidth, posters_top + poster_height / 3.0);
        const auto size = QSizeF(card.art.size());
        const auto shown = place.size().scaled(size, Qt::KeepAspectRatio);
        painter.drawImage(place, card.art,
                          QRectF(QPointF((size.width() - shown.width()) / 2,
                                         (size.height() - shown.height()) / 2),
                                 shown));
        const auto veil = [&](const QPointF& to,
                              std::initializer_list<std::pair<double, double>> stops) {
            QLinearGradient gradient(QPointF(), to);
            for (const auto& [at, strength] : stops) {
                auto color = colors.canvas;
                color.setAlphaF(static_cast<float>(strength));
                gradient.setColorAt(at, color);
            }
            painter.fillRect(place.adjusted(0, 0, 0, 1), gradient);
        };
        veil(place.topRight(),
             {{0.0, light ? 0.80 : 0.62}, {0.45, light ? 0.62 : 0.42}, {1.0, light ? 0.30 : 0.10}});
        // From the figures down it is enough by itself for their small words to read on any art.
        veil(place.bottomLeft(), {{0.0, 0.10},
                                  {kFiguresTop / place.height(), 0.55},
                                  {(kFiguresTop + 40) / place.height(), 0.77},
                                  {1.0, 1.0}});
    }

    painter.setPen(colors.ink);
    painter.setFont(font(76, QFont::Bold));
    drawLines(painter, QStringLiteral("%1 en anime").arg(card.year), QPointF(kMargin, 64), kInner,
              1);

    const int figure_width =
        card.figures.isEmpty() ? kInner : kInner / static_cast<int>(card.figures.size());
    // All of one size, the one at which the longest ("99 h 59 min") is whole and apart.
    int figure_size = 54;
    for (const auto& [caption, value] : card.figures) {
        while (figure_size > 28 &&
               QFontMetricsF(font(figure_size, QFont::DemiBold)).horizontalAdvance(value) >
                   figure_width - 2 * kGap) {
            --figure_size;
        }
    }
    for (qsizetype i = 0; i < card.figures.size(); ++i) {
        const auto& [caption, value] = card.figures.at(i);
        const auto x = kMargin + static_cast<qreal>(i * figure_width);
        painter.setPen(colors.ink);
        painter.setFont(font(figure_size, QFont::DemiBold));
        const auto end = drawLines(painter, value, QPointF(x, kFiguresTop), figure_width - kGap, 1);
        painter.setPen(colors.muted);
        painter.setFont(font(28));
        drawLines(painter, caption, QPointF(x, end + 2), figure_width - kGap, 1);
    }

    for (qsizetype i = 0; i < card.works.size(); ++i) {
        const auto& work = card.works.at(i);
        const QRectF place(kMargin + static_cast<qreal>(i * (column + kGap)), posters_top,
                           poster_width, poster_height);
        QPainterPath shape;
        shape.addRoundedRect(place, 12, 12);
        painter.fillPath(shape, colors.raised);
        if (!work.poster.isNull()) {
            // It fills its place; what does not fit is cut from both sides.
            const auto size = QSizeF(work.poster.size());
            const auto shown = place.size().scaled(size, Qt::KeepAspectRatio);
            painter.save();
            painter.setClipPath(shape);
            painter.drawImage(place, work.poster,
                              QRectF(QPointF((size.width() - shown.width()) / 2,
                                             (size.height() - shown.height()) / 2),
                                     shown));
            painter.restore();
        }
        painter.setPen(colors.ink);
        const auto title_font = font(columns == 1 ? 44 : columns == 2 ? 30 : 26, QFont::DemiBold);
        const auto detail_font = font(columns == 1 ? 30 : 24);
        const bool titled = work.poster.isNull(); // its place carries the title
        if (titled) {
            constexpr int kPadding = 20;
            painter.setFont(font(26, QFont::DemiBold));
            drawLines(painter, work.title, place.topLeft() + QPointF(kPadding, kPadding),
                      place.width() - 2 * kPadding, 6);
        }
        QPointF words(place.left(), place.bottom() + (titled ? 12 : 14));
        qreal width = place.width();
        const int most = beside ? 5 : 2;
        if (beside) { // half way up the poster
            words.setX(place.right() + kGap + (columns == 1 ? 8 : 0));
            width = place.left() + column - words.x();
            const auto lines = titled ? 0 : linesOf(work.title, title_font, width, most).size();
            const auto tall = static_cast<qreal>(lines) * QFontMetricsF(title_font).lineSpacing() +
                              QFontMetricsF(detail_font).lineSpacing();
            words.setY(place.center().y() - tall / 2);
        }
        if (!titled) {
            painter.setFont(title_font);
            words.setY(drawLines(painter, work.title, words, width, most));
        }
        painter.setPen(colors.muted);
        painter.setFont(detail_font);
        drawLines(painter, work.detail, words + QPointF(0, 2), width, 1);
    }

    for (qsizetype i = 0; i < card.facts.size(); ++i) {
        const auto& [caption, value] = card.facts.at(i);
        const QRectF row(kMargin, posters_end + static_cast<qreal>(i * kFactHeight), kInner,
                         kFactHeight);
        painter.setPen(QPen(colors.stroke, 2));
        painter.drawLine(row.topLeft(), row.topRight());
        painter.setPen(colors.muted);
        painter.setFont(font(30));
        painter.drawText(row, Qt::AlignLeft | Qt::AlignVCenter, caption);
        painter.setPen(colors.ink);
        painter.setFont(font(30, QFont::DemiBold));
        painter.drawText(row, Qt::AlignRight | Qt::AlignVCenter, value);
    }

    const QRectF footer(kMargin, height - kMargin - 56, 56, 56);
    qreal name_left = footer.left();
    if (const QImage icon(QStringLiteral(":/qt/qml/AnimeHub/assets/animehub.png"));
        !icon.isNull()) {
        painter.drawImage(footer, icon);
        name_left = footer.right() + 16;
    }
    painter.setPen(colors.ink);
    painter.setFont(font(32, QFont::DemiBold));
    painter.drawText(QRectF(name_left, footer.top(), kInner, footer.height()),
                     Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("AnimeHub"));
    painter.end();
    return image;
}

} // namespace animehub::app
