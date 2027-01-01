#include "anime_view.h"

#include "display.h"
#include "library_model.h"
#include "shell.h"
#include "util/file_names.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>

namespace animehub::app {

using downloads::TaskState;
using library::FileState;
using library::WatchState;

namespace {

const QLocale& spanish() {
    static const QLocale kSpanish(QLocale::Spanish, QLocale::Spain);
    return kSpanish;
}

// "9,1", "8,73", "10": up to `decimals`, none trailing.
QString decimal(double value, int decimals) {
    auto text = spanish().toString(value, 'f', decimals);
    if (text.contains(spanish().decimalPoint())) {
        while (text.endsWith(QLatin1Char('0'))) {
            text.chop(1);
        }
        if (text.endsWith(spanish().decimalPoint())) {
            text.chop(1);
        }
    }
    return text;
}

// Offline fallback slug for a stored Spanish genre label: "Fantasía" -> "fantasia",
// "Ciencia Ficción" -> "ciencia-ficcion".
QString slugifyGenre(const QString& text) {
    const auto decomposed = text.normalized(QString::NormalizationForm_D).toLower();
    QString out;
    out.reserve(decomposed.size());
    bool pending_dash = false;
    for (const auto ch : decomposed) {
        if (ch.category() == QChar::Mark_NonSpacing) {
            continue;
        }
        if ((ch >= u'a' && ch <= u'z') || (ch >= u'0' && ch <= u'9')) {
            if (pending_dash && !out.isEmpty()) {
                out.append(QLatin1Char('-'));
            }
            pending_dash = false;
            out.append(ch);
        } else {
            pending_dash = true;
        }
    }
    return out;
}

QString shortMonth(int month) {
    static constexpr std::array<std::u16string_view, 12> kMonths{
        u"Ene", u"Feb", u"Mar", u"Abr", u"May", u"Jun",
        u"Jul", u"Ago", u"Sep", u"Oct", u"Nov", u"Dic",
    };
    return month >= 1 && month <= 12
               ? QStringView(kMonths[static_cast<size_t>(month - 1)]).toString()
               : QString();
}

// Smart Spanish emission range: "Oct – Dic 2026", "Sep 2023 – Mar 2024", "Oct 2026", or "2026".
QString formatEmission(const QDate& start, const QDate& end, std::optional<int> fallback_year) {
    if (start.isValid() && end.isValid()) {
        if (start.year() == end.year()) {
            if (start.month() == end.month()) {
                return shortMonth(start.month()) + QLatin1Char(' ') + QString::number(start.year());
            }
            return shortMonth(start.month()) + QStringLiteral(" – ") + shortMonth(end.month()) +
                   QLatin1Char(' ') + QString::number(start.year());
        }
        return shortMonth(start.month()) + QLatin1Char(' ') + QString::number(start.year()) +
               QStringLiteral(" – ") + shortMonth(end.month()) + QLatin1Char(' ') +
               QString::number(end.year());
    }
    if (start.isValid()) {
        return shortMonth(start.month()) + QLatin1Char(' ') + QString::number(start.year());
    }
    if (end.isValid()) {
        return shortMonth(end.month()) + QLatin1Char(' ') + QString::number(end.year());
    }
    return fallback_year ? QString::number(*fallback_year) : QString();
}

QString relationLabel(api::RelationKind kind) {
    using api::RelationKind;
    switch (kind) {
    case RelationKind::Prequel:
        return QStringLiteral("Precuela");
    case RelationKind::Sequel:
        return QStringLiteral("Secuela");
    case RelationKind::MainStory:
        return QStringLiteral("Historia principal");
    case RelationKind::FullStory:
        return QStringLiteral("Historia completa");
    case RelationKind::SideStory:
        return QStringLiteral("Historia paralela");
    case RelationKind::SpinOff:
        return QStringLiteral("Spin-off");
    case RelationKind::Summary:
        return QStringLiteral("Resumen");
    case RelationKind::Alternative:
        return QStringLiteral("Versión alternativa");
    case RelationKind::AlternativeSetting:
        return QStringLiteral("Ambientación alternativa");
    case RelationKind::Other:
        break;
    }
    return QStringLiteral("Relacionado");
}

// Incoming relations preserve the provider's source -> target kind; invert it so the label
// describes the related anime from this anime's perspective.
api::RelationKind inverseRelationKind(api::RelationKind kind) {
    using api::RelationKind;
    switch (kind) {
    case RelationKind::Prequel:
        return RelationKind::Sequel;
    case RelationKind::Sequel:
        return RelationKind::Prequel;
    case RelationKind::MainStory:
        return RelationKind::SideStory;
    case RelationKind::FullStory:
        return RelationKind::Summary;
    case RelationKind::SideStory:
    case RelationKind::SpinOff:
        return RelationKind::MainStory;
    case RelationKind::Summary:
        return RelationKind::FullStory;
    case RelationKind::Alternative:
    case RelationKind::AlternativeSetting:
    case RelationKind::Other:
        return kind;
    }
    return RelationKind::Other;
}

QVariantMap figure(const QString& caption, const QString& value, double progress = -1,
                   bool problem = false) {
    return {{QStringLiteral("caption"), caption},
            {QStringLiteral("value"), value},
            {QStringLiteral("progress"), progress},
            {QStringLiteral("problem"), problem}};
}

// With something to do about it beside: `kind` for the page, `text` for who reads it.
QVariantMap actionable(QVariantMap figure, const QString& kind, const QString& text) {
    figure.insert(QStringLiteral("kind"), kind);
    figure.insert(QStringLiteral("action"), text);
    return figure;
}

// A download that only waits to try again can try now.
QVariantMap retryable(const QVariantMap& figure) {
    return actionable(figure, QStringLiteral("retry"), QStringLiteral("Reintentar ahora"));
}

// Another disk has the place of the one it needs: that one can be taken.
QVariantMap replaceable(const QVariantMap& figure) {
    return actionable(figure, QStringLiteral("disk"), QStringLiteral("Usar este disco"));
}

// Why some wait, with the way out there is.
QVariantMap waitingFigure(const QVariantMap& figure, bool replaced) {
    return replaced ? replaceable(figure) : retryable(figure);
}

// A typed position: complete and valid, still incomplete, or wrong (with what is wrong).
struct Clock {
    bool complete = false;
    QString problem;
    qint64 ms = 0;
};

Clock parseClock(const QString& text, qint64 duration_ms) {
    static const QRegularExpression kAllowed(QStringLiteral("^[0-9:]*$"));
    static const QRegularExpression kClock(QStringLiteral("^(?:(\\d+):)?(\\d{1,2}):(\\d{2})$"));
    const QString kFormat = QStringLiteral("Escribe el minuto como 12:34 o 1:02:03.");
    const auto clock = text.trimmed();
    if (!kAllowed.match(clock).hasMatch()) {
        return {.problem = kFormat};
    }
    const auto parts = clock.split(QLatin1Char(':'));
    if (parts.size() > 3 || parts.last().size() > 2) {
        return {.problem = kFormat};
    }
    if (parts.size() < 2 || parts.last().size() < 2) {
        return {}; // "12", "12:", "12:3": still being typed
    }
    const auto match = kClock.match(clock);
    if (!match.hasMatch()) {
        return {.problem = kFormat};
    }
    const bool hours = !match.captured(1).isEmpty();
    const qint64 minutes = match.captured(2).toLongLong();
    const qint64 seconds = match.captured(3).toLongLong();
    if (seconds >= 60) {
        return {.problem = QStringLiteral("Los segundos llegan hasta 59.")};
    }
    if (hours && minutes >= 60) {
        return {.problem = QStringLiteral("Los minutos llegan hasta 59.")};
    }
    const qint64 ms = ((match.captured(1).toLongLong() * 60 + minutes) * 60 + seconds) * 1000;
    if (duration_ms > 0 && ms >= duration_ms) {
        return {.problem = QStringLiteral("El episodio dura ") + display::clock(duration_ms) +
                           QLatin1Char('.')};
    }
    return {.complete = true, .ms = ms};
}

QString percent(double fraction) {
    return QString::number(static_cast<int>(std::floor(std::clamp(fraction, 0.0, 1.0) * 100))) +
           QStringLiteral(" %");
}

// Watched, under way or left halfway for another one.
bool begun(const library::EpisodeRecord& episode) {
    return episode.state != WatchState::Unwatched || episode.positionMs > 0;
}

// A mark, and what the rule sent to the bin with it.
QString binnedText(const QString& mark, const downloads::BinnedEpisodes& gone) {
    return mark + QStringLiteral(". ") +
           (gone.count == 1
                ? QStringLiteral("1 movido a la Papelera")
                : QStringLiteral("%1 movidos a la Papelera").arg(display::count(gone.count))) +
           QStringLiteral(" · ") + display::bytes(gone.bytes);
}

} // namespace

AnimeView::AnimeView(Services services, QObject* parent)
    : QObject(parent), services_(std::move(services)),
      requests_(services_.downloads, services_.library), episodes_(&requests_, this),
      related_(this), history_(services_.library),
      notifier_(staticMetaObject, {"slugChanged", "synopsisChanged", "keepAheadChanged"}),
      groups_{.header = notifier_.mask(&AnimeView::headerChanged),
              .flags = notifier_.mask(&AnimeView::flagsChanged),
              .record = notifier_.mask(&AnimeView::recordChanged),
              .action = notifier_.mask(&AnimeView::actionChanged),
              .loading = notifier_.mask(&AnimeView::loadingChanged),
              .folder = notifier_.mask(&AnimeView::downloadFolderChanged)} {
    groups_.all = groups_.header | groups_.flags | groups_.record | groups_.action |
                  groups_.loading | groups_.folder;
    // Downloads report progress several times a second: one repaint per event-loop turn.
    notify_timer_.setSingleShot(true);
    notify_timer_.setInterval(0);
    connect(&notify_timer_, &QTimer::timeout, this, &AnimeView::notifyChanges);

    const auto on_stored = [this](const QString& slug) {
        // What readLibrary() itself stores (the new episodes seen) is already in what it read.
        if (slug == slug_ && !reading_) {
            readLibrary();
        } else if (slug != slug_ && record_ && seen()) {
            // Its sequel may be this one, or one after it.
            readNextSeason();
            update(groups_.action);
        }
    };
    connect(&services_.library, &library::LibraryService::animeChanged, this, on_stored);
    connect(&services_.library, &library::LibraryService::refreshed, this, on_stored);
    if (services_.keepAhead) {
        connect(services_.keepAhead, &downloads::KeepAhead::ruleChanged, this,
                [this](const QString& slug) {
                    if (slug == slug_) {
                        emit keepAheadChanged();
                    }
                });
        connect(this, &AnimeView::slugChanged, this, &AnimeView::keepAheadChanged);
    }
    connect(&services_.library, &library::LibraryService::refreshFailed, this,
            [this](const QString& slug, const api::ApiError& error) {
                if (slug == slug_) {
                    loadFailed(error);
                }
            });
    connect(&history_, &HistoryView::message, this, &AnimeView::message);
    connect(&history_, &HistoryView::undoable, this, [this](const QString& text) {
        undo_ = [this] { history_.undo(); };
        emit undoable(text);
    });
    // A download changes the main action and its figures, not the header; its progress ticks
    // several times a second. The folder is looked for again only when a task can change it:
    // a new one (of any series: their names must not collide) or one of this anime that moved
    // to another state or path.
    const auto on_task = [this](qint64 id, bool added) {
        const auto task = services_.downloads.task(id);
        if (!task || slug_.isEmpty()) {
            return;
        }
        if (task->slug != slug_) {
            if (added) {
                invalidateFolder();
            }
            // Another series moving in the queue moves the next episode's place in it.
            if (summary_.place > 0) {
                updateFromQueue();
            }
            return;
        }
        const auto known = std::ranges::find(tasks_, id, &downloads::Task::id);
        const bool moved = added || known == tasks_.end() || known->state != task->state ||
                           known->targetPath != task->targetPath ||
                           known->engineDestination != task->engineDestination;
        if (known == tasks_.end()) {
            tasks_.append(*task);
        } else {
            *known = *task;
        }
        episodes_.setTask(*task);
        trackCancelAsked(*task);
        if (moved) {
            invalidateFolder();
        }
        updateFromQueue();
    };
    connect(&services_.downloads, &downloads::DownloadManager::taskAdded, this,
            [on_task](qint64 id) { on_task(id, true); });
    connect(&services_.downloads, &downloads::DownloadManager::taskChanged, this,
            [on_task](qint64 id) { on_task(id, false); });
    connect(&services_.downloads, &downloads::DownloadManager::taskRemoved, this, [this] {
        if (slug_.isEmpty()) {
            return;
        }
        pruneRemovedCancelAsked();
        invalidateFolder();
        updateFromQueue(true);
    });
    connect(&requests_, &DownloadRequests::laterChanged, this, [this] {
        if (!slug_.isEmpty()) {
            updateFromQueue();
        }
    });
    connect(&services_.settings, &AppSettings::dubbedChanged, this, [this] {
        if (!slug_.isEmpty()) {
            update(groups_.flags); // "Según Ajustes · Doblado"
        }
    });
    connect(&services_.settings, &AppSettings::downloadDirectoryChanged, this, [this] {
        if (!slug_.isEmpty()) {
            invalidateFolder();
            readAbsences(episodes_.episodes()); // where a download would go
        }
    });
    connect(&services_.library, &library::LibraryService::absencesChanged, this, [this] {
        if (!slug_.isEmpty()) {
            readAbsences(episodes_.episodes());
            update(groups_.action | groups_.loading);
        }
    });
    if (services_.schedule) {
        connect(services_.schedule, &LibraryModel::scheduleChanged, this, [this] {
            if (!slug_.isEmpty()) {
                readSchedule();
                update(groups_.action | groups_.loading);
            }
        });
    }
}

void AnimeView::open(const QString& slug, const library::AnimeRecord& hint) {
    if (slug == slug_ && record_) {
        reload();
        return;
    }
    if (!slug_.isEmpty()) {
        services_.library.cancel(this, QStringLiteral("openFolder"));
        services_.library.cancel(this, QStringLiteral("folder ") + slug_);
    }
    ++generation_;
    slug_ = slug;
    folder_there_ = false;
    hint_ = hint;
    problem_.clear();
    offline_ = false;
    cancel_asked_.reset();
    cancel_series_asked_.clear();
    saved_at_ = {};
    record_.reset();
    detail_.reset();
    next_airing_.reset();
    next_season_.reset();
    positioned_ = false;
    related_.setCards({});
    history_.setSlug(slug_);
    emit slugChanged();
    invalidateFolder();
    readTasks();
    // Straight to the new list: an empty one in between cancels the rows being built.
    readLibrary();
    reload();
    // At once: the page never shows the previous anime.
    notify_timer_.stop();
    notifyChanges();
}

void AnimeView::reload() {
    if (slug_.isEmpty()) {
        return;
    }
    problem_.clear();
    fetchDetail();
    readSchedule();
    update(groups_.all);
}

void AnimeView::fetchDetail() {
    // The library asks for the detail and the episodes at once and keeps a snapshot; score,
    // trailer, next airing and relations stay here.
    const auto generation = generation_;
    fetching_ = true;
    services_.library.refreshShown(
        slug_, this, [this, generation](const api::Result<api::AnimeDetail>& result) {
            if (generation != generation_) {
                return;
            }
            if (!result) {
                fetching_ = false;
                offline_ = result.error().kind == api::ApiError::Kind::Offline ||
                           result.error().kind == api::ApiError::Kind::Timeout;
                loadFailed(result.error());
                return;
            }
            const bool fresh = result->origin == api::Origin::Network;
            saved_at_ = fresh ? QDateTime::currentDateTimeUtc() : result->savedAt;
            offline_ = offline_ && !fresh;
            detail_ = result->value;
            auto relations = detail_->relations;
            std::ranges::stable_sort(relations, {}, &api::Relation::position);
            auto incoming = detail_->incomingRelations;
            std::ranges::stable_sort(incoming, {}, &api::Relation::position);
            QList<Card> cards;
            QSet<QString> seen;
            const auto append_card = [&](const api::Relation& relation, api::RelationKind kind) {
                const auto& slug = relation.anime.slug;
                if (slug.isEmpty() || slug == slug_ || seen.contains(slug)) {
                    return;
                }
                seen.insert(slug);
                // "Precuela · TV · 2020": the year tells apart seasons that share a name.
                QStringList what{relationLabel(kind)};
                if (relation.anime.category) {
                    what.append(display::category(relation.anime.category->name));
                }
                if (relation.anime.startDate.isValid()) {
                    what.append(QString::number(relation.anime.startDate.year()));
                }
                cards.append({.slug = slug,
                              .title = relation.anime.title,
                              .posterUrl = relation.anime.posterUrl,
                              .caption = what.join(QStringLiteral(" · "))});
            };
            for (const auto& relation : relations) {
                append_card(relation, relation.kind);
            }
            for (const auto& relation : incoming) {
                append_card(relation, inverseRelationKind(relation.kind));
            }
            related_.setCards(std::move(cards));
            if (fresh) {
                fetching_ = false;
                rememberRelated();
            }
            readNextSeason();
            update(groups_.header | groups_.action | groups_.loading);
        });
}

void AnimeView::readSchedule() {
    next_airing_ = services_.schedule ? services_.schedule->nextAiring(slug_) : std::nullopt;
}

void AnimeView::loadFailed(const api::ApiError& error) {
    problem_ = episodes_.episodes().isEmpty()
                   ? QStringLiteral("No se pudo cargar este anime. ") +
                         (error.kind == api::ApiError::Kind::NotFound
                              ? QStringLiteral("Ya no está en el catálogo.")
                              : LibraryModel::reasonOf(error))
                   : QString();
    update(groups_.action | groups_.loading);
}

void AnimeView::rememberRelated() {
    // A related anime opens with its poster and title at once, as one from the catalog does.
    // Those already saved keep what they have.
    QList<library::AnimeRecord> snapshots;
    for (const auto* list : {&detail_->relations, &detail_->incomingRelations}) {
        for (const auto& relation : *list) {
            if (!relation.anime.slug.isEmpty() && relation.anime.slug != slug_) {
                snapshots.append(library::snapshotOf(relation.anime));
            }
        }
    }
    if (const auto saved = services_.library.rememberNew(snapshots); !saved) {
        report(std::unexpected(saved.error()));
    }
}

void AnimeView::readTasks() {
    tasks_.clear();
    for (const auto& task : services_.downloads.tasks()) {
        if (task.slug == slug_) {
            tasks_.append(task);
        }
    }
    episodes_.setTasks(tasks_);
}

void AnimeView::readLibrary() {
    const QScopedValueRollback reading(reading_, true);
    const auto folder_before = folderInputs();
    auto entry = services_.library.repository().entry(slug_);
    if (entry && *entry) {
        record_ = **entry;
    }
    if (record_ && record_->inLibrary && record_->newEpisodes > 0) {
        // The page shows them: no longer news, in the list read below too.
        report(services_.library.seen(slug_));
        record_->newEpisodes = 0;
    }
    auto list = services_.library.repository().episodes(slug_);
    auto episodes = list ? std::move(*list) : QList<library::EpisodeRecord>();
    readAbsences(episodes);
    if (positioned_) {
        episodes_.setEpisodes(std::move(episodes));
    } else {
        // The first list of an anime opens on the page of the episode to watch next.
        positioned_ = !episodes.isEmpty();
        episodes_.load(std::move(episodes), record_ ? record_->resumeNumber : std::nullopt);
    }
    if (folderInputs() != folder_before) {
        invalidateFolder(); // a new title, year or files can move it; watching does not
    }
    readNextSeason();
    update(groups_.all);
}

void AnimeView::readAbsences(const QList<library::EpisodeRecord>& episodes) {
    QHash<double, library::FileState> absent;
    QSet<double> elsewhere;
    for (const auto& episode : episodes) {
        const auto why = services_.library.absence(episode.filePath);
        if (why == library::FileState::Here) {
            continue;
        }
        absent.insert(episode.number, why);
        if (!util::isInside(episode.filePath, services_.settings.downloadDirectory())) {
            elsewhere.insert(episode.number);
        }
    }
    episodes_.setAbsent(std::move(absent), std::move(elsewhere));
}

bool AnimeView::isThere(const library::EpisodeRecord& episode) {
    const auto state = services_.library.missed(episode.filePath);
    if (library::isThere(state)) {
        return true;
    }
    emit message(display::absence(state), true);
    return false;
}

QStringList AnimeView::folderInputs() const {
    QStringList inputs{title(), QString::number(source().startYear.value_or(0))};
    for (const auto& episode : episodes_.episodes()) {
        if (!episode.filePath.isEmpty()) {
            inputs.append(episode.filePath);
        }
    }
    return inputs;
}

void AnimeView::invalidateFolder() {
    folder_stale_ = true;
    update(groups_.folder);
}

void AnimeView::update(quint64 groups) {
    if (groups & groups_.header) {
        syncSynopsis(); // at once, as before: an expanded synopsis collapses only when it changes
    }
    if (groups & groups_.action) {
        summary_ = summarize();
        episodes_.setNext(seen() ? std::nullopt : summary_.target);
    }
    dirty_ |= groups;
    if (!notify_timer_.isActive()) {
        notify_timer_.start();
    }
}

void AnimeView::syncSynopsis() {
    const auto current = synopsis();
    if (current == last_synopsis_) {
        return;
    }
    last_synopsis_ = current;
    emit synopsisChanged();
}

// The summary and the tasks read the whole queue, which tells of each of the episodes an action
// changes: they are read once, after the last one.
void AnimeView::updateFromQueue(bool removed) {
    summary_stale_ = true;
    tasks_stale_ |= removed;
    update(groups_.loading);
}

void AnimeView::notifyChanges() {
    if (std::exchange(tasks_stale_, false)) {
        readTasks();
    }
    if (std::exchange(summary_stale_, false)) {
        summary_ = summarize();
        dirty_ |= groups_.action;
    }
    notifier_.emitChanges(*this, std::exchange(dirty_, 0));
}

AnimeView::Summary AnimeView::summarize() const {
    Summary summary;
    const auto& list = episodes_.episodes();
    QSet<QString> files;
    for (const auto& episode : list) {
        const bool watched = episode.state == WatchState::Watched;
        summary.watched += watched ? 1 : 0;
        summary.watching = summary.watching || episode.state == WatchState::Watching;
        if (episodes_.hasFile(episode)) {
            const bool away = episodes_.isAway(episode);
            ++summary.onDisk;
            summary.away += away ? 1 : 0;
            summary.replaced = summary.replaced ||
                               services_.library.absence(episode.filePath) == FileState::Replaced;
            if (!files.contains(episode.filePath)) { // one may hold several episodes
                files.insert(episode.filePath);
                summary.diskBytes += episode.fileSize;
            }
            summary.watchedOnDisk = summary.watchedOnDisk || (watched && !away);
        }
    }
    summary.missing =
        episodes_.offer([this](const auto& episode) { return !episodes_.hasFile(episode); });
    summary.unwatchedMissing = episodes_.offer([this](const auto& episode) {
        return !episodes_.hasFile(episode) && episode.state != WatchState::Watched;
    });

    summary.canBeCleaned = canBeCleaned(files);

    // The series' downloads as the Downloads page counts them: every one still listed.
    double transferred = 0;
    bool moving = false;
    for (const auto& task : tasks_) {
        if (task.state == TaskState::Cancelled) {
            continue;
        }
        if (task.held) {
            ++summary.held;
            continue;
        }
        ++summary.batchTotal;
        if (task.state == TaskState::Completed) {
            ++summary.batchDone;
            continue;
        }
        summary.partialBytes += downloads::downloadedBytes(task);
        transferred += downloads::downloadedShare(task);
        if (task.state == TaskState::Failed) {
            ++summary.failed;
        } else if (task.state == TaskState::Paused) {
            summary.paused = true;
        } else {
            summary.running = true;
            if (task.state != TaskState::Waiting) {
                moving = true;
                summary.transferring = summary.transferring || task.state != TaskState::Queued;
            } else if (task.issue == downloads::TaskIssue::DiskAway) {
                summary.disk = display::withoutPeriod(display::issue(task));
            } else if (!summary.retryAt.isValid() || task.retryAt < summary.retryAt) {
                summary.retryAt = task.retryAt;
            }
        }
    }
    summary.paused = summary.paused && !summary.running;
    summary.active = summary.batchTotal - summary.batchDone - summary.failed;
    if (moving) {
        summary.retryAt = {};
        summary.disk.clear();
    }
    if (summary.batchTotal > 0) {
        summary.batchProgress = (summary.batchDone + transferred) / summary.batchTotal;
    }

    if (list.isEmpty()) {
        if (premiere().isValid()) {
            summary.primary = PrimaryAction::Upcoming;
        }
        return summary;
    }

    if (seen()) {
        summarizeSeen(summary);
        return summary;
    }
    if (record_ && record_->resumeNumber && episodes_.episode(*record_->resumeNumber)) {
        summary.target = *record_->resumeNumber;
    } else {
        summary.target = std::ranges::find_if(list, [](const library::EpisodeRecord& episode) {
                             return episode.state != WatchState::Watched;
                         })->number;
    }

    // Single-episode work or film: follow its one file or download directly.
    if (single()) {
        summary.target = list.first().number;
        if (episodes_.hasFile(list.first())) {
            summary.primary = PrimaryAction::Play;
        } else if (!followFilm(summary)) {
            summary.primary = PrimaryAction::Download;
        }
        return summary;
    }

    // Dual-Role series logic:
    // 1) Target episode (the next unwatched one) is on disk.
    if (const auto target = episodes_.episode(*summary.target);
        target && episodes_.hasFile(*target)) {
        summary.primary = PrimaryAction::Play;
        return summary;
    }

    // 2) Target is not on disk and unqueued unwatched episodes remain: stay on global DownloadAll
    //    even while individual episodes are downloading or paused.
    if (!summary.unwatchedMissing.numbers.isEmpty()) {
        summary.primary = PrimaryAction::DownloadAll;
        return summary;
    }

    // 3) No unqueued episodes left: act on the series' active, paused, or failed downloads.
    followDownloads(summary);
    return summary;
}

bool AnimeView::seen() const {
    const auto& list = episodes_.episodes();
    if (list.isEmpty()) {
        return false;
    }
    // Also a finished series with an episode more than it has, if none is left after the last
    // one watched.
    return std::ranges::all_of(
               list, [](const auto& episode) { return episode.state == WatchState::Watched; }) ||
           (record_ && record_->finished() && !record_->resumeNumber);
}

void AnimeView::summarizeSeen(Summary& summary) const {
    summary.target = episodes_.episodes().first().number;
    if (next_season_ && next_season_->available) {
        summary.primary = PrimaryAction::NextSeason;
    } else if (single() && episodes_.hasFile(episodes_.episodes().first())) {
        summary.primary = PrimaryAction::Rewatch;
    } else if (!(single() ? followFilm(summary) : followDownloads(summary))) {
        summary.primary = airing()             ? PrimaryAction::Upcoming
                          : rewatchDownloads() ? PrimaryAction::Download
                                               : PrimaryAction::Rewatch;
    }
}

int AnimeView::queuedPlace(qint64 task_id) const {
    int place = 0;
    for (const auto& task : services_.downloads.tasks()) {
        if (task.state == TaskState::Queued) {
            ++place;
            if (task.id == task_id) {
                return place;
            }
        }
    }
    return 0;
}

bool AnimeView::followFilm(Summary& summary) const {
    summary.job = episodes_.task(*summary.target);
    if (!summary.job || summary.job->held) {
        summary.job.reset();
        return false;
    }
    switch (summary.job->state) {
    case TaskState::Queued:
        summary.place = queuedPlace(summary.job->id);
        summary.primary = PrimaryAction::Queued;
        break;
    case TaskState::Waiting:
        summary.primary = PrimaryAction::Queued;
        break;
    case TaskState::Paused:
        summary.primary = PrimaryAction::Paused;
        break;
    case TaskState::Failed:
        summary.primary = PrimaryAction::Failed;
        break;
    default: // finding its file, transferring or checking it
        summary.primary = PrimaryAction::Downloading;
        break;
    }
    return true;
}

bool AnimeView::followDownloads(Summary& summary) const {
    const auto find_task = [this](const auto& matches) -> std::optional<downloads::Task> {
        for (const auto& task : tasks_) {
            if (!task.held && matches(task.state)) {
                return task;
            }
        }
        return std::nullopt;
    };
    if (summary.running) {
        summary.primary = PrimaryAction::PauseAll;
        if (summary.active == 1) {
            summary.job = find_task([](TaskState state) {
                return state != TaskState::Cancelled && state != TaskState::Completed &&
                       state != TaskState::Failed;
            });
            if (summary.job && summary.job->state == TaskState::Queued) {
                summary.place = queuedPlace(summary.job->id);
            }
        }
        return true;
    }
    if (summary.paused) {
        summary.primary = PrimaryAction::ResumeAll;
        if (summary.active == 1) {
            summary.job = find_task([](TaskState state) { return state == TaskState::Paused; });
        }
        return true;
    }
    if (summary.failed > 0) {
        summary.primary = PrimaryAction::Failed;
        if (summary.failed == 1) {
            summary.job = find_task([](TaskState state) { return state == TaskState::Failed; });
        }
        return true;
    }
    return false;
}

QDateTime AnimeView::premiere() const {
    if (!detail_ || !episodes_.episodes().isEmpty() ||
        detail_->nextEpisodeAt <= QDateTime::currentDateTime()) {
        return {};
    }
    return detail_->nextEpisodeAt;
}

const library::AnimeRecord& AnimeView::source() const {
    return record_ ? static_cast<const library::AnimeRecord&>(*record_) : hint_;
}

QString AnimeView::title() const {
    return source().title;
}

// Only when it says something else: "Kaguya-sama: Love is War" repeats "Kaguya-sama Love is War".
QString AnimeView::alternativeTitle() const {
    const auto alternative = record_ ? record_->alternativeTitle : QString();
    const auto letters = [](const QString& text) {
        QString kept;
        for (const auto c : text) {
            if (c.isLetterOrNumber()) {
                kept.append(c.toCaseFolded());
            }
        }
        return kept;
    };
    return letters(alternative) == letters(title()) ? QString() : alternative;
}

QString AnimeView::synopsis() const {
    return record_ && !record_->synopsis.isEmpty() ? record_->synopsis : hint_.synopsis;
}

QUrl AnimeView::posterUrl() const {
    return record_ && !record_->posterUrl.isEmpty() ? record_->posterUrl : hint_.posterUrl;
}

QUrl AnimeView::backdropUrl() const {
    return record_ && !record_->backdropUrl.isEmpty() ? record_->backdropUrl : hint_.backdropUrl;
}

QString AnimeView::scoreText() const {
    if (!detail_ || !detail_->score || *detail_->score <= 0) {
        return {};
    }
    return decimal(*detail_->score, 2);
}

QVariantList AnimeView::genreChips() const {
    QVariantList result;
    if (detail_ && !detail_->genres.isEmpty()) {
        result.reserve(detail_->genres.size());
        for (const auto& genre : detail_->genres) {
            const auto name = genre.name.trimmed();
            if (name.isEmpty()) {
                continue;
            }
            const auto slug = genre.slug.isEmpty() ? slugifyGenre(name) : genre.slug;
            result.append(
                QVariantMap{{QStringLiteral("name"), name}, {QStringLiteral("slug"), slug}});
        }
        return result;
    }
    const auto raw = source().genres;
    if (raw.isEmpty()) {
        return result;
    }
    for (const auto& part : raw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const auto name = part.trimmed();
        if (name.isEmpty()) {
            continue;
        }
        result.append(QVariantMap{{QStringLiteral("name"), name},
                                  {QStringLiteral("slug"), slugifyGenre(name)}});
    }
    return result;
}

QString AnimeView::sourceUrl() const {
    return detail_ && detail_->sourceUrl.isValid() ? detail_->sourceUrl.toString() : QString();
}

bool AnimeView::mature() const {
    return detail_ && detail_->mature;
}

namespace {

QVariantMap detail(const QString& label, const QString& value) {
    return {{QStringLiteral("label"), label}, {QStringLiteral("value"), value}};
}

} // namespace

QString AnimeView::statusText() const {
    return display::status(source().status);
}

QString AnimeView::metaLine() const {
    const auto& anime = source();
    QStringList parts;
    if (!anime.category.isEmpty()) {
        parts.append(display::category(anime.category));
    }
    if (anime.startYear) {
        parts.append(QString::number(*anime.startYear));
    }
    if (const int count = episodeCount(); count > 1) {
        parts.append(QStringLiteral("%1 episodios").arg(display::count(count)));
    }
    return parts.join(QStringLiteral(" · "));
}

int AnimeView::episodeCount() const {
    return std::max(source().episodeCount.value_or(0), episodes_.total());
}

QVariantList AnimeView::details() const {
    QVariantList details;
    const auto year = source().startYear;
    const auto emission = formatEmission(detail_ ? detail_->startDate : QDate(),
                                         detail_ ? detail_->endDate : QDate(), year);
    // The year alone is already in the header.
    if (!emission.isEmpty() && (!year || emission != QString::number(*year))) {
        details.append(detail(QStringLiteral("Emisión"), emission));
    }
    // The header has the score; this is what it is worth.
    if (const int votes = detail_ ? detail_->votes.value_or(0) : 0;
        votes > 0 && !scoreText().isEmpty()) {
        details.append(detail(QStringLiteral("Votos"),
                              display::count(votes) + QStringLiteral(" en AnimeAV1")));
    }
    return details;
}

QUrl AnimeView::trailerUrl() const {
    return detail_ ? detail_->trailerUrl : QUrl();
}

bool AnimeView::single() const {
    const auto& anime = source();
    const int count = anime.episodeCount.value_or(0);
    if (count == 1) {
        return true;
    }
    return count == 0 && episodes_.total() == 1 && anime.status == api::AnimeStatus::Finished;
}

// Still gets new episodes: airing, about to, or between seasons.
bool AnimeView::airing() const {
    const auto status = source().status;
    return status == api::AnimeStatus::Airing || status == api::AnimeStatus::Upcoming ||
           status == api::AnimeStatus::Paused;
}

bool AnimeView::inLibrary() const {
    return record_ && record_->inLibrary;
}

bool AnimeView::archived() const {
    return record_ && record_->archived;
}

bool AnimeView::favorite() const {
    return record_ && record_->favorite;
}

bool AnimeView::notify() const {
    return !record_ || (record_->notify && !record_->watchLater);
}

bool AnimeView::autoDownload() const {
    return record_ && record_->autoDownload && !record_->watchLater;
}

bool AnimeView::refreshing() const {
    return fetching_ || services_.library.isRefreshing(slug_);
}

// The anime's own folder, where the queue puts its episodes.
QString AnimeView::folderPath(bool on_disk) const {
    return services_.library.repository()
        .workFolder(services_.settings.downloadDirectory(), slug_, title(), on_disk)
        .value_or(QString());
}

QString AnimeView::savedSince() const {
    if (!saved_at_.isValid()) {
        return {};
    }
    const auto local = saved_at_.toLocalTime();
    const auto days = local.date().daysTo(QDate::currentDate());
    if (days <= 0) {
        return (local.time().hour() == 1 ? QStringLiteral("la ") : QStringLiteral("las ")) +
               display::time(saved_at_);
    }
    return days == 1 ? QStringLiteral("ayer")
                     : QStringLiteral("hace %1 días").arg(display::count(days));
}

QString AnimeView::titleOf(const QString& slug) const {
    const auto stored = services_.library.repository().anime(slug);
    return stored && *stored ? (*stored)->title : QString();
}

QString AnimeView::downloadFolder() {
    // Once for all the events of a turn: the first read after them looks for it.
    if (folder_stale_) {
        lookForFolder();
    }
    return folder_;
}

void AnimeView::lookForFolder() {
    folder_stale_ = false;
    ++folder_reads_;
    if (slug_.isEmpty()) {
        folder_.clear();
        return;
    }
    const auto late = std::make_shared<bool>(false);
    QStringList folders{services_.settings.downloadDirectory()};
    if (const auto own = folderPath(false); !own.isEmpty()) {
        folders.append(own);
    }
    folders.removeDuplicates();
    const bool found =
        services_.library.ask({.who = this,
                               .what = QStringLiteral("folder ") + slug_,
                               .paths = {.files = files(), .folders = folders},
                               .stands = [this, slug = slug_] { return slug == slug_; },
                               .act =
                                   [this, late] {
                                       const auto folder = folderPath(true);
                                       folder_there_ = !folder.isEmpty() && QDir(folder).exists();
                                       if (const auto shown = QDir::toNativeSeparators(folder);
                                           std::exchange(folder_, shown) != shown && *late) {
                                           update(groups_.folder);
                                       }
                                   }});
    if (!found) {
        *late = true;
        folder_ = QDir::toNativeSeparators(folderPath(false));
    }
}

double AnimeView::firstNumber() const {
    return episodes_.episodes().isEmpty() ? 0 : episodes_.episodes().first().number;
}

double AnimeView::lastNumber() const {
    return episodes_.episodes().isEmpty() ? 0 : episodes_.episodes().last().number;
}

bool AnimeView::showSecondaryDownload() const {
    return !single() && summary_.primary == PrimaryAction::Play &&
           !summary_.unwatchedMissing.numbers.isEmpty();
}

QString AnimeView::batchDownloadText() const {
    const int count = unwatchedMissingCount();
    if (count <= 0) {
        return {};
    }
    const auto& [numbers, later] = summary_.unwatchedMissing;
    if (count == 1) {
        return display::downloadLabel(later, EpisodeModel::countText(numbers));
    }
    const bool rest = hasDownloads() || summary_.onDisk > 0 || summary_.watched > 0 ||
                      (later && summary_.held > 0);
    return display::downloadLabel(
        later, rest ? QStringLiteral("restantes") : QStringLiteral("todo"), count);
}

QString AnimeView::missingText() const {
    const auto& [numbers, later] = summary_.missing;
    const auto& unwatched = summary_.unwatchedMissing;
    if (unwatched.numbers == numbers) {
        return batchDownloadText();
    }
    // Those left for later are what the button starts: these are the watched ones alone.
    const bool also = !unwatched.numbers.isEmpty() && unwatched.later == later;
    return display::downloadLabel(
        later, also ? QStringLiteral("también los vistos") : QStringLiteral("vistos"),
        static_cast<int>(numbers.size()));
}

QString AnimeView::filmText(bool later) const {
    return display::downloadLabel(
        later, source().category.startsWith(QStringLiteral("Pel"), Qt::CaseInsensitive)
                   ? QStringLiteral("película")
                   : QString());
}

// "Descargar ep. 9", or a work of one file by what it is.
QString AnimeView::downloadText(double number) const {
    const bool later = requests_.later() && !episodes_.task(number);
    if (!single()) {
        return display::downloadLabel(later,
                                      QStringLiteral("ep. ") + display::episodeNumber(number));
    }
    return filmText(later);
}

// A verb and what it acts on: "Continuar ep. 9", "Ver ep. 1", "Descargar todo (8)", or
// "Reanudar la descarga".
QString AnimeView::primaryText() const {
    const auto object = [this](const QString& film) {
        return single() || !summary_.target
                   ? film
                   : QStringLiteral(" ep. ") + display::episodeNumber(*summary_.target);
    };
    const auto download = QStringLiteral(" la descarga");
    switch (summary_.primary) {
    case PrimaryAction::Play: {
        const auto episode = summary_.target ? episodes_.episode(*summary_.target) : std::nullopt;
        const bool resume = single() ? (episode && episode->positionMs > 0)
                                     : (started() || (episode && episode->positionMs > 0));
        return (resume ? QStringLiteral("Continuar") : QStringLiteral("Ver")) + object({});
    }
    case PrimaryAction::Rewatch:
        return rewatchText();
    case PrimaryAction::NextSeason:
        return QStringLiteral("Seguir con ") + next_season_->work.title;
    case PrimaryAction::Download:
        return downloadText(*summary_.target);
    case PrimaryAction::Queued:
        return QStringLiteral("Pausar") + object(download);
    case PrimaryAction::Downloading:
        if (!summary_.job) {
            return QStringLiteral("Pausar") + object(download);
        }
        switch (summary_.job->state) {
        case TaskState::Resolving: // no size yet
            return QStringLiteral("Pausar") + object(download);
        case TaskState::Verifying: // too late to pause
            return QStringLiteral("Comprobando · ") + percent(primaryProgress());
        default:
            return QStringLiteral("Pausar · ") + percent(primaryProgress());
        }
    case PrimaryAction::Paused:
        return QStringLiteral("Reanudar") + object(download);
    case PrimaryAction::Failed:
        return single() ? QStringLiteral("Reintentar la descarga")
                        : QStringLiteral("Reintentar fallidos");
    case PrimaryAction::DownloadAll:
        return batchDownloadText();
    case PrimaryAction::PauseAll:
        if (summary_.active == 1 && summary_.job) {
            if (summary_.job->state == TaskState::Verifying) {
                return QStringLiteral("Comprobando · ") + percent(primaryProgress());
            }
            if (summary_.job->state == TaskState::Downloading) {
                return QStringLiteral("Pausar · ") + percent(primaryProgress());
            }
        }
        return QStringLiteral("Pausar descargas");
    case PrimaryAction::ResumeAll:
        return QStringLiteral("Reanudar descargas");
    case PrimaryAction::Upcoming:
    case PrimaryAction::None:
        break;
    }
    return {};
}

bool AnimeView::primaryEnabled() const {
    switch (summary_.primary) {
    case PrimaryAction::None:
    case PrimaryAction::Upcoming:
        return false;
    case PrimaryAction::Downloading:
        return summary_.job && summary_.job->state != TaskState::Verifying;
    case PrimaryAction::PauseAll:
        return !(summary_.active == 1 && summary_.job &&
                 summary_.job->state == TaskState::Verifying);
    default:
        return true;
    }
}

QString AnimeView::primaryHint() const {
    if (!primaryEnabled()) {
        return {};
    }
    if (batch()) {
        const auto verb = summary_.primary == PrimaryAction::PauseAll ? QStringLiteral("Pausar")
                                                                      : QStringLiteral("Reanudar");
        if (summary_.active == 1 && summary_.job) {
            return verb + QStringLiteral(" la descarga del episodio ") +
                   display::episodeNumber(summary_.job->number);
        }
        return verb +
               QStringLiteral(" la descarga de %1 episodios").arg(display::count(summary_.active));
    }
    if (summary_.primary == PrimaryAction::Failed && !single()) {
        if (summary_.failed == 1 && summary_.job) {
            return QStringLiteral("Reintentar la descarga del episodio ") +
                   display::episodeNumber(summary_.job->number);
        }
        return summary_.failed == 1 ? QStringLiteral("Reintentar la descarga fallida")
                                    : QStringLiteral("Reintentar %1 descargas fallidas")
                                          .arg(display::count(summary_.failed));
    }
    if (!summary_.target) {
        return {};
    }
    const auto download = single() ? QStringLiteral("la descarga")
                                   : QStringLiteral("la descarga del episodio ") +
                                         display::episodeNumber(*summary_.target);
    switch (summary_.primary) {
    case PrimaryAction::Queued:
    case PrimaryAction::Downloading:
        return QStringLiteral("Pausar ") + download;
    case PrimaryAction::Paused:
        return QStringLiteral("Reanudar ") + download;
    case PrimaryAction::Failed:
        return QStringLiteral("Reintentar ") + download;
    default:
        return {};
    }
}

bool AnimeView::batch() const {
    return summary_.primary == PrimaryAction::PauseAll ||
           summary_.primary == PrimaryAction::ResumeAll;
}

double AnimeView::primaryProgress() const {
    if (summary_.job &&
        (summary_.primary == PrimaryAction::Downloading ||
         summary_.primary == PrimaryAction::Paused || (batch() && summary_.active == 1))) {
        return downloads::downloadedShare(*summary_.job);
    }
    if (batch()) {
        return summary_.batchProgress;
    }
    return 0.0;
}

double AnimeView::watchedProgress() const {
    const auto& list = episodes_.episodes();
    if (list.isEmpty()) {
        return 0;
    }
    if (single()) {
        const auto& film = list.first();
        if (film.state == WatchState::Watched) {
            return 1;
        }
        return film.state == WatchState::Watching && film.durationMs > 0
                   ? static_cast<double>(film.positionMs) / static_cast<double>(film.durationMs)
                   : 0;
    }
    return static_cast<double>(summary_.watched) / static_cast<double>(episodeCount());
}

// "Descarga En cola (2.º) · Vistos 12/13 · En disco 12/13 · 2,3 GB · Próximo episodio Viernes
// 13:34 · Ep. 5"; what the main button already says stays out. Episodes are counted "x/y"
// throughout, on what the anime will have, as the library's cards do.
QVariantList AnimeView::figures() const {
    QVariantList figures;
    const auto& list = episodes_.episodes();
    const auto& job = summary_.job;
    const bool own_failed = job && job->state == TaskState::Failed;
    // The next episode's download alone, or the series' downloads together.
    const bool alone = job && summary_.active - (own_failed ? 0 : 1) == 0;
    const bool waits_replaced = std::ranges::any_of(tasks_, &downloads::Task::waitsForAnotherDisk);
    if (alone) {
        QString state;
        switch (job->state) {
        case TaskState::Queued:
            state = summary_.place > 0 ? QStringLiteral("En cola (%1.º)").arg(summary_.place)
                                       : QStringLiteral("En cola");
            break;
        case TaskState::Waiting: // why it waits and until when, as the Downloads row says it
        case TaskState::Resolving:
            state = display::download(*job);
            break;
        case TaskState::Paused: // counted as the button counts it while it runs
            state = QStringLiteral("En pausa · ") + percent(primaryProgress());
            break;
        case TaskState::Failed: // why, as the row says it
            state = display::issue(*job);
            break;
        default: // transferring or checking: the button counts it
            break;
        }
        if (!state.isEmpty()) {
            const auto shown = figure(QStringLiteral("Descarga"), state, -1, own_failed);
            figures.append(job->state == TaskState::Waiting ? waitingFigure(shown, waits_replaced)
                                                            : shown);
        }
    } else if (summary_.active > 0) {
        const bool waiting = !summary_.paused && !summary_.transferring &&
                             (summary_.retryAt.isValid() || !summary_.disk.isEmpty());
        const auto state = summary_.paused              ? QStringLiteral("En pausa")
                           : summary_.transferring      ? QStringLiteral("Descargando")
                           : !waiting                   ? QStringLiteral("En cola")
                           : summary_.retryAt.isValid() ? QStringLiteral("En espera")
                                                        : summary_.disk;
        QString text;
        if (summary_.batchTotal == 1 && summary_.active == 1) {
            const auto single_it = std::ranges::find_if(
                tasks_, [](const auto& t) { return t.inQueue() && t.state != TaskState::Failed; });
            if (single_it != tasks_.end()) {
                const auto ep = display::shortEpisode(single_it->number);
                if (summary_.transferring && single_it->bytesTotal > 0) {
                    text = ep + QStringLiteral(" · ") + percent(summary_.batchProgress);
                } else {
                    text = ep + QStringLiteral(" · ") + state;
                }
            }
        }
        if (text.isEmpty()) {
            text =
                state + QStringLiteral(" · %1/%2").arg(summary_.batchDone).arg(summary_.batchTotal);
        }
        const auto shown = figure(QStringLiteral("Descarga"), text, summary_.batchProgress);
        figures.append(waiting ? waitingFigure(shown, waits_replaced) : shown);
    } else if (summary_.held > 0) {
        const auto state = QStringLiteral("Para más tarde");
        figures.append(figure(
            QStringLiteral("Descarga"),
            single() ? state : state + QStringLiteral(" · %1").arg(display::count(summary_.held))));
    }
    if (single()) {
        if (!list.isEmpty() && list.first().state == WatchState::Watching &&
            list.first().positionMs > 0) {
            const auto& film = list.first();
            figures.append(figure(QStringLiteral("Visionado"),
                                  film.durationMs > 0
                                      ? display::clock(film.positionMs) + QStringLiteral(" de ") +
                                            display::clock(film.durationMs)
                                      : display::clock(film.positionMs),
                                  watchedProgress()));
        }
    } else if (started()) {
        figures.append(figure(QStringLiteral("Vistos"),
                              QStringLiteral("%1/%2").arg(display::count(summary_.watched),
                                                          display::count(episodeCount())),
                              watchedProgress()));
    }
    if (summary_.onDisk > 0) {
        const auto caption = QStringLiteral("En disco");
        const auto size = display::bytes(summary_.diskBytes);
        const auto clean = QStringLiteral("clean");
        const auto bin = QStringLiteral("Mover a la Papelera");
        // Counted as "Vistos" is: "12/13 · 2,3 GB". The size goes with what frees it, once.
        const auto count = QStringLiteral("%1/%2").arg(display::count(summary_.onDisk),
                                                       display::count(episodeCount()));
        const auto separator = QStringLiteral(" · ");
        if (summary_.canBeCleaned) {
            figures.append(single()
                               ? actionable(figure(caption, size), clean, bin)
                               : actionable(figure(caption, count), clean, bin + separator + size));
        } else {
            const auto shown =
                figure(caption, (single() ? size : count + separator + size) +
                                    (summary_.away > 0
                                         ? separator + display::withoutPeriod(display::absence(
                                                           summary_.replaced ? FileState::Replaced
                                                                             : FileState::Away))
                                         : QString()));
            figures.append(summary_.replaced && !waits_replaced ? replaceable(shown) : shown);
        }
    }
    if (const int failed = summary_.failed - (alone && own_failed ? 1 : 0); failed > 0) {
        figures.append(figure(QStringLiteral("Con error"),
                              failed == 1
                                  ? QStringLiteral("1 episodio")
                                  : QStringLiteral("%1 episodios").arg(display::count(failed)),
                              -1, true));
    }
    // When the next episode comes, once and as text: the header already says it airs.
    if (const auto start = premiere(); start.isValid()) {
        figures.append(
            figure(QStringLiteral("Estreno"), display::when(start, QDateTime::currentDateTime())));
    } else if (next_airing_ && airing()) {
        const auto now = QDateTime::currentDateTimeUtc();
        // Within the grace it keeps its hour: no "Ahora", as on AnimeHub Web.
        const auto at =
            next_airing_->late ? QStringLiteral("Retrasado") : display::when(next_airing_->at, now);
        figures.append(
            figure(QStringLiteral("Próximo episodio"),
                   at + QStringLiteral(" · ") + display::shortEpisode(next_airing_->number)));
    }
    // What comes after it, not yet: once it can be watched, the button says it.
    if (next_season_ && !next_season_->available) {
        figures.append(figure(QStringLiteral("Secuela"),
                              nextSeason().value(QStringLiteral("when")).toString()));
    }
    return figures;
}

bool AnimeView::report(const storage::Stored<void>& result) {
    if (!result) {
        qWarning("library change: %s", qPrintable(result.error().message));
        emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                         display::storageError(result.error().message),
                     true);
    }
    return result.has_value();
}

// What the page knows of the anime: its saved record, the card it was opened from, or the answer
// of the API.
library::AnimeRecord AnimeView::snapshot() const {
    if (record_) {
        return *record_;
    }
    if (!hint_.slug.isEmpty()) {
        return hint_;
    }
    return detail_ ? library::snapshotOf(*detail_) : library::AnimeRecord{};
}

library::Stored<void> AnimeView::join() {
    return joining()();
}

std::function<library::Stored<void>()> AnimeView::joining() {
    if (inLibrary()) {
        return [this, slug = slug_] {
            return services_.library.follow(slug); // one saved for later starts here
        };
    }
    return [this, snapshot = this->snapshot()]() -> library::Stored<void> {
        if (snapshot.slug.isEmpty()) {
            return {};
        }
        const auto added = services_.library.add(snapshot);
        if (added) {
            emit addedToLibrary(snapshot.slug, QStringLiteral("Añadido a la biblioteca"));
        }
        return added;
    };
}

QStringList AnimeView::files() const {
    return services_.library.repository().filesOf(slug_).value_or(QStringList());
}

void AnimeView::joinLibrary() {
    const bool was_in_library = inLibrary();
    auto done = change([this] { return join(); });
    if (done && !was_in_library && inLibrary()) {
        offerUndo(QStringLiteral("Añadido a la biblioteca"), std::move(*done));
    }
}

void AnimeView::primary() {
    switch (summary_.primary) {
    case PrimaryAction::Play:
        play(*summary_.target);
        break;
    case PrimaryAction::Rewatch:
        rewatch();
        break;
    case PrimaryAction::NextSeason: {
        const auto& slug = next_season_->work.slug;
        const auto next = services_.library.repository().entry(slug);
        emit nextSeasonRequested(slug, next && *next && (*next)->resumeOnDisk);
        break;
    }
    case PrimaryAction::Download:
        download(*summary_.target);
        break;
    case PrimaryAction::Queued:
    case PrimaryAction::Downloading:
        pauseDownload(*summary_.target);
        break;
    case PrimaryAction::Paused:
        resumeDownload(*summary_.target);
        break;
    case PrimaryAction::Failed:
        if (single() && summary_.target) {
            retryDownload(*summary_.target);
        } else {
            retryFailed();
        }
        break;
    case PrimaryAction::DownloadAll:
        downloadUnwatched();
        break;
    case PrimaryAction::PauseAll:
        pauseSeries();
        break;
    case PrimaryAction::ResumeAll:
        resumeSeries();
        break;
    case PrimaryAction::Upcoming:
    case PrimaryAction::None:
        break;
    }
}

void AnimeView::play(double number) {
    const auto episode = episodes_.episode(number);
    if (!episode || episode->filePath.isEmpty()) {
        return;
    }
    const playback::PlayRequest request{
        .slug = slug_,
        .number = number,
        .filePath = episode->filePath,
        .title = single() ? title() : title() + QStringLiteral(" · ") + display::episode(number),
        .startMs = episode->positionMs};
    // One at a time, whoever asks for it: the last one.
    services_.library.ask(
        {.who = &services_.player,
         .what = QStringLiteral("play"),
         .paths = {.files = {request.filePath}},
         .stands = [self = QPointer(this)] { return !self.isNull(); },
         .act =
             [this, request, join = joining(), joins = !inLibrary()] {
                 if (const auto started = services_.player.play(request); !started) {
                     emit message(display::notPlayed(services_.library.missed(request.filePath),
                                                     started.error()),
                                  true);
                 } else if (report(join()) && joins) {
                     emit message(QStringLiteral("Añadido a la biblioteca"), false);
                 }
             },
         .asked = true});
}

void AnimeView::download(double number) {
    request({number});
}

void AnimeView::downloadMissing() {
    request(summary_.missing.numbers);
}

void AnimeView::downloadUnwatched() {
    request(summary_.unwatchedMissing.numbers);
}

void AnimeView::downloadSelection() {
    request(episodes_.selectedOffer().numbers, [this] { episodes_.clearSelection(); });
}

void AnimeView::request(const QList<double>& numbers, std::function<void()> then, bool confirmed) {
    QList<double> wanted;
    for (const auto number : numbers) {
        if (const auto episode = episodes_.episode(number);
            episode && episodes_.downloadable(*episode)) {
            wanted.append(number);
        }
    }
    requests_.ask({askedOf(wanted)}, std::move(then), confirmed);
}

DownloadRequests::Work AnimeView::askedOf(const QList<double>& numbers) {
    return {
        .slug = slug_, .title = title(), .numbers = numbers, .single = single(), .join = joining()};
}

int AnimeView::missingBetween(double from, double to) const {
    return static_cast<int>(
        std::ranges::count_if(summary_.missing.numbers, [from, to](double number) {
            return number >= from && number <= to;
        }));
}

void AnimeView::downloadRange(double from, double to) {
    QList<double> numbers;
    for (const auto number : summary_.missing.numbers) {
        if (number >= from && number <= to) {
            numbers.append(number);
        }
    }
    request(numbers, {}, true); // its dialog says how many and where
}

void AnimeView::pauseSeries() {
    services_.downloads.pauseSeries(slug_);
}

QList<qint64> AnimeView::movableToLater(double number) const {
    QList<qint64> ids;
    for (const auto& task : tasks_) {
        if ((number < 0 || task.number == number) &&
            downloads::DownloadManager::canMoveToLater(task)) {
            ids.append(task.id);
        }
    }
    return ids;
}

bool AnimeView::canMoveToLater(double number) const {
    return !movableToLater(number).isEmpty();
}

void AnimeView::moveToLater(double number) {
    requests_.moveToLater(movableToLater(number));
}

void AnimeView::resumeSeries() {
    services_.downloads.resumeSeries(slug_);
}

void AnimeView::retryFailed() {
    services_.downloads.retryFailed(slug_);
}

void AnimeView::useDisk() {
    QStringList targets;
    for (const auto& task : std::as_const(tasks_)) {
        if (task.waitsForAnotherDisk()) {
            targets.append(task.targetPath);
        }
    }
    QStringList files;
    for (const auto& episode : episodes_.episodes()) {
        if (services_.library.absence(episode.filePath) == FileState::Replaced) {
            files.append(episode.filePath);
        }
    }
    services_.downloads.useDisks(files, targets, this, [this] { // it went meanwhile
        emit message(display::absence(FileState::Away), true);
    });
}

void AnimeView::retryWaiting() {
    services_.downloads.retryWaiting(slug_);
}

void AnimeView::trackCancelAsked(const downloads::Task& task) {
    const auto update = [&task](CancelAsked& asked) -> bool {
        if (asked.id != task.id) {
            return true;
        }
        if (task.held || task.state == TaskState::Completed || task.state == TaskState::Cancelled) {
            return false;
        }
        if (asked.wasBeingCancelled) {
            if (task.beingCancelled()) {
                return task.again != downloads::Again::No && task.again != downloads::Again::Later;
            }
            // The re-request asked about has now started its own transfer.
            asked.wasBeingCancelled = false;
            asked.submission = task.engineSubmission;
            return true;
        }
        if (task.beingCancelled()) {
            return false;
        }
        if (asked.submission.isEmpty() && !task.engineSubmission.isEmpty()) {
            asked.submission = task.engineSubmission;
            return true;
        }
        return asked.submission.isEmpty() || task.engineSubmission.isEmpty() ||
               task.engineSubmission == asked.submission;
    };
    if (cancel_asked_ && !update(*cancel_asked_)) {
        cancel_asked_.reset();
    }
    for (auto it = cancel_series_asked_.begin(); it != cancel_series_asked_.end();) {
        if (update(*it)) {
            ++it;
        } else {
            it = cancel_series_asked_.erase(it);
        }
    }
}

void AnimeView::pruneRemovedCancelAsked() {
    const auto gone = [this](const CancelAsked& asked) {
        return !services_.downloads.task(asked.id).has_value();
    };
    if (cancel_asked_ && gone(*cancel_asked_)) {
        cancel_asked_.reset();
    }
    cancel_series_asked_.removeIf(gone);
}

bool AnimeView::matchesCancelAsked(const CancelAsked& asked, const downloads::Task& task) const {
    if (task.id != asked.id || task.slug != slug_ || !task.inQueue()) {
        return false;
    }
    if (task.beingCancelled()) {
        return asked.wasBeingCancelled && task.again != downloads::Again::No &&
               task.again != downloads::Again::Later && task.engineSubmission == asked.submission;
    }
    return asked.submission.isEmpty() || task.engineSubmission.isEmpty() ||
           task.engineSubmission == asked.submission;
}

void AnimeView::cancelSeries(bool confirmed) {
    if (confirmed) {
        const auto asked = std::exchange(cancel_series_asked_, {});
        QList<qint64> ids;
        for (const auto& entry : asked) {
            if (const auto task = services_.downloads.task(entry.id);
                task && matchesCancelAsked(entry, *task)) {
                ids.append(entry.id);
            }
        }
        if (ids.isEmpty()) {
            return;
        }
        services_.downloads.cancelAll(ids);
        emit doneForGood();
        return;
    }

    if (std::exchange(tasks_stale_, false)) {
        readTasks();
    }
    if (std::exchange(summary_stale_, false)) {
        summary_ = summarize();
        dirty_ |= groups_.action;
    }
    cancel_asked_.reset();
    cancel_series_asked_.clear();
    QList<CancelAsked> asked;
    QList<qint64> ids;
    qint64 partial_bytes = 0;
    for (const auto& task : std::as_const(tasks_)) {
        if (task.inQueue() && !(task.beingCancelled() && (task.again == downloads::Again::No ||
                                                          task.again == downloads::Again::Later))) {
            ids.append(task.id);
            asked.append(CancelAsked{.id = task.id,
                                     .submission = task.engineSubmission,
                                     .wasBeingCancelled = task.beingCancelled()});
            if (!task.beingCancelled()) {
                partial_bytes += downloads::downloadedBytes(task);
            }
        }
    }
    if (ids.isEmpty()) {
        return;
    }
    if (partial_bytes > 0) {
        cancel_series_asked_ = std::move(asked);
        emit cancelConfirmationNeeded(
            -1, QStringLiteral("¿Cancelar la descarga de %1?").arg(title()),
            QStringLiteral("Se borrarán los %1 descargados.").arg(display::bytes(partial_bytes)));
        return;
    }
    services_.downloads.cancelAll(ids);
    emit doneForGood();
}

void AnimeView::pauseDownload(double number) {
    if (const auto task = episodes_.task(number)) {
        services_.downloads.pause(task->id);
    }
}

void AnimeView::resumeDownload(double number) {
    if (const auto task = episodes_.task(number)) {
        if (task->held) {
            requests_.ask({askedOf({number})}); // as any other: a work for later starts here
        } else {
            services_.downloads.resume(task->id);
        }
    }
}

void AnimeView::cancelDownload(double number, bool confirmed) {
    if (confirmed) {
        const auto asked = std::exchange(cancel_asked_, std::nullopt);
        if (!asked) {
            return;
        }
        const auto task = services_.downloads.task(asked->id);
        if (!task || task->number != number || !matchesCancelAsked(*asked, *task)) {
            return;
        }
        services_.downloads.cancelAll({task->id});
        emit doneForGood();
        return;
    }
    if (std::exchange(tasks_stale_, false)) {
        readTasks();
    }
    cancel_asked_.reset();
    cancel_series_asked_.clear();
    const auto task = episodes_.task(number);
    if (!task) {
        return;
    }
    if (task->held) {
        requests_.removeFromLater({task->id});
        return;
    }
    if (task->beingCancelled() &&
        (task->again == downloads::Again::No || task->again == downloads::Again::Later)) {
        return;
    }
    const auto partial_bytes =
        task->beingCancelled() ? qint64{0} : downloads::downloadedBytes(*task);
    if (partial_bytes > 0) {
        cancel_asked_ = CancelAsked{.id = task->id,
                                    .submission = task->engineSubmission,
                                    .wasBeingCancelled = task->beingCancelled()};
        emit cancelConfirmationNeeded(
            number,
            single() ? QStringLiteral("¿Cancelar la descarga de %1?").arg(title())
                     : QStringLiteral("¿Cancelar la descarga del episodio %1?")
                           .arg(display::episodeNumber(number)),
            QStringLiteral("Se borrarán los %1 descargados.").arg(display::bytes(partial_bytes)));
        return;
    }
    services_.downloads.cancelAll({task->id});
    emit doneForGood();
}

void AnimeView::retryDownload(double number) {
    if (const auto task = episodes_.task(number)) {
        services_.downloads.retry(task->id);
    }
}

std::optional<library::WorkChange>
AnimeView::change(const std::function<library::Stored<void>()>& act) {
    auto change = services_.library.change(slug_, act);
    if (!change) {
        report(std::unexpected(change.error()));
        return std::nullopt;
    }
    return std::move(*change);
}

void AnimeView::offerUndo(const QString& text, library::WorkChange change) {
    // What the change sends to the bin by itself goes in its notice and comes back with it, and
    // what it queues by itself leaves the queue.
    const auto binned = std::make_shared<std::optional<downloads::BinnedEpisodes>>();
    undo_ = [this, text, change = std::move(change), binned] {
        if (!binned->has_value()) {
            takeBack(change);
            if (services_.keepAhead) {
                services_.keepAhead->takeBack(change.slug);
            }
            return;
        }
        bringBack(binnedText(text, **binned), (*binned)->files,
                  [this, change, gone = **binned](bool late) {
                      const auto undone = services_.library.undo(change);
                      const bool ok = report(undone.transform([](bool) {}));
                      int already = 0;
                      const auto restored = services_.keepAhead->bringBack(gone, false, &already);
                      services_.keepAhead->takeBack(change.slug);
                      if (!restored || library::filesIn(gone.files) - *restored > 0) {
                          return sayRestored(restored, gone.files, already, late) && ok;
                      }
                      if (!ok) {
                          return false;
                      }
                      if (!*undone && *restored == already) {
                          if (!late) {
                              emit undoDeclined();
                          }
                          return false;
                      }
                      return true;
                  });
    };
    if (services_.keepAhead) {
        // While its disk sleeps the mark is told without it, and again once it is known. Undone by
        // then, or with something else in its place, what did go is told apart.
        const auto late = std::make_shared<bool>(false);
        services_.keepAhead->lookNow(
            slug_, [this, text, late, rule = services_.keepAhead, mark = std::weak_ptr(binned)](
                       const std::optional<downloads::BinnedEpisodes>& gone) {
                const auto known = mark.lock();
                if (!gone) {
                    return;
                }
                if (!known) {
                    rule->leaveUntold(*gone);
                    return;
                }
                *known = gone;
                if (*late) {
                    emit undoable(binnedText(text, *gone));
                }
            });
        *late = true;
    }
    emit undoable(binned->has_value() ? binnedText(text, **binned) : text);
}

void AnimeView::takeBack(const library::WorkChange& change) {
    const auto undone = services_.library.undo(change);
    if (report(undone.transform([](bool) {})) && !*undone) {
        emit undoDeclined();
    }
}

void AnimeView::keepUndo(const QString& text, library::WorkChange change) {
    undo_ = [this, change = std::move(change)] { takeBack(change); };
    emit quietlyUndoable(text);
}

void AnimeView::mark(const QString& text, WatchState state, const QList<double>& chosen,
                     const std::function<library::Stored<void>()>& act) {
    const bool changes = std::ranges::any_of(episodes_.episodes(), [&](const auto& episode) {
        return chosen.contains(episode.number) &&
               (episode.state != state || (state == WatchState::Unwatched && begun(episode)));
    });
    auto done = change([&] {
        if (state == WatchState::Watched) {
            if (auto joined = join(); !joined) {
                return joined;
            }
        }
        return act();
    });
    if (done && changes) {
        offerUndo(text, std::move(*done));
    }
}

void AnimeView::undo() {
    if (auto undo = std::exchange(undo_, {})) {
        undo();
    }
}

void AnimeView::forgetUndo() {
    undo_ = {};
}

void AnimeView::markWatched(double number) {
    mark(single() ? QStringLiteral("Marcado como visto")
                  : display::episode(number) + QStringLiteral(" marcado como visto"),
         WatchState::Watched, {number},
         [&] { return services_.library.markWatched(slug_, number); });
}

void AnimeView::markUnwatched(double number) {
    mark(single() ? QStringLiteral("Marcado como no visto")
                  : display::episode(number) + QStringLiteral(" marcado como no visto"),
         WatchState::Unwatched, {number},
         [&] { return services_.library.markUnwatched(slug_, number); });
}

void AnimeView::markWatchedThrough(double number) {
    QList<double> numbers;
    for (const auto& episode : episodes_.episodes()) {
        if (episode.number <= number) {
            numbers.append(episode.number);
        }
    }
    if (numbers.isEmpty()) {
        return;
    }
    mark(QStringLiteral("Episodios %1–%2 marcados como vistos")
             .arg(display::episodeNumber(numbers.first()), display::episodeNumber(number)),
         WatchState::Watched, numbers,
         [&] { return services_.library.markWatchedThrough(slug_, number); });
}

void AnimeView::markUnwatchedFrom(double number) {
    QList<double> numbers;
    for (const auto& episode : episodes_.episodes()) {
        if (episode.number >= number && begun(episode)) {
            numbers.append(episode.number);
        }
    }
    if (numbers.isEmpty()) {
        return;
    }
    const auto first = display::episodeNumber(numbers.first());
    mark(numbers.size() == 1 ? QStringLiteral("Episodio %1 marcado como no visto").arg(first)
                             : QStringLiteral("Episodios %1–%2 marcados como no vistos")
                                   .arg(first, display::episodeNumber(numbers.last())),
         WatchState::Unwatched, numbers,
         [&] { return services_.library.markUnwatchedFrom(slug_, number); });
}

bool AnimeView::unwatchedBefore(double number) const {
    return std::ranges::any_of(episodes_.episodes(), [number](const auto& episode) {
        return episode.number < number && episode.state != WatchState::Watched;
    });
}

bool AnimeView::startedAfter(double number) const {
    return std::ranges::any_of(episodes_.episodes(), [number](const auto& episode) {
        return episode.number > number && begun(episode);
    });
}

QList<double> AnimeView::everyNumber() const {
    QList<double> numbers;
    for (const auto& episode : episodes_.episodes()) {
        numbers.append(episode.number);
    }
    return numbers;
}

void AnimeView::markAllWatched() {
    const auto numbers = everyNumber();
    if (numbers.isEmpty()) {
        return;
    }
    mark(single() ? QStringLiteral("Marcado como visto")
                  : QStringLiteral("Todo marcado como visto"),
         WatchState::Watched, numbers,
         [&] { return services_.library.markWatchedThrough(slug_, numbers.last()); });
}

void AnimeView::markAllUnwatched() {
    mark(single() ? QStringLiteral("Marcado como no visto")
                  : QStringLiteral("Todo marcado como no visto"),
         WatchState::Unwatched, everyNumber(),
         [&] { return services_.library.markAllUnwatched(slug_); });
}

void AnimeView::markSelection(bool watched) {
    const auto state = watched ? WatchState::Watched : WatchState::Unwatched;
    QList<double> numbers;
    for (const auto number : episodes_.selection()) {
        if (episodes_.episode(number)->state != state) {
            numbers.append(number);
        }
    }
    episodes_.clearSelection();
    if (numbers.isEmpty()) {
        return;
    }
    const auto count = numbers.size();
    mark(count == 1 ? QStringLiteral("Episodio %1 marcado como %2")
                          .arg(display::episodeNumber(numbers.first()),
                               watched ? QStringLiteral("visto") : QStringLiteral("no visto"))
                    : QStringLiteral("%1 episodios marcados como %2")
                          .arg(display::count(count),
                               watched ? QStringLiteral("vistos") : QStringLiteral("no vistos")),
         state, numbers, [&] { return services_.library.markEpisodes(slug_, numbers, watched); });
}

QString AnimeView::positionText(double number) const {
    const auto episode = episodes_.episode(number);
    return episode && episode->positionMs > 0 ? display::clock(episode->positionMs) : QString();
}

bool AnimeView::clockValid(double number, const QString& clock) const {
    const auto episode = episodes_.episode(number);
    return parseClock(clock, episode ? episode->durationMs : 0).complete;
}

QString AnimeView::clockProblem(double number, const QString& clock) const {
    const auto episode = episodes_.episode(number);
    return parseClock(clock, episode ? episode->durationMs : 0).problem;
}

void AnimeView::continueFrom(double number, const QString& clock) {
    const auto episode = episodes_.episode(number);
    const auto parsed = parseClock(clock, episode ? episode->durationMs : 0);
    if (!parsed.complete) {
        return; // the dialog does not let an invalid position through
    }
    auto done = change([&] {
        if (auto joined = join(); !joined) {
            return joined;
        }
        return services_.library.markWatching(slug_, number, parsed.ms);
    });
    if (done) {
        offerUndo(QStringLiteral("Posición guardada"), std::move(*done));
    }
}

void AnimeView::trashFile(double number) {
    const auto episode = episodes_.episode(number);
    if (!episode || episode->filePath.isEmpty()) {
        return;
    }
    const auto name = single() ? QStringLiteral("Archivo") : display::episode(number);
    services_.library.ask(
        {.who = this,
         .what = QStringLiteral("trash %1 of %2").arg(QString::number(number), slug_),
         .paths = {.files = files()},
         .act = [this, slug = slug_, episode = *episode, name] { trashNow(slug, episode, name); },
         .asked = true});
}

void AnimeView::trashNow(const QString& slug, const library::EpisodeRecord& episode,
                         const QString& name) {
    const auto now = services_.library.repository().episode(slug, episode.number);
    if (!now || !*now || (*now)->filePath != episode.filePath || !isThere(episode)) {
        return; // it is no longer the one that was to go
    }
    const auto trashed = services_.library.trashFiles(slug, {episode.number});
    if (!trashed) {
        emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                         display::storageError(trashed.error().message),
                     true);
    } else if (trashed->failed > 0) {
        emit message(display::leftOnDisk(trashed->kept), true);
    } else {
        offerRestore(name + QStringLiteral(" en la Papelera"), slug, trashed->files);
    }
}

QList<double> AnimeView::queuedNumbers() const {
    QList<double> queued;
    for (const auto& task : tasks_) {
        if (task.state != TaskState::Completed && task.state != TaskState::Cancelled) {
            queued.append(task.number);
        }
    }
    return queued;
}

bool AnimeView::canBeCleaned(const QSet<QString>& files) const {
    // As many as were announced, and each of those there are: a special may be one more.
    const bool whole = record_ && record_->finished() &&
                       std::ranges::all_of(episodes_.episodes(), [](const auto& episode) {
                           return episode.state == WatchState::Watched;
                       });
    if (!whole || files.isEmpty() || !queuedNumbers().isEmpty()) {
        return false;
    }
    // All of it goes: nothing on a disk that is out, nor what another episode needs.
    const auto shared = services_.library.repository().sharesFiles(slug_);
    return shared && !*shared && std::ranges::all_of(files, [this](const QString& path) {
               return services_.library.absence(path) == FileState::Here;
           });
}

void AnimeView::trashWatched() {
    QList<double> watched;
    for (const auto& episode : episodes_.episodes()) {
        if (episode.state == WatchState::Watched) {
            watched.append(episode.number);
        }
    }
    services_.library.ask({.who = this,
                           .what = QStringLiteral("trash ") + slug_,
                           .paths = {.files = files()},
                           .act = [this, slug = slug_, watched,
                                   single = single()] { trashWatchedNow(slug, watched, single); },
                           .asked = true});
}

void AnimeView::trashWatchedNow(const QString& slug, const QList<double>& watched, bool single) {
    // Neither what is in the queue, whose file, if it has one, is not touched, nor what was
    // watched since.
    QList<double> kept;
    for (const auto& episode :
         services_.library.repository().episodes(slug).value_or(QList<library::EpisodeRecord>())) {
        if (!watched.contains(episode.number) ||
            services_.downloads.activeTaskFor(slug, episode.number)) {
            kept.append(episode.number);
        }
    }
    const auto trashed = services_.library.trashWatched(slug, kept);
    if (!trashed) {
        emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                         display::storageError(trashed.error().message),
                     true);
        return;
    }
    const auto left = display::leftOnDisk(trashed->kept);
    if (trashed->count == 0) {
        if (!left.isEmpty()) {
            emit message(left, true);
        }
        return;
    }
    // What did go can come back, also when something stayed.
    const int gone = library::episodesIn(trashed->files);
    const auto summary =
        (single      ? QStringLiteral("Archivo en la Papelera · ")
         : gone == 1 ? QStringLiteral("1 episodio en la Papelera · ")
                     : QStringLiteral("%1 episodios en la Papelera · ").arg(display::count(gone))) +
        display::bytes(trashed->bytes);
    offerRestore(summary + (left.isEmpty() ? QString() : QStringLiteral(". ") + left), slug,
                 trashed->files, summary);
}

// Files in the bin can come back with "Deshacer".
void AnimeView::offerRestore(const QString& text, const QString& slug,
                             QList<library::TrashedFile> files, const QString& what) {
    if (files.isEmpty()) {
        emit message(text, false);
        return;
    }
    const auto undone_text = what.isEmpty() ? text : what;
    undo_ = [this, undone_text, slug, files = std::move(files)] {
        bringBack(undone_text, files, [this, slug, files](bool late) {
            int already = 0;
            const auto restored = services_.library.restore(slug, files, &already);
            return sayRestored(restored, files, already, late);
        });
    };
    emit undoable(text);
}

void AnimeView::bringBack(const QString& text, const QList<library::TrashedFile>& files,
                          std::function<bool(bool late)> back) {
    const auto late = std::make_shared<bool>(false);
    services_.library.undos().bringBack(
        {.who = this,
         .text = text,
         .files = library::pathsOf(files),
         .back = [late, back = std::move(back)] { return back(*late); }});
    *late = true;
}

bool AnimeView::sayRestored(const library::Stored<int>& restored,
                            const QList<library::TrashedFile>& files, int already, bool late) {
    if (!restored) {
        emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                         display::storageError(restored.error().message),
                     true);
    } else if (const auto missing = library::filesIn(files) - *restored; missing > 0) {
        emit message(missing == 1 ? QStringLiteral("Un archivo ya no está en la Papelera.")
                                  : QStringLiteral("%1 archivos ya no están en la Papelera.")
                                        .arg(display::count(missing)),
                     true);
    } else if (*restored > already) {
        return true;
    } else if (!late) {
        emit undoDeclined();
    }
    return false;
}

void AnimeView::showFile(double number) {
    if (services_.settings.isolated()) {
        return;
    }
    const auto episode = episodes_.episode(number);
    if (!episode || episode->filePath.isEmpty()) {
        return;
    }
    services_.library.ask({.who = this,
                           .what = QStringLiteral("show"),
                           .paths = {.files = {episode->filePath}},
                           .act =
                               [this, episode = *episode] {
                                   if (!isThere(episode)) {
                                       return;
                                   }
                                   if (services_.shell.reveal) {
                                       services_.shell.reveal(episode.filePath);
                                   } else {
                                       shell::reveal(episode.filePath);
                                   }
                               },
                           .asked = true});
}

bool AnimeView::hasFolder() {
    lookForFolder();
    return folder_there_;
}

void AnimeView::openFolder() {
    if (services_.settings.isolated()) {
        return;
    }
    const auto known = files();
    const auto place = known.isEmpty() ? services_.settings.downloadDirectory()
                                       : QFileInfo(known.first()).absolutePath();
    QStringList folders{services_.settings.downloadDirectory(), place};
    if (const auto own = folderPath(false); !own.isEmpty()) {
        folders.append(own);
    }
    folders.removeDuplicates();
    services_.library.ask(
        {.who = this,
         .what = QStringLiteral("openFolder"),
         .paths = {.files = known, .folders = folders},
         .stands = [this, slug = slug_] { return slug == slug_; },
         .act =
             [this, place] {
                 auto& disks = services_.downloads.disks();
                 disks.lookAgain();
                 const auto folder = folderPath(true);
                 if (library::isAway(disks.folder(folder)) || !QDir(folder).exists()) {
                     // Its videos may be in another one, whose disk is out.
                     emit message(display::folderAbsence(disks.folder(place)), true);
                 } else if (services_.shell.open) {
                     services_.shell.open(folder);
                 } else {
                     shell::open(folder);
                 }
             },
         .asked = true});
}

void AnimeView::openTrailer() {
    if (services_.settings.isolated()) {
        return;
    }
    if (const auto url = trailerUrl(); url.isValid()) {
        if (services_.shell.openUrl) {
            services_.shell.openUrl(url);
        } else {
            QDesktopServices::openUrl(url);
        }
    }
}

void AnimeView::openSource() {
    if (services_.settings.isolated()) {
        return;
    }
    if (detail_ && detail_->sourceUrl.isValid() &&
        (detail_->sourceUrl.scheme() == u"https" || detail_->sourceUrl.scheme() == u"http")) {
        if (services_.shell.openUrl) {
            services_.shell.openUrl(detail_->sourceUrl);
        } else {
            QDesktopServices::openUrl(detail_->sourceUrl);
        }
    }
}

void AnimeView::setFavorite(bool value) {
    if (value == favorite()) {
        return;
    }
    const bool was_in_library = inLibrary();
    auto done =
        change([&] { return services_.library.setFlag(slug_, library::Flag::Favorite, value); });
    announceJoined(was_in_library); // marking something is a way of keeping it
    if (done && !was_in_library && inLibrary()) {
        offerUndo(QStringLiteral("Añadido a la biblioteca"), std::move(*done));
    } else if (done) {
        keepUndo(value ? QStringLiteral("Añadido a favoritos")
                       : QStringLiteral("Quitado de favoritos"),
                 std::move(*done)); // the star says it
    }
}

void AnimeView::announceJoined(bool was_in_library, const QString& text) {
    if (!was_in_library && inLibrary()) {
        emit addedToLibrary(slug_, text);
    }
}

void AnimeView::setNews(bool notify, bool download) {
    if (notify == this->notify() && download == autoDownload()) {
        return;
    }
    auto done = change([&] {
        const auto set = [this](library::Flag flag, bool on) {
            return services_.library.setFlag(slug_, flag, on);
        };
        // The one that goes on, first: a work followed by the one or by the other is so all along,
        // and since when it was.
        auto kept =
            download ? set(library::Flag::AutoDownload, true) : set(library::Flag::Notify, notify);
        return !kept      ? kept
               : download ? set(library::Flag::Notify, notify)
                          : set(library::Flag::AutoDownload, false);
    });
    if (done) {
        keepUndo(QStringLiteral("Aviso de episodios nuevos cambiado"), std::move(*done));
    }
}

// The person's own record: score and note.

int AnimeView::ownScore() const {
    return record_ ? record_->score.value_or(0) : 0;
}

QString AnimeView::ownScoreText() const {
    return ownScore() > 0 ? QStringLiteral("%1 de 10").arg(ownScore())
                          : QStringLiteral("Sin puntuar");
}

QString AnimeView::note() const {
    return record_ ? record_->note : QString();
}

void AnimeView::setOwnScore(int score) {
    if (score < 0 || score > 10 || score == ownScore()) {
        return;
    }
    const bool was_in_library = inLibrary();
    auto done = change([&] {
        return services_.library.setScore(slug_, score > 0 ? std::optional(score) : std::nullopt);
    });
    announceJoined(was_in_library);
    if (done) {
        offerUndo(score > 0 ? QStringLiteral("Puntuación guardada")
                            : QStringLiteral("Puntuación quitada"),
                  std::move(*done));
    }
}

void AnimeView::setNote(const QString& note) {
    if (note.trimmed() == this->note()) {
        return;
    }
    const bool was_in_library = inLibrary();
    auto done = change([&] { return services_.library.setNote(slug_, note); });
    announceJoined(was_in_library);
    if (done) {
        offerUndo(note.trimmed().isEmpty() ? QStringLiteral("Nota quitada")
                                           : QStringLiteral("Nota guardada"),
                  std::move(*done));
    }
}

// --- What to watch next, "Ver más tarde", audio and link ---

QList<library::StoryWork> AnimeView::sequelsOf(const QString& slug) const {
    const auto& repository = services_.library.repository();
    auto works = repository.sequelsOf(slug).value_or(QList<library::StoryWork>());
    if (slug != slug_ || !detail_) {
        return works;
    }
    // As the API relates them now: the library keeps the relations only of what it follows.
    QList<api::AnimeSummary> related;
    for (const auto& relation : detail_->relations) {
        if (relation.kind == api::RelationKind::Sequel) {
            related.append(relation.anime);
        }
    }
    for (const auto& relation : detail_->incomingRelations) {
        if (relation.kind == api::RelationKind::Prequel) {
            related.append(relation.anime);
        }
    }
    for (const auto& anime : std::as_const(related)) {
        if (anime.slug.isEmpty() || anime.slug == slug_ ||
            std::ranges::contains(works, anime.slug, &library::StoryWork::slug)) {
            continue;
        }
        const auto stored = repository.storyWorks({anime.slug});
        if (stored && !stored->isEmpty()) {
            works.append(stored->first());
        } else {
            const auto record = library::snapshotOf(anime);
            works.append({.slug = record.slug,
                          .title = record.title,
                          .posterUrl = record.posterUrl,
                          .backdropUrl = record.backdropUrl,
                          .status = record.status,
                          .startYear = record.startYear});
        }
    }
    return works;
}

void AnimeView::readNextSeason() {
    // Paused, it waits for a season of its own, but one that is another anime can be here already.
    const auto status = source().status;
    const bool on_air = status == api::AnimeStatus::Airing || status == api::AnimeStatus::Upcoming;
    next_season_ =
        seen() && !on_air
            ? library::nextSeason(slug_, record_ && record_->archived,
                                  [this](const QString& slug) { return sequelsOf(slug); })
            : std::nullopt;
}

QVariantMap AnimeView::nextSeason() const {
    if (!next_season_) {
        return {};
    }
    const auto& work = next_season_->work;
    QVariantMap next{{QStringLiteral("slug"), work.slug},
                     {QStringLiteral("title"), work.title},
                     {QStringLiteral("posterUrl"), work.posterUrl},
                     {QStringLiteral("state"), next_season_->available
                                                   ? QStringLiteral("available")
                                                   : QStringLiteral("upcoming")},
                     {QStringLiteral("text"), QString()},
                     {QStringLiteral("when"), QString()}};
    if (next_season_->available) {
        next.insert(QStringLiteral("text"), QStringLiteral("Seguir con ") + work.title);
        return next;
    }
    // The day it premieres if the page knows it, else its year when it is not this one.
    const auto today = QDate::currentDate();
    QDate premiere;
    if (detail_) {
        for (const auto* list : {&detail_->relations, &detail_->incomingRelations}) {
            for (const auto& relation : *list) {
                if (relation.anime.slug == work.slug && relation.anime.startDate.isValid()) {
                    premiere = relation.anime.startDate;
                }
            }
        }
    }
    auto when = display::status(api::AnimeStatus::Upcoming);
    if (premiere >= today) {
        when += QStringLiteral(" · ") + display::date(premiere.startOfDay(), today);
    } else if (work.startYear.value_or(0) > today.year()) {
        when += QStringLiteral(" · ") + QString::number(*work.startYear);
    }
    next.insert(QStringLiteral("when"), when);
    return next;
}

bool AnimeView::canRewatch() const {
    return summary_.primary == PrimaryAction::NextSeason &&
           !(rewatchDownloads() && episodes_.task(firstNumber())
                                       .transform([](const auto& task) { return !task.held; })
                                       .value_or(false));
}

bool AnimeView::rewatchDownloads() const {
    const auto& episodes = episodes_.episodes();
    return !episodes.isEmpty() && !episodes_.hasFile(episodes.first());
}

QString AnimeView::rewatchText() const {
    return rewatchDownloads() ? downloadText(firstNumber()) : QStringLiteral("Volver a ver");
}

void AnimeView::rewatch() {
    if (episodes_.episodes().isEmpty()) {
        return;
    }
    if (rewatchDownloads()) {
        download(firstNumber());
    } else {
        play(firstNumber());
    }
}

bool AnimeView::watchLater() const {
    return record_ && record_->watchLater;
}

void AnimeView::setWatchLater(bool value) {
    if (value == watchLater()) {
        return;
    }
    const auto snapshot = this->snapshot();
    if (snapshot.slug.isEmpty()) {
        return;
    }
    const bool was_in_library = inLibrary();
    auto done = change([&] {
        return value ? services_.library.saveForLater(snapshot) : services_.library.follow(slug_);
    });
    const auto text = value ? QStringLiteral("Añadido a Ver más tarde")
                            : QStringLiteral("Quitado de Ver más tarde");
    announceJoined(was_in_library, text);
    if (done) {
        offerUndo(text, std::move(*done));
    }
}

AnimeView::Audio AnimeView::audio() const {
    if (!record_ || !record_->audio) {
        return Audio::FromSettings;
    }
    return *record_->audio == api::Audio::Dub ? Audio::Dubbed : Audio::Subtitled;
}

QStringList AnimeView::audioChoices() const {
    const auto subtitled = QStringLiteral("Subtitulado");
    const auto dubbed = QStringLiteral("Doblado");
    return {QStringLiteral("Según Ajustes · ") + (services_.settings.dubbed() ? dubbed : subtitled),
            subtitled, dubbed};
}

void AnimeView::setAudio(Audio audio) {
    if (audio == this->audio()) {
        return;
    }
    if (report(services_.library.setAudio(slug_, audio == Audio::FromSettings ? std::nullopt
                                                 : audio == Audio::Dubbed
                                                     ? std::optional(api::Audio::Dub)
                                                     : std::optional(api::Audio::Sub)))) {
        emit doneForGood();
    }
}

QString AnimeView::shareUrl() const {
    return slug_.isEmpty() ? QString() : display::webPage(slug_);
}

// --- The next episodes on disk ---

int AnimeView::keepAhead() const {
    return services_.keepAhead ? services_.keepAhead->rule(slug_).episodes : 0;
}

QString AnimeView::keepAheadLabel() {
    return QStringLiteral("Descargar los próximos episodios");
}

QStringList AnimeView::keepAheadTexts() {
    QStringList texts{QStringLiteral("No"), QStringLiteral("1 episodio")};
    for (int episodes = 2; episodes <= downloads::KeepAhead::kMostEpisodes; ++episodes) {
        texts.append(QStringLiteral("%1 episodios").arg(display::count(episodes)));
    }
    return texts;
}

bool AnimeView::binWatched() const {
    return services_.keepAhead && services_.keepAhead->rule(slug_).binWatched;
}

QString AnimeView::binWatchedLabel() {
    return QStringLiteral("Mover los vistos a la Papelera automáticamente");
}

QString AnimeView::binWatchedDetail() {
    return QStringLiteral("El último visto se queda.");
}

void AnimeView::setKeepAhead(int episodes) {
    if (!services_.keepAhead || slug_.isEmpty()) {
        return;
    }
    if (episodes > 0) {
        report(join());
    }
    auto rule = services_.keepAhead->rule(slug_);
    rule.episodes = episodes;
    if (report(services_.keepAhead->setRule(slug_, rule))) {
        emit doneForGood();
    }
}

void AnimeView::setBinWatched(bool value) {
    if (!services_.keepAhead) {
        return;
    }
    auto rule = services_.keepAhead->rule(slug_);
    rule.binWatched = value;
    if (report(services_.keepAhead->setRule(slug_, rule))) {
        emit doneForGood();
    }
}

} // namespace animehub::app
