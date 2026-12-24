#include "update_view.h"

#include "display.h"
#include "update/release_notes.h"

#include <QDate>
#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTime>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <utility>

namespace animehub::app {
namespace {

const auto kIconUpdate = QStringLiteral("e777");
const auto kIconDownload = QStringLiteral("e896");

QString homepage() {
#ifdef ANIMEHUB_HOMEPAGE_URL
    return QStringLiteral(ANIMEHUB_HOMEPAGE_URL);
#else
    return QStringLiteral("https://github.com/duardor968/animehub-desktop");
#endif
}

QUrl fallbackReleasesUrl() {
    return QUrl(homepage() + QStringLiteral("/releases/latest"));
}

QString modeDisplayName(AppSettings::UpdateMode mode) {
    switch (mode) {
    case AppSettings::UpdateMode::Auto:
        return QStringLiteral("Automáticas");
    case AppSettings::UpdateMode::NotifyOnly:
        return QStringLiteral("Solo avisar");
    case AppSettings::UpdateMode::Manual:
        return QStringLiteral("Manuales");
    }
    return QStringLiteral("Automáticas");
}

AppSettings::UpdateMode parsePreviewMode(const QString& mode, AppSettings::UpdateMode fallback) {
    if (mode == u"auto") {
        return AppSettings::UpdateMode::Auto;
    }
    if (mode == u"notify") {
        return AppSettings::UpdateMode::NotifyOnly;
    }
    if (mode == u"manual") {
        return AppSettings::UpdateMode::Manual;
    }
    return fallback;
}

QString formatReleaseDateLabel(const QString& iso_date) {
    const QDate parsed = QDate::fromString(iso_date.trimmed(), Qt::ISODate);
    if (!parsed.isValid()) {
        return {};
    }
    // Pass a reference year different from `parsed.year()` so display::date always includes the
    // year (e.g. "21 dic 2026") while reusing the app's single Spanish month/date formatter.
    const QDate other_year(parsed.year() == 1 ? 2 : parsed.year() - 1, 1, 1);
    return display::date(QDateTime(parsed, QTime(12, 0)), other_year);
}

} // namespace

UpdateView::UpdateView(update::UpdateService& service, AppSettings& settings,
                       std::function<void(const QUrl&)> open_url,
                       std::function<int()> active_downloads, QObject* parent)
    : QObject(parent), service_(service), settings_(settings), open_url_(std::move(open_url)),
      active_downloads_(std::move(active_downloads)),
      raw_release_notes_(update::loadBundledReleaseNotes()),
      notifier_(staticMetaObject, {"releaseNotesChanged"}) {
    rebuildReleaseNotes();
    notifier_.emitChanges(*this); // what every group shows now; nothing listens yet
    connect(&service_, &update::UpdateService::changed, this, &UpdateView::notifyChanges);
    connect(&service_, &update::UpdateService::releaseNotesStateChanged, this,
            &UpdateView::onReleaseNotesStateChanged);
    connect(&settings_, &AppSettings::updateModeChanged, this, &UpdateView::notifyChanges);
}

update::UpdateState UpdateView::effectiveState() const {
    return preview_ ? preview_->state : service_.state();
}

AppSettings::UpdateMode UpdateView::effectiveMode() const {
    return preview_ ? preview_->mode : settings_.updateMode();
}

update::CheckSource UpdateView::effectiveSource() const {
    return preview_ ? preview_->source : service_.lastCheckSource();
}

qint64 UpdateView::effectiveDownloadedBytes() const {
    return preview_ ? preview_->downloadedBytes : service_.downloadedBytes();
}

qint64 UpdateView::effectiveTotalBytes() const {
    return preview_ ? preview_->totalBytes : service_.totalBytes();
}

qint64 UpdateView::effectiveSpeedBytesPerSec() const {
    return preview_ ? preview_->speedBytesPerSec : service_.speedBytesPerSec();
}

qint64 UpdateView::effectiveLastCheckedAtMs() const {
    return preview_ ? preview_->lastCheckedAtMs : service_.lastCheckedAtMs();
}

QString UpdateView::effectiveErrorMessage() const {
    return preview_ ? preview_->errorMessage : service_.errorMessage();
}

QString UpdateView::state() const {
    switch (effectiveState()) {
    case update::UpdateState::Idle:
        return QStringLiteral("uptodate");
    case update::UpdateState::Checking:
        return QStringLiteral("checking");
    case update::UpdateState::Available:
        return QStringLiteral("available");
    case update::UpdateState::Downloading:
        return QStringLiteral("downloading");
    case update::UpdateState::Verifying:
        return QStringLiteral("verifying");
    case update::UpdateState::Ready:
        return QStringLiteral("ready");
    case update::UpdateState::Applying:
        return QStringLiteral("applying");
    case update::UpdateState::Error:
        return QStringLiteral("error");
    }
    return QStringLiteral("uptodate");
}

bool UpdateView::checking() const {
    return effectiveState() == update::UpdateState::Checking;
}

bool UpdateView::busy() const {
    const auto st = effectiveState();
    return st == update::UpdateState::Checking || st == update::UpdateState::Downloading ||
           st == update::UpdateState::Verifying || st == update::UpdateState::Applying;
}

bool UpdateView::available() const {
    return effectiveState() == update::UpdateState::Available;
}

bool UpdateView::downloading() const {
    const auto st = effectiveState();
    return st == update::UpdateState::Downloading || st == update::UpdateState::Verifying;
}

bool UpdateView::ready() const {
    return effectiveState() == update::UpdateState::Ready;
}

bool UpdateView::error() const {
    return effectiveState() == update::UpdateState::Error;
}

bool UpdateView::majorUpdate() const {
    return preview_ ? preview_->majorUpdate : service_.isMajorUpdate();
}

bool UpdateView::manualOnly() const {
    return preview_ ? preview_->manualOnly : service_.requiresManualUpdate();
}

QString UpdateView::targetVersion() const {
    return preview_ ? preview_->targetVersion : service_.availableVersion();
}

QString UpdateView::notes() const {
    return preview_ ? preview_->notes : service_.releaseNotes().trimmed();
}

QUrl UpdateView::releaseUrl() const {
    return preview_ ? preview_->releaseUrl : service_.releaseUrl();
}

QUrl UpdateView::manualDownloadUrl() const {
    if (preview_) {
        return preview_->manualDownloadUrl.isValid() ? preview_->manualDownloadUrl
                                                     : fallbackReleasesUrl();
    }
    if (const auto& manifest = service_.availableManifest(); manifest.has_value()) {
        if (service_.installMode() == update::InstallMode::LinuxDeb && manifest->deb &&
            !manifest->deb->urls.isEmpty()) {
            return manifest->deb->urls.first();
        }
        if (manifest->requiresFullInstaller && manifest->installer &&
            !manifest->installer->urls.isEmpty()) {
            return manifest->installer->urls.first();
        }
        if (manifest->releaseUrl.isValid()) {
            return manifest->releaseUrl;
        }
    }
    return fallbackReleasesUrl();
}

double UpdateView::progress() const {
    const auto st = effectiveState();
    if (st == update::UpdateState::Verifying || st == update::UpdateState::Ready ||
        st == update::UpdateState::Applying) {
        return 1.0;
    }
    if (st != update::UpdateState::Downloading) {
        return 0.0;
    }
    const qint64 total = effectiveTotalBytes();
    if (total <= 0) {
        return 0.0;
    }
    return std::clamp(static_cast<double>(effectiveDownloadedBytes()) / static_cast<double>(total),
                      0.0, 1.0);
}

int UpdateView::progressPercent() const {
    return std::clamp(static_cast<int>(std::lround(progress() * 100.0)), 0, 100);
}

QString UpdateView::sizeText() const {
    const qint64 total = effectiveTotalBytes();
    return total > 0 ? display::bytes(total) : QString();
}

QString UpdateView::progressDetailText() const {
    const auto st = effectiveState();
    if (st == update::UpdateState::Verifying) {
        return QStringLiteral("Verificando…");
    }
    if (st != update::UpdateState::Downloading) {
        return {};
    }
    const qint64 done = std::max<qint64>(0, effectiveDownloadedBytes());
    const qint64 total = effectiveTotalBytes();
    const qint64 speed = effectiveSpeedBytesPerSec();

    QStringList parts;
    if (total > 0) {
        parts.append(display::bytes(done) + QStringLiteral(" de ") + display::bytes(total));
    } else if (done > 0) {
        parts.append(display::bytes(done));
    }
    if (speed > 0) {
        parts.append(display::speed(speed));
    }
    if (total > 0) {
        parts.append(QStringLiteral("%1 %").arg(progressPercent()));
    }
    return parts.join(QStringLiteral(" · "));
}

bool UpdateView::everChecked() const {
    return effectiveLastCheckedAtMs() > 0;
}

QString UpdateView::lastCheckedText() const {
    const QString mode_name = modeDisplayName(effectiveMode());
    const qint64 checked_ms = effectiveLastCheckedAtMs();
    if (checked_ms <= 0) {
        return QStringLiteral("Sin comprobar todavía · %1").arg(mode_name);
    }
    const QDateTime at = QDateTime::fromMSecsSinceEpoch(checked_ms);
    const QDateTime now = QDateTime::currentDateTime();
    if (at.toLocalTime().date() == now.toLocalTime().date()) {
        return QStringLiteral("Última comprobación: hoy a las %1 · %2")
            .arg(display::time(at), mode_name);
    }
    return QStringLiteral("Última comprobación: %1 · %2").arg(display::when(at, now), mode_name);
}

QString UpdateView::readySubtitleText() const {
    if (effectiveMode() == AppSettings::UpdateMode::Auto && !majorUpdate() &&
        effectiveSource() == update::CheckSource::Api) {
        return QStringLiteral("Se instalará al reiniciar o al salir");
    }
    return QStringLiteral("Lista para instalar al reiniciar");
}

QString UpdateView::formatErrorSummary(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("No se pudo comprobar");
    }
    const QString lower = trimmed.toLower();
    if (lower == QStringLiteral("sin conexión")) {
        return QStringLiteral("Sin conexión");
    }
    // Security / allowlist / redirect rejections MUST be checked before network keywords so
    // "Blocked redirect to untrusted host" is never misclassified as offline.
    if (lower.contains(QLatin1StringView("too many redirects"))) {
        return QStringLiteral("Demasiadas redirecciones al descargar la actualización");
    }
    if (lower.contains(QLatin1StringView("redirect"))) {
        return QStringLiteral("Redirección bloqueada por seguridad");
    }
    if (lower.contains(QLatin1StringView("untrusted host")) ||
        lower.contains(QLatin1StringView("outside allowlist")) ||
        lower.contains(QLatin1StringView("security policy")) ||
        lower.contains(QLatin1StringView("not an allowed https")) ||
        lower.contains(QLatin1StringView("no allowed https")) ||
        lower.contains(QLatin1StringView("unsafe file path")) ||
        lower.contains(QLatin1StringView("unsafe solid-tar")) ||
        lower.contains(QLatin1StringView("non-regular tar"))) {
        return QStringLiteral("Origen de actualización bloqueado por seguridad");
    }
    if (lower.contains(QLatin1StringView("revoked key"))) {
        return QStringLiteral("Firma de actualización revocada");
    }
    if (lower.contains(QLatin1StringView("untrusted key"))) {
        return QStringLiteral("Firma de actualización no confiable");
    }
    if (lower.contains(QLatin1StringView("ed25519")) ||
        lower.contains(QLatin1StringView("signature"))) {
        return QStringLiteral("No se pudo verificar la firma de la actualización");
    }
    if (lower.contains(QLatin1StringView("downgrade")) ||
        lower.contains(QLatin1StringView("rollback")) ||
        lower.contains(QLatin1StringView("releaseseq"))) {
        return QStringLiteral("Actualización rechazada por seguridad");
    }
    if (lower.contains(QLatin1StringView("sha-256")) ||
        lower.contains(QLatin1StringView("sha256")) ||
        lower.contains(QLatin1StringView("checksum"))) {
        return QStringLiteral("Falló la verificación de integridad de la actualización");
    }
    if (lower.contains(QLatin1StringView("size mismatch")) ||
        lower.contains(QLatin1StringView("does not match")) ||
        lower.contains(QLatin1StringView("truncated")) ||
        lower.contains(QLatin1StringView("zstd")) ||
        lower.contains(QLatin1StringView("decompress")) ||
        lower.contains(QLatin1StringView("solid-tar")) ||
        lower.contains(QLatin1StringView("ustar")) ||
        lower.contains(QLatin1StringView("pack slice")) ||
        lower.contains(QLatin1StringView("incomplete")) ||
        lower.contains(QLatin1StringView("http 206")) ||
        lower.contains(QLatin1StringView("offset alignment")) ||
        lower.contains(QLatin1StringView("stream consumer aborted")) ||
        lower.contains(QLatin1StringView("unsupported entry encoding"))) {
        return QStringLiteral("El paquete de actualización llegó dañado o incompleto");
    }
    if (lower.contains(QLatin1StringView("no valid .ahpack")) ||
        lower.contains(QLatin1StringView("no valid appimage")) ||
        lower.contains(QLatin1StringView("invalid appimage")) ||
        lower.contains(QLatin1StringView("no download urls")) ||
        lower.contains(QLatin1StringView("no fallback release url"))) {
        return QStringLiteral("No hay un paquete de actualización disponible para este sistema");
    }
    if (lower.contains(QLatin1StringView("manifest")) ||
        lower.contains(QLatin1StringView("desktop release json")) ||
        lower.contains(QLatin1StringView("minupdaterprotocol")) ||
        lower.contains(QLatin1StringView("bridgeversion")) ||
        lower.contains(QLatin1StringView("file entry"))) {
        return QStringLiteral("La información de actualización no es válida");
    }
    if (lower.contains(QLatin1StringView("updater helper"))) {
        return QStringLiteral("No se pudo iniciar el asistente de actualización");
    }
    if (lower.contains(QLatin1StringView("back up")) ||
        lower.contains(QLatin1StringView("backup")) ||
        lower.contains(QLatin1StringView("sqlite"))) {
        return QStringLiteral("No se pudo crear la copia de seguridad previa");
    }
    if (lower.contains(QLatin1StringView("staging")) ||
        lower.contains(QLatin1StringView("could not open")) ||
        lower.contains(QLatin1StringView("could not create")) ||
        lower.contains(QLatin1StringView("failed writing")) ||
        lower.contains(QLatin1StringView("could not commit")) ||
        lower.contains(QLatin1StringView("failed committing")) ||
        lower.contains(QLatin1StringView("read error")) ||
        lower.contains(QLatin1StringView("could not move")) ||
        lower.contains(QLatin1StringView("could not rename")) ||
        lower.contains(QLatin1StringView("could not finalize")) ||
        lower.contains(QLatin1StringView("is missing")) ||
        lower.contains(QLatin1StringView("disk")) ||
        lower.contains(QLatin1StringView("permission"))) {
        return QStringLiteral("No se pudieron guardar los archivos de actualización en el disco");
    }
    static const QRegularExpression kHttpStatus(QStringLiteral("^http\\s+(\\d{3})\\b"));
    if (const auto match = kHttpStatus.match(lower); match.hasMatch()) {
        const int code = match.captured(1).toInt();
        if (code == 404) {
            return QStringLiteral("No se encontró la actualización en el servidor");
        }
        if (code == 407) {
            return QStringLiteral("Error de proxy o autenticación de red");
        }
        if (code == 429) {
            return QStringLiteral("El servidor de actualizaciones pidió esperar");
        }
        if (code >= 500) {
            return QStringLiteral("El servidor de actualizaciones no está disponible");
        }
        return QStringLiteral("El servidor de actualizaciones respondió con error (%1)").arg(code);
    }
    if (lower.contains(QLatin1StringView("proxy")) ||
        lower.contains(QLatin1StringView("http 407"))) {
        return QStringLiteral("Error de proxy o autenticación de red");
    }
    if (lower.contains(QStringLiteral("sin conexión")) ||
        lower.contains(QLatin1StringView("host not found")) ||
        lower.contains(QLatin1StringView("host unreachable")) ||
        lower.contains(QLatin1StringView("unknown host")) ||
        lower.contains(QLatin1StringView("host name was not found")) ||
        (lower.startsWith(QLatin1StringView("host ")) &&
         lower.contains(QLatin1StringView(" not found"))) ||
        lower.contains(QLatin1StringView("remote host closed")) ||
        lower.contains(QLatin1StringView("name resolution")) ||
        lower.contains(QLatin1StringView("connection")) ||
        lower.contains(QLatin1StringView("network")) ||
        lower.contains(QLatin1StringView("timeout")) ||
        lower.contains(QLatin1StringView("timed out")) ||
        lower.contains(QLatin1StringView("unreachable")) ||
        lower.contains(QLatin1StringView("ssl handshake")) ||
        lower.contains(QLatin1StringView("tls")) || lower.contains(QLatin1StringView("socket"))) {
        return QStringLiteral("Sin conexión");
    }
    return QStringLiteral("No se pudo completar la actualización");
}

QString UpdateView::errorDetailText() const {
    return QStringLiteral("%1 · Sigues en la versión %2")
        .arg(formatErrorSummary(effectiveErrorMessage()), service_.currentVersion());
}

bool UpdateView::pillVisible() const {
    const auto mode = effectiveMode();
    if (mode == AppSettings::UpdateMode::Manual) {
        return false;
    }
    const auto st = effectiveState();
    if (mode == AppSettings::UpdateMode::Auto) {
        if (st == update::UpdateState::Ready) {
            return true;
        }
        return st == update::UpdateState::Available && (majorUpdate() || manualOnly());
    }
    // NotifyOnly
    return st == update::UpdateState::Available || st == update::UpdateState::Downloading ||
           st == update::UpdateState::Verifying || st == update::UpdateState::Ready;
}

QString UpdateView::pillIcon() const {
    const auto st = effectiveState();
    if (st == update::UpdateState::Ready) {
        return kIconUpdate;
    }
    if (st == update::UpdateState::Downloading || st == update::UpdateState::Verifying) {
        return kIconDownload;
    }
    if (st == update::UpdateState::Available) {
        return (manualOnly() || majorUpdate()) ? kIconUpdate : kIconDownload;
    }
    return kIconUpdate;
}

QString UpdateView::pillLabel() const {
    const QString ver = targetVersion();
    const auto st = effectiveState();
    if (st == update::UpdateState::Ready) {
        return QStringLiteral("Actualizar a %1").arg(ver);
    }
    if (st == update::UpdateState::Verifying) {
        return QStringLiteral("Verificando %1…").arg(ver);
    }
    if (st == update::UpdateState::Downloading) {
        if (effectiveTotalBytes() > 0) {
            return QStringLiteral("Descargando %1 · %2 %").arg(ver).arg(progressPercent());
        }
        return QStringLiteral("Descargando %1…").arg(ver);
    }
    if (st == update::UpdateState::Available) {
        return QStringLiteral("Nueva versión %1").arg(ver);
    }
    return {};
}

QString UpdateView::pillTooltip() const {
    const QString ver = targetVersion();
    const auto st = effectiveState();
    if (st == update::UpdateState::Ready) {
        return QStringLiteral("Reiniciar y actualizar a %1").arg(ver);
    }
    if (st == update::UpdateState::Verifying) {
        return QStringLiteral("Verificando actualización %1").arg(ver);
    }
    if (st == update::UpdateState::Downloading) {
        const qint64 done = std::max<qint64>(0, effectiveDownloadedBytes());
        const qint64 total = effectiveTotalBytes();
        const qint64 speed = effectiveSpeedBytesPerSec();
        QStringList parts;
        if (total > 0) {
            parts.append(display::bytes(done) + QStringLiteral(" de ") + display::bytes(total));
        }
        if (speed > 0) {
            parts.append(display::speed(speed));
        }
        return parts.isEmpty() ? QStringLiteral("Ver progreso en Ajustes")
                               : parts.join(QStringLiteral(" · "));
    }
    if (st == update::UpdateState::Available) {
        if (manualOnly()) {
            return QStringLiteral("Ver actualización %1 en Ajustes").arg(ver);
        }
        if (majorUpdate()) {
            return QStringLiteral("Ver novedades de %1 en Ajustes").arg(ver);
        }
        const QString sz = sizeText();
        return sz.isEmpty() ? QStringLiteral("Descargar actualización %1").arg(ver)
                            : QStringLiteral("Descargar actualización %1 (%2)").arg(ver, sz);
    }
    return {};
}

int UpdateView::activeDownloadsCount() const {
    if (preview_) {
        return preview_->activeDownloads;
    }
    return active_downloads_ ? std::max(0, active_downloads_()) : 0;
}

QVariantList UpdateView::releaseNotesHistory() const {
    return release_notes_history_;
}

bool UpdateView::hasUnreadReleaseNotes() const {
    return unread_release_count_ > 0;
}

QString UpdateView::unreadReleaseBadge() const {
    if (unread_release_count_ <= 0) {
        return {};
    }
    if (unread_release_count_ == 1) {
        return QStringLiteral("Sin leer");
    }
    return QStringLiteral("%1 sin leer").arg(unread_release_count_);
}

void UpdateView::markReleaseNotesSeen() {
    service_.markReleaseNotesSeen();
}

void UpdateView::setReleaseNotesEntries(QList<update::ReleaseNoteEntry> entries) {
    raw_release_notes_ = std::move(entries);
    has_custom_release_notes_ = true;
    rebuildReleaseNotes();
    emit releaseNotesChanged();
}

void UpdateView::onReleaseNotesStateChanged() {
    if (!has_custom_release_notes_ && raw_release_notes_.isEmpty()) {
        raw_release_notes_ = update::loadBundledReleaseNotes();
    }
    rebuildReleaseNotes();
    emit releaseNotesChanged();
}

void UpdateView::rebuildReleaseNotes() {
    const QString current_str = service_.currentVersion();
    const auto current_ver = update::SemVer::parse(current_str);
    const bool has_valid_current = current_ver.has_value() && current_ver->isValid();
    const QString last_seen_str = service_.lastSeenReleaseVersion();

    struct RankedEntry {
        update::SemVer semver;
        const update::ReleaseNoteEntry* entry = nullptr;
    };

    QList<RankedEntry> ranked;
    ranked.reserve(raw_release_notes_.size());
    QSet<QString> seen_versions;

    for (const update::ReleaseNoteEntry& entry : std::as_const(raw_release_notes_)) {
        const QString source_ver = !entry.version.trimmed().isEmpty() ? entry.version : entry.tag;
        const auto parsed = update::SemVer::parse(source_ver);
        if (!parsed || !parsed->isValid()) {
            continue;
        }
        if (has_valid_current && *parsed > *current_ver) {
            continue;
        }
        const QString canonical = parsed->toString();
        if (seen_versions.contains(canonical)) {
            continue;
        }
        seen_versions.insert(canonical);
        ranked.append(RankedEntry{.semver = *parsed, .entry = &entry});
    }

    std::sort(ranked.begin(), ranked.end(),
              [](const RankedEntry& a, const RankedEntry& b) { return a.semver > b.semver; });

    QVariantList history;
    history.reserve(ranked.size() + 1);
    int unread_count = 0;
    const auto notes_html = [](const QString& text) {
        return update::formatReleaseNotesRichText(
            update::withoutChangesLine(update::withoutVersionLead(text)));
    };
    const auto tag_of = [](const RankedEntry& item) {
        const QString tag = item.entry->tag.trimmed();
        return tag.isEmpty() ? QLatin1Char('v') + item.semver.toString() : tag;
    };
    // Only a published version has a date: that of its tag. GitHub knows nothing of the others.
    const auto published = [](const RankedEntry& item) { return !item.entry->date.isEmpty(); };
    const auto last_published = [&](qsizetype from) {
        const auto found = std::find_if(ranked.cbegin() + from, ranked.cend(), published);
        return found == ranked.cend() ? QString() : tag_of(*found);
    };

    if (const auto next = update::SemVer::parse(targetVersion());
        offersVersion() && !notes().isEmpty() && next && has_valid_current &&
        *next > *current_ver) {
        history.append(QVariantMap{
            {QStringLiteral("version"), next->toString()},
            {QStringLiteral("dateLabel"), QString()},
            {QStringLiteral("notesHtml"), notes_html(notes())},
            {QStringLiteral("changesUrl"),
             update::changesUrl(homepage(), last_published(0), QLatin1Char('v') + next->toString())
                 .toString()},
            {QStringLiteral("isCurrent"), false},
            {QStringLiteral("isNew"), true}});
    }
    for (qsizetype i = 0; i < ranked.size(); ++i) {
        const RankedEntry& item = ranked[i];
        const update::ReleaseNoteEntry& entry = *item.entry;
        const QString canonical = item.semver.toString();
        const QString tag = tag_of(item);
        const bool is_current = has_valid_current && item.semver == *current_ver;
        const bool is_new = update::isReleaseUnread(canonical, last_seen_str, current_str);
        if (is_new) {
            ++unread_count;
        }

        QVariantMap row;
        row.insert(QStringLiteral("version"), canonical);
        row.insert(QStringLiteral("tag"), tag);
        row.insert(QStringLiteral("date"), entry.date);
        row.insert(QStringLiteral("dateLabel"), formatReleaseDateLabel(entry.date));
        row.insert(QStringLiteral("notesHtml"), notes_html(entry.notes));
        row.insert(QStringLiteral("changesUrl"),
                   published(item)
                       ? update::changesUrl(homepage(), last_published(i + 1), tag).toString()
                       : QString());
        row.insert(QStringLiteral("isCurrent"), is_current);
        row.insert(QStringLiteral("isNew"), is_new);
        history.append(std::move(row));
    }

    release_notes_history_ = std::move(history);
    unread_release_count_ = unread_count;
}

void UpdateView::checkNow() {
    if (preview_) {
        return;
    }
    service_.checkNow(true);
}

void UpdateView::downloadNow() {
    if (preview_) {
        return;
    }
    service_.downloadNow();
}

void UpdateView::cancelDownload() {
    if (preview_) {
        return;
    }
    service_.cancelDownload();
}

void UpdateView::requestApply() {
    if (!ready()) {
        return;
    }
    if (activeDownloadsCount() > 0) {
        emit restartConfirmationRequested();
        return;
    }
    applyAndRestart();
}

void UpdateView::applyAndRestart() {
    if (preview_) {
        return;
    }
    service_.applyAndRestart();
}

void UpdateView::openManualDownload() {
    const QUrl url = manualDownloadUrl();
    if (url.isValid() && open_url_) {
        open_url_(url);
    }
}

void UpdateView::handlePillClick() {
    const auto st = effectiveState();
    if (st == update::UpdateState::Ready) {
        requestApply();
        return;
    }
    if (st == update::UpdateState::Downloading || st == update::UpdateState::Verifying) {
        emit openAboutRequested();
        return;
    }
    if (st == update::UpdateState::Available) {
        if (manualOnly() || majorUpdate()) {
            emit openAboutRequested();
        } else {
            downloadNow();
        }
    }
}

void UpdateView::requestRestartConfirmation() {
    emit restartConfirmationRequested();
}

void UpdateView::notifyActiveDownloadsChanged() {
    notifyChanges();
}

void UpdateView::notifyChanges() {
    notifier_.emitChanges(*this);
    if (const auto offered =
            offersVersion() ? targetVersion() + QLatin1Char('\n') + notes() : QString();
        offered != offered_) {
        offered_ = offered;
        rebuildReleaseNotes();
        emit releaseNotesChanged();
    }
}

bool UpdateView::offersVersion() const {
    return available() || downloading() || ready();
}

void UpdateView::previewState(const QString& state_name, const QString& mode_name) {
    if (state_name.isEmpty()) {
        preview_.reset();
        notifyChanges();
        return;
    }
    Preview p;
    p.targetVersion = QStringLiteral("1.1.0");
    p.notes = QStringLiteral("La biblioteca y las descargas, más a mano.\n\n"
                             "## Novedades\n"
                             "- **Biblioteca**: los episodios se arrastran al Explorador, uno o "
                             "varios a la vez.\n\n"
                             "## Mejoras\n"
                             "- **Descargas**: la cola se ordena también con el teclado.\n\n"
                             "## Correcciones\n"
                             "- La cola no se reanudaba al volver la conexión.");
    p.releaseUrl = QUrl(QStringLiteral("https://github.com/duardor968/animehub-desktop/releases/"
                                       "tag/v1.1.0"));
    p.manualDownloadUrl = p.releaseUrl;
    p.lastCheckedAtMs = QDateTime(QDate::currentDate(), QTime(12, 30)).toMSecsSinceEpoch();

    if (state_name == u"uptodate") {
        p.state = update::UpdateState::Idle;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::Auto);
    } else if (state_name == u"available") {
        p.state = update::UpdateState::Available;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::Auto);
        p.totalBytes = 1'400'000;
    } else if (state_name == u"downloading") {
        p.state = update::UpdateState::Downloading;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::Auto);
        p.downloadedBytes = 1'100'000;
        p.totalBytes = 1'400'000;
        p.speedBytesPerSec = 3'800'000;
    } else if (state_name == u"ready") {
        p.state = update::UpdateState::Ready;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::Auto);
        p.downloadedBytes = 1'400'000;
        p.totalBytes = 1'400'000;
    } else if (state_name == u"error") {
        p.state = update::UpdateState::Error;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::Auto);
        p.errorMessage = QStringLiteral("Sin conexión");
    } else if (state_name == u"notify-available") {
        p.state = update::UpdateState::Available;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::NotifyOnly);
        p.totalBytes = 1'400'000;
    } else if (state_name == u"notify-downloading") {
        p.state = update::UpdateState::Downloading;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::NotifyOnly);
        p.downloadedBytes = 1'100'000;
        p.totalBytes = 1'400'000;
        p.speedBytesPerSec = 3'800'000;
    } else if (state_name == u"confirm-restart") {
        p.state = update::UpdateState::Ready;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::Auto);
        p.downloadedBytes = 1'400'000;
        p.totalBytes = 1'400'000;
        p.activeDownloads = 2;
    } else {
        p.state = update::UpdateState::Idle;
        p.mode = parsePreviewMode(mode_name, AppSettings::UpdateMode::Auto);
    }

    preview_ = std::move(p);
    notifyChanges();
}

} // namespace animehub::app
