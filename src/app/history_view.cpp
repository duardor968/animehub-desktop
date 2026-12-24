#include "history_view.h"

#include "display.h"

#include <QThreadPool>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace animehub::app {
namespace {

using library::HistoryLine;

// Lines read at a time; whole days, so usually a few more.
constexpr int kPageLines = 50;

// 1, 2, 3…: whole episodes one after another.
bool isRun(const QList<double>& numbers) {
    return numbers.last() - numbers.first() == static_cast<double>(numbers.size() - 1) &&
           std::ranges::all_of(numbers, [](double number) { return number == std::trunc(number); });
}

} // namespace

DayWatch::DayWatch(QObject* parent) : QObject(parent) {
    timer_.setInterval(std::chrono::seconds(30));
    connect(&timer_, &QTimer::timeout, this, [this] { look(true); });
}

void DayWatch::setActive(bool active) {
    active_ = active;
    if (active) {
        look(false);
    }
    follow();
}

void DayWatch::setWindowShown(bool shown) {
    window_shown_ = shown;
    if (shown && active_) {
        look(true);
    }
    follow();
}

void DayWatch::follow() {
    if (active_ && window_shown_) {
        timer_.start();
    } else {
        timer_.stop();
    }
}

void DayWatch::look(bool announce) {
    const auto now = QDateTime::currentDateTime();
    const bool other = now.date() != day_ || now.offsetFromUtc() != offset_;
    day_ = now.date();
    offset_ = now.offsetFromUtc();
    if (other && announce) {
        emit changed();
    }
}

HistoryView::HistoryView(library::LibraryService& library, QObject* parent)
    : QAbstractListModel(parent), library_(library) {
    // A playback says something every few seconds; a mark of several anime, all at once.
    reload_timer_.setSingleShot(true);
    reload_timer_.setInterval(100);
    connect(&reload_timer_, &QTimer::timeout, this, &HistoryView::reload);
    connect(&library_, &library::LibraryService::animeChanged, this, &HistoryView::changed);
    connect(&library_, &library::LibraryService::historyChanged, this, [this] { changed(slug_); });
    connect(&day_, &DayWatch::changed, this, [this] {
        reload();
        today_ = QDate::currentDate();
        if (!lines_.isEmpty()) { // the same lines read otherwise: "Hoy" is "Ayer"
            emit dataChanged(index(0), index(rowCount() - 1), {DayRole, TimeRole});
        }
    });
}

void HistoryView::setActive(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    day_.setActive(active);
    if (active) {
        reload();
    } else {
        reload_timer_.stop();
        whole_ = restored_ = false;
    }
    emit activeChanged();
}

void HistoryView::setSlug(const QString& slug) {
    if (slug_ == slug) {
        return;
    }
    slug_ = slug;
    whole_ = restored_ = false;
    stale_ = true; // what is being read is of the other
    show({.gone = lines_.size()});
    read_ = false;
    if (!summary_.isEmpty()) {
        summary_.clear();
        emit summaryChanged();
    }
    if (active_) {
        reload();
    }
}

void HistoryView::changed(const QString& slug) {
    if (active_ && (slug_.isEmpty() || slug == slug_)) {
        reload_timer_.start();
    }
}

void HistoryView::reload() {
    reload_timer_.stop();
    if (writing_) {
        return; // read when it is written
    }
    const auto& history = library_.repository().history();
    if (!read_) { // a page, at once
        read(history.page(slug_, {}, kPageLines).transform([this](library::HistoryPage page) {
            return changeOf(lines_, std::move(page));
        }));
        return;
    }
    if (reading_) {
        stale_ = true;
        return;
    }
    stale_ = false;
    // As much as was on view, so that what the person looks at stays in place. It may be years:
    // even comparing it takes a while.
    const int least = whole_ ? std::numeric_limits<int>::max()
                             : std::max(kPageLines, static_cast<int>(lines_.size()));
    // And the line that comes back: the last one may be a day of its own, past all those.
    const auto until = restored_ && removed_ > 0 ? std::optional(removed_at_) : std::nullopt;
    reading_ = true;
    history.ask<Change>(
        this,
        [slug = slug_, least, until, now = lines_](const library::History& all) mutable {
            const auto lines = std::exchange(now, {});
            return all.page(slug, {}, least, until).transform([&lines](library::HistoryPage page) {
                return changeOf(lines, std::move(page));
            });
        },
        [this](storage::Stored<Change> change) {
            reading_ = false;
            if (!active_ || writing_) {
                return; // read again when it is on view, or written
            }
            if (stale_) {
                reload();
                return;
            }
            read(std::move(change));
        });
}

void HistoryView::read(storage::Stored<Change> change) {
    const bool whole = std::exchange(whole_, false);
    const bool restored = std::exchange(restored_, false);
    if (!change) {
        report(change.error());
        return;
    }
    today_ = QDate::currentDate();
    const bool first = !std::exchange(read_, true);
    const bool was_empty = lines_.isEmpty();
    show(std::move(*change));
    if (first && was_empty && lines_.isEmpty()) {
        emit countChanged(); // read, and there is nothing
    }
    readSummary();
    if (whole && !next_) {
        emit wholeRead();
    }
    if (restored) {
        const auto line = std::ranges::find_if(lines_, [this](const HistoryLine& each) {
            return removed_ == 0 || each.ids.contains(removed_);
        });
        if (line != lines_.end()) {
            emit lineRestored(static_cast<int>(line - lines_.begin()));
        }
    }
}

HistoryView::Change HistoryView::changeOf(const QList<HistoryLine>& now,
                                          library::HistoryPage page) {
    // A line is known by its oldest viewing: a new one of the same sitting joins it. What is
    // equal at both ends stays; what is between them is replaced.
    const auto same = [](const HistoryLine& a, const HistoryLine& b) {
        return a.ids.last() == b.ids.last();
    };
    const auto& lines = page.lines;
    const auto common = std::min(now.size(), lines.size());
    qsizetype head = 0;
    while (head < common && same(now[head], lines[head])) {
        ++head;
    }
    qsizetype tail = 0;
    while (tail < common - head &&
           same(now[now.size() - 1 - tail], lines[lines.size() - 1 - tail])) {
        ++tail;
    }
    Change change{.head = head,
                  .gone = now.size() - head - tail,
                  .added = lines.sliced(head, lines.size() - head - tail),
                  .next = page.next};
    for (qsizetype row = 0; row < lines.size(); ++row) {
        if (row == head) {
            row = lines.size() - tail; // what is added is as it is
            if (row == lines.size()) {
                break;
            }
        }
        if (now[row < head ? row : row - lines.size() + now.size()] != lines[row]) {
            change.changed.append({static_cast<int>(row), lines[row]});
        }
    }
    return change;
}

void HistoryView::show(Change change) {
    // The view asks for more as soon as rows leave: not before they are all there.
    next_.reset();
    const auto [head, gone] = std::pair(change.head, change.gone);
    if (gone > 0) {
        beginRemoveRows({}, static_cast<int>(head), static_cast<int>(head + gone - 1));
        if (gone == lines_.size()) {
            // Letting go of years of lines takes a while too.
            QThreadPool::globalInstance()->start([lines = std::exchange(lines_, {})] {});
        } else {
            lines_.remove(head, gone);
        }
        endRemoveRows();
    }
    const auto added = change.added.size();
    if (added > 0) {
        beginInsertRows({}, static_cast<int>(head), static_cast<int>(head + added - 1));
        lines_.insert(head, added, {});
        std::ranges::move(change.added, lines_.begin() + head);
        endInsertRows();
    }
    for (auto& [row, line] : change.changed) {
        lines_[row] = std::move(line);
        emit dataChanged(index(row), index(row));
    }
    next_ = change.next;
    if (gone != added) {
        emit countChanged();
    }
}

void HistoryView::readSummary() {
    QString summary;
    if (!slug_.isEmpty()) {
        if (const auto played = library_.repository().history().played(slug_);
            played && played->watchedMs > 0) {
            auto day =
                display::pastDay(QDateTime::fromMSecsSinceEpoch(played->lastAt).date(), today_);
            day[0] = day[0].toLower();
            summary =
                display::duration(played->watchedMs) + QStringLiteral(" · última vez: ") + day;
        }
    }
    if (summary != summary_) {
        summary_ = summary;
        emit summaryChanged();
    }
}

QString HistoryView::emptyText() {
    return QStringLiteral("Aún no hay historial");
}

QString HistoryView::clearQuestion() {
    return QStringLiteral("¿Borrar todo el historial?");
}

QString HistoryView::clearDetail() {
    return QStringLiteral("Las estadísticas pierden las fechas, y el tiempo pasa a ser una "
                          "estimación. Los episodios vistos siguen marcados como vistos.");
}

int HistoryView::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(lines_.size());
}

QString HistoryView::textOf(const HistoryLine& line) const {
    if (line.marked) {
        return line.single ? QStringLiteral("Marcado como visto")
               : line.numbers.size() == 1
                   ? display::episode(line.numbers.first()) + QStringLiteral(" marcado como visto")
                   : display::episodes(static_cast<int>(line.numbers.size())) +
                         QStringLiteral(" marcados como vistos");
    }
    if (line.single && !line.category.isEmpty()) {
        return display::category(line.category);
    }
    return display::episode(line.numbers.first());
}

QString HistoryView::detailOf(const HistoryLine& line) const {
    if (line.marked) {
        return line.numbers.size() > 1 && isRun(line.numbers)
                   ? QStringLiteral("Episodios %1 a %2")
                         .arg(display::episodeNumber(line.numbers.first()),
                              display::episodeNumber(line.numbers.last()))
                   : QString();
    }
    QStringList parts;
    if (line.timeKnown) {
        parts.append(line.watchedMs > 0 ? display::duration(line.watchedMs)
                                        : QStringLiteral("Menos de 1 min"));
    }
    if (line.finished == 0) {
        parts.append(QStringLiteral("sin terminar"));
    } else if (line.finished > 1) {
        parts.append(QStringLiteral("%1 veces").arg(display::count(line.finished)));
    }
    return parts.join(QStringLiteral(" · "));
}

QVariant HistoryView::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= lines_.size()) {
        return {};
    }
    const auto& line = lines_.at(index.row());
    switch (role) {
    case SlugRole:
        return line.slug;
    case TitleRole:
    case Qt::DisplayRole:
        return line.title;
    case PosterRole:
        return line.posterUrl;
    case TextRole:
        return textOf(line);
    case DetailRole:
        return detailOf(line);
    case TimeRole:
        return display::time(QDateTime::fromMSecsSinceEpoch(line.endedAt));
    case DayRole:
        return display::pastDay(line.day, today_);
    case MarkedRole:
        return line.marked;
    case FinishedRole:
        return line.finished > 0;
    case EpisodeRole:
        return line.numbers.size() == 1 ? line.numbers.first() : -1.0;
    default:
        return {};
    }
}

QHash<int, QByteArray> HistoryView::roleNames() const {
    static const QHash<int, QByteArray> kRoles{
        {SlugRole, "slug"},       {TitleRole, "title"},   {PosterRole, "posterUrl"},
        {TextRole, "text"},       {DetailRole, "detail"}, {TimeRole, "time"},
        {DayRole, "day"},         {MarkedRole, "marked"}, {FinishedRole, "finished"},
        {EpisodeRole, "episode"},
    };
    return kRoles;
}

bool HistoryView::canFetchMore(const QModelIndex& parent) const {
    return !parent.isValid() && active_ && next_.has_value();
}

void HistoryView::fetchMore(const QModelIndex& parent) {
    if (!canFetchMore(parent)) {
        return;
    }
    auto page = library_.repository().history().page(slug_, next_, kPageLines);
    if (!page) {
        next_.reset(); // not again on every scroll; opening the page again tries anew
        report(page.error());
        return;
    }
    next_ = page->next;
    stale_ = stale_ || reading_; // what is being read is without these
    if (page->lines.isEmpty()) {
        return;
    }
    beginInsertRows({}, static_cast<int>(lines_.size()),
                    static_cast<int>(lines_.size() + page->lines.size()) - 1);
    lines_.append(std::move(page->lines));
    endInsertRows();
    emit countChanged();
}

void HistoryView::readWhole() {
    if (!next_) {
        emit wholeRead();
        return;
    }
    whole_ = true;
    reload();
}

void HistoryView::remove(int row) {
    if (row < 0 || row >= lines_.size() || writing_) {
        return;
    }
    const auto oldest = lines_.at(row).ids.last();
    const auto started = lines_.at(row).startedAt;
    const auto removal = library_.removeHistory(lines_.at(row).ids);
    if (removal) {
        removed_ = oldest;
        removed_at_ = started;
        stale_ = stale_ || reading_;
        beginRemoveRows({}, row, row);
        lines_.removeAt(row);
        endRemoveRows();
        emit countChanged();
        readSummary();
    }
    removed(removal, QStringLiteral("Quitado del historial"));
}

void HistoryView::clear() {
    if (writing_) {
        return;
    }
    writing_ = true;
    library_.clearHistory(this, [this](const storage::Stored<int>& removal) {
        writing_ = false;
        if (removal) {
            removed_ = 0;
        }
        if (active_) {
            reload();
        }
        removed(removal, QStringLiteral("Historial borrado"));
    });
}

void HistoryView::removed(const storage::Stored<int>& removal, const QString& text) {
    if (!removal) {
        report(removal.error());
        return;
    }
    // What was removed before it can no longer be brought back.
    if (const int before = std::exchange(removal_, *removal); before > 0) {
        library_.repository().history().forget(before);
    }
    emit undoable(text);
}

void HistoryView::undo() {
    if (writing_) {
        emit undoDeclined();
        return;
    }
    if (removal_ == 0) {
        return;
    }
    writing_ = true;
    library_.undoHistory(std::exchange(removal_, 0), this,
                         [this](const storage::Stored<void>& undone) {
                             writing_ = false;
                             if (active_) {
                                 restored_ = undone.has_value();
                                 reload();
                             }
                             if (!undone) {
                                 report(undone.error());
                             }
                         });
}

void HistoryView::report(const storage::StorageError& error) {
    qWarning("history: %s", qPrintable(error.message));
    emit message(display::storageError(error.message), true);
}

} // namespace animehub::app
