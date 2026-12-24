#include "download_series_model.h"

#include <QQmlEngine>
#include <QSet>

#include <algorithm>

namespace animehub::app {
namespace {

// Turns `current` into `next` through removals, moves and insertions keyed by `key_of`, so a
// view keeps the delegates of the rows that stay. What leaves or arrives together does so in one
// step, and a row that goes further down moves once instead of every row it jumps over. The
// callbacks change `current` themselves.
template <typename Row, typename KeyOf, typename Remove, typename Move, typename Insert,
          typename Update>
void reconcile(const QList<Row>& current, const QList<Row>& next, KeyOf key_of, Remove remove,
               Move move, Insert insert, Update update) {
    using Key = decltype(key_of(Row{}));
    QHash<Key, qsizetype> places;
    places.reserve(next.size());
    for (qsizetype i = 0; i < next.size(); ++i) {
        places.insert(key_of(next[i]), i);
    }
    QSet<Key> staying;
    for (auto end = current.size(); end > 0;) {
        if (const auto key = key_of(current[end - 1]); places.contains(key)) {
            staying.insert(key);
            --end;
            continue;
        }
        auto first = end - 1;
        while (first > 0 && !places.contains(key_of(current[first - 1]))) {
            --first;
        }
        remove(static_cast<int>(first), static_cast<int>(end - first));
        end = first;
    }
    for (qsizetype i = 0; i < next.size();) {
        const auto key = key_of(next[i]);
        if (!staying.contains(key)) {
            auto end = i + 1;
            while (end < next.size() && !staying.contains(key_of(next[end]))) {
                ++end;
            }
            insert(static_cast<int>(i), next.sliced(i, end - i));
            i = end;
            continue;
        }
        if (key_of(current[i]) != key) {
            if (key_of(current[i + 1]) == key) {
                const auto place = std::min(places.value(key_of(current[i])), current.size() - 1);
                move(static_cast<int>(i), static_cast<int>(place));
            } else {
                auto found = i + 2;
                while (key_of(current[found]) != key) {
                    ++found;
                }
                move(static_cast<int>(found), static_cast<int>(i));
            }
        }
        update(static_cast<int>(i), next[i]);
        ++i;
    }
}

} // namespace

void DownloadEpisodesModel::setRows(const QList<DownloadEpisodeRow>& rows) {
    const auto count = rows_.size();
    reconcile(
        rows_, rows, [](const DownloadEpisodeRow& row) { return row.id; },
        [this](int i, int gone) {
            beginRemoveRows({}, i, i + gone - 1);
            rows_.remove(i, gone);
            endRemoveRows();
        },
        [this](int from, int to) {
            beginMoveRows({}, from, from, {}, to > from ? to + 1 : to);
            rows_.move(from, to);
            endMoveRows();
        },
        [this](int i, const QList<DownloadEpisodeRow>& added) {
            beginInsertRows({}, i, i + static_cast<int>(added.size()) - 1);
            rows_ = rows_.first(i) + added + rows_.sliced(i);
            endInsertRows();
        },
        [this](int i, const DownloadEpisodeRow& row) {
            if (rows_[i] != row) {
                rows_[i] = row;
                emit dataChanged(index(i), index(i));
            }
        });
    if (rows_.size() != count) {
        emit countChanged();
    }
}

int DownloadEpisodesModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant DownloadEpisodesModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rows_.size()) {
        return {};
    }
    const auto& row = rows_[index.row()];
    switch (role) {
    case IdRole:
        return row.id;
    case NumberRole:
        return row.number;
    case EpisodeRole:
        return row.episode;
    case LabelRole:
    case Qt::DisplayRole:
        return row.label;
    case TitleRole:
        return row.title;
    case ImageRole:
    case StillUrlRole:
        return row.image;
    case StateRole:
        return row.state;
    case StateGroupRole:
        return row.stateGroup;
    case StateTextRole:
        return row.stateText;
    case ProgressRole:
        return row.progress;
    case PercentTextRole:
        return row.percentText;
    case SpeedTextRole:
        return row.speedText;
    case SizeTextRole:
        return row.sizeText;
    case EtaTextRole:
        return row.etaText;
    case ProviderRole:
        return row.provider;
    case FilePathRole:
        return row.filePath;
    case DetailRole:
        return row.detail;
    case ProblemRole:
        return row.problem;
    case HasFileRole:
    case CanPlayRole:
        return row.hasFile;
    case CanPauseRole:
        return row.canPause;
    case CanResumeRole:
        return row.canResume;
    case CanRetryRole:
        return row.canRetry;
    case CanRetryNowRole:
        return row.canRetryNow;
    case CanCancelRole:
        return row.canCancel;
    case ForcedRole:
        return row.forced;
    case CanForceRole:
        return row.canForce;
    case CanMoveUpRole:
        return row.canMoveUp;
    case CanMoveDownRole:
        return row.canMoveDown;
    case PartialRole:
        return row.partial;
    default:
        return {};
    }
}

QHash<int, QByteArray> DownloadEpisodesModel::roleNames() const {
    static const QHash<int, QByteArray> kRoles{{IdRole, "taskId"},
                                               {NumberRole, "number"},
                                               {EpisodeRole, "episode"},
                                               {LabelRole, "label"},
                                               {TitleRole, "title"},
                                               {ImageRole, "image"},
                                               {StillUrlRole, "stillUrl"},
                                               {StateRole, "taskState"},
                                               {StateGroupRole, "stateGroup"},
                                               {StateTextRole, "stateText"},
                                               {ProgressRole, "progress"},
                                               {PercentTextRole, "percentText"},
                                               {SpeedTextRole, "speedText"},
                                               {SizeTextRole, "sizeText"},
                                               {EtaTextRole, "etaText"},
                                               {ProviderRole, "provider"},
                                               {FilePathRole, "filePath"},
                                               {DetailRole, "detail"},
                                               {ProblemRole, "problem"},
                                               {HasFileRole, "hasFile"},
                                               {CanPlayRole, "canPlay"},
                                               {CanPauseRole, "canPause"},
                                               {CanResumeRole, "canResume"},
                                               {CanRetryRole, "canRetry"},
                                               {CanRetryNowRole, "canRetryNow"},
                                               {CanCancelRole, "canCancel"},
                                               {ForcedRole, "forced"},
                                               {CanForceRole, "canForce"},
                                               {CanMoveUpRole, "canMoveUp"},
                                               {CanMoveDownRole, "canMoveDown"},
                                               {PartialRole, "partial"}};
    return kRoles;
}

DownloadEpisodesModel* DownloadSeriesModel::episodesOf(const QString& slug) {
    auto*& model = episodes_[slug];
    if (!model) {
        model = new DownloadEpisodesModel(this);
        QQmlEngine::setObjectOwnership(model, QQmlEngine::CppOwnership);
    }
    return model;
}

void DownloadSeriesModel::setRows(QList<DownloadSeriesRow> rows) {
    const auto count = rows_.size();
    reconcile(
        rows_, rows, [](const DownloadSeriesRow& row) { return row.slug; },
        [this](int i, int gone) {
            beginRemoveRows({}, i, i + gone - 1);
            const auto removed = rows_.sliced(i, gone);
            rows_.remove(i, gone);
            endRemoveRows();
            for (const auto& row : removed) {
                if (auto* model = episodes_.take(row.slug)) {
                    model->deleteLater();
                }
            }
        },
        [this](int from, int to) {
            beginMoveRows({}, from, from, {}, to > from ? to + 1 : to);
            rows_.move(from, to);
            endMoveRows();
        },
        [this](int i, const QList<DownloadSeriesRow>& added) {
            for (const auto& row : added) {
                episodesOf(row.slug)->setRows(row.episodes);
            }
            beginInsertRows({}, i, i + static_cast<int>(added.size()) - 1);
            rows_ = rows_.first(i) + added + rows_.sliced(i);
            endInsertRows();
        },
        [this](int i, const DownloadSeriesRow& row) {
            if (rows_[i] == row) {
                return;
            }
            episodesOf(row.slug)->setRows(row.episodes);
            rows_[i] = row;
            emit dataChanged(index(i), index(i));
        });
    if (rows_.size() != count) {
        emit countChanged();
    }
}

const DownloadSeriesRow* DownloadSeriesModel::row(const QString& slug) const {
    const auto it = std::ranges::find(rows_, slug, &DownloadSeriesRow::slug);
    return it == rows_.end() ? nullptr : &*it;
}

int DownloadSeriesModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant DownloadSeriesModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rows_.size()) {
        return {};
    }
    const auto& row = rows_[index.row()];
    switch (role) {
    case SlugRole:
        return row.slug;
    case TitleRole:
    case Qt::DisplayRole:
        return row.title;
    case PosterRole:
        return row.poster;
    case BackdropRole:
        return row.backdrop;
    case SummaryRole:
        return row.summary;
    case AmountTextRole:
        return row.amountText;
    case ProgressRole:
        return row.progress;
    case FailedRole:
        return row.failed;
    case FailedTextRole:
        return row.failedText;
    case CanPauseRole:
        return row.canPause;
    case CanResumeRole:
        return row.canResume;
    case CanRetryRole:
        return row.canRetry;
    case EngineLineRole:
        return row.engineLine;
    case FirstRole:
        return row.first;
    case CancelTextRole:
        return row.cancelText;
    case FilesOnDiskRole:
        return row.filesOnDisk;
    case DiskTextRole:
        return row.diskText;
    case WatchTextRole:
        return row.watchText;
    case HasFolderRole:
        return row.hasFolder;
    case NoticeRole:
        return row.notice;
    case RunningRole:
        return row.running;
    case ActiveCountRole:
        return row.activeCount;
    case ForcedCountRole:
        return row.forcedCount;
    case HasForceableRole:
        return row.hasForceable;
    case RunningSpeedTextRole:
        return row.runningSpeedText;
    case CancelCountRole:
        return row.cancelCount;
    case FilesGoneRole:
        return row.filesGone;
    case CanRetryNowRole:
        return row.canRetryNow;
    case LastRole:
        return row.last;
    case CanMoveUpRole:
        return row.canMoveUp;
    case CanMoveDownRole:
        return row.canMoveDown;
    case ProblemsRole: {
        QVariantList problems;
        for (const auto& problem : row.problems) {
            problems.append(QVariantMap{{QStringLiteral("text"), problem.text},
                                        {QStringLiteral("count"), problem.count},
                                        {QStringLiteral("action"), problem.action},
                                        {QStringLiteral("actionText"), problem.actionText}});
        }
        return problems;
    }
    case ProblemTextRole:
        return row.problemText;
    case ProblemActionRole:
        return row.problems.isEmpty() ? QString() : row.problems.first().action;
    case ProblemActionTextRole:
        return row.problems.isEmpty() ? QString() : row.problems.first().actionText;
    case EpisodesRole:
    case TasksRole:
        return QVariant::fromValue(episodes_.value(row.slug));
    case TaskCountRole:
        return static_cast<int>(row.episodes.size());
    default:
        return {};
    }
}

QHash<int, QByteArray> DownloadSeriesModel::roleNames() const {
    static const QHash<int, QByteArray> kRoles{{SlugRole, "slug"},
                                               {TitleRole, "title"},
                                               {PosterRole, "poster"},
                                               {BackdropRole, "backdrop"},
                                               {SummaryRole, "summary"},
                                               {AmountTextRole, "amountText"},
                                               {ProgressRole, "progress"},
                                               {FailedRole, "failed"},
                                               {FailedTextRole, "failedText"},
                                               {CanPauseRole, "canPause"},
                                               {CanResumeRole, "canResume"},
                                               {CanRetryRole, "canRetry"},
                                               {EngineLineRole, "engineLine"},
                                               {FirstRole, "first"},
                                               {CancelTextRole, "cancelText"},
                                               {FilesOnDiskRole, "filesOnDisk"},
                                               {DiskTextRole, "diskText"},
                                               {WatchTextRole, "watchText"},
                                               {HasFolderRole, "hasFolder"},
                                               {NoticeRole, "notice"},
                                               {RunningRole, "running"},
                                               {ActiveCountRole, "activeCount"},
                                               {ForcedCountRole, "forcedCount"},
                                               {HasForceableRole, "hasForceable"},
                                               {RunningSpeedTextRole, "runningSpeedText"},
                                               {CancelCountRole, "cancelCount"},
                                               {FilesGoneRole, "filesGone"},
                                               {CanRetryNowRole, "canRetryNow"},
                                               {LastRole, "last"},
                                               {CanMoveUpRole, "canMoveUp"},
                                               {CanMoveDownRole, "canMoveDown"},
                                               {ProblemsRole, "problems"},
                                               {ProblemTextRole, "problemText"},
                                               {ProblemActionRole, "problemAction"},
                                               {ProblemActionTextRole, "problemActionText"},
                                               {EpisodesRole, "episodes"},
                                               {TasksRole, "tasks"},
                                               {TaskCountRole, "taskCount"}};
    return kRoles;
}

} // namespace animehub::app
