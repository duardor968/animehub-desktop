#include "history_view.h"

#include "display.h"

#include <algorithm>
#include <chrono>
#include <cmath>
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
    if (active) {
        look(false);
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
    }
    emit activeChanged();
}

void HistoryView::setSlug(const QString& slug) {
    if (slug_ == slug) {
        return;
    }
    slug_ = slug;
    read_ = false;
    next_.reset();
    show({});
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
    today_ = QDate::currentDate();
    // As much as was on view, so that what the person looks at stays in place.
    auto page = library_.repository().history().page(
        slug_, {}, std::max(kPageLines, static_cast<int>(lines_.size())));
    if (!page) {
        report(page.error());
        return;
    }
    const bool first = !std::exchange(read_, true);
    next_ = page->next;
    const bool was_empty = lines_.isEmpty();
    show(std::move(page->lines));
    if (first && was_empty && lines_.isEmpty()) {
        emit countChanged(); // read, and there is nothing
    }
    readSummary();
}

void HistoryView::show(QList<HistoryLine> lines) {
    // A line is known by its oldest viewing: a new one of the same sitting joins it. What is
    // equal at both ends stays; what is between them is replaced.
    const auto same = [](const HistoryLine& a, const HistoryLine& b) {
        return a.ids.last() == b.ids.last();
    };
    const auto size = lines_.size();
    const auto common = std::min(size, lines.size());
    qsizetype head = 0;
    while (head < common && same(lines_[head], lines[head])) {
        ++head;
    }
    qsizetype tail = 0;
    while (tail < common - head && same(lines_[size - 1 - tail], lines[lines.size() - 1 - tail])) {
        ++tail;
    }
    if (const auto gone = size - head - tail; gone > 0) {
        beginRemoveRows({}, static_cast<int>(head), static_cast<int>(head + gone - 1));
        lines_.remove(head, gone);
        endRemoveRows();
    }
    if (const auto added = lines.size() - head - tail; added > 0) {
        beginInsertRows({}, static_cast<int>(head), static_cast<int>(head + added - 1));
        for (qsizetype i = 0; i < added; ++i) {
            lines_.insert(head + i, lines[head + i]);
        }
        endInsertRows();
    }
    for (qsizetype row = 0; row < lines_.size(); ++row) {
        const auto at = index(static_cast<int>(row));
        if (lines_[row] != lines[row]) {
            lines_[row] = std::move(lines[row]);
            emit dataChanged(at, at);
        }
    }
    if (lines_.size() != size) {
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
                display::duration(played->watchedMs) + QStringLiteral(" · última vez, ") + day;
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
    return QStringLiteral("Las estadísticas pierden el tiempo y las fechas. Los episodios vistos "
                          "siguen marcados como vistos.");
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
        parts.append(QStringLiteral("%1 veces").arg(line.finished));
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
    if (page->lines.isEmpty()) {
        return;
    }
    beginInsertRows({}, static_cast<int>(lines_.size()),
                    static_cast<int>(lines_.size() + page->lines.size()) - 1);
    lines_.append(std::move(page->lines));
    endInsertRows();
    emit countChanged();
}

void HistoryView::remove(int row) {
    if (row < 0 || row >= lines_.size()) {
        return;
    }
    removed(library_.removeHistory(lines_.at(row).ids), QStringLiteral("Quitado del historial"));
}

void HistoryView::clear() {
    removed(library_.clearHistory(), QStringLiteral("Historial borrado"));
}

void HistoryView::removed(const storage::Stored<int>& removal, const QString& text) {
    if (!removal) {
        report(removal.error());
        return;
    }
    // What was removed before it can no longer be brought back.
    if (const int before = std::exchange(removal_, *removal); before > 0) {
        static_cast<void>(library_.repository().history().forget(before));
    }
    if (active_) {
        reload();
    }
    emit undoable(text);
}

void HistoryView::undo() {
    if (const int removal = std::exchange(removal_, 0); removal > 0) {
        if (const auto undone = library_.undoHistory(removal); !undone) {
            report(undone.error());
        }
    }
}

void HistoryView::report(const storage::StorageError& error) {
    qWarning("history: %s", qPrintable(error.message));
    emit message(display::storageError(error.message), true);
}

} // namespace animehub::app
