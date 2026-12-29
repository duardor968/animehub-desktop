#include "episode_model.h"

#include "display.h"

#include <algorithm>
#include <utility>

namespace animehub::app {

using downloads::TaskState;

namespace {

bool sameNumbers(const QList<library::EpisodeRecord>& a, const QList<library::EpisodeRecord>& b) {
    return std::ranges::equal(a, b, {}, &library::EpisodeRecord::number,
                              &library::EpisodeRecord::number);
}

// "Quedan 12 min"; the minute it was left at while its length is not known.
QString progressText(const library::EpisodeRecord& episode) {
    if (episode.state != library::WatchState::Watching || episode.positionMs <= 0) {
        return {};
    }
    const auto left = (episode.durationMs - episode.positionMs) / 1000;
    return left > 0 ? display::remainingPhrase(left, true) : display::clock(episode.positionMs);
}

} // namespace

// ---- EpisodeSpan

EpisodeSpan::EpisodeSpan(const EpisodeModel& source) : source_(source) {}

void EpisodeSpan::reset(const QList<int>& rows) {
    if (rows.isEmpty() && rows_.isEmpty()) {
        return;
    }
    beginResetModel();
    rows_ = rows;
    endResetModel();
    emit countChanged();
}

void EpisodeSpan::show(const QList<int>& rows) {
    if (rows == rows_) {
        return;
    }
    const auto remove = [this](qsizetype first, qsizetype last) {
        beginRemoveRows({}, static_cast<int>(first), static_cast<int>(last));
        rows_.remove(first, last - first + 1);
        endRemoveRows();
    };
    for (auto last = rows_.size() - 1; last >= 0; --last) {
        if (!rows.contains(rows_[last])) {
            auto first = last;
            while (first > 0 && !rows.contains(rows_[first - 1])) {
                --first;
            }
            remove(first, last);
            last = first;
        }
    }
    // The rows are in order, so only the cards can have changed places among those that stay.
    if (const auto cards = rows_.indexOf(kCards); cards >= 0) {
        const auto before = std::ranges::count_if(rows.first(rows.indexOf(kCards)),
                                                  [this](int row) { return rows_.contains(row); });
        if (before != cards) {
            remove(cards, cards);
        }
    }
    for (qsizetype first = 0; first < rows.size(); ++first) {
        if (first < rows_.size() && rows_[first] == rows[first]) {
            continue;
        }
        auto last = first;
        while (last + 1 < rows.size() && !rows_.contains(rows[last + 1])) {
            ++last;
        }
        beginInsertRows({}, static_cast<int>(first), static_cast<int>(last));
        for (auto row = first; row <= last; ++row) {
            rows_.insert(row, rows[row]);
        }
        endInsertRows();
        first = last;
    }
    emit countChanged();
}

void EpisodeSpan::refresh(int first, int last) {
    const auto shown = [&](qsizetype row) {
        return row < rows_.size() && rows_[row] >= first && rows_[row] <= last;
    };
    for (qsizetype row = 0; row < rows_.size(); ++row) {
        if (shown(row)) {
            auto end = row;
            while (shown(end + 1)) {
                ++end;
            }
            emit dataChanged(index(static_cast<int>(row)), index(static_cast<int>(end)));
            row = end;
        }
    }
}

int EpisodeSpan::rowOf(double number) const {
    const int row = source_.rowOf(number);
    return row < 0 ? -1 : static_cast<int>(rows_.indexOf(row));
}

int EpisodeSpan::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant EpisodeSpan::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rows_.size()) {
        return {};
    }
    const int row = rows_[index.row()];
    if (role == EpisodeModel::CardsRole) {
        return row == kCards;
    }
    return row == kCards ? QVariant() : source_.data(source_.index(row), role);
}

QHash<int, QByteArray> EpisodeSpan::roleNames() const {
    auto names = source_.roleNames();
    names.insert(EpisodeModel::CardsRole, "cards");
    return names;
}

// ---- EpisodeModel

EpisodeModel::EpisodeModel(const DownloadRequests* requests, QObject* parent)
    : QAbstractListModel(parent), requests_(requests), rows_(*this), next_(*this) {
    if (requests_ != nullptr) {
        connect(requests_, &DownloadRequests::laterChanged, this, &EpisodeModel::selectionChanged);
    }
}

QString EpisodeModel::countText(const QList<double>& numbers) {
    if (numbers.isEmpty()) {
        return {};
    }
    return numbers.size() == 1 ? QStringLiteral("ep. ") + display::episodeNumber(numbers.first())
                               : display::episodes(static_cast<int>(numbers.size()));
}

int EpisodeModel::rowsOn(qsizetype size, int page) {
    return static_cast<int>(
        std::clamp<qsizetype>(size - qsizetype{page} * kPageSize, 0, kPageSize));
}

int EpisodeModel::pageCount() const {
    return static_cast<int>((episodes_.size() + kPageSize - 1) / kPageSize);
}

QStringList EpisodeModel::pageLabels() const {
    QStringList labels;
    for (qsizetype start = 0; start < episodes_.size(); start += kPageSize) {
        const auto end = std::min(start + kPageSize, episodes_.size()) - 1;
        const auto from = display::episodeNumber(episodes_[start].number);
        labels.append(start == end
                          ? from
                          : from + QChar(0x2013) + display::episodeNumber(episodes_[end].number));
    }
    return labels;
}

void EpisodeModel::load(QList<library::EpisodeRecord> episodes, std::optional<double> shown) {
    if (episodes.isEmpty() && episodes_.isEmpty()) {
        return;
    }
    beginResetModel();
    episodes_ = std::move(episodes);
    selected_.clear();
    anchor_.reset();
    page_ = 0;
    show_watched_ = false;
    next_number_ = shown;
    if (shown) {
        if (const int index = indexOf(*shown); index >= 0) {
            page_ = index / kPageSize;
        }
    }
    endResetModel();
    arrange(true);
    emit countChanged();
    emit pageChanged();
    emit selectionChanged();
}

void EpisodeModel::setEpisodes(QList<library::EpisodeRecord> episodes) {
    const bool selection_shrinks = std::ranges::any_of(selected_, [&episodes](double number) {
        return std::ranges::find(episodes, number, &library::EpisodeRecord::number) ==
               episodes.end();
    });
    if (selection_shrinks) {
        QSet<double> kept;
        for (const auto& episode : episodes) {
            if (selected_.contains(episode.number)) {
                kept.insert(episode.number);
            }
        }
        selected_ = std::move(kept);
    }
    if (episodes.size() == episodes_.size() && sameNumbers(episodes, episodes_)) {
        episodes_ = std::move(episodes);
        refreshPage();
        arrange(false);
        emit selectionChanged(); // what can be downloaded may have changed
        return;
    }
    // Episodes only ever get appended (a new one airs, the next page arrives): insert them
    // without resetting, so the list keeps its scroll position.
    const bool appended = episodes.size() > episodes_.size() &&
                          sameNumbers(episodes_, episodes.mid(0, episodes_.size()));
    if (appended) {
        const int before = rowCount();
        const int after = rowsOn(episodes.size(), page_);
        if (after > before) {
            beginInsertRows({}, before, after - 1);
            episodes_ = std::move(episodes);
            endInsertRows();
        } else {
            episodes_ = std::move(episodes);
        }
        refreshPage();
        arrange(false);
        emit countChanged();
        emit pageChanged();
        emit selectionChanged();
        return;
    }
    beginResetModel();
    episodes_ = std::move(episodes);
    page_ = std::clamp(page_, 0, std::max(0, pageCount() - 1));
    endResetModel();
    arrange(true);
    emit countChanged();
    emit pageChanged();
    emit selectionChanged();
}

void EpisodeModel::setPage(int page) {
    page = std::clamp(page, 0, std::max(0, pageCount() - 1));
    if (page == page_) {
        return;
    }
    beginResetModel();
    page_ = page;
    endResetModel();
    arrange(true);
    emit countChanged();
    emit pageChanged();
    emit selectionChanged();
}

void EpisodeModel::arrange(bool afresh) {
    const int start = next_number_ ? rowOf(*next_number_) : -1;
    const int end = start < 0 ? 0 : std::min(rowCount(), start + card_count_);
    int watched = 0;
    QList<int> rows;
    QList<int> cards;
    for (int row = 0; row < rowCount(); ++row) {
        if (row < start && episodes_[first() + row].state == library::WatchState::Watched) {
            ++watched;
            if (!show_watched_) {
                continue;
            }
        }
        if (row >= start && row < end) {
            if (cards.isEmpty()) {
                rows.append(EpisodeSpan::kCards);
            }
            cards.append(row);
        } else {
            rows.append(row);
        }
    }
    if (afresh) {
        next_.reset(cards);
        rows_.reset(rows);
    } else {
        next_.show(cards);
        rows_.show(rows);
    }
    watched_before_ = watched;
    emit arranged();
}

void EpisodeModel::setNext(std::optional<double> number) {
    if (number != next_number_) {
        next_number_ = number;
        arrange(false);
    }
}

void EpisodeModel::setCardCount(int count) {
    if (count != card_count_) {
        card_count_ = count;
        arrange(false);
    }
}

void EpisodeModel::setShowWatched(bool show) {
    if (show != show_watched_) {
        show_watched_ = show;
        arrange(false);
    }
}

int EpisodeModel::indexOf(double number) const {
    const auto it = std::ranges::find(episodes_, number, &library::EpisodeRecord::number);
    return it == episodes_.end() ? -1 : static_cast<int>(it - episodes_.begin());
}

int EpisodeModel::rowOf(double number) const {
    const int index = indexOf(number);
    return index >= first() && index < first() + rowCount() ? index - first() : -1;
}

void EpisodeModel::refresh(double number) {
    if (const int row = rowOf(number); row >= 0) {
        emit dataChanged(index(row), index(row));
        rows_.refresh(row, row);
        next_.refresh(row, row);
    }
}

void EpisodeModel::refreshPage() {
    if (rowCount() > 0) {
        emit dataChanged(index(0), index(rowCount() - 1));
        rows_.refresh(0, rowCount() - 1);
        next_.refresh(0, rowCount() - 1);
    }
}

void EpisodeModel::setTask(const downloads::Task& task) {
    if (task.state == TaskState::Cancelled || task.state == TaskState::Completed) {
        if (!tasks_.remove(task.number)) {
            return;
        }
    } else {
        tasks_.insert(task.number, task);
    }
    refresh(task.number);
    if (selected_.contains(task.number)) {
        emit selectionChanged();
    }
}

void EpisodeModel::setTasks(const QList<downloads::Task>& tasks) {
    tasks_.clear();
    for (const auto& task : tasks) {
        if (task.state != TaskState::Cancelled && task.state != TaskState::Completed) {
            tasks_.insert(task.number, task);
        }
    }
    refreshPage();
    emit selectionChanged();
}

std::optional<library::EpisodeRecord> EpisodeModel::episode(double number) const {
    const int index = indexOf(number);
    return index >= 0 ? std::optional(episodes_[index]) : std::nullopt;
}

std::optional<downloads::Task> EpisodeModel::task(double number) const {
    const auto it = tasks_.find(number);
    return it == tasks_.end() ? std::nullopt : std::optional(*it);
}

void EpisodeModel::setAbsent(QHash<double, library::FileState> absent, QSet<double> elsewhere) {
    if (absent == absent_ && elsewhere == elsewhere_) {
        return;
    }
    absent_ = std::move(absent);
    elsewhere_ = std::move(elsewhere);
    refreshPage();
    emit selectionChanged(); // what can be downloaded may have changed
}

bool EpisodeModel::hasFile(const library::EpisodeRecord& episode) const {
    return !episode.filePath.isEmpty() &&
           absent_.value(episode.number, library::FileState::Here) != library::FileState::Lost;
}

bool EpisodeModel::isAway(const library::EpisodeRecord& episode) const {
    return library::isAway(absent_.value(episode.number, library::FileState::Here));
}

bool EpisodeModel::downloadable(const library::EpisodeRecord& episode) const {
    return !hasFile(episode) || (isAway(episode) && elsewhere_.contains(episode.number));
}

DownloadRequests::Offer
EpisodeModel::offer(const std::function<bool(const library::EpisodeRecord&)>& among) const {
    QList<double> fresh;
    QList<double> held;
    for (const auto& episode : episodes_) {
        if (!downloadable(episode) || !among(episode)) {
            continue;
        }
        const auto task = tasks_.constFind(episode.number);
        if (task == tasks_.cend()) {
            fresh.append(episode.number);
        } else if (task->held) {
            held.append(episode.number);
        }
    }
    return requests_ ? requests_->offer(fresh, held) : DownloadRequests::Offer{.numbers = fresh};
}

DownloadRequests::Offer EpisodeModel::selectedOffer() const {
    return offer([this](const auto& episode) { return selected_.contains(episode.number); });
}

int EpisodeModel::selectedMissing() const {
    return static_cast<int>(selectedOffer().numbers.size());
}

QString EpisodeModel::downloadText() const {
    const auto offer = selectedOffer();
    return display::downloadLabel(offer.numbers.isEmpty() ? requests_ && requests_->later()
                                                          : offer.later,
                                  countText(offer.numbers));
}

int EpisodeModel::pageSelection() const {
    int selected = 0;
    for (int row = 0; row < rowCount(); ++row) {
        selected += selected_.contains(episodes_[first() + row].number) ? 1 : 0;
    }
    if (selected == 0) {
        return Qt::Unchecked;
    }
    return selected == rowCount() ? Qt::Checked : Qt::PartiallyChecked;
}

QList<double> EpisodeModel::selection() const {
    QList<double> numbers;
    for (const auto& episode : episodes_) {
        if (selected_.contains(episode.number)) {
            numbers.append(episode.number);
        }
    }
    return numbers;
}

void EpisodeModel::toggle(double number, bool extend) {
    const int to = indexOf(number);
    if (to < 0) {
        return;
    }
    const int from = extend && anchor_ ? indexOf(*anchor_) : -1;
    if (from >= 0) {
        for (int index = std::min(from, to); index <= std::max(from, to); ++index) {
            selected_.insert(episodes_[index].number);
        }
        refreshPage();
    } else {
        if (!selected_.remove(number)) {
            selected_.insert(number);
        }
        refresh(number);
    }
    anchor_ = number;
    emit selectionChanged();
}

void EpisodeModel::selectPage(bool selected) {
    for (int row = 0; row < rowCount(); ++row) {
        const auto number = episodes_[first() + row].number;
        if (selected) {
            selected_.insert(number);
        } else {
            selected_.remove(number);
        }
    }
    anchor_.reset();
    refreshPage();
    emit selectionChanged();
}

void EpisodeModel::selectAll() {
    for (const auto& episode : std::as_const(episodes_)) {
        selected_.insert(episode.number);
    }
    anchor_.reset();
    refreshPage();
    emit selectionChanged();
}

bool EpisodeModel::reveal(double number) {
    const int index = indexOf(number);
    if (index < 0) {
        return false;
    }
    setPage(index / kPageSize);
    if (rows_.rowOf(number) < 0 && next_.rowOf(number) < 0) {
        setShowWatched(true);
    }
    return true;
}

double EpisodeModel::shownFrom(double number) const {
    double shown = -1;
    for (int row = 0; row < rowCount(); ++row) {
        const double at = episodes_[first() + row].number;
        if (rows_.rowOf(at) < 0 && next_.rowOf(at) < 0) {
            continue;
        }
        shown = at;
        if (at >= number) {
            break;
        }
    }
    return shown;
}

QList<QUrl> EpisodeModel::files(double number) const {
    const bool all = selected_.contains(number);
    QList<QUrl> files;
    for (const auto& episode : episodes_) {
        if (hasFile(episode) && !isAway(episode) &&
            (episode.number == number || (all && selected_.contains(episode.number)))) {
            files.append(QUrl::fromLocalFile(episode.filePath));
        }
    }
    return files;
}

void EpisodeModel::clearSelection() {
    if (selected_.isEmpty()) {
        return;
    }
    selected_.clear();
    anchor_.reset();
    refreshPage();
    emit selectionChanged();
}

QString EpisodeModel::standing(const library::EpisodeRecord& episode) const {
    QStringList parts;
    if (episode.state == library::WatchState::Watched) {
        parts.append(QStringLiteral("Visto"));
    } else if (const auto progress = progressText(episode); !progress.isEmpty()) {
        parts.append(progress);
    }
    if (const auto task = tasks_.find(episode.number); task != tasks_.end()) {
        if (task->state == TaskState::Failed) {
            parts.append(QStringLiteral("No se pudo descargar"));
        }
        parts.append(display::download(*task));
    } else if (const auto why = absent_.value(episode.number, library::FileState::Here);
               why != library::FileState::Here) {
        parts.append(display::absence(why));
    } else if (!episode.filePath.isEmpty()) {
        parts.append(QStringLiteral("En disco"));
    } else {
        parts.append(QStringLiteral("Sin descargar"));
    }
    parts.removeAll(QString());
    return parts.join(QStringLiteral(" · "));
}

int EpisodeModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : rowsOn(episodes_.size(), page_);
}

QVariant EpisodeModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rowCount()) {
        return {};
    }
    const auto& episode = episodes_[first() + index.row()];
    const auto task = tasks_.find(episode.number);
    const bool has_task = task != tasks_.end();
    switch (role) {
    case NumberRole:
        return episode.number;
    case LabelRole:
    case Qt::DisplayRole:
        return display::episode(episode.number);
    case TitleRole:
        return episode.title;
    case DateRole:
        return display::date(episode.publishedAt);
    case ImageRole:
        return episode.imageUrl;
    case WatchStateRole:
        return static_cast<int>(episode.state);
    case ProgressRole:
        // In progress, or left halfway for another one.
        return (episode.state == library::WatchState::Watching || episode.positionMs > 0) &&
                       episode.durationMs > 0
                   ? static_cast<double>(episode.positionMs) /
                         static_cast<double>(episode.durationMs)
                   : -1.0;
    case FreshRole:
        return episode.isNew;
    case HasFileRole:
        return hasFile(episode);
    case DownloadStateRole:
        return !has_task    ? QString()
               : task->held ? QStringLiteral("later")
                            : downloads::stateKey(task->state);
    case DownloadProgressRole:
        return has_task ? downloads::downloadedShare(*task) : 0.0;
    case SelectedRole:
        return selected_.contains(episode.number);
    case FirstRole:
        return first() + index.row() == 0;
    case StandingRole:
        return standing(episode);
    default:
        return {};
    }
}

QHash<int, QByteArray> EpisodeModel::roleNames() const {
    return {{NumberRole, "number"},
            {LabelRole, "label"},
            {TitleRole, "title"},
            {DateRole, "date"},
            {ImageRole, "imageUrl"},
            {WatchStateRole, "watchState"},
            {ProgressRole, "progress"},
            {FreshRole, "fresh"},
            {HasFileRole, "hasFile"},
            {DownloadStateRole, "downloadState"},
            {DownloadProgressRole, "downloadProgress"},
            {SelectedRole, "selected"},
            {FirstRole, "first"},
            {StandingRole, "standing"}};
}

} // namespace animehub::app
