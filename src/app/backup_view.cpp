#include "backup_view.h"

#include "display.h"
#include "util/file_names.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <tuple>

namespace animehub::app {
namespace {

using backup::BackupError;
using backup::BackupIssue;
using backup::BackupKind;
using backup::BackupManifest;

constexpr qsizetype kMaxDetails = 1000;
// A change is often several, one after another; what a person does next takes longer.
constexpr auto kLinkReviewDelay = std::chrono::milliseconds(50);

QString counted(qint64 count, const QString& one, const QString& many) {
    return display::count(count) + u' ' + (count == 1 ? one : many);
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
    return copy.kind == BackupKind::Damaged ? QStringLiteral("Puede no recuperarse entera")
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
    const auto last =
        more > 0 ? QStringLiteral("%1 más").arg(display::count(more)) : names.takeLast();
    return QStringLiteral("No se pudieron leer %1 carpetas: %2 y %3")
        .arg(display::count(folders.size()), names.join(QStringLiteral(", ")), last);
}

// One line per work of a list sorted by work; `added`, those that join the library with it.
QVariantList byWork(const QList<backup::FoundEpisode>& found,
                    const QList<library::AnimeRecord>& added = {}) {
    QVariantList works;
    for (qsizetype first = 0; first < found.size() && works.size() < kMaxDetails;) {
        QList<double> numbers;
        qsizetype next = first;
        for (; next < found.size() && found[next].slug == found[first].slug; ++next)
            numbers.append(found[next].number);
        auto detail = numbersText(numbers);
        if (std::ranges::contains(added, found[first].slug, &library::AnimeRecord::slug))
            detail += QStringLiteral(" · Se añade a tu biblioteca");
        works.append(QVariantMap{{QStringLiteral("title"), found[first].title},
                                 {QStringLiteral("poster"), QUrl(found[first].posterUrl)},
                                 {QStringLiteral("detail"), detail}});
        first = next;
    }
    return works;
}

QString reasonText(backup::NotRecognised reason) {
    switch (reason) {
    case backup::NotRecognised::UnknownName:
        return QStringLiteral("Su nombre no es el de ningún episodio de tu biblioteca");
    case backup::NotRecognised::NoEpisode:
        return QStringLiteral("El catálogo no tiene este episodio");
    case backup::NotRecognised::Unanswered:
        return QStringLiteral("El catálogo no ha respondido");
    case backup::NotRecognised::OtherSize:
        return QStringLiteral("No coincide el tamaño: puede estar incompleto");
    case backup::NotRecognised::SeveralWorks:
        return QStringLiteral("Hay varios animes que se llaman así");
    }
    return {};
}

BackupError unavailable(const storage::StorageError& error) {
    return {BackupIssue::LibraryUnavailable, error.message, {}};
}

// Names compare as people read them: some systems store "é" as two characters.
QString nameKey(const QString& name) {
    return name.normalized(QString::NormalizationForm_C).toCaseFolded();
}

// "Title - 05", as util::downloadBasePath() writes it; empty for any other name.
struct NamedEpisode {
    QString title;
    QString name; // without the number of a copy
    double number = 0;
};
std::optional<NamedEpisode> episodeOf(const QString& video) {
    static const QRegularExpression kName(
        QStringLiteral("^((.+) - ([0-9]{2,4}(?:\\.[0-9]+)?))(?: \\([0-9]{1,3}\\))?$"));
    const auto match =
        kName.match(QFileInfo(video).completeBaseName().normalized(QString::NormalizationForm_C));
    if (!match.hasMatch())
        return std::nullopt;
    return NamedEpisode{match.captured(2), match.captured(1), match.captured(3).toDouble()};
}

} // namespace

BackupView::BackupView(backup::BackupService& service, library::LibraryService& library,
                       api::ApiClient& api, AppSettings& settings, QString portable_folder,
                       QObject* parent)
    : QObject(parent), service_(service), library_(library), api_(api), settings_(settings),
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
    review_link_.setSingleShot(true);
    review_link_.setInterval(kLinkReviewDelay);
    connect(&review_link_, &QTimer::timeout, this, [this] {
        // Half undone, the answer would be of neither before nor after: once it is, all is read.
        if (activity_ == Activity::Undoing)
            return;
        service_.askLastLink([this](const backup::Backed<backup::LastLink>& now) {
            const auto last = now.value_or(backup::LastLink{});
            // Kept meanwhile, there is none any more.
            if (last != last_link_ && !linkedText().isEmpty()) {
                last_link_ = last;
                emit missingChanged();
            }
        });
    });
    using Service = library::LibraryService;
    connect(&library_, &Service::animeChanged, this, &BackupView::reviewLink);
    connect(&library_, &Service::listChanged, this, &BackupView::reviewLink);
    connect(&library_, &Service::historyChanged, this, &BackupView::reviewLink);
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
        if (asking_)
            return QStringLiteral("Buscando animes en el catálogo… %1 de %2")
                .arg(display::count(progress_), display::count(titles_.size()));
        return progress_ == 0
                   ? QStringLiteral("Buscando episodios…")
                   : QStringLiteral("Buscando episodios… %1 vídeos").arg(display::count(progress_));
    case Activity::Linking:
        if (adding_ || (!new_works_.isEmpty() && !before_)) // about to
            return QStringLiteral("Añadiendo animes… %1 de %2")
                .arg(display::count(progress_), display::count(new_works_.size()));
        return progress_ == 0 || !search_
                   ? QStringLiteral("Enlazando episodios…")
                   : QStringLiteral("Enlazando episodios… %1 de %2")
                         .arg(display::count(progress_), display::count(search_->found.size()));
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
                                 .arg(display::count(missing_));
}

void BackupView::searchIn(const QUrl& folder) {
    const auto path = folder.toLocalFile();
    if (path.isEmpty() || !begin(Activity::Searching))
        return;
    search_.reset();
    new_works_.clear();
    emit searchChanged();
    service_.search(
        path, [this](int videos) { advance(videos); },
        [this](const backup::Backed<backup::SearchResult>& result) {
            search_ = result ? std::optional(*result) : std::nullopt;
            if (search_) {
                nameVideos();
                return;
            }
            finish(&result.error());
            emit searchChanged();
        });
}

void BackupView::nameVideos() {
    titles_.clear();
    QHash<QString, qsizetype> places;
    for (qsizetype at = 0; at < search_->unknown.size(); ++at) {
        const auto& video = search_->unknown[at];
        const auto episode = episodeOf(video.path);
        if (video.reason != backup::NotRecognised::UnknownName || video.size == 0 || !episode)
            continue;
        const auto key = nameKey(episode->title);
        if (!places.contains(key)) {
            places.insert(key, titles_.size());
            titles_.append({episode->title, episode->name, episode->number, {}});
        }
        titles_[places.value(key)].places.append(at);
    }
    if (titles_.isEmpty()) {
        finish();
        emit searchChanged();
        return;
    }
    asking_ = std::make_unique<QObject>();
    failures_ = 0;
    advance(0); // so far it counted videos
    askCatalog();
}

// The next title, or what all of them said.
void BackupView::askCatalog() {
    if (progress_ < titles_.size()) {
        // As many whole words as the catalog takes.
        api_.suggestions(
            util::safeFileName(titles_[progress_].title, {}, 100), asking_.get(),
            [this](const api::Result<QList<api::AnimeSummary>>& answer) { takeAnswer(answer); });
        return;
    }
    asking_.release()->deleteLater(); // it may be answering through it
    search_->unknown.removeIf(
        [](const backup::UnknownVideo& video) { return video.path.isEmpty(); });
    finish();
    emit searchChanged();
}

void BackupView::nextTitle() {
    advance(progress_ + 1);
    askCatalog();
}

void BackupView::unanswered(const api::ApiError& error, const std::function<void()>& again) {
    // As many in a row are the catalog's fault, not the title's.
    constexpr int kGiveUpAfter = 3;
    if (error.kind == api::ApiError::Kind::RateLimited) {
        QTimer::singleShot(std::max(error.retryAfter, std::chrono::seconds(1)), asking_.get(),
                           again);
        return;
    }
    qWarning("backup: the catalog about \"%s\": %s", qPrintable(titles_[progress_].title),
             qPrintable(error.message));
    problem_ = error.offline()
                   ? QStringLiteral("Sin conexión: solo se reconocen los episodios de los animes "
                                    "de tu biblioteca.")
                   : QStringLiteral("El catálogo no ha respondido a todo: puede haber más "
                                    "episodios. Vuelve a buscar dentro de un momento.");
    emit problemChanged();
    const bool stop = error.offline() || ++failures_ == kGiveUpAfter;
    const auto last = stop ? titles_.size() : progress_ + 1;
    for (; progress_ < last; ++progress_) {
        for (const auto at : std::as_const(titles_[progress_].places)) {
            if (auto& video = search_->unknown[at]; !video.path.isEmpty())
                video.reason = backup::NotRecognised::Unanswered;
        }
    }
    advance(progress_);
    askCatalog();
}

void BackupView::takeAnswer(const api::Result<QList<api::AnimeSummary>>& answer) {
    if (!answer) {
        unanswered(answer.error(), [this] { askCatalog(); });
        return;
    }
    const auto& named = titles_[progress_];
    QList<api::AnimeSummary> same;
    // With the same number: how much of a long title fits depends on it.
    std::ranges::copy_if(
        answer->value, std::back_inserter(same), [&named](const api::AnimeSummary& anime) {
            const QFileInfo file(
                util::downloadBasePath(QStringLiteral("."), anime.title, named.number));
            return nameKey(file.fileName()) == nameKey(named.name);
        });
    // Of two that would give their files this name, neither.
    if (same.size() > 1) {
        for (const auto at : named.places)
            search_->unknown[at].reason = backup::NotRecognised::SeveralWorks;
    }
    if (same.size() == 1) {
        // One of the library was already looked for by its episodes.
        const auto known = library_.repository().anime(same.first().slug);
        if (known && !(*known && (*known)->inLibrary)) {
            askEpisodes(library::snapshotOf(same.first()), 1);
            return;
        }
    }
    failures_ = 0;
    nextTitle();
}

void BackupView::askEpisodes(const library::AnimeRecord& anime, int page) {
    api_.episodes(
        anime.slug, page, asking_.get(),
        [this, anime, page](const api::Result<api::EpisodePage>& answer) {
            if (!answer) {
                unanswered(answer.error(), [this, anime, page] { askEpisodes(anime, page); });
                return;
            }
            const auto& [items, pages] = std::tie(answer->value.items, answer->value.totalPages);
            bool left = false;
            for (const auto at : std::as_const(titles_[progress_].places)) {
                auto& video = search_->unknown[at];
                if (video.path.isEmpty())
                    continue;
                const auto number = episodeOf(video.path)->number;
                if (!std::ranges::contains(items, number, &api::Episode::number)) {
                    video.reason = backup::NotRecognised::NoEpisode;
                    left = true;
                    continue;
                }
                if (!std::ranges::contains(new_works_, anime.slug, &library::AnimeRecord::slug))
                    new_works_.append(anime);
                search_->found.append({anime.slug, anime.title, number, video.path, video.size,
                                       anime.posterUrl.toString()});
                video.path.clear(); // recognised: it leaves the others at the end
            }
            if (left && page < pages) {
                askEpisodes(anime, page + 1);
                return;
            }
            failures_ = 0;
            nextTitle();
        });
}

QVariantMap BackupView::search() const {
    if (!search_ || asking_)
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
                                 : QStringLiteral("%1 no están").arg(display::count(missing)));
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
            {QStringLiteral("added"), new_works_.size()},
            {QStringLiteral("missing"), missing},
            {QStringLiteral("unknown"), unknown},
            {QStringLiteral("summary"), text}};
}

QVariantList BackupView::foundWorks() const {
    return search_ ? byWork(search_->found, new_works_) : QVariantList();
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
        videos.append(QVariantMap{{QStringLiteral("title"), QFileInfo(video.path).fileName()},
                                  {QStringLiteral("detail"), reasonText(video.reason)}});
    }
    return videos;
}

void BackupView::linkFound(bool download_there) {
    if (!search_ || (search_->found.isEmpty() && !download_there) || !begin(Activity::Linking))
        return;
    download_there_ = download_there;
    before_.reset();
    if (new_works_.isEmpty()) {
        link();
        return;
    }
    service_.askLibrary([this](const backup::Backed<backup::LibraryBefore>& before) {
        if (!before) {
            finish(&before.error());
            return;
        }
        before_ = *before;
        addWorks();
    });
}

void BackupView::addWorks() {
    adding_ = std::make_unique<QObject>();
    // Queued: joining says it changed before its episodes are asked for.
    const auto told = [this](const QString& slug) {
        if (adding_ && progress_ < new_works_.size() && new_works_[progress_].slug == slug &&
            !library_.isRefreshing(slug)) {
            advance(progress_ + 1);
            if (adding_) // or stopped as it was told
                addNext();
        }
    };
    using Service = library::LibraryService;
    for (const auto signal : {&Service::animeChanged, &Service::refreshed})
        connect(&library_, signal, adding_.get(), told, Qt::QueuedConnection);
    connect(&library_, &Service::refreshFailed, adding_.get(), told, Qt::QueuedConnection);
    addNext();
}

void BackupView::addNext() {
    if (progress_ == new_works_.size()) {
        adding_.release()->deleteLater(); // it is what called
        advance(0);
        link();
        return;
    }
    const auto record = new_works_[progress_]; // whoever is told may stop it all
    // It came with another of these, and the person took it out before its turn.
    const auto excluded = library_.repository().isExcluded(record.slug);
    if (excluded && *excluded && !before_->library.around.excluded.contains(record.slug)) {
        advance(progress_ + 1);
        if (adding_)
            addNext();
        return;
    }
    const auto added = excluded ? library_.addFound(record) : std::unexpected(excluded.error());
    if (!added && adding_) {
        adding_.release()->deleteLater();
        (void)takeOutAdded();
        const auto error = unavailable(added.error());
        finish(&error);
    }
}

QStringList BackupView::newSlugs() const {
    QStringList slugs;
    for (const auto& work : new_works_)
        slugs.append(work.slug);
    return slugs;
}

std::optional<BackupError> BackupView::takeOutAdded() {
    if (!before_)
        return std::nullopt;
    if (const auto out = library_.takeOut(newSlugs(), before_->library.around); !out)
        return unavailable(out.error());
    return std::nullopt;
}

void BackupView::link() {
    service_.link(
        search_->found, [this](int episodes) { advance(episodes); },
        [this, download_there = download_there_,
         folder = search_->folder](const backup::Backed<QStringList>& works) {
            QString left_out;
            // Those whose videos could not be linked: with one, it stays.
            auto error = takeOutAdded();
            if (works) {
                if (download_there && !works->isEmpty())
                    settings_.setDownloadDirectory(folder);
                changed(*works);
                left_out = unlinkedText(*works);
                search_.reset();
            } else if (!error) {
                // Stopped or failed, nothing changed and what was found is still there to link.
                error = works.error();
            }
            finish(error ? &*error : nullptr);
            emit searchChanged();
            refreshFiles();
            // Those before stay for good. That these come is told, though they are as many.
            if (works && !works->isEmpty()) {
                last_link_ = {};
                emit missingChanged();
            }
            if (works)
                emit linked();
            if (!left_out.isEmpty())
                emit message(left_out, true);
        },
        {.folder = search_->folder,
         .downloads = download_there_ ? settings_.downloadDirectory() : QString(),
         .added = newSlugs(),
         .before = before_});
}

QString BackupView::unlinkedText(const QStringList& linked) const {
    const auto added = newSlugs();
    QSet<QString> gone; // whose videos are no longer as they were found
    QSet<QString> unread;
    for (const auto& episode : std::as_const(search_->found)) {
        if (linked.contains(episode.slug))
            continue;
        const QFileInfo file(episode.path);
        if (!file.isFile() || file.size() != episode.size)
            gone.insert(episode.slug);
        else if (added.contains(episode.slug))
            unread.insert(episode.slug);
    }
    unread.subtract(gone);
    const auto anime = [](qsizetype count) {
        return counted(count, QStringLiteral("anime"), QStringLiteral("animes"));
    };
    QStringList said;
    if (!unread.isEmpty())
        said
            << QStringLiteral("No se pudieron leer los episodios de %1.").arg(anime(unread.size()));
    if (!gone.isEmpty())
        said << QStringLiteral("Los vídeos de %1 ya no están como se encontraron.")
                    .arg(anime(gone.size()));
    if (!said.isEmpty())
        said << QStringLiteral("Vuelve a buscarlos dentro de un momento.");
    return said.join(u' ');
}

void BackupView::changed(const QStringList& works) {
    for (const auto& slug : works)
        emit library_.animeChanged(slug);
    if (!works.isEmpty())
        emit library_.listChanged();
}

QString BackupView::linkedText() const {
    QStringList done;
    if (last_link_.episodes > 0)
        done << counted(last_link_.episodes, QStringLiteral("episodio enlazado"),
                        QStringLiteral("episodios enlazados"));
    if (last_link_.added > 0)
        done << counted(last_link_.added, QStringLiteral("anime añadido"),
                        QStringLiteral("animes añadidos"));
    return done.isEmpty() ? QString()
                          : done.join(QStringLiteral(" y ")) + QStringLiteral(" desde ") +
                                QDir::toNativeSeparators(last_link_.folder);
}

void BackupView::undoLink() {
    if (linkedText().isEmpty() || !begin(Activity::Undoing))
        return;
    service_.undoLink([this](const backup::Backed<backup::UndoneLink>& undone) {
        if (undone) {
            library_.wentOut(undone->out);
            changed(undone->works);
            const auto& origin = undone->origin;
            if (!origin.downloads.isEmpty() && settings_.downloadDirectory() == origin.folder)
                settings_.setDownloadDirectory(origin.downloads);
        }
        // It cannot be asked for again until what is said of it is of after.
        on_read_ = [this, error = undone ? std::nullopt : std::optional(undone.error())] {
            finish(error ? &*error : nullptr);
            reviewLink();
        };
        refreshFiles();
    });
}

void BackupView::keepLink() {
    if (linkedText().isEmpty() || activity_ != Activity::None)
        return;
    service_.forgetLastLink();
    if (refreshing_ > 0)
        refreshFiles();
    last_link_ = {};
    emit missingChanged();
}

void BackupView::reviewLink() {
    if (!linkedText().isEmpty() && !review_link_.isActive())
        review_link_.start();
}

void BackupView::dismissMissing() {
    if (missing_ == 0)
        return;
    service_.dismissMissing();
    if (refreshing_ > 0)
        refreshFiles();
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
    if (asking_) {
        asking_.reset();
        search_.reset();
        new_works_.clear();
        finish();
        emit searchChanged();
    } else if (adding_) {
        adding_.release()->deleteLater(); // it may be what called
        const auto error = takeOutAdded();
        finish(error ? &*error : nullptr);
    } else {
        service_.cancel();
    }
}

void BackupView::refreshFiles() {
    ++refreshing_;
    service_.watchFiles(library_.asker(), [this](const backup::Backed<backup::FilesNow>& now) {
        --refreshing_;
        if (now)
            changed(now->returned);
        else
            qWarning("missing files: %s", qPrintable(now.error().detail));
        if (refreshing_ > 0) // asked again since: that one knows all
            return;
        const auto missing = now ? now->missing : missing_;
        const auto last = now ? now->lastLink : backup::LastLink{};
        if (missing != missing_ || last != last_link_) {
            missing_ = missing;
            last_link_ = last;
            emit missingChanged();
            reviewLink(); // what was done while this was on its way
        }
        if (on_read_)
            std::exchange(on_read_, {})();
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
