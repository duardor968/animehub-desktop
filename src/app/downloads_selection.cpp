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

QList<const DownloadSeriesRow*> DownloadsSelection::onView(Section section) const {
    QList<const DownloadSeriesRow*> rows;
    const auto add = [&](const DownloadSeriesModel* part) {
        if (!folded_.contains(part)) {
            std::ranges::transform(part->rows(), std::back_inserter(rows),
                                   [](const DownloadSeriesRow& row) { return &row; });
        }
    };
    switch (section) {
    case Section::None:
        break;
    case Section::Line:
        add(downloads_->current());
        add(downloads_->active());
        add(downloads_->queue());
        break;
    case Section::Later:
        add(later_->series());
        break;
    case Section::Completed:
        add(downloads_->completed());
        break;
    }
    return rows;
}

QList<const DownloadSeriesRow*> DownloadsSelection::chosenRows() const {
    auto rows = onView(section_);
    rows.removeIf([this](const DownloadSeriesRow* row) { return !chosen_.contains(row->slug); });
    return rows;
}

QStringList DownloadsSelection::slugs() const {
    QStringList slugs;
    for (const auto* row : chosenRows()) {
        slugs.append(row->slug);
    }
    return slugs;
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

void DownloadsSelection::chooseAll(Section section) {
    QSet<QString> all;
    for (const auto* row : onView(section)) {
        all.insert(row->slug);
    }
    if (all.isEmpty()) {
        return;
    }
    set(section, std::move(all));
}

void DownloadsSelection::clear() {
    set(section_, {});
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
    Facts facts{.text = display::animes(count()),
                .everything = rows.size() == onView(section_).size()};
    const auto taken = removal();
    switch (section_) {
    case Section::None:
        break;
    case Section::Line: {
        using Move = DownloadsView::Move;
        facts.canPause = any(&DownloadSeriesRow::canPause);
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
        downloads_->resumeSeries(slugs());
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

void DownloadsSelection::pause() {
    downloads_->pauseSeries(slugs());
}

// Only of the series that have a failed one, as in their own menus: what waits in the others goes
// on waiting.
void DownloadsSelection::retry() {
    QStringList failed;
    for (const auto* row : chosenRows()) {
        if (row->canRetry) {
            failed.append(row->slug);
        }
    }
    downloads_->retryFailed(failed);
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
        removal.slugs.append(row->slug);
        removal.files += row->filesOnDisk;
        removal.fileBytes += row->diskBytes;
        for (const auto& episode : row->episodes) {
            if (episode.stateGroup == u"completed") {
                ++removal.whole;
                continue;
            }
            removal.unfinished.append(episode.id);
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
    asked_ = removal();
    if (asked_.slugs.isEmpty()) {
        return;
    }
    if (section_ == Section::Later) {
        later_->remove(asked_.slugs);
        return;
    }
    if (!asked_.asks()) {
        confirmRemoval();
        return;
    }
    if (section_ == Section::Line) {
        const auto what = QStringLiteral("Cancelar ") +
                          display::episodes(static_cast<int>(asked_.unfinished.size()));
        emit removalAsked(
            QStringLiteral("¿") + what + QStringLiteral(" de ") + asked_.title + QLatin1Char('?'),
            display::lostWithCancel(asked_.lostBytes, asked_.lost, asked_.lostName, asked_.whole),
            what);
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
    if (asked.section == Section::Line) {
        downloads_->cancelEpisodes(asked.unfinished);
    } else if (asked.section == Section::Completed) {
        if (bin) {
            downloads_->trashSeries(asked.slugs);
        } else {
            downloads_->forgetSeries(asked.slugs);
        }
    }
}

} // namespace animehub::app
