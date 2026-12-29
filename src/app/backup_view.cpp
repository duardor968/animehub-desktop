#include "backup_view.h"

#include "display.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QStandardPaths>

#include <algorithm>

namespace animehub::app {
namespace {

using backup::BackupError;
using backup::BackupIssue;
using backup::BackupKind;
using backup::BackupManifest;

constexpr qsizetype kMaxDetails = 1000;

QString number(qint64 value) {
    static const QLocale kSpanish(QLocale::Spanish, QLocale::Spain);
    return kSpanish.toString(value);
}

QString counted(qint64 count, const QString& one, const QString& many) {
    return number(count) + u' ' + (count == 1 ? one : many);
}

QString episodes(qint64 count) {
    return counted(count, QStringLiteral("episodio"), QStringLiteral("episodios"));
}

QString kindText(BackupKind kind) {
    switch (kind) {
    case BackupKind::Manual:
        return QStringLiteral("Manual");
    case BackupKind::Automatic:
        return QStringLiteral("Automática");
    case BackupKind::BeforeRestore:
        return QStringLiteral("Antes de restaurar");
    case BackupKind::Damaged:
        return QStringLiteral("Dañada");
    }
    return {};
}

// What it holds, or what can be expected of one in pieces.
QString heldText(const BackupManifest& copy) {
    return copy.kind == BackupKind::Damaged ? QStringLiteral("Se recupera lo que se pueda leer")
                                            : BackupView::contentText(copy);
}

// "Episodio 5", "Episodios 1-12", "Episodios 1-3, 7"
QString numbersText(QList<double> numbers) {
    std::ranges::sort(numbers);
    numbers.erase(std::ranges::unique(numbers).begin(), numbers.end());
    QStringList ranges;
    for (qsizetype first = 0; first < numbers.size();) {
        qsizetype last = first;
        while (last + 1 < numbers.size() && numbers[last + 1] == numbers[last] + 1)
            ++last;
        const auto from = display::episodeNumber(numbers[first]);
        ranges << (first == last ? from : from + u'-' + display::episodeNumber(numbers[last]));
        first = last + 1;
    }
    return (numbers.size() == 1 ? QStringLiteral("Episodio ") : QStringLiteral("Episodios ")) +
           ranges.join(QStringLiteral(", "));
}

// What could not be looked into, by its name inside `folder`: "No se pudo leer la carpeta Anime/B".
QString unreadText(const QStringList& folders, const QString& folder) {
    constexpr qsizetype kNamed = 3;
    QStringList names;
    for (const auto& path : folders.first(std::min(folders.size(), kNamed)))
        names << QDir::toNativeSeparators(QDir(folder).relativeFilePath(path));
    if (folders.size() == 1)
        return QStringLiteral("No se pudo leer la carpeta ") + names.first();
    const auto more = folders.size() - names.size();
    const auto last = more > 0 ? QStringLiteral("%1 más").arg(number(more)) : names.takeLast();
    return QStringLiteral("No se pudieron leer %1 carpetas: %2 y %3")
        .arg(number(folders.size()), names.join(QStringLiteral(", ")), last);
}

// One line per work of a list sorted by work.
QVariantList byWork(const QList<backup::FoundEpisode>& found) {
    QVariantList works;
    for (qsizetype first = 0; first < found.size() && works.size() < kMaxDetails;) {
        QList<double> numbers;
        qsizetype next = first;
        for (; next < found.size() && found[next].slug == found[first].slug; ++next)
            numbers.append(found[next].number);
        works.append(QVariantMap{{QStringLiteral("title"), found[first].title},
                                 {QStringLiteral("poster"), QUrl(found[first].posterUrl)},
                                 {QStringLiteral("detail"), numbersText(numbers)}});
        first = next;
    }
    return works;
}

} // namespace

BackupView::BackupView(backup::BackupService& service, library::LibraryService& library,
                       AppSettings& settings, QString portable_folder, QObject* parent)
    : QObject(parent), service_(service), library_(library), settings_(settings),
      portable_folder_(std::move(portable_folder)) {
    connect(&service_, &backup::BackupService::automaticFinished, this, [this](bool made) {
        if (made || !automatic_problem_.isEmpty()) {
            automatic_problem_.clear();
            refreshCopies();
        }
    });
    connect(&service_, &backup::BackupService::automaticFailed, this,
            [this](const BackupError& error) {
                qWarning("automatic backup: %s", qPrintable(error.detail));
                automatic_problem_ =
                    QStringLiteral("No se pudo hacer la copia automática. ") + describe(error);
                emit copiesChanged();
            });
}

bool BackupView::begin(Activity activity) {
    if (activity_ != Activity::None)
        return false;
    progress_ = 0;
    activity_ = activity;
    emit activityChanged();
    if (!problem_.isEmpty()) {
        problem_.clear();
        emit problemChanged();
    }
    return true;
}

void BackupView::finish(const BackupError* error) {
    activity_ = Activity::None;
    emit activityChanged();
    // What the person stopped is no problem to tell them about.
    if (error && error->issue != BackupIssue::Cancelled) {
        qWarning("backup: %s", qPrintable(error->detail));
        problem_ = describe(*error);
        emit problemChanged();
    }
}

void BackupView::advance(int progress) {
    if (activity_ == Activity::None)
        return;
    progress_ = progress;
    emit activityChanged();
}

QString BackupView::activityText() const {
    switch (activity_) {
    case Activity::None:
        return {};
    case Activity::Creating:
        return QStringLiteral("Creando la copia…");
    case Activity::Checking:
        return QStringLiteral("Comprobando la copia…");
    case Activity::Restoring:
        return QStringLiteral("Preparando la restauración…");
    case Activity::Searching:
        return progress_ == 0
                   ? QStringLiteral("Buscando episodios…")
                   : QStringLiteral("Buscando episodios… %1 vídeos").arg(number(progress_));
    case Activity::Linking:
        return progress_ == 0 || !search_
                   ? QStringLiteral("Enlazando episodios…")
                   : QStringLiteral("Enlazando episodios… %1 de %2")
                         .arg(number(progress_), number(search_->found.size()));
    case Activity::Undoing:
        return QStringLiteral("Deshaciendo…");
    }
    return {};
}

QString BackupView::momentText(const BackupManifest& copy) {
    const auto local = copy.createdAt.toLocalTime();
    return display::date(local) + QStringLiteral(", ") + display::time(local);
}

QString BackupView::contentText(const BackupManifest& copy) {
    return counted(copy.works, QStringLiteral("anime"), QStringLiteral("animes")) +
           QStringLiteral(" · ") +
           counted(copy.episodesSeen, QStringLiteral("episodio visto"),
                   QStringLiteral("episodios vistos"));
}

QString BackupView::copyText(const backup::BackupCopy& copy) {
    return QStringList{momentText(copy.manifest), kindText(copy.manifest.kind),
                       heldText(copy.manifest)}
        .join(QStringLiteral(" · "));
}

QString BackupView::rescueText(const backup::Rescue& rescue, bool copies) {
    using From = backup::Rescue::From;
    const auto aside = QStringLiteral(" El archivo dañado se guarda aparte.");
    switch (rescue.from) {
    case From::Copy:
        return QStringLiteral("La copia más reciente es del %1: %2.")
                   .arg(momentText(rescue.manifest), contentText(rescue.manifest)) +
               aside;
    case From::BeforeUpdate:
        return (copies ? QStringLiteral("Se puede restaurar la biblioteca que se guardó al "
                                        "actualizar AnimeHub, del %1: %2.")
                       : QStringLiteral("No hay copias de seguridad, pero sí la biblioteca que se "
                                        "guardó al actualizar AnimeHub, del %1: %2."))
                   .arg(momentText(rescue.manifest), contentText(rescue.manifest)) +
               aside;
    case From::Damaged:
        return (copies ? QStringLiteral("Parte de la biblioteca se puede leer: %1.")
                       : QStringLiteral("No hay copias de seguridad, pero parte de la biblioteca "
                                        "se puede leer: %1."))
                   .arg(contentText(rescue.manifest)) +
               aside;
    }
    return {};
}

QString BackupView::describe(const BackupError& error) {
    switch (error.issue) {
    case BackupIssue::Cancelled:
        return QStringLiteral("Cancelado.");
    case BackupIssue::CannotRead:
        return QStringLiteral("No se pudo leer el archivo. Comprueba que sigue en su sitio y que "
                              "el disco está conectado.");
    case BackupIssue::NotABackup:
        return QStringLiteral("Este archivo no es una copia de seguridad de AnimeHub.");
    case BackupIssue::Damaged:
        return QStringLiteral("La copia está dañada o incompleta y no se puede restaurar.");
    case BackupIssue::NewerVersion:
        return error.version.isEmpty()
                   ? QStringLiteral("Esta copia es de una versión más reciente de AnimeHub. "
                                    "Actualiza AnimeHub para restaurarla.")
                   : QStringLiteral("Esta copia es de AnimeHub %1, una versión más reciente. "
                                    "Actualiza AnimeHub para restaurarla.")
                         .arg(error.version);
    case BackupIssue::CannotWrite:
        return QStringLiteral("No se pudo guardar. Comprueba que queda espacio y que puedes "
                              "escribir en la carpeta.");
    case BackupIssue::LibraryDamaged:
        return QStringLiteral("No se pudo leer la biblioteca: está dañada.");
    case BackupIssue::LibraryBusy:
        return QStringLiteral("Otra ventana de AnimeHub u otro programa está usando la "
                              "biblioteca. Ciérralo y vuelve a intentarlo.");
    case BackupIssue::FolderMissing:
        return QStringLiteral("La carpeta no existe o su disco no está conectado.");
    case BackupIssue::FolderUnreadable:
        return QStringLiteral("No se pudo leer la carpeta. Comprueba que tienes permiso para "
                              "abrirla.");
    case BackupIssue::LibraryUnavailable:
        return QStringLiteral("No se pudo abrir la biblioteca. Comprueba que queda espacio en el "
                              "disco y que ningún otro programa la está usando.");
    }
    return {};
}

QString BackupView::leftOutText() {
    return QStringLiteral(
        "La copia guarda la biblioteca, los episodios vistos, los ajustes y la ruta de cada vídeo "
        "descargado. No incluye los vídeos, las cuentas y contraseñas, los dispositivos "
        "vinculados, las descargas sin terminar ni su carpeta, el proxy ni la conexión con "
        "JDownloader.");
}

QString BackupView::portableText() const {
    return portable_folder_.isEmpty()
               ? QString()
               : QStringLiteral("Modo portable: la biblioteca, los ajustes y las cachés están en "
                                "%1. Las cuentas y contraseñas se guardan en este equipo: en otro "
                                "tendrás que volver a iniciar sesión. Si también usas AnimeHub "
                                "instalado con los mismos vídeos, los que muevas a la Papelera en "
                                "uno desaparecen del otro, y cada uno hace sus descargas.")
                     .arg(QDir::toNativeSeparators(portable_folder_));
}

QVariantList BackupView::copies() const {
    QVariantList list;
    for (const auto& copy : copies_) {
        list.append(QVariantMap{{QStringLiteral("path"), copy.path},
                                {QStringLiteral("kind"), kindText(copy.manifest.kind)},
                                {QStringLiteral("date"), momentText(copy.manifest)},
                                {QStringLiteral("size"), display::bytes(copy.size)},
                                {QStringLiteral("content"), heldText(copy.manifest)}});
    }
    return list;
}

QString BackupView::automaticText() const {
    const auto last = std::ranges::find(copies_, BackupKind::Automatic,
                                        [](const auto& copy) { return copy.manifest.kind; });
    return last == copies_.cend()
               ? QStringLiteral("Se hace una automática cada día que hay cambios")
               : QStringLiteral("Última copia automática: ") + momentText(last->manifest);
}

QUrl BackupView::suggestedFile() const {
    return QUrl::fromLocalFile(
        QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
            .filePath(QStringLiteral("AnimeHub %1.ahbackup")
                          .arg(QDate::currentDate().toString(Qt::ISODate))));
}

void BackupView::create(const QUrl& file) {
    auto path = file.toLocalFile();
    if (path.isEmpty() || !begin(Activity::Creating))
        return;
    if (!path.endsWith(u".ahbackup", Qt::CaseInsensitive))
        path += QStringLiteral(".ahbackup");
    service_.create(path, [this, path](const backup::Backed<BackupManifest>& made) {
        finish(made ? nullptr : &made.error());
        if (made)
            emit created(path);
    });
}

void BackupView::refreshCopies() {
    service_.list([this](const backup::Backed<QList<backup::BackupCopy>>& copies) {
        if (copies) {
            copies_ = *copies;
            emit copiesChanged();
        }
    });
}

void BackupView::openCopy(const QUrl& file) {
    openCopyAt(file.toLocalFile());
}

void BackupView::openCopyAt(const QString& path) {
    if (path.isEmpty() || !begin(Activity::Checking))
        return;
    service_.check(path, [this, path](const backup::Backed<BackupManifest>& copy) {
        restoring_path_.clear();
        restoring_.reset();
        if (!copy) {
            finish(&copy.error());
            emit restoringChanged();
            return;
        }
        // Beside it, what it replaces. Not being able to tell is no reason not to restore.
        service_.describe([this, path, copy = *copy](const backup::Backed<BackupManifest>& now) {
            if (!now && now.error().issue == BackupIssue::Cancelled) {
                finish(&now.error());
                emit restoringChanged();
                return;
            }
            restoring_path_ = path;
            restoring_ = copy;
            current_ = now ? contentText(*now) : QString();
            finish();
            emit restoringChanged();
        });
    });
}

QVariantMap BackupView::restoring() const {
    if (!restoring_)
        return {};
    return {{QStringLiteral("date"), momentText(*restoring_)},
            {QStringLiteral("content"), contentText(*restoring_)},
            {QStringLiteral("version"),
             restoring_->kind == BackupKind::Damaged
                 ? QStringLiteral("Lo que se puede leer de una biblioteca dañada")
                 : QStringLiteral("AnimeHub ") + restoring_->appVersion},
            {QStringLiteral("current"), current_},
            {QStringLiteral("note"),
             QStringLiteral("Sustituye tu biblioteca y tus ajustes. Antes se guarda una copia de "
                            "lo que tienes ahora, y las descargas de este equipo se quedan como "
                            "están. AnimeHub se cerrará y volverá a abrirse.")}};
}

void BackupView::restore() {
    if (!restoring_ || !begin(Activity::Restoring))
        return;
    service_.stage(restoring_path_, [this](const backup::Backed<BackupManifest>& staged) {
        restoring_.reset();
        restoring_path_.clear();
        finish(staged ? nullptr : &staged.error());
        emit restoringChanged();
        if (staged)
            emit restartNeeded();
    });
}

void BackupView::dismissRestore() {
    if (activity_ == Activity::Restoring || !restoring_)
        return;
    restoring_.reset();
    restoring_path_.clear();
    emit restoringChanged();
}

QString BackupView::missingText() const {
    return missing_ == 0   ? QString()
           : missing_ == 1 ? QStringLiteral("1 episodio descargado ya no está en su carpeta")
                           : QStringLiteral("%1 episodios descargados ya no están en su carpeta")
                                 .arg(number(missing_));
}

void BackupView::searchIn(const QUrl& folder) {
    const auto path = folder.toLocalFile();
    if (path.isEmpty() || !begin(Activity::Searching))
        return;
    search_.reset();
    emit searchChanged();
    service_.search(
        path, [this](int videos) { advance(videos); },
        [this](const backup::Backed<backup::SearchResult>& result) {
            search_ = result ? std::optional(*result) : std::nullopt;
            finish(result ? nullptr : &result.error());
            emit searchChanged();
        });
}

QVariantMap BackupView::search() const {
    if (!search_)
        return {};
    const int found = search_->foundEpisodes();
    const auto missing = search_->missing.size();
    const auto unknown = search_->unknown.size();
    QStringList summary;
    if (found > 0)
        summary << episodes(found) + (found == 1 ? QStringLiteral(" encontrado")
                                                 : QStringLiteral(" encontrados"));
    else
        summary << (search_->unreadable.isEmpty()
                        ? QStringLiteral("Ningún episodio por enlazar en esta carpeta")
                        : QStringLiteral("ningún episodio por enlazar"));
    if (missing > 0)
        summary << (missing == 1 ? QStringLiteral("1 no está")
                                 : QStringLiteral("%1 no están").arg(number(missing)));
    if (unknown > 0)
        summary << counted(unknown, QStringLiteral("vídeo no reconocido"),
                           QStringLiteral("vídeos no reconocidos"));
    if (search_->alreadyLinked > 0)
        summary << counted(search_->alreadyLinked, QStringLiteral("vídeo ya enlazado"),
                           QStringLiteral("vídeos ya enlazados"));
    auto text = summary.join(QStringLiteral(" · "));
    // The rest is only of what could be read.
    if (!search_->unreadable.isEmpty())
        text.prepend(unreadText(search_->unreadable, search_->folder) +
                     QStringLiteral(". En el resto: "));
    return {{QStringLiteral("folder"), QDir::toNativeSeparators(search_->folder)},
            {QStringLiteral("found"), found},
            {QStringLiteral("missing"), missing},
            {QStringLiteral("unknown"), unknown},
            {QStringLiteral("summary"), text}};
}

QVariantList BackupView::foundWorks() const {
    return search_ ? byWork(search_->found) : QVariantList();
}

QVariantList BackupView::missingWorks() const {
    return search_ ? byWork(search_->missing) : QVariantList();
}

QVariantList BackupView::unknownVideos() const {
    QVariantList videos;
    if (!search_)
        return videos;
    for (const auto& video :
         search_->unknown.first(std::min(search_->unknown.size(), kMaxDetails))) {
        const auto reason =
            video.reason == backup::NotRecognised::OtherSize
                ? QStringLiteral("No coincide el tamaño: puede estar incompleto")
            : video.reason == backup::NotRecognised::SeveralWorks
                ? QStringLiteral("Varios animes de tu biblioteca se llaman así")
                : QStringLiteral("Su nombre no es el de ningún episodio de tu biblioteca");
        videos.append(QVariantMap{{QStringLiteral("title"), QFileInfo(video.path).fileName()},
                                  {QStringLiteral("detail"), reason}});
    }
    return videos;
}

void BackupView::linkFound(bool download_there) {
    if (!search_ || (search_->found.isEmpty() && !download_there) || !begin(Activity::Linking))
        return;
    service_.link(
        search_->found, [this](int episodes) { advance(episodes); },
        [this, download_there, folder = search_->folder](const backup::Backed<QStringList>& works) {
            if (works) {
                if (download_there)
                    settings_.setDownloadDirectory(folder);
                changed(*works);
                search_.reset();
            }
            // Stopped or failed, nothing changed and what was found is still there to link.
            finish(works ? nullptr : &works.error());
            emit searchChanged();
            refreshFiles();
            if (works)
                emit linked();
        },
        {.folder = search_->folder,
         .downloads = download_there ? settings_.downloadDirectory() : QString()});
}

void BackupView::changed(const QStringList& works) {
    for (const auto& slug : works)
        emit library_.animeChanged(slug);
    if (!works.isEmpty())
        emit library_.listChanged();
}

QString BackupView::linkedText() const {
    return last_link_.episodes == 0
               ? QString()
               : counted(last_link_.episodes, QStringLiteral("episodio enlazado"),
                         QStringLiteral("episodios enlazados")) +
                     QStringLiteral(" desde ") + QDir::toNativeSeparators(last_link_.folder);
}

void BackupView::undoLink() {
    if (last_link_.episodes == 0 || !begin(Activity::Undoing))
        return;
    service_.undoLink([this](const backup::Backed<backup::UndoneLink>& undone) {
        if (undone) {
            changed(undone->works);
            const auto& [folder, downloads] = undone->origin;
            if (!downloads.isEmpty() && settings_.downloadDirectory() == folder)
                settings_.setDownloadDirectory(downloads);
        }
        finish(undone ? nullptr : &undone.error());
        refreshFiles();
    });
}

void BackupView::keepLink() {
    if (last_link_.episodes == 0 || activity_ != Activity::None)
        return;
    service_.keepLink();
    last_link_ = {};
    emit missingChanged();
}

void BackupView::dismissMissing() {
    if (missing_ == 0)
        return;
    service_.dismissMissing();
    missing_ = 0;
    emit missingChanged();
}

void BackupView::dismissSearch() {
    if (activity_ == Activity::Linking || !search_)
        return;
    search_.reset();
    emit searchChanged();
}

void BackupView::cancel() {
    service_.cancel();
}

void BackupView::refreshFiles() {
    service_.watchFiles([this](const backup::Backed<backup::FilesNow>& now) {
        if (!now) {
            qWarning("missing files: %s", qPrintable(now.error().detail));
            return;
        }
        changed(now->returned);
        if (now->missing != missing_ || now->lastLink.episodes != last_link_.episodes ||
            now->lastLink.folder != last_link_.folder) {
            missing_ = now->missing;
            last_link_ = now->lastLink;
            emit missingChanged();
        }
    });
}

void BackupView::announce(const backup::RestoreOutcome& outcome) {
    using State = backup::RestoreOutcome::State;
    if (outcome.state == State::Failed) {
        emit message(QStringLiteral("No se pudo restaurar la copia y tu biblioteca sigue como "
                                    "estaba. ") +
                         describe(outcome.error) +
                         (outcome.again ? QStringLiteral(" Se volverá a intentar la próxima vez "
                                                         "que se abra AnimeHub.")
                                        : QString()),
                     true);
    } else if (outcome.state == State::Restored) {
        auto text = QStringLiteral("Biblioteca restaurada: ") + contentText(outcome.restored);
        if (!outcome.damagedLibrary.isEmpty())
            text += QStringLiteral(". La anterior estaba dañada y se guardó aparte");
        if (!outcome.settingsRestored)
            text += QStringLiteral(". No se pudieron restaurar los ajustes");
        emit message(text, !outcome.settingsRestored);
    }
}

} // namespace animehub::app
