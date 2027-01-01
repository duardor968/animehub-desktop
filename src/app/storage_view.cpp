#include "storage_view.h"

#include "display.h"
#include "row_reconcile.h"
#include "util/file_names.h"
#include "util/in_pool.h"
#include "util/title_order.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QPointer>
#include <QStorageInfo>

#include <algorithm>
#include <utility>

namespace animehub::app {
namespace {

using library::EpisodeKey;
using library::FileState;
using library::Kept;

StorageView::Disk systemDisk(const QString& directory) {
    // The folder may not exist yet: the disk is that of the first one above it that does.
    QFileInfo info(directory);
    while (!info.exists() && info.absolutePath() != info.absoluteFilePath()) {
        info.setFile(info.absolutePath());
    }
    const QStorageInfo storage(info.absoluteFilePath());
    return storage.isValid() ? StorageView::Disk{.free = storage.bytesAvailable(),
                                                 .total = storage.bytesTotal(),
                                                 .root = storage.rootPath()}
                             : StorageView::Disk{};
}

QString episodes(int count) {
    return display::episodes(count);
}

// Why a file with something watched stays where it is.
std::optional<Kept> staysBecause(const library::StoredFile& file,
                                 const library::CleanupRules& rules) {
    const auto reason = library::keptBecause(file, rules);
    // Watched in part, it stays for the part that is not: it holds several.
    return reason == Kept::Unwatched ? Kept::Shared : reason;
}

bool anyWatched(const library::StoredFile& file) {
    return std::ranges::any_of(file.episodes, &library::StoredFile::Episode::watched);
}

QString staying(const std::map<Kept, int>& kept) {
    const auto text = display::keptText(kept);
    return text.isEmpty() ? QString()
                          : QStringLiteral("Se quedan en disco: ") + text + QLatin1Char('.');
}

QString inBin(int count, qint64 bytes) {
    return episodes(count) + QStringLiteral(" en la Papelera · ") + display::bytes(bytes);
}

} // namespace

StorageView::StorageView(library::LibraryService& library, const LibraryModel& model,
                         downloads::DownloadManager& downloads, std::function<QString()> directory,
                         QObject* parent, ReadDisk read_disk)
    : QAbstractListModel(parent), library_(library), model_(model), downloads_(downloads),
      directory_(std::move(directory)),
      read_disk_(read_disk ? std::move(read_disk) : ReadDisk(systemDisk)), cleaner_(library) {
    refresh_timer_.setSingleShot(true);
    refresh_timer_.setInterval(100);
    connect(&refresh_timer_, &QTimer::timeout, this, &StorageView::refresh);
    const auto soon = [this] {
        if (active_) {
            refresh_timer_.start();
        }
    };
    // After the model: it has the titles.
    connect(&model_, &LibraryModel::entriesChanged, this, soon);
    connect(&library_, &library::LibraryService::absencesChanged, this, soon);
    connect(&downloads_, &downloads::DownloadManager::taskAdded, this, soon);
    connect(&downloads_, &downloads::DownloadManager::taskRemoved, this, soon);
    connect(&downloads_, &downloads::DownloadManager::taskChanged, this, [this, soon](qint64 id) {
        // Out of the queue or into it.
        if (const auto task = downloads_.task(id);
            task && (!task->inQueue() || task->state == downloads::TaskState::Queued)) {
            soon();
        }
    });
    connect(&cleaner_, &library::StorageCleaner::progress, this, [this](int done, int total) {
        done_ = done;
        moving_ = total;
        emit busyChanged();
    });
    connect(&cleaner_, &library::StorageCleaner::cleaned, this, &StorageView::finished);
    connect(&cleaner_, &library::StorageCleaner::restored, this, &StorageView::restored);
}

void StorageView::setActive(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    emit activeChanged();
    if (active_) {
        refresh();
    } else {
        refresh_timer_.stop();
        selectAll(false);
        dismiss();
    }
}

library::CleanupRules StorageView::rules() const {
    return {.downloadDirectory = directory_(),
            .queued = [&downloads = downloads_](const QString& slug, double number) {
                const auto task = downloads.activeTaskFor(slug, number);
                return task && task->inQueue();
            }};
}

void StorageView::refresh() {
    auto files = library_.repository().storedFiles();
    if (!files) {
        emit message(display::storageError(files.error().message), true);
        return;
    }
    stored_ = std::move(*files);
    // What went to the bin since that reading may come back: it is not missing then.
    QSet<QString> absent;
    for (const auto& file : std::as_const(stored_)) {
        if (absent_.contains(file.path)) {
            absent.insert(file.path);
        }
    }
    absent_ = std::move(absent);
    files_.clear();
    away_bytes_ = 0;
    QSet<EpisodeKey> away;
    for (const auto& file : std::as_const(stored_)) {
        if (const auto state = library_.absence(file.path); library::isAway(state)) {
            away_bytes_ += file.size;
            for (const auto& episode : file.episodes) {
                away.insert({episode.slug, episode.number});
            }
        } else if (state != FileState::Lost && !absent_.contains(file.path)) {
            files_.append(file);
        }
    }
    away_ = static_cast<int>(away.size());
    const auto rules = this->rules();
    QHash<QString, Row> works;
    total_ = 0;
    episodes_ = 0;
    recoverable_ = 0;
    recoverable_count_ = 0;
    library::KeptCount kept;
    // One with two copies is one, and takes what both do.
    QSet<EpisodeKey> counted;
    QSet<EpisodeKey> going;
    for (const auto& file : std::as_const(files_)) {
        total_ += file.size;
        const bool goes = !library::keptBecause(file, rules);
        if (goes) {
            // It holds one episode and no more.
            const auto& episode = file.episodes.first();
            auto& row = works[episode.slug];
            recoverable_ += file.size;
            row.recoverable += file.size;
            if (const EpisodeKey key{episode.slug, episode.number}; !going.contains(key)) {
                going.insert(key);
                ++recoverable_count_;
                ++row.recoverableCount;
            }
        } else if (anyWatched(file)) {
            kept.add(*staysBecause(file, rules), file);
        }
        QSet<QString> sized;
        for (const auto& episode : file.episodes) {
            auto& row = works[episode.slug];
            if (const EpisodeKey key{episode.slug, episode.number}; !counted.contains(key)) {
                counted.insert(key);
                ++episodes_;
                ++row.episodes;
                row.watched += episode.watched ? 1 : 0;
            }
            if (!sized.contains(episode.slug)) { // a file of several of its episodes, once
                sized.insert(episode.slug);
                row.bytes += file.size;
            }
        }
    }
    kept_ = kept.byReason();
    qint64 largest = 0;
    for (const auto& row : std::as_const(works)) {
        largest = std::max(largest, row.bytes);
    }
    QHash<QString, const library::LibraryEntry*> entries;
    for (const auto& entry : model_.entries()) {
        entries.insert(entry.slug, &entry);
    }
    selected_.removeIf(
        [&works](const QString& slug) { return works.value(slug).recoverableCount == 0; });
    QList<Row> rows;
    rows.reserve(works.size());
    for (auto it = works.begin(); it != works.end(); ++it) {
        auto row = it.value();
        row.slug = it.key();
        if (const auto* entry = entries.value(row.slug)) {
            row.title = entry->title;
            row.posterUrl = entry->posterUrl;
            row.lastWatched = entry->lastActivityAt;
        } else if (const auto anime = library_.repository().anime(row.slug); anime && *anime) {
            row.title = (*anime)->title; // files of one no longer in the library
            row.posterUrl = (*anime)->posterUrl;
        }
        row.selected = selected_.contains(row.slug);
        if (largest > 0) {
            row.share = static_cast<double>(row.bytes) / static_cast<double>(largest);
            row.recoverableShare =
                static_cast<double>(row.recoverable) / static_cast<double>(largest);
        }
        rows.append(row);
    }
    show(std::move(rows));
    loaded_ = true;
    emit changed();
    readDisk();
}

void StorageView::readDisk() {
    const auto directory = directory_();
    // The folder may be another one before this one's disk answers.
    const auto reading = ++reading_;
    // Also with another disk in its place, or the empty folder of a mount point.
    downloads_.disks().ask(directory,
                           [receiver = QPointer(this), directory, reading](FileState state) {
                               if (receiver && receiver->reading_ == reading) {
                                   receiver->readFiles(directory, state);
                               }
                           });
}

void StorageView::readFiles(const QString& directory, FileState state) {
    util::pool().start([receiver = QPointer(this), read = read_disk_, directory, state,
                        reading = reading_, ask = library_.asker(), files = stored_] {
        const auto in_folder = [&directory](const library::StoredFile& file) {
            return util::isInside(file.path, directory);
        };
        // With files in it, the folder is there as long as its disk is.
        const bool gone = library::isAway(state) ||
                          (!QFileInfo::exists(directory) && std::ranges::any_of(files, in_folder));
        const auto disk = gone ? Disk{} : read(directory);
        qint64 own = 0;
        qint64 elsewhere = 0;
        QSet<QString> absent;
        bool away = false;
        QHash<QString, bool> here; // by folder: whether it is on that disk
        bool another = state == FileState::Replaced;
        for (const auto& file : files) {
            if (const auto where = ask(file.path); !library::isThere(where)) {
                // One without a name takes downloads, and what it holds says it is another one.
                another = another || (state == FileState::Unknown && where == FileState::Replaced &&
                                      in_folder(file));
                // Those of a folder that is gone come back with it.
                if (library::isAway(where)) {
                    away = true;
                } else if (!(gone && in_folder(file))) {
                    absent.insert(file.path);
                }
                continue;
            }
            const auto folder = QFileInfo(file.path).absolutePath();
            auto known = here.constFind(folder);
            if (known == here.cend()) {
                known = here.insert(folder,
                                    disk.root.isEmpty() ||
                                        read(folder).root.compare(disk.root, util::kPathCase) == 0);
            }
            (*known ? own : elsewhere) += file.size;
        }
        auto* app = QCoreApplication::instance();
        if (!app) {
            return;
        }
        QMetaObject::invokeMethod(
            app,
            [receiver, reading, disk = another ? Disk{} : disk,
             state = another ? FileState::Replaced : state, own, elsewhere,
             absent = std::move(absent), away] {
                if (receiver && receiver->reading_ == reading) {
                    if (away) {
                        receiver->library_.verifyFilesAsync(); // it may be the first to miss them
                    }
                    receiver->disk_ = disk;
                    receiver->disk_state_ = state;
                    receiver->own_ = own;
                    receiver->elsewhere_ = elsewhere;
                    const bool other = std::exchange(receiver->absent_, absent) != absent;
                    if (receiver->active_ && other) {
                        receiver->refresh();
                    } else if (receiver->active_) {
                        emit receiver->changed(); // else, with the reading on its return
                    }
                    emit receiver->freeTextChanged();
                }
            },
            Qt::QueuedConnection);
    });
}

void StorageView::useDisk() {
    const auto directory = directory_();
    library_.ask({.who = this,
                  .what = QStringLiteral("disk"),
                  .paths = {.folders = {directory}},
                  .act =
                      [this, directory] {
                          // The one that was offered may have gone meanwhile.
                          if (!downloads_.useDisk(directory)) {
                              emit message(display::absence(FileState::Away), true);
                          }
                          readDisk();
                      },
                  .asked = true});
}

void StorageView::show(QList<Row> rows) {
    std::ranges::sort(rows, [this](const Row& a, const Row& b) {
        switch (sort_) {
        case Sort::Size:
            break;
        case Sort::Recoverable:
            if (a.recoverable != b.recoverable) {
                return a.recoverable > b.recoverable;
            }
            break;
        case Sort::LastWatched:
            // The longest unseen first: what is least missed.
            if (a.lastWatched != b.lastWatched) {
                return a.lastWatched < b.lastWatched;
            }
            break;
        case Sort::Title:
            if (const int order = util::compareTitles(a.title, b.title); order != 0) {
                return order < 0;
            }
            return a.slug < b.slug;
        }
        return a.bytes != b.bytes ? a.bytes > b.bytes : a.slug < b.slug;
    });
    RowReconcile::apply(
        *this, rows_, rows, [](const Row& row) { return row.slug; },
        [](const Row& a, const Row& b) {
            QList<int> roles;
            if (a.title != b.title) {
                roles.append({TitleRole, Qt::DisplayRole});
            }
            if (a.posterUrl != b.posterUrl) {
                roles.append(PosterRole);
            }
            if (a.bytes != b.bytes) {
                roles.append(SizeTextRole);
            }
            if (a.share != b.share) {
                roles.append(ShareRole);
            }
            if (a.episodes != b.episodes || a.watched != b.watched) {
                roles.append(EpisodesTextRole);
            }
            if (a.recoverableShare != b.recoverableShare) {
                roles.append(RecoverableShareRole);
            }
            if (a.recoverable != b.recoverable || a.recoverableCount != b.recoverableCount) {
                roles.append({RecoverableTextRole, RecoverableCountRole});
            }
            if (a.selected != b.selected) {
                roles.append(SelectedRole);
            }
            return roles;
        });
}

void StorageView::setSort(Sort sort) {
    if (sort_ == sort) {
        return;
    }
    sort_ = sort;
    emit sortChanged();
    show(rows_);
}

void StorageView::repaintSelection() {
    auto rows = rows_;
    for (auto& row : rows) {
        row.selected = selected_.contains(row.slug);
    }
    show(std::move(rows));
    emit changed();
}

void StorageView::select(const QString& slug, bool selected) {
    const auto row = std::ranges::find(rows_, slug, &Row::slug);
    if (selected == selected_.contains(slug) || row == rows_.end() ||
        (selected && row->recoverableCount == 0)) {
        return;
    }
    if (selected) {
        selected_.insert(slug);
    } else {
        selected_.remove(slug);
    }
    repaintSelection();
}

void StorageView::selectAll(bool selected) {
    selected_.clear();
    if (selected) {
        for (const auto& row : std::as_const(rows_)) {
            if (row.recoverableCount > 0) {
                selected_.insert(row.slug);
            }
        }
    }
    repaintSelection();
}

void StorageView::clean(const QStringList& slugs) {
    prepare([&slugs](const QString& slug) { return slugs.contains(slug); });
}

void StorageView::cleanSelected() {
    prepare([this](const QString& slug) { return selected_.contains(slug); });
}

void StorageView::cleanAll() {
    prepare([](const QString&) { return true; });
}

void StorageView::prepare(const std::function<bool(const QString& slug)>& chosen) {
    if (busy()) {
        return;
    }
    refresh_timer_.stop();
    refresh(); // by the library and the queue as they are now
    const auto rules = this->rules();
    struct Item {
        int count = 0;
        qint64 bytes = 0;
    };
    QHash<QString, Item> items;
    library::KeptCount kept_count;
    QSet<EpisodeKey> asked;
    pending_paths_.clear();
    int count = 0;
    qint64 bytes = 0;
    for (const auto& file : std::as_const(files_)) {
        if (!anyWatched(file) ||
            !std::ranges::any_of(file.episodes, chosen, &library::StoredFile::Episode::slug)) {
            continue;
        }
        if (const auto reason = staysBecause(file, rules)) {
            kept_count.add(*reason, file);
            continue;
        }
        pending_paths_.append(file.path);
        const auto& episode = file.episodes.first();
        auto& item = items[episode.slug];
        item.bytes += file.size;
        bytes += file.size;
        if (const EpisodeKey key{episode.slug, episode.number}; !asked.contains(key)) {
            asked.insert(key);
            ++item.count;
            ++count;
        }
    }
    const auto& kept = kept_count.byReason();
    if (count == 0) {
        const auto stays = display::keptText(kept);
        pending_.clear();
        emit pendingChanged();
        emit message(stays.isEmpty() ? QStringLiteral("No hay episodios vistos en disco.")
                                     : QStringLiteral("Los episodios vistos se quedan en disco: ") +
                                           stays + QLatin1Char('.'),
                     false);
        return;
    }
    QVariantList list;
    QString only;
    for (const auto& row : std::as_const(rows_)) { // as the page sorts them
        if (const auto it = items.constFind(row.slug); it != items.cend()) {
            only = row.title;
            list.append(
                QVariantMap{{QStringLiteral("title"), row.title},
                            {QStringLiteral("poster"), row.posterUrl},
                            {QStringLiteral("detail"), episodes(it->count) + QStringLiteral(" · ") +
                                                           display::bytes(it->bytes)}});
        }
    }
    const auto what = count == 1
                          ? QStringLiteral("el episodio visto")
                          : QStringLiteral("los %1 episodios vistos").arg(display::count(count));
    const auto whose =
        items.size() == 1 ? only : QStringLiteral("%1 animes").arg(display::count(items.size()));
    pending_ = {{QStringLiteral("question"),
                 QStringLiteral("¿Mover a la Papelera %1 de %2?").arg(what, whose)},
                {QStringLiteral("detail"),
                 (count == 1 ? QStringLiteral("Ocupa %1.") : QStringLiteral("Ocupan %1."))
                         .arg(display::bytes(bytes)) +
                     QStringLiteral(" El espacio se libera al vaciar la Papelera.")},
                {QStringLiteral("kept"), staying(kept)},
                {QStringLiteral("items"), list}};
    emit pendingChanged();
}

void StorageView::confirm() {
    if (pending_.isEmpty() || busy()) {
        return;
    }
    const auto paths = std::exchange(pending_paths_, {});
    pending_.clear();
    emit pendingChanged();
    done_ = 0;
    moving_ = static_cast<int>(paths.size());
    returning_ = false;
    cleaner_.clean(paths, rules());
    emit busyChanged();
}

void StorageView::dismiss() {
    pending_paths_.clear();
    if (!pending_.isEmpty()) {
        pending_.clear();
        emit pendingChanged();
    }
}

void StorageView::finished(const library::Cleanup& result) {
    restoreNext();
    emit busyChanged();
    selectAll(false);
    if (active_) {
        refresh();
    }
    const auto kept = display::keptText(result.kept);
    if (!result.error.isEmpty()) {
        emit message(QStringLiteral("No se pudo guardar el cambio: ") +
                         display::storageError(result.error),
                     true);
    }
    if (result.count == 0) {
        if (!kept.isEmpty()) {
            emit message(
                QStringLiteral("No se movió nada a la Papelera: ") + kept + QLatin1Char('.'), true);
        } else if (result.kept.contains(Kept::Missing)) {
            emit message(QStringLiteral("No se movió nada a la Papelera: los archivos no están en "
                                        "su carpeta."),
                         true);
        }
        return;
    }
    const auto summary = inBin(result.count, result.bytes);
    const auto stays = staying(result.kept);
    const auto text = summary + (stays.isEmpty() ? QString() : QStringLiteral(". ") + stays);
    keepUndo(summary, result.files);
    emit undoable(text);
}

void StorageView::keepUndo(QString text, QList<library::CleanedFile> files) {
    cleaned_.append({.text = std::move(text), .files = std::move(files)});
    emit undoChanged();
}

void StorageView::stop() {
    cleaner_.stop();
}

void StorageView::undo() {
    if (cleaned_.isEmpty() || busy()) {
        return;
    }
    const auto last = cleaned_.takeLast();
    emit undoChanged();
    QStringList paths;
    for (const auto& cleaned : last.files) {
        paths.append(cleaned.file.path);
    }
    library_.undos().bringBack(
        {.who = this, .text = last.text, .files = paths, .back = [this, last] {
             undone_.append(last.files);
             restoreNext();
             return false; // it is told once they are back
         }});
}

void StorageView::restoreNext() {
    if (undone_.isEmpty() || busy()) {
        return;
    }
    const auto files = undone_.takeFirst();
    done_ = 0;
    moving_ = static_cast<int>(files.size());
    returning_ = true;
    cleaner_.restore(files);
    emit busyChanged();
}

void StorageView::restored(int count, int missing, const QString& error,
                           const QList<library::CleanedFile>& left) {
    restoreNext();
    emit busyChanged();
    if (!left.isEmpty()) {
        qint64 bytes = 0;
        for (const auto& cleaned : left) {
            bytes += cleaned.file.size;
        }
        keepUndo(inBin(library::episodesIn(left), bytes), left);
    }
    if (active_) {
        refresh();
    }
    if (!error.isEmpty()) {
        emit message(
            QStringLiteral("No se pudo guardar el cambio: ") + display::storageError(error), true);
    } else if (missing > 0) {
        emit message(missing == 1 ? QStringLiteral("Un archivo ya no está en la Papelera.")
                                  : QStringLiteral("%1 archivos ya no están en la Papelera.")
                                        .arg(display::count(missing)),
                     true);
    } else if (count > 0) {
        emit message(count == 1
                         ? QStringLiteral("1 episodio recuperado")
                         : QStringLiteral("%1 episodios recuperados").arg(display::count(count)),
                     false);
    }
}

QString StorageView::undoText() const {
    return cleaned_.isEmpty() ? QString() : cleaned_.last().text;
}

QString StorageView::activityText() const {
    return !busy()      ? QString()
           : returning_ ? QStringLiteral("Recuperando de la Papelera…")
                        : QStringLiteral("Moviendo a la Papelera…");
}

double StorageView::progress() const {
    return busy() && moving_ > 0 ? static_cast<double>(done_) / moving_ : 0;
}

QString StorageView::busyText() const {
    return busy() ? QStringLiteral("%1 de %2").arg(display::count(done_), display::count(moving_))
                  : QString();
}

QString StorageView::totalText() const {
    return display::bytes(total_);
}

QString StorageView::episodesText() const {
    return episodes(episodes_) + QStringLiteral(" en disco");
}

QString StorageView::awayText() const {
    return away_ > 0 ? episodes(away_) + QStringLiteral(" (") + display::bytes(away_bytes_) +
                           QStringLiteral(") en un disco que no está conectado")
                     : QString();
}

QString StorageView::goneText() const {
    return library::isAway(disk_state_)
               ? display::absence(disk_state_)
               : QStringLiteral("No se encuentra la carpeta de descargas. Comprueba que su disco "
                                "está conectado.");
}

QString StorageView::recoverableText() const {
    return recoverable_count_ > 0 ? display::bytes(recoverable_) : QString();
}

QString StorageView::keptText() const {
    return staying(kept_);
}

QString StorageView::diskOwnText() const {
    return hasDisk() ? display::bytes(own_) : QString();
}

QString StorageView::diskOtherText() const {
    return hasDisk() ? display::bytes(std::max<qint64>(0, disk_->total - disk_->free - own_))
                     : QString();
}

QString StorageView::elsewhereText() const {
    return hasDisk() && elsewhere_ > 0
               ? display::bytes(elsewhere_) + QStringLiteral(" en otros discos")
               : QString();
}

QString StorageView::diskText() const {
    return hasDisk() ? QStringLiteral("%1 libres de %2")
                           .arg(display::bytes(disk_->free), display::bytes(disk_->total))
                     : QString();
}

QString StorageView::freeText() const {
    return hasDisk() ? display::bytes(disk_->free) + QStringLiteral(" libres") : QString();
}

QString StorageView::leftIn(const QString& folder) const {
    int kept = 0;
    if (const auto files = library_.repository().episodeFiles()) {
        kept = static_cast<int>(std::ranges::count_if(*files, [&folder](const auto& file) {
            return util::isInside(std::get<2>(file), folder);
        }));
    }
    // What is queued keeps the place it was given.
    const auto tasks = downloads_.tasks();
    const auto coming = std::ranges::count_if(tasks, [&folder](const downloads::Task& task) {
        return task.state != downloads::TaskState::Completed &&
               task.state != downloads::TaskState::Cancelled &&
               util::isInside(task.targetPath, folder);
    });
    if (kept + coming == 0) {
        return {};
    }
    QStringList parts;
    if (kept > 0) {
        parts.append(episodes(kept));
    }
    if (coming > 0) {
        parts.append(coming == 1
                         ? QStringLiteral("1 descarga sin terminar")
                         : QStringLiteral("%1 descargas sin terminar").arg(display::count(coming)));
    }
    return parts.join(QStringLiteral(" y ")) +
           (kept + coming == 1 ? QStringLiteral(" sigue en ") : QStringLiteral(" siguen en ")) +
           QDir::toNativeSeparators(folder);
}

double StorageView::diskShare() const {
    return hasDisk()
               ? std::clamp(static_cast<double>(own_) / static_cast<double>(disk_->total), 0.0, 1.0)
               : 0;
}

double StorageView::diskOtherShare() const {
    return hasDisk()
               ? std::clamp(
                     1.0 - static_cast<double>(disk_->free) / static_cast<double>(disk_->total) -
                         diskShare(),
                     0.0, 1.0)
               : 0;
}

int StorageView::selectableCount() const {
    return static_cast<int>(
        std::ranges::count_if(rows_, [](const Row& row) { return row.recoverableCount > 0; }));
}

QString StorageView::selectedText() const {
    qint64 bytes = 0;
    for (const auto& row : rows_) {
        bytes += row.selected ? row.recoverable : 0;
    }
    return bytes > 0 ? display::bytes(bytes) : QString();
}

int StorageView::selectedRecoverable() const {
    int count = 0;
    for (const auto& row : rows_) {
        count += row.selected ? row.recoverableCount : 0;
    }
    return count;
}

QString StorageView::episodesOf(const Row& row) const {
    const auto watched = row.watched == 1
                             ? QStringLiteral("1 visto")
                             : QStringLiteral("%1 vistos").arg(display::count(row.watched));
    return episodes(row.episodes) + (row.watched > 0 ? QStringLiteral(" · ") + watched : QString());
}

int StorageView::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant StorageView::data(const QModelIndex& index, int role) const {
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
        return row.posterUrl;
    case SizeTextRole:
        return display::bytes(row.bytes);
    case ShareRole:
        return row.share;
    case EpisodesTextRole:
        return episodesOf(row);
    case RecoverableTextRole:
        return row.recoverableCount > 0 ? display::bytes(row.recoverable) : QString();
    case RecoverableCountRole:
        return row.recoverableCount;
    case RecoverableShareRole:
        return row.recoverableShare;
    case SelectedRole:
        return row.selected;
    default:
        return {};
    }
}

QHash<int, QByteArray> StorageView::roleNames() const {
    static const QHash<int, QByteArray> kRoles{
        {SlugRole, "slug"},
        {TitleRole, "title"},
        {PosterRole, "posterUrl"},
        {SizeTextRole, "sizeText"},
        {ShareRole, "share"},
        {EpisodesTextRole, "episodesText"},
        {RecoverableTextRole, "recoverableText"},
        {RecoverableCountRole, "recoverableCount"},
        {RecoverableShareRole, "recoverableShare"},
        {SelectedRole, "selected"},
    };
    return kRoles;
}

} // namespace animehub::app
