#include "downloads_selection.h"

#include "display.h"

#include <algorithm>
#include <ranges>
#include <utility>

namespace animehub::app {

DownloadsSelection::DownloadsSelection(QObject* parent) : QObject(parent) {}

void DownloadsSelection::setDownloads(DownloadsView* downloads) {
    downloads_ = downloads;
    for (auto* part :
         {downloads->current(), downloads->active(), downloads->queue(), downloads->completed()}) {
        follow(part);
    }
}

void DownloadsSelection::setLater(LaterView* later) {
    later_ = later;
    follow(later->series());
}

void DownloadsSelection::follow(DownloadSeriesModel* part) {
    connect(part, &DownloadSeriesModel::countChanged, this, &DownloadsSelection::refreshLater);
    connect(part, &DownloadSeriesModel::rowsMoved, this, &DownloadsSelection::refreshLater);
    connect(part, &DownloadSeriesModel::dataChanged, this, &DownloadsSelection::refreshLater);
}

QList<DownloadSeriesModel*> DownloadsSelection::partsOf(Section section) const {
    switch (section) {
    case Section::None:
        break;
    case Section::Line:
        return {downloads_->current(), downloads_->active(), downloads_->queue()};
    case Section::Later:
        return {later_->series()};
    case Section::Completed:
        return {downloads_->completed()};
    }
    return {};
}

DownloadsSelection::Rows
DownloadsSelection::onView(const QList<DownloadSeriesModel*>& parts) const {
    Rows rows;
    for (const auto* part : parts) {
        if (!folded_.contains(part)) {
            std::ranges::transform(part->rows(), std::back_inserter(rows),
                                   [](const DownloadSeriesRow& row) { return &row; });
        }
    }
    return rows;
}

DownloadsSelection::Rows DownloadsSelection::onView(Section section) const {
    return onView(partsOf(section));
}

DownloadsSelection::Rows DownloadsSelection::chosenRows() const {
    auto rows = onView(section_);
    rows.removeIf([this](const DownloadSeriesRow* row) { return !chosen_.contains(row->slug); });
    return rows;
}

QStringList DownloadsSelection::slugs(bool DownloadSeriesRow::* says) const {
    QStringList slugs;
    for (const auto* row : chosenRows()) {
        if (says == nullptr || row->*says) {
            slugs.append(row->slug);
        }
    }
    return slugs;
}

DownloadSeriesModel* DownloadsSelection::here() const {
    const auto parts = partsOf(section_);
    const auto last = std::ranges::find_if(
        parts, [this](const DownloadSeriesModel* part) { return part->row(from_) != nullptr; });
    if (last != parts.end()) {
        return *last;
    }
    const auto some = std::ranges::find_if(parts, [this](const DownloadSeriesModel* part) {
        return std::ranges::any_of(part->rows(),
                                   [this](const auto& row) { return chosen_.contains(row.slug); });
    });
    return some == parts.end() ? nullptr : *some;
}

DownloadsSelection::Rows DownloadsSelection::allWith(DownloadSeriesModel* part) const {
    auto rows = onView({part});
    if (part == downloads_->current()) {
        const auto others = onView({downloads_->active()});
        rows += others.isEmpty() ? onView({downloads_->queue()}) : others;
    }
    return rows;
}

bool DownloadsSelection::holds(Section section, const QString& slug) const {
    return section == section_ && chosen_.contains(slug);
}

void DownloadsSelection::choose(Section section, const QString& slug, bool extend) {
    const auto rows = onView(section);
    const auto place = [&rows](const QString& slug) {
        return std::ranges::find(rows, slug, &DownloadSeriesRow::slug) - rows.begin();
    };
    const auto at = place(slug);
    if (at == rows.size()) {
        return;
    }
    auto next = section == section_ ? chosen_ : QSet<QString>();
    const auto from = extend && !next.isEmpty() ? place(from_) : rows.size();
    if (from < rows.size()) {
        for (auto index = std::min(from, at); index <= std::max(from, at); ++index) {
            next.insert(rows[index]->slug);
        }
    } else {
        if (!next.remove(slug)) {
            next.insert(slug);
        }
        from_ = slug;
    }
    set(section, std::move(next));
}

void DownloadsSelection::chooseAll(DownloadSeriesModel* part) {
    if (part == nullptr) {
        part = here();
    }
    const auto rows = part ? allWith(part) : Rows();
    if (rows.isEmpty()) {
        return;
    }
    const auto section = part == later_->series()          ? Section::Later
                         : part == downloads_->completed() ? Section::Completed
                                                           : Section::Line;
    auto all = section == section_ ? chosen_ : QSet<QString>();
    for (const auto* row : rows) {
        all.insert(row->slug);
    }
    if (part->row(from_) == nullptr) {
        from_ = rows.first()->slug;
    }
    set(section, std::move(all));
}

void DownloadsSelection::clear() {
    set(section_, {});
}

QList<QUrl> DownloadsSelection::files() const {
    QList<QUrl> files;
    for (const auto& slug : slugs()) {
        files += downloads_->files(slug);
    }
    return files;
}

void DownloadsSelection::fold(DownloadSeriesModel* part, bool folded) {
    if (folded ? folded_.contains(part) : !folded_.remove(part)) {
        return;
    }
    if (folded) {
        folded_.insert(part);
    }
    refresh();
}

void DownloadsSelection::set(Section section, QSet<QString> chosen) {
    if (section == section_ && chosen == chosen_) {
        readFacts(); // what goes with the last one may be other
        return;
    }
    section_ = section;
    chosen_ = std::move(chosen);
    readFacts();
    emit chosenChanged();
}

// A series goes from one part of the line to another in two steps: it is looked for after both.
void DownloadsSelection::refreshLater() {
    if (!chosen_.isEmpty() && !std::exchange(refreshing_, true)) {
        QMetaObject::invokeMethod(this, &DownloadsSelection::refresh, Qt::QueuedConnection);
    }
}

void DownloadsSelection::refresh() {
    refreshing_ = false;
    const auto left = slugs();
    if (left.size() < chosen_.size()) {
        set(section_, {left.cbegin(), left.cend()});
    } else {
        readFacts();
    }
}

void DownloadsSelection::readFacts() {
    if (chosen_.isEmpty()) {
        return;
    }
    const auto rows = chosenRows();
    const auto slugs = this->slugs();
    const auto any = [&rows](auto what) { return std::ranges::any_of(rows, what); };
    auto* part = here();
    Facts facts{.text = display::animes(count()),
                .everything =
                    part != nullptr && std::ranges::all_of(allWith(part), [this](const auto* row) {
                        return chosen_.contains(row->slug);
                    })};
    const auto taken = removal();
    switch (section_) {
    case Section::None:
        break;
    case Section::Line: {
        using Move = DownloadsView::Move;
        facts.canPause = any(&DownloadSeriesRow::canPause);
        facts.canRetryNow = any(&DownloadSeriesRow::canRetryNow);
        facts.canForce = any(&DownloadSeriesRow::hasForceable);
        facts.canMoveFirst = downloads_->canMove(slugs, Move::First);
        facts.canMoveLast = downloads_->canMove(slugs, Move::Last);
        facts.canMoveToLater = any(&DownloadSeriesRow::canMoveToLater);
        int failed = 0;
        for (const auto* row : rows) {
            failed += row->canRetry ? row->failed : 0;
        }
        const auto retry =
            failed == 1 ? QStringLiteral("Reintentar") : QStringLiteral("Reintentar fallidos");
        if (any(&DownloadSeriesRow::canResume)) {
            facts.main = Main::Resume;
            facts.mainText = QStringLiteral("Reanudar");
            facts.retryText = failed > 0 ? retry : QString();
        } else if (failed > 0) {
            facts.main = Main::Retry;
            facts.mainText = retry;
        }
        facts.removeText = QStringLiteral("Cancelar ") +
                           display::episodes(static_cast<int>(taken.unfinished.size())) +
                           (taken.asks() ? QStringLiteral("…") : QString());
        break;
    }
    case Section::Later: {
        // As each of them, which has no other when no server has any of its episodes.
        int ready = 0;
        for (const auto* row : rows) {
            ready += static_cast<int>(
                std::ranges::count_if(row->episodes, &DownloadEpisodeRow::canForce));
        }
        facts.main = ready > 0 ? Main::Start : Main::LookAgain;
        facts.mainText =
            ready > 0 ? QStringLiteral("Descargar (%1)").arg(ready) : QStringLiteral("Reintentar");
        facts.removeText = QStringLiteral("Quitar de Más tarde");
        break;
    }
    case Section::Completed:
        facts.removeText =
            taken.asks() ? QStringLiteral("Quitar…") : QStringLiteral("Quitar de la lista");
        break;
    }
    if (std::exchange(facts_, facts) != facts) {
        emit factsChanged();
    }
}

void DownloadsSelection::act() {
    switch (facts_.main) {
    case Main::Nothing:
        break;
    case Main::Resume:
        downloads_->resumeSeries(slugs(&DownloadSeriesRow::canResume));
        break;
    case Main::Retry:
        retry();
        break;
    case Main::Start:
        later_->start(slugs());
        break;
    case Main::LookAgain:
        later_->lookAgain(slugs());
        break;
    }
}

// Of the series whose own menu offers it, here and in what follows: the queue in pause already
// holds the others, and what waits in one with nothing failed goes on waiting.
void DownloadsSelection::pause() {
    downloads_->pauseSeries(slugs(&DownloadSeriesRow::canPause));
}

void DownloadsSelection::retry() {
    downloads_->retryFailed(slugs(&DownloadSeriesRow::canRetry));
}

void DownloadsSelection::retryNow() {
    downloads_->retryWaiting(slugs(&DownloadSeriesRow::canRetryNow));
}

void DownloadsSelection::force() {
    downloads_->forceSeries(slugs(&DownloadSeriesRow::hasForceable));
}

void DownloadsSelection::moveFirst() {
    downloads_->move(slugs(), DownloadsView::Move::First);
}

void DownloadsSelection::moveLast() {
    downloads_->move(slugs(), DownloadsView::Move::Last);
}

void DownloadsSelection::moveToLater() {
    downloads_->moveToLater(slugs());
}

DownloadsSelection::Removal DownloadsSelection::removal() const {
    Removal removal{.section = section_};
    const auto rows = chosenRows();
    for (const auto* row : rows) {
        removal.files += row->filesOnDisk;
        removal.fileBytes += row->diskBytes;
        for (const auto& episode : row->episodes) {
            if (episode.stateGroup == u"completed") {
                removal.finished.append({row->slug, episode.id});
                continue;
            }
            removal.unfinished.append({row->slug, episode.id});
            removal.running += episode.stateGroup == u"running" ? 1 : 0;
            if (episode.partialBytes > 0) {
                removal.lostBytes += episode.partialBytes;
                if (removal.lost++ == 0) {
                    removal.lostName =
                        QStringLiteral("episodio ") + episode.episode +
                        (rows.size() > 1 ? QStringLiteral(" de ") + row->title : QString());
                }
            }
        }
    }
    removal.title = rows.size() == 1 ? rows.first()->title : display::animes(count());
    return removal;
}

void DownloadsSelection::remove() {
    if (chosen_.isEmpty()) {
        return;
    }
    if (section_ == Section::Later) {
        later_->remove(slugs());
        return;
    }
    asked_ = removal();
    if (!asked_.asks()) {
        confirmRemoval();
        return;
    }
    if (section_ == Section::Line) {
        const auto what = QStringLiteral("Cancelar ") +
                          display::episodes(static_cast<int>(asked_.unfinished.size()));
        auto detail = display::lostWithCancel(asked_.lostBytes, asked_.lost, asked_.lostName,
                                              static_cast<int>(asked_.finished.size()));
        // Of several, the ones that download may be out of sight.
        if (count() > 1 && asked_.running > 0) {
            detail += QLatin1Char(' ') + display::episodes(asked_.running) +
                      (asked_.running == 1 ? QStringLiteral(" se está descargando ahora.")
                                           : QStringLiteral(" se están descargando ahora."));
        }
        emit removalAsked(QStringLiteral("¿") + what + QStringLiteral(" de ") + asked_.title +
                              QLatin1Char('?'),
                          detail, what);
    } else {
        emit removalAsked(QStringLiteral("¿Quitar ") + asked_.title +
                              QStringLiteral(" de Descargas?"),
                          display::episodes(asked_.files) + QStringLiteral(" · ") +
                              display::bytes(asked_.fileBytes) + QStringLiteral(" en disco."),
                          {});
    }
}

void DownloadsSelection::confirmRemoval(bool bin) {
    const auto asked = std::exchange(asked_, {});
    // A series that left its section meanwhile, though it came back, is not what was asked about.
    const auto still = [this, &asked](const QList<Removal::Episode>& episodes) {
        QList<qint64> ids;
        for (const auto& [slug, id] : episodes) {
            if (holds(asked.section, slug)) {
                ids.append(id);
            }
        }
        return ids;
    };
    if (asked.section == Section::Line) {
        downloads_->cancelEpisodes(still(asked.unfinished));
    } else if (asked.section == Section::Completed) {
        if (bin) {
            downloads_->trashEpisodes(still(asked.finished));
        } else {
            downloads_->forgetEpisodes(still(asked.finished));
        }
    }
}

} // namespace animehub::app
