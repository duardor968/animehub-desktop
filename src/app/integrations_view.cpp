#include "integrations_view.h"

#include "display.h"

#include <QVariantMap>

#include <algorithm>
#include <utility>

namespace animehub::app {
namespace {

namespace anilist = integrations::anilist;
using anilist::MatchState;

// "1 anime", "3 animes".
QString counted(int count, const QString& one, const QString& several) {
    return QStringLiteral("%1 %2").arg(count).arg(count == 1 ? one : several);
}

QString episodes(int count) {
    return counted(count, QStringLiteral("episodio"), QStringLiteral("episodios"));
}

// The lists of AniList, as its Spanish-speaking users and the other trackers name them.
QString statusName(const QString& status) {
    if (status == u"CURRENT") {
        return QStringLiteral("Viendo");
    }
    if (status == u"COMPLETED") {
        return QStringLiteral("Completado");
    }
    return {};
}

QString formatName(const QString& format) {
    if (format == u"MOVIE") {
        return QStringLiteral("Película");
    }
    if (format == u"SPECIAL") {
        return QStringLiteral("Especial");
    }
    return format == u"TV_SHORT" ? QStringLiteral("TV") : format;
}

QString joined(const QStringList& parts) {
    QStringList present = parts;
    present.removeAll(QString());
    return present.join(QStringLiteral(" · "));
}

// "Mushoku Tensei", "TV · 2021 · 23 episodios · 2 partes".
QString titleOf(const anilist::Candidate& parts) {
    return parts.isEmpty() ? QString() : parts.first().title;
}

QString detailOf(const anilist::Candidate& parts) {
    if (parts.isEmpty()) {
        return {};
    }
    const auto& first = parts.first();
    int count = 0;
    for (const auto& media : parts) {
        count = media.episodes == 0 || count < 0 ? -1 : count + media.episodes;
    }
    return joined({formatName(first.format),
                   first.year > 0 ? QString::number(first.year) : QString(),
                   count > 0 ? episodes(count) : QString(),
                   parts.size() > 1 ? QStringLiteral("%1 partes").arg(parts.size()) : QString()});
}

QVariantMap candidateRow(const anilist::Candidate& parts) {
    QVariantList ids;
    for (const auto& media : parts) {
        ids.append(media.id);
    }
    return {{QStringLiteral("ids"), ids},
            {QStringLiteral("title"), titleOf(parts)},
            {QStringLiteral("detail"), detailOf(parts)},
            {QStringLiteral("poster"), parts.isEmpty() ? QUrl() : parts.first().poster},
            {QStringLiteral("page"), parts.isEmpty() ? QUrl() : parts.first().page}};
}

QVariantMap workRow(const anilist::LocalWork& work) {
    return {{QStringLiteral("slug"), work.slug},
            {QStringLiteral("title"), work.title.title},
            {QStringLiteral("poster"), work.posterUrl}};
}

QString changeText(const anilist::Write& write) {
    const auto before = write.before.value_or(anilist::Entry{});
    QString progress;
    if (write.progress) {
        progress =
            before.progress > 0
                ? QStringLiteral("Episodio %1 → %2").arg(before.progress).arg(*write.progress)
                : episodes(*write.progress);
    }
    return joined(
        {write.before ? QString() : QStringLiteral("Se añade a tu lista"), progress,
         statusName(write.status),
         write.score ? QStringLiteral("Puntuación %1").arg(*write.score / 10) : QString()});
}

std::pair<QString, QString> stateName(MatchState state) {
    switch (state) {
    case MatchState::Linked:
        return {QStringLiteral("linked"), QStringLiteral("Vinculado")};
    case MatchState::Doubtful:
        return {QStringLiteral("doubtful"), QStringLiteral("Por confirmar")};
    case MatchState::Missing:
        return {QStringLiteral("missing"), QStringLiteral("No encontrado")};
    case MatchState::Excluded:
        return {QStringLiteral("excluded"), QStringLiteral("Sin vincular")};
    }
    return {};
}

} // namespace

// --- Discord

DiscordView::DiscordView(AppSettings& settings, integrations::DiscordPresence* service,
                         QObject* parent)
    : QObject(parent), settings_(settings), service_(service) {
    if (service_ == nullptr) {
        return;
    }
    connect(service_, &integrations::DiscordPresence::changed, this, &DiscordView::changed);
    connect(&settings_, &AppSettings::discordActivityChanged, this, [this] {
        service_->setEnabled(settings_.discordActivity());
        emit changed();
    });
}

QString DiscordView::problem() const {
    using State = integrations::DiscordPresence::State;
    if (service_ == nullptr) {
        return {};
    }
    switch (service_->state()) {
    case State::Unreachable:
        return QStringLiteral("Discord no está abierto");
    case State::Refused:
        return QStringLiteral("Discord rechazó la conexión de AnimeHub");
    case State::Off:
    case State::Idle:
    case State::Shown:
        break;
    }
    return {};
}

// --- AniList

AniListView::AniListView(AppSettings& settings, anilist::Service* service,
                         std::function<void(const QUrl&)> open_url, QObject* parent)
    : QObject(parent), settings_(settings), service_(service), open_url_(std::move(open_url)) {
    if (service_ == nullptr) {
        return;
    }
    connect(service_, &anilist::Service::changed, this, [this] {
        if (service_->state() != anilist::Service::State::SigningIn) {
            sign_in_page_.clear();
        }
        emit changed();
    });
    connect(service_, &anilist::Service::matchesChanged, this, [this] {
        emit matchesChanged();
        emit changed(); // the works to confirm are part of the status
    });
    connect(&settings_, &AppSettings::aniListSyncChanged, this, [this] {
        service_->setEnabled(settings_.aniListSync());
        emit changed();
    });
    connect(service_, &anilist::Service::signedIn, this,
            [this] { settings_.setAniListSync(true); });
    connect(service_, &anilist::Service::signInFailed, this,
            [this](anilist::Service::SignInFailure failure) {
                using Failure = anilist::Service::SignInFailure;
                switch (failure) {
                case Failure::NoWayBack:
                    setSignInProblem(
                        QStringLiteral("El sistema no permite volver del navegador a AnimeHub"));
                    return;
                case Failure::Refused:
                    setSignInProblem(QStringLiteral("AniList no aceptó la sesión"));
                    return;
                case Failure::Denied:
                    setSignInProblem(QStringLiteral("AniList no dio permiso a AnimeHub"));
                    return;
                case Failure::TimedOut:
                    setSignInProblem(QStringLiteral("Se agotó el tiempo para iniciar sesión"));
                    return;
                case Failure::Network:
                    setSignInProblem(QStringLiteral("No se pudo contactar con AniList"));
                    return;
                case Failure::NotSaved:
#ifdef Q_OS_LINUX
                    setSignInProblem(
                        QStringLiteral("No se pudo guardar la sesión en el llavero del sistema"));
#else
                    setSignInProblem(QStringLiteral(
                        "No se pudo guardar la sesión en el Administrador de credenciales"));
#endif
                    return;
                case Failure::NotAToken:
                    setSignInProblem(QStringLiteral("Esa dirección no contiene una sesión válida"));
                    return;
                }
            });
    connect(service_, &anilist::Service::sessionExpired, this, [this] {
        emit sessionExpired(QStringLiteral("La sesión de AniList caducó"),
                            QStringLiteral("Inicia sesión en Ajustes para seguir sincronizando"));
    });
    connect(service_, &anilist::Service::searched, this,
            [this](const QString& text, const QList<anilist::Media>& found, bool failed) {
                if (text != searching_) {
                    return; // an earlier search
                }
                searching_.clear();
                search_results_.clear();
                for (const auto& media : found) {
                    search_results_.append(candidateRow({media}));
                }
                search_text_ = failed            ? QStringLiteral("No se pudo buscar en AniList")
                               : found.isEmpty() ? QStringLiteral("Sin resultados")
                                                 : QString();
                emit searchChanged();
            });
    connect(service_, &anilist::Service::listRead, this, [this](bool ok) {
        if (std::exchange(checking_incoming_, false)) {
            incoming_text_ = incomingAnswer(ok);
        }
        emit incomingChanged();
    });
}

AniListView::State AniListView::state() const {
    using Service = anilist::Service;
    if (service_ == nullptr) {
        return State::SignedOut;
    }
    switch (service_->state()) {
    case Service::State::SignedOut:
        return State::SignedOut;
    case Service::State::SigningIn:
        return State::SigningIn;
    case Service::State::Expired:
        return State::Expired;
    case Service::State::Off:
        return State::Off;
    case Service::State::Matching:
    case Service::State::Comparing:
    case Service::State::Sending:
        return State::Working;
    case Service::State::Review:
        return State::Review;
    case Service::State::Waiting:
        return State::Waiting;
    case Service::State::Synced:
        return State::Synced;
    }
    return State::SignedOut;
}

QString AniListView::account() const {
    return service_ != nullptr && service_->account() ? service_->account()->name : QString();
}

int AniListView::pendingCount() const {
    return service_ != nullptr ? service_->pendingCount() : 0;
}

QStringList AniListView::refused() const {
    QStringList titles;
    if (service_ != nullptr) {
        if (const auto slugs = service_->refused(); !slugs.isEmpty()) {
            for (const auto& [work, match] : service_->matches()) {
                if (slugs.contains(work.slug)) {
                    titles.append(work.title.title);
                }
            }
        }
    }
    return titles;
}

bool AniListView::attention() const {
    const auto now = state();
    return now == State::Expired || now == State::Review || now == State::Waiting ||
           (now == State::Synced && !refused().isEmpty());
}

QString AniListView::statusText() const {
    using Service = anilist::Service;
    if (service_ == nullptr) {
        return {};
    }
    const int pending = pendingCount();
    const auto waiting = pending > 0 ? counted(pending, QStringLiteral("cambio pendiente"),
                                               QStringLiteral("cambios pendientes"))
                                     : QString();
    switch (service_->state()) {
    case Service::State::SignedOut:
    case Service::State::Off:
        return {};
    case Service::State::SigningIn:
        return QStringLiteral("Inicia sesión en el navegador");
    case Service::State::Expired:
        return joined({QStringLiteral("La sesión de AniList caducó"), waiting});
    case Service::State::Waiting:
        return joined({QStringLiteral("Sin conexión con AniList"), waiting});
    case Service::State::Comparing:
        return QStringLiteral("Comparando con tu lista");
    case Service::State::Matching:
        return QStringLiteral("Buscando tus animes en AniList · %1 de %2")
            .arg(service_->matchedCount())
            .arg(service_->matchTotal());
    case Service::State::Review:
        return counted(static_cast<int>(changes().size()), QStringLiteral("cambio por revisar"),
                       QStringLiteral("cambios por revisar"));
    case Service::State::Sending:
        return service_->isHeld()
                   ? joined({QStringLiteral("AniList pide esperar un momento"), waiting})
                   : joined({QStringLiteral("Actualizando AniList"), waiting});
    case Service::State::Synced:
        if (const auto count = refused().size(); count > 0) {
            return counted(static_cast<int>(count), QStringLiteral("cambio rechazado por AniList"),
                           QStringLiteral("cambios rechazados por AniList"));
        }
        if (const int count = doubtfulCount(); count > 0) {
            return joined(
                {QStringLiteral("Al día"), counted(count, QStringLiteral("anime por confirmar"),
                                                   QStringLiteral("animes por confirmar"))});
        }
        return QStringLiteral("Al día");
    }
    return {};
}

void AniListView::setSignInProblem(const QString& problem) {
    sign_in_problem_ = problem;
    emit changed();
}

void AniListView::signIn() {
    if (service_ == nullptr) {
        return;
    }
    sign_in_problem_.clear();
    const auto page = service_->signIn();
    if (page.isEmpty()) {
        return;
    }
    sign_in_page_ = page;
    incoming_text_.clear(); // of the session that ended
    open_url_(page);
    emit changed();
    emit incomingChanged();
}

void AniListView::cancelSignIn() {
    if (service_ != nullptr) {
        sign_in_problem_.clear();
        service_->cancelSignIn();
    }
}

void AniListView::finishSignIn(const QString& text) {
    if (service_ != nullptr) {
        sign_in_problem_.clear();
        service_->finishSignIn(text);
    }
}

void AniListView::signOut() {
    if (service_ != nullptr) {
        service_->signOut();
        settings_.setAniListSync(false);
        incoming_text_.clear();
        emit matchesChanged();
        emit incomingChanged();
    }
}

void AniListView::applyChanges() {
    if (service_ != nullptr) {
        service_->applyChanges();
    }
}

void AniListView::retry() {
    if (service_ != nullptr) {
        service_->retry();
    }
}

QVariantList AniListView::changes() const {
    QVariantList rows;
    if (service_ == nullptr) {
        return rows;
    }
    for (const auto& [work, writes] : service_->changes()) {
        for (const auto& write : writes) {
            auto row = workRow(work);
            row.insert(QStringLiteral("anilistTitle"), write.media.title);
            row.insert(QStringLiteral("detail"), changeText(write));
            rows.append(row);
        }
    }
    return rows;
}

QVariantList AniListView::matches() const {
    QVariantList rows;
    if (service_ == nullptr) {
        return rows;
    }
    auto found = service_->matches();
    std::ranges::stable_sort(found, {}, [](const anilist::Service::Found& one) {
        return one.match.state == MatchState::Doubtful  ? 0
               : one.match.state == MatchState::Missing ? 1
                                                        : 2;
    });
    for (const auto& [work, match] : std::as_const(found)) {
        auto row = workRow(work);
        const auto [key, name] = stateName(match.state);
        row.insert(QStringLiteral("state"), key);
        row.insert(QStringLiteral("stateText"), name);
        row.insert(QStringLiteral("anilistTitle"), titleOf(match.parts));
        row.insert(QStringLiteral("anilistDetail"), detailOf(match.parts));
        row.insert(QStringLiteral("page"),
                   match.parts.isEmpty() ? QUrl() : match.parts.first().page);
        row.insert(QStringLiteral("manual"), match.manual);
        rows.append(row);
    }
    return rows;
}

int AniListView::doubtfulCount() const {
    return service_ == nullptr
               ? 0
               : static_cast<int>(std::ranges::count_if(service_->matches(), [](const auto& one) {
                     return one.match.state == MatchState::Doubtful;
                 }));
}

QVariantList AniListView::candidates(const QString& slug) const {
    QVariantList rows;
    if (service_ == nullptr) {
        return rows;
    }
    for (const auto& [work, match] : service_->matches()) {
        if (work.slug == slug) {
            for (const auto& candidate : match.candidates) {
                rows.append(candidateRow(candidate));
            }
        }
    }
    return rows;
}

void AniListView::search(const QString& text) {
    if (service_ == nullptr || text.trimmed().isEmpty()) {
        return;
    }
    searching_ = text;
    search_text_.clear();
    emit searchChanged();
    service_->search(text);
}

void AniListView::link(const QString& slug, const QVariantList& ids) {
    if (service_ != nullptr) {
        QList<int> media;
        for (const auto& id : ids) {
            media.append(id.toInt());
        }
        service_->link(slug, media);
    }
}

void AniListView::exclude(const QString& slug) {
    if (service_ != nullptr) {
        service_->exclude(slug);
    }
}

void AniListView::lookAgain(const QString& slug) {
    if (service_ != nullptr) {
        service_->lookAgain(slug);
    }
}

QVariantList AniListView::incoming() const {
    QVariantList rows;
    if (service_ == nullptr) {
        return rows;
    }
    for (const auto& [work, through] : service_->incoming()) {
        auto row = workRow(work);
        row.insert(QStringLiteral("detail"),
                   work.watchedThrough
                       ? QStringLiteral("Episodio %1 → %2").arg(*work.watchedThrough).arg(through)
                       : QStringLiteral("Hasta el episodio %1").arg(through));
        rows.append(row);
    }
    return rows;
}

QString AniListView::incomingAnswer(bool read) const {
    if (!read) {
        return QStringLiteral("No se pudo leer tu lista de AniList");
    }
    return service_->incoming().isEmpty() ? QStringLiteral("Tu progreso ya está al día")
                                          : QString();
}

void AniListView::checkIncoming() {
    if (service_ == nullptr || checking_incoming_) {
        return;
    }
    checking_incoming_ = true;
    incoming_text_.clear();
    service_->readList();
    if (!service_->isReadingList()) {
        // The comparison has just read it, or there is no session to read it with.
        checking_incoming_ = false;
        incoming_text_ = incomingAnswer(service_->isListKnown());
    }
    emit incomingChanged();
}

void AniListView::bringIncoming() {
    if (service_ == nullptr) {
        return;
    }
    if (const int count = service_->bringProgress(); count > 0) {
        emit incomingChanged();
        emit incomingDone(counted(count, QStringLiteral("episodio marcado como visto"),
                                  QStringLiteral("episodios marcados como vistos")));
    }
}

void AniListView::undoIncoming() {
    if (service_ != nullptr) {
        service_->undoBringProgress();
        emit incomingChanged();
    }
}

bool AniListView::canUndoIncoming() const {
    return service_ != nullptr && service_->canUndo();
}

} // namespace animehub::app
