#include "app_settings.h"

#include "platform/autostart.h"
#include "platform/installed_apps.h"
#include "util/in_pool.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QStandardPaths>
#include <QTime>
#include <QTimeZone>

#include <algorithm>
#include <array>
#include <utility>

namespace animehub::app {
namespace {

const auto kDownloadDirectory = QStringLiteral("downloads/directory");
const auto kProviders = QStringLiteral("downloads/providers");
const auto kDisabledProviders = QStringLiteral("downloads/disabledProviders");
constexpr std::array kAllProviders{api::Provider::Mega, api::Provider::Pixeldrain,
                                   api::Provider::TransferIt, api::Provider::Mp4Upload,
                                   api::Provider::OneFichier};
const auto kDubbed = QStringLiteral("downloads/dubbed");
const auto kConcurrent = QStringLiteral("downloads/concurrent");
constexpr int kMinConcurrent = 1;
constexpr int kMaxConcurrent = 6;
const auto kQueueRunning = QStringLiteral("downloads/queueRunning");
const auto kEnqueueStartsQueue = QStringLiteral("downloads/enqueueStartsQueue");
const auto kLaterStartMs = QStringLiteral("downloads/laterStartMs");
const auto kScheduleMode = QStringLiteral("downloads/scheduleMode");
const auto kScheduleStartMinute = QStringLiteral("downloads/scheduleStartMinute");
const auto kScheduleEndMinute = QStringLiteral("downloads/scheduleEndMinute");
const auto kScheduleDaysMask = QStringLiteral("downloads/scheduleDaysMask");
const auto kScheduleStartAtMs = QStringLiteral("downloads/scheduleStartAtMs");
constexpr int kDefaultScheduleStartMinute = 23 * 60;
constexpr int kDefaultScheduleEndMinute = 7 * 60;
constexpr int kMaxScheduleMinute = 24 * 60 - 1;
const auto kNativeLimitEnabled = QStringLiteral("downloads/nativeLimitEnabled");
const auto kNativeLimitKBps = QStringLiteral("downloads/nativeLimitKBps");
constexpr int kDefaultNativeLimitKBps = 2000;
constexpr int kMinNativeLimitKBps = 1;
constexpr int kMaxNativeLimitKBps = 1'000'000;
const auto kPlayer = QStringLiteral("playback/player");
// Earlier versions only told the system's player from the bundled one.
const auto kSystemPlayer = QStringLiteral("playback/systemPlayer");
// The default player whose suggestion was answered.
const auto kPlayerSuggestionAnswered = QStringLiteral("playback/playerSuggestionAnswered");
// Manually configured player executables on this computer (`playback/playerPaths/<key>`).
const auto kPlayerPathsGroup = QStringLiteral("playback/playerPaths/");
const auto kUserMpvConfig = QStringLiteral("playback/userMpvConfig");
const auto kAnime4k = QStringLiteral("playback/imageEnhancement");
// All of them; off, nothing of AnimeHub is told outside its window.
const auto kNotifications = QStringLiteral("notifications/enabled");
const auto kNotifyEpisodes = QStringLiteral("notifications/episodes");
const auto kNotifyDownloads = QStringLiteral("notifications/downloads");
const auto kIncludeSpinOffs = QStringLiteral("library/includeSpinOffs");
const auto kIncludeAlternatives = QStringLiteral("library/includeAlternatives");
const auto kAniListSync = QStringLiteral("integrations/aniListSync");
const auto kCloseAction = QStringLiteral("window/closeAction");
const auto kTheme = QStringLiteral("ui/theme");
const auto kUpdateMode = QStringLiteral("updates/mode");
const auto kAutoOpenReleaseNotes = QStringLiteral("updates/autoOpenReleaseNotes");
const auto kTrayNoticeShown = QStringLiteral("window/trayNoticeShown");
const auto kJdOfferHidden = QStringLiteral("notices/jdownloaderOfferHidden");
const auto kServersOfferHidden = QStringLiteral("notices/serversOfferHidden");
const auto kJDownloader = QStringLiteral("jdownloader/mode");
const auto kJDownloaderDevice = QStringLiteral("jdownloader/device");
// JDownloader as the engine of every download, and how it was reached then.
const auto kJDownloaderEngine = QStringLiteral("downloads/jdownloader");
const auto kJDownloaderCloud = QStringLiteral("jdownloader/cloudEngine");
const auto kJDownloaderEndpoint = QStringLiteral("jdownloader/endpoint");
const auto kJDownloaderExecutable = QStringLiteral("jdownloader/executable");
const auto kDownloadEpisodesStyle = QStringLiteral("ui/downloadEpisodesStyle");
const auto kScheduleViewMode = QStringLiteral("ui/scheduleViewMode");
const auto kScheduleFollowingOnly = QStringLiteral("ui/scheduleFollowingOnly");

// What changes when `key` does.
QList<void (AppSettings::*)()> signalsFor(const QString& key) {
    using S = AppSettings;
    static const QHash<QString, QList<void (S::*)()>> kSignals{
        {kDownloadDirectory, {&S::downloadDirectoryChanged}},
        {kProviders, {&S::providersChanged}},
        {kDisabledProviders, {&S::providersChanged}},
        {kDubbed, {&S::dubbedChanged}},
        {kConcurrent, {&S::maxConcurrentChanged}},
        {kQueueRunning, {&S::queueRunningChanged}},
        {kEnqueueStartsQueue, {&S::enqueueStartsQueueChanged}},
        {kLaterStartMs, {&S::laterStartChanged}},
        {kScheduleMode, {&S::scheduleChanged}},
        {kScheduleStartMinute, {&S::scheduleChanged}},
        {kScheduleEndMinute, {&S::scheduleChanged}},
        {kScheduleDaysMask, {&S::scheduleChanged}},
        {kScheduleStartAtMs, {&S::scheduleChanged}},
        {kNativeLimitEnabled, {&S::speedLimitChanged}},
        {kNativeLimitKBps, {&S::speedLimitChanged}},
        {kPlayer, {&S::playerChanged, &S::playerSuggestionChanged, &S::playerExecutableChanged}},
        {kPlayerSuggestionAnswered, {&S::playerSuggestionChanged}},
        {kUserMpvConfig, {&S::userMpvConfigChanged}},
        {kAnime4k, {&S::anime4kChanged}},
        {kNotifications, {&S::notificationsChanged}},
        {kNotifyEpisodes, {&S::notificationKindsChanged}},
        {kNotifyDownloads, {&S::notificationKindsChanged}},
        {kIncludeSpinOffs, {&S::relationPolicyChanged}},
        {kIncludeAlternatives, {&S::relationPolicyChanged}},
        {kAniListSync, {&S::aniListSyncChanged}},
        {kCloseAction, {&S::closeActionChanged}},
        {kTheme, {&S::themeChanged}},
        {kUpdateMode, {&S::updateModeChanged}},
        {kAutoOpenReleaseNotes, {&S::autoOpenReleaseNotesChanged}},
        // The servers JDownloader brings depend on how it is reached.
        {kJDownloader, {&S::jdownloaderChanged, &S::providersChanged}},
        {kJDownloaderCloud, {&S::jdownloaderChanged}},
        {kJDownloaderEngine, {&S::jdownloaderChanged}},
        {kJDownloaderEndpoint, {&S::jdownloaderChanged}},
        {kJDownloaderExecutable, {&S::jdownloaderChanged}},
        {kJDownloaderDevice, {&S::jdownloaderDeviceChanged}},
        {kDownloadEpisodesStyle, {&S::downloadEpisodesStyleChanged}},
        {kScheduleViewMode, {&S::scheduleViewModeChanged}},
        {kScheduleFollowingOnly, {&S::scheduleFollowingOnlyChanged}},
    };
    if (key.startsWith(kPlayerPathsGroup)) {
        return {&S::playersChanged, &S::playerChanged, &S::playerExecutableChanged};
    }
    return kSignals.value(key); // notices already shown and the proxy's keys: no property
}

const auto kProxyGroup = QStringLiteral("proxy/");

} // namespace

AppSettings::AppSettings(const QString& path, QString default_download_directory, QObject* parent)
    : QObject(parent), settings_(path, QSettings::IniFormat),
      default_download_directory_(std::move(default_download_directory)) {}

void AppSettings::write(const QString& key, const QVariant& value) {
    if (settings_.value(key) == value) {
        return;
    }
    settings_.setValue(key, value);
    unsynced_ = true;
    for (const auto signal : signalsFor(key)) {
        if (!pending_.contains(signal)) {
            pending_.append(signal);
        }
    }
    if (batch_depth_ == 0) {
        flush();
    }
}

void AppSettings::remove(const QString& key) {
    if (!settings_.contains(key)) {
        return;
    }
    settings_.remove(key);
    unsynced_ = true;
    for (const auto signal : signalsFor(key)) {
        if (!pending_.contains(signal)) {
            pending_.append(signal);
        }
    }
    if (batch_depth_ == 0) {
        flush();
    }
}

void AppSettings::flush() {
    if (std::exchange(unsynced_, false)) {
        settings_.sync();
    }
    for (const auto signal : std::exchange(pending_, {})) {
        emit(this->*signal)();
    }
}

QString AppSettings::downloadDirectory() const {
    if (isolated_)
        return QDir::cleanPath(default_download_directory_);
    return QDir::cleanPath(
        settings_.value(kDownloadDirectory, default_download_directory_).toString());
}

QString AppSettings::nativeDownloadDirectory() const {
    return QDir::toNativeSeparators(downloadDirectory());
}

void AppSettings::setDownloadDirectory(const QString& directory) {
    if (isolated_)
        return;
    if (!directory.isEmpty()) {
        write(kDownloadDirectory, QDir::cleanPath(directory));
        emit downloadDirectoryChosen();
    }
}

QStringList AppSettings::providerOrder() const {
    const auto stored = settings_.value(kProviders).toStringList();
    QStringList order;
    for (const auto& key : stored) {
        const auto provider = api::providerFromKey(key);
        if (provider && downloads::DownloadManager::isNative(*provider) && !order.contains(key)) {
            order.append(key);
        }
    }
    for (const auto provider :
         {api::Provider::Mega, api::Provider::Pixeldrain, api::Provider::TransferIt}) {
        if (!order.contains(api::providerKey(provider))) {
            order.append(api::providerKey(provider));
        }
    }
    return order;
}

void AppSettings::setProviderOrder(const QStringList& order) {
    write(kProviders, order);
}

bool AppSettings::dubbed() const {
    return settings_.value(kDubbed, false).toBool();
}

void AppSettings::setDubbed(bool dubbed) {
    write(kDubbed, dubbed);
}

int AppSettings::maxConcurrent() const {
    bool ok = false;
    const int value = settings_.value(kConcurrent, 2).toInt(&ok);
    return ok ? std::clamp(value, kMinConcurrent, kMaxConcurrent) : 2;
}

void AppSettings::setMaxConcurrent(int count) {
    const int clamped = std::clamp(count, kMinConcurrent, kMaxConcurrent);
    if (clamped == maxConcurrent()) {
        return;
    }
    write(kConcurrent, clamped);
}

bool AppSettings::nativeLimitEnabled() const {
    return settings_.value(kNativeLimitEnabled, false).toBool();
}

void AppSettings::setNativeLimitEnabled(bool enabled) {
    if (enabled == nativeLimitEnabled()) {
        return;
    }
    write(kNativeLimitEnabled, enabled);
}

int AppSettings::nativeLimitKBps() const {
    return std::clamp(settings_.value(kNativeLimitKBps, kDefaultNativeLimitKBps).toInt(),
                      kMinNativeLimitKBps, kMaxNativeLimitKBps);
}

void AppSettings::setNativeLimitKBps(int rate) {
    const int clamped = std::clamp(rate, kMinNativeLimitKBps, kMaxNativeLimitKBps);
    if (clamped == nativeLimitKBps()) {
        return;
    }
    write(kNativeLimitKBps, clamped);
}

QString AppSettings::speedLimitText() const {
    const int kbps = nativeLimitKBps();
    if (kbps < 1000) {
        return QString::number(kbps) + QStringLiteral(" KB/s");
    }
    const int tenths = (kbps + 50) / 100;
    if (tenths % 10 == 0) {
        return QString::number(tenths / 10) + QStringLiteral(" MB/s");
    }
    static const QLocale kSpanish(QLocale::Spanish, QLocale::Spain);
    return kSpanish.toString(static_cast<double>(tenths) / 10.0, 'f', 1) + QStringLiteral(" MB/s");
}

const QList<platform::PlayerApp>& AppSettings::installedPlayers() const {
    if (!installed_players_) {
        installed_players_ = player_source_.installed();
    }
    return *installed_players_;
}

void AppSettings::setPlayerSource(PlayerSource source) {
    player_source_ = std::move(source);
    refreshPlayers();
}

void AppSettings::setPlayerExecutablePicker(PlayerExecutablePicker picker) {
    player_source_.pickExecutable = std::move(picker);
}

void AppSettings::refreshPlayers() {
    installed_players_.reset();
    player_executable_error_.clear();
    player_executable_error_key_.clear();
    emit playersChanged();
    emit playerChanged();
    emit playerExecutableChanged();
    util::inPool(this, player_source_.byDefault,
                 [this](const std::optional<platform::PlayerApp>& player) {
                     if (default_player_ != player) {
                         default_player_ = player;
                         emit playersChanged(); // what the system's option does
                     }
                     emit playerSuggestionChanged();
                 });
}

QString AppSettings::playerPath(const QString& key) const {
    const auto id = platform::playerFromKey(key);
    if (!id || *id == platform::PlayerId::Mpv) {
        return {};
    }
    return settings_.value(kPlayerPathsGroup + platform::playerKey(*id)).toString().trimmed();
}

std::optional<platform::PlayerApp>
AppSettings::resolvedExternalPlayer(platform::PlayerId id) const {
    const auto manual = playerPath(platform::playerKey(id));
    if (!manual.isEmpty()) {
        if (platform::identifyPlayerExecutable(manual) == id) {
            return platform::PlayerApp{
                .id = id, .program = QDir::cleanPath(QFileInfo(manual).absoluteFilePath())};
        }
        return std::nullopt;
    }
    const auto& detected = installedPlayers();
    const auto it = std::ranges::find(detected, id, &platform::PlayerApp::id);
    return it != detected.cend() ? std::optional(*it) : std::nullopt;
}

QString AppSettings::player() const {
    const auto stored = settings_.value(kPlayer).toString();
    if (stored == u"mpv" || stored == u"system") {
        return stored;
    }
    if (stored.isEmpty()) {
        return settings_.value(kSystemPlayer, false).toBool() ? QStringLiteral("system")
                                                              : QStringLiteral("mpv");
    }
    if (const auto id = platform::playerFromKey(stored); id && *id != platform::PlayerId::Mpv) {
        if (platform::supportedPlayers().contains(*id) ||
            std::ranges::any_of(installedPlayers(),
                                [id](const platform::PlayerApp& app) { return app.id == *id; })) {
            return stored;
        }
    }
    return QStringLiteral("system");
}

void AppSettings::setPlayer(const QString& player) {
    if (player.isEmpty()) {
        return;
    }
    const auto options = playerOptions();
    if (std::ranges::none_of(options, [&player](const QVariant& option) {
            const auto map = option.toMap();
            return !map.value(QStringLiteral("header")).toBool() &&
                   map.value(QStringLiteral("key")).toString() == player;
        })) {
        return;
    }
    const bool cleared_error = !player_executable_error_.isEmpty();
    player_executable_error_.clear();
    player_executable_error_key_.clear();
    const Batch batch(*this);
    dismissPlayerSuggestion();
    write(kPlayer, player);
    if (cleared_error && !pending_.contains(&AppSettings::playerExecutableChanged)) {
        pending_.append(&AppSettings::playerExecutableChanged);
    }
}

QVariantList AppSettings::playerOptions() const {
    const auto option = [](const QString& key, const QString& name, const QString& detail,
                           const QString& row_detail, bool ready, bool external,
                           bool header = false) {
        return QVariantMap{
            {QStringLiteral("key"), key},       {QStringLiteral("name"), name},
            {QStringLiteral("detail"), detail}, {QStringLiteral("rowDetail"), row_detail},
            {QStringLiteral("ready"), ready},   {QStringLiteral("external"), external},
            {QStringLiteral("header"), header}};
    };
    const auto does = [](platform::PlayerId id) {
        return id == platform::PlayerId::Showtime
                   ? QStringLiteral("Guarda el minuto, con un solo episodio cada vez")
                   : QStringLiteral("Guarda el minuto y sigue con los siguientes episodios");
    };
#ifdef Q_OS_WIN
    const auto mpv = QStringLiteral("Incluido (mpv)");
#else
    const auto mpv = QStringLiteral("mpv");
#endif
    const auto mpv_detail = does(platform::PlayerId::Mpv);
    QVariantList options{option(QStringLiteral("mpv"), mpv, mpv_detail, mpv_detail, true, false)};

    const auto supported = platform::supportedPlayers();
    QList<platform::PlayerId> undetected;
    for (const auto id : supported) {
        if (resolvedExternalPlayer(id)) {
            const auto text = does(id);
            options.append(
                option(platform::playerKey(id), platform::playerName(id), text, text, true, true));
        } else {
            undetected.append(id);
        }
    }
    for (const auto& app : installedPlayers()) {
        if (app.id != platform::PlayerId::Mpv && !supported.contains(app.id) &&
            resolvedExternalPlayer(app.id)) {
            const auto text = does(app.id);
            options.append(option(platform::playerKey(app.id), platform::playerName(app.id), text,
                                  text, true, true));
        }
    }
    // One AnimeHub can follow is followed there too.
    const auto system_detail = default_player_
                                   ? platform::playerName(default_player_->id) +
                                         QStringLiteral(" · ") + does(default_player_->id)
                                   : QStringLiteral("Abrir un episodio lo marca como visto");
    options.append(option(QStringLiteral("system"), QStringLiteral("Aplicación predeterminada"),
                          system_detail, system_detail, true, false));
    if (!undetected.isEmpty()) {
        options.append(
            option({}, QStringLiteral("Compatibles (no detectados)"), {}, {}, false, false, true));
        for (const auto id : undetected) {
            options.append(option(platform::playerKey(id), platform::playerName(id),
                                  QStringLiteral("No detectado · indicar ejecutable"), does(id),
                                  false, true));
        }
    }
    return options;
}

QVariantMap AppSettings::playerExecutable() const {
    const auto current = player();
    if (current == u"mpv" || current == u"system") {
        return {};
    }
    const auto id = platform::playerFromKey(current);
    if (!id || *id == platform::PlayerId::Mpv) {
        return {};
    }
    const auto key = platform::playerKey(*id);
    const auto name = platform::playerName(*id);
    const auto manual = playerPath(key);
    const auto& detected = installedPlayers();
    const auto auto_it = std::ranges::find(detected, *id, &platform::PlayerApp::id);

    QString state;
    QString detail;
    bool ready = false;
    bool warning = false;
    const bool has_custom = !manual.isEmpty();
    if (has_custom) {
        const auto native = QDir::toNativeSeparators(manual);
        if (platform::identifyPlayerExecutable(manual) == *id) {
            state = QStringLiteral("manual");
            detail = QStringLiteral("Ruta manual · %1").arg(native);
            ready = true;
        } else {
            state = QStringLiteral("manual-missing");
            detail = QStringLiteral("No se encuentra el ejecutable guardado · %1").arg(native);
            warning = true;
        }
    } else if (auto_it != detected.cend()) {
        state = QStringLiteral("auto");
        if (!auto_it->flatpakId.isEmpty()) {
            detail =
                QStringLiteral("Detectado automáticamente · Flatpak (%1)").arg(auto_it->flatpakId);
        } else if (!auto_it->program.isEmpty()) {
            detail = QStringLiteral("Detectado automáticamente · %1")
                         .arg(QDir::toNativeSeparators(auto_it->program));
        } else {
            detail = QStringLiteral("Detectado automáticamente");
        }
        ready = true;
    } else {
        state = QStringLiteral("missing");
        detail = QStringLiteral("No detectado · elige su ejecutable para usarlo");
        warning = true;
    }
    const auto error = player_executable_error_key_ == key ? player_executable_error_ : QString();
    return {{QStringLiteral("key"), key},
            {QStringLiteral("name"), name},
            {QStringLiteral("state"), state},
            {QStringLiteral("detail"), detail},
            {QStringLiteral("ready"), ready},
            {QStringLiteral("warning"), warning},
            {QStringLiteral("hasCustomPath"), has_custom},
            {QStringLiteral("path"), manual},
            {QStringLiteral("error"), error}};
}

bool AppSettings::choosePlayerExecutable(const QString& key) {
    const auto id = platform::playerFromKey(key);
    if (!id || *id == platform::PlayerId::Mpv || !player_source_.pickExecutable) {
        return false;
    }
    QString initial_dir;
    if (const auto manual = playerPath(platform::playerKey(*id)); !manual.isEmpty()) {
        const QFileInfo info(manual);
        if (info.dir().exists()) {
            initial_dir = info.dir().absolutePath();
        }
    } else {
        const auto& detected = installedPlayers();
        if (const auto it = std::ranges::find(detected, *id, &platform::PlayerApp::id);
            it != detected.cend() && it->flatpakId.isEmpty() && !it->program.isEmpty()) {
            const QFileInfo info(it->program);
            if (info.dir().exists()) {
                initial_dir = info.dir().absolutePath();
            }
        }
    }
    const auto picked = player_source_.pickExecutable(*id, initial_dir);
    if (picked.trimmed().isEmpty()) {
        return false;
    }
    return setPlayerExecutable(platform::playerKey(*id), picked);
}

bool AppSettings::setPlayerExecutable(const QString& key, const QString& path) {
    const auto id = platform::playerFromKey(key);
    if (!id || *id == platform::PlayerId::Mpv) {
        return false;
    }
    const auto local = path.startsWith(u"file:") ? QUrl(path).toLocalFile() : path;
    const auto trimmed = local.trimmed();
    if (trimmed.isEmpty()) {
        return false;
    }
    const auto canonical_key = platform::playerKey(*id);
    const auto fail = [this, &canonical_key](const QString& message) {
        if (player_executable_error_key_ != canonical_key || player_executable_error_ != message) {
            player_executable_error_key_ = canonical_key;
            player_executable_error_ = message;
            emit playerExecutableChanged();
        }
        return false;
    };
    const QFileInfo info(trimmed);
    if (!info.isFile()) {
        return fail(QStringLiteral("No se encuentra el archivo elegido."));
    }
#ifndef Q_OS_WIN
    if (!info.isExecutable()) {
        return fail(QStringLiteral("El archivo elegido no tiene permisos de ejecución."));
    }
#endif
    const auto identified = platform::identifyPlayerExecutable(info.absoluteFilePath());
    if (!identified) {
        return fail(
            QStringLiteral("Ese archivo no corresponde a %1.").arg(platform::playerName(*id)));
    }
    if (*identified != *id) {
        return fail(QStringLiteral("Ese ejecutable corresponde a %1, no a %2.")
                        .arg(platform::playerName(*identified), platform::playerName(*id)));
    }
    const auto clean = QDir::cleanPath(info.absoluteFilePath());
    player_executable_error_.clear();
    player_executable_error_key_.clear();
    const Batch batch(*this);
    write(kPlayerPathsGroup + canonical_key, clean);
    for (const auto signal : {&AppSettings::playersChanged, &AppSettings::playerChanged,
                              &AppSettings::playerExecutableChanged}) {
        if (!pending_.contains(signal)) {
            pending_.append(signal);
        }
    }
    return true;
}

void AppSettings::resetPlayerExecutable(const QString& key) {
    const auto id = platform::playerFromKey(key);
    if (!id || *id == platform::PlayerId::Mpv) {
        return;
    }
    const bool cleared_error = !player_executable_error_.isEmpty();
    player_executable_error_.clear();
    player_executable_error_key_.clear();
    const Batch batch(*this);
    remove(kPlayerPathsGroup + platform::playerKey(*id));
    if (cleared_error && !pending_.contains(&AppSettings::playerExecutableChanged)) {
        pending_.append(&AppSettings::playerExecutableChanged);
    }
}

void AppSettings::clearPlayerExecutableError() {
    if (player_executable_error_.isEmpty() && player_executable_error_key_.isEmpty()) {
        return;
    }
    player_executable_error_.clear();
    player_executable_error_key_.clear();
    emit playerExecutableChanged();
}

QVariantMap AppSettings::playerSuggestion() const {
    const auto current = player();
    if (current == u"system") {
        return {}; // that player is the one in use
    }
    const auto& app = default_player_;
    if (!app || settings_.value(kPlayerSuggestionAnswered) == platform::playerKey(app->id)) {
        return {};
    }
    const auto name = platform::playerName(app->id);
    auto text = QStringLiteral("%1 es tu reproductor predeterminado");
    if (app->id == platform::PlayerId::Mpv) {
#ifdef Q_OS_WIN
        // The user's own mpv, apart from the bundled one.
        text = QStringLiteral("Tu %1, con tu configuración, es el reproductor predeterminado");
#else
        return {}; // the system's mpv is the one "mpv" uses
#endif
    } else if (app->id == platform::PlayerId::Showtime) {
        text = QStringLiteral("%1 es tu reproductor predeterminado, con un solo episodio cada vez");
    } else if (platform::playerKey(app->id) == current) {
        return {};
    }
    return {{QStringLiteral("text"), text.arg(name)},
            {QStringLiteral("action"), QStringLiteral("Usar %1").arg(name)},
            {QStringLiteral("dismiss"), QStringLiteral("No volver a mostrar")}};
}

void AppSettings::acceptPlayerSuggestion() {
    if (playerSuggestion().isEmpty()) {
        return;
    }
    // The user's own mpv is only reached as the system's player.
    const auto id = default_player_->id;
    setPlayer(id == platform::PlayerId::Mpv ? QStringLiteral("system") : platform::playerKey(id));
}

void AppSettings::dismissPlayerSuggestion() {
    if (!playerSuggestion().isEmpty()) {
        write(kPlayerSuggestionAnswered, platform::playerKey(default_player_->id));
    }
}

AppSettings::PlayerChoice AppSettings::playerChoice() {
    installed_players_.reset(); // one may have gone since
    const auto chosen = player();
    if (chosen == u"mpv") {
        return {};
    }
    if (chosen == u"system") {
        return {.kind = playback::PlayerKind::System, .app = {}};
    }
    if (const auto id = platform::playerFromKey(chosen); id && *id != platform::PlayerId::Mpv) {
        if (auto app = resolvedExternalPlayer(*id)) {
            return {.kind = playback::PlayerKind::App, .app = std::move(app)};
        }
        return {.kind = playback::PlayerKind::App,
                .app = platform::PlayerApp{.id = *id, .program = {}}};
    }
    return {.kind = playback::PlayerKind::System, .app = {}};
}

bool AppSettings::userMpvConfig() const {
    return settings_.value(kUserMpvConfig, false).toBool();
}

void AppSettings::setUserMpvConfig(bool enabled) {
    write(kUserMpvConfig, enabled);
}

QString AppSettings::anime4k() const {
    const auto stored = settings_.value(kAnime4k).toString();
    return stored == u"fast" || stored == u"quality" ? stored : QStringLiteral("off");
}

void AppSettings::setAnime4k(const QString& preset) {
    if (preset == u"off" || preset == u"fast" || preset == u"quality") {
        write(kAnime4k, preset);
    }
}

bool AppSettings::notifications() const {
    return settings_.value(kNotifications, true).toBool();
}

void AppSettings::setNotifications(bool enabled) {
    write(kNotifications, enabled);
}

bool AppSettings::notifyEpisodes() const {
    return settings_.value(kNotifyEpisodes, true).toBool();
}

void AppSettings::setNotifyEpisodes(bool enabled) {
    write(kNotifyEpisodes, enabled);
}

bool AppSettings::notifyDownloads() const {
    return settings_.value(kNotifyDownloads, true).toBool();
}

void AppSettings::setNotifyDownloads(bool enabled) {
    write(kNotifyDownloads, enabled);
}

bool AppSettings::aniListSync() const {
    return settings_.value(kAniListSync, false).toBool();
}

void AppSettings::setAniListSync(bool enabled) {
    if (enabled != aniListSync()) {
        write(kAniListSync, enabled);
    }
}

QString AppSettings::startCommand() const {
    auto command = QLatin1Char('"') + QDir::toNativeSeparators(platform::launcherPath()) +
                   QStringLiteral("\" --tray");
    const QDir data = QFileInfo(settings_.fileName()).absoluteDir();
    if (!portable_ &&
        data != QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))) {
        command += QStringLiteral(" --data-dir \"") +
                   QDir::toNativeSeparators(data.absolutePath()) + QLatin1Char('"');
    }
    return command;
}

bool AppSettings::startWithWindows() const {
    if (isolated_)
        return false;
    return platform::autostartCommand(platform::autostartLocation(portable_), portable_)
               .compare(startCommand(), Qt::CaseInsensitive) == 0;
}

void AppSettings::followStartEntry() {
    if (isolated_ || !portable_)
        return;
    const auto location = platform::autostartLocation(portable_);
    if (!platform::autostartCommand(location, portable_).isEmpty() && !startWithWindows())
        platform::setAutostartCommand(startCommand(), location, portable_);
}

void AppSettings::setStartWithWindows(bool enabled) {
    if (isolated_)
        return;
    if (enabled == startWithWindows()) {
        return;
    }
    platform::setAutostartCommand(enabled ? startCommand() : QString(),
                                  platform::autostartLocation(portable_), portable_);
    emit startWithWindowsChanged();
}

AppSettings::CloseAction AppSettings::closeAction() const {
    const auto value = settings_.value(kCloseAction).toString();
    if (value == u"tray") {
        return CloseAction::Tray;
    }
    if (value == u"quit") {
        return CloseAction::Quit;
    }
    return CloseAction::Ask;
}

void AppSettings::setCloseAction(CloseAction action) {
    write(kCloseAction, action == CloseAction::Tray   ? QStringLiteral("tray")
                        : action == CloseAction::Quit ? QStringLiteral("quit")
                                                      : QStringLiteral("ask"));
}

AppSettings::Theme AppSettings::theme() const {
    const auto value = settings_.value(kTheme).toString();
    return value == u"light" ? Theme::Light : value == u"system" ? Theme::System : Theme::Dark;
}

void AppSettings::setTheme(Theme theme) {
    write(kTheme, theme == Theme::Light    ? QStringLiteral("light")
                  : theme == Theme::System ? QStringLiteral("system")
                                           : QStringLiteral("dark"));
}

AppSettings::UpdateMode AppSettings::updateMode() const {
    if (isolated_) {
        return UpdateMode::Auto;
    }
    const auto value = settings_.value(kUpdateMode).toString();
    if (value == u"notify") {
        return UpdateMode::NotifyOnly;
    }
    if (value == u"manual") {
        return UpdateMode::Manual;
    }
    return UpdateMode::Auto;
}

void AppSettings::setUpdateMode(UpdateMode mode) {
    if (isolated_) {
        return;
    }
    write(kUpdateMode, mode == UpdateMode::NotifyOnly ? QStringLiteral("notify")
                       : mode == UpdateMode::Manual   ? QStringLiteral("manual")
                                                      : QStringLiteral("auto"));
}

bool AppSettings::trayNoticeShown() const {
    return settings_.value(kTrayNoticeShown, false).toBool();
}

void AppSettings::setTrayNoticeShown() {
    write(kTrayNoticeShown, true);
}

bool AppSettings::jdownloaderOfferHidden() const {
    return settings_.value(kJdOfferHidden, false).toBool();
}

void AppSettings::hideJdownloaderOffer() {
    write(kJdOfferHidden, true);
}

bool AppSettings::serversOfferHidden() const {
    return settings_.value(kServersOfferHidden, false).toBool();
}

void AppSettings::hideServersOffer() {
    write(kServersOfferHidden, true);
}

AppSettings::JDownloader AppSettings::jdownloader() const {
    // As the engine it was reached the way its own setting said.
    if (settings_.value(kJDownloaderEngine, false).toBool()) {
        return settings_.value(kJDownloaderCloud, false).toBool() ? JDownloader::Remote
                                                                  : JDownloader::Local;
    }
    const auto value = settings_.value(kJDownloader).toString();
    if (value == u"local") {
        return JDownloader::Local;
    }
    if (value == u"remote") {
        return JDownloader::Remote;
    }
    return JDownloader::Off;
}

void AppSettings::setJdownloader(JDownloader mode) {
    const Batch batch(*this);
    write(kJDownloader, mode == JDownloader::Local    ? QStringLiteral("local")
                        : mode == JDownloader::Remote ? QStringLiteral("remote")
                                                      : QStringLiteral("off"));
    write(kJDownloaderCloud, mode == JDownloader::Remote);
    if (mode != JDownloader::Off) {
        return;
    }
    write(kJDownloaderEngine, false);
    // Without JDownloader only MEGA, Pixeldrain and transfer.it download: one of them stays on.
    if (auto disabled = disabledProviders(); !anyUsable(disabled)) {
        disabled.removeAll(providerOrder().first());
        write(kDisabledProviders, disabled);
    }
}

QString AppSettings::jdownloaderDevice() const {
    return settings_.value(kJDownloaderDevice).toString();
}

void AppSettings::setJdownloaderDevice(const QString& id) {
    write(kJDownloaderDevice, id);
}

QString AppSettings::downloadEpisodesStyle() const {
    const auto stored = settings_.value(kDownloadEpisodesStyle).toString();
    return stored == u"compact" ? stored : QStringLiteral("cards");
}

void AppSettings::setDownloadEpisodesStyle(const QString& style) {
    write(kDownloadEpisodesStyle,
          style == u"compact" ? QStringLiteral("compact") : QStringLiteral("cards"));
}

QString AppSettings::scheduleViewMode() const {
    const auto stored = settings_.value(kScheduleViewMode).toString();
    return stored == u"week" ? stored : QStringLiteral("day");
}

void AppSettings::setScheduleViewMode(const QString& mode) {
    write(kScheduleViewMode, mode == u"week" ? QStringLiteral("week") : QStringLiteral("day"));
}

bool AppSettings::scheduleFollowingOnly() const {
    return settings_.value(kScheduleFollowingOnly, false).toBool();
}

void AppSettings::setScheduleFollowingOnly(bool followingOnly) {
    write(kScheduleFollowingOnly, followingOnly);
}

bool AppSettings::autoOpenReleaseNotes() const {
    return settings_.value(kAutoOpenReleaseNotes, false).toBool();
}

void AppSettings::setAutoOpenReleaseNotes(bool enabled) {
    if (enabled == autoOpenReleaseNotes()) {
        return;
    }
    write(kAutoOpenReleaseNotes, enabled);
}

bool AppSettings::includeSpinOffs() const {
    return settings_.value(kIncludeSpinOffs, false).toBool();
}

void AppSettings::setIncludeSpinOffs(bool enabled) {
    if (enabled == includeSpinOffs()) {
        return;
    }
    write(kIncludeSpinOffs, enabled);
}

bool AppSettings::includeAlternatives() const {
    return settings_.value(kIncludeAlternatives, false).toBool();
}

void AppSettings::setIncludeAlternatives(bool enabled) {
    if (enabled == includeAlternatives()) {
        return;
    }
    write(kIncludeAlternatives, enabled);
}

bool AppSettings::queueRunning() const {
    return settings_.value(kQueueRunning, true).toBool();
}

void AppSettings::setQueueRunning(bool running) {
    if (running == queueRunning()) {
        return;
    }
    write(kQueueRunning, running);
}

bool AppSettings::enqueueStartsQueue() const {
    return settings_.value(kEnqueueStartsQueue, true).toBool();
}

void AppSettings::setEnqueueStartsQueue(bool enabled) {
    if (enabled == enqueueStartsQueue()) {
        return;
    }
    write(kEnqueueStartsQueue, enabled);
}

QDateTime AppSettings::laterStart() const {
    bool ok = false;
    const qint64 ms = settings_.value(kLaterStartMs).toLongLong(&ok);
    return ok && ms > 0 ? QDateTime::fromMSecsSinceEpoch(ms) : QDateTime();
}

void AppSettings::setLaterStart(const QDateTime& at) {
    const qint64 ms = at.isValid() ? at.toMSecsSinceEpoch() : 0;
    if (ms != settings_.value(kLaterStartMs, qint64{0}).toLongLong()) {
        write(kLaterStartMs, ms);
    }
}

int AppSettings::scheduleMode() const {
    bool ok = false;
    const int raw = settings_.value(kScheduleMode, 0).toInt(&ok);
    return (ok && raw >= 0 && raw <= 2) ? raw : 0;
}

void AppSettings::setScheduleMode(int mode) {
    const int sanitized = (mode >= 0 && mode <= 2) ? mode : 0;
    if (sanitized == scheduleMode()) {
        return;
    }
    write(kScheduleMode, sanitized);
}

int AppSettings::scheduleStartMinute() const {
    bool ok = false;
    const int raw = settings_.value(kScheduleStartMinute, kDefaultScheduleStartMinute).toInt(&ok);
    return ok ? std::clamp(raw, 0, kMaxScheduleMinute) : kDefaultScheduleStartMinute;
}

void AppSettings::setScheduleStartMinute(int minute) {
    const int clamped = std::clamp(minute, 0, kMaxScheduleMinute);
    if (clamped == scheduleStartMinute()) {
        return;
    }
    write(kScheduleStartMinute, clamped);
}

int AppSettings::scheduleEndMinute() const {
    bool ok = false;
    const int raw = settings_.value(kScheduleEndMinute, kDefaultScheduleEndMinute).toInt(&ok);
    return ok ? std::clamp(raw, 0, kMaxScheduleMinute) : kDefaultScheduleEndMinute;
}

void AppSettings::setScheduleEndMinute(int minute) {
    const int clamped = std::clamp(minute, 0, kMaxScheduleMinute);
    if (clamped == scheduleEndMinute()) {
        return;
    }
    write(kScheduleEndMinute, clamped);
}

int AppSettings::scheduleDaysMask() const {
    bool ok = false;
    const int raw =
        settings_.value(kScheduleDaysMask, static_cast<int>(downloads::kAllDaysMask)).toInt(&ok);
    const int masked = ok ? (raw & static_cast<int>(downloads::kAllDaysMask))
                          : static_cast<int>(downloads::kAllDaysMask);
    return masked == 0 ? static_cast<int>(downloads::kAllDaysMask) : masked;
}

void AppSettings::setScheduleDaysMask(int mask) {
    const int sanitized = mask & static_cast<int>(downloads::kAllDaysMask);
    if (sanitized == 0 || sanitized == scheduleDaysMask()) {
        return;
    }
    write(kScheduleDaysMask, sanitized);
}

qint64 AppSettings::scheduleStartAtMs() const {
    bool ok = false;
    const qint64 value = settings_.value(kScheduleStartAtMs, qint64{0}).toLongLong(&ok);
    return ok && value > 0 ? value : qint64{0};
}

void AppSettings::setScheduleStartAtMs(qint64 epochMs) {
    const qint64 sanitized = epochMs > 0 ? epochMs : qint64{0};
    if (sanitized == scheduleStartAtMs()) {
        return;
    }
    write(kScheduleStartAtMs, sanitized);
}

downloads::DownloadSchedule AppSettings::downloadSchedule() const {
    const int raw_mode = scheduleMode();
    const auto mode = raw_mode == 1   ? downloads::ScheduleMode::Window
                      : raw_mode == 2 ? downloads::ScheduleMode::StartAt
                                      : downloads::ScheduleMode::Always;
    const qint64 start_at_ms = scheduleStartAtMs();
    return {.mode = mode,
            .startMinute = scheduleStartMinute(),
            .endMinute = scheduleEndMinute(),
            .daysMask = static_cast<quint8>(scheduleDaysMask()),
            .startAtUtc = start_at_ms > 0
                              ? QDateTime::fromMSecsSinceEpoch(start_at_ms, QTimeZone::UTC)
                              : QDateTime()};
}

void AppSettings::clearOneShotSchedule() {
    const Batch batch(*this);
    if (scheduleStartAtMs() != 0) {
        write(kScheduleStartAtMs, qint64{0});
    }
    if (scheduleMode() == 2) {
        write(kScheduleMode, 0);
    }
}

void AppSettings::setScheduleAlways() {
    const Batch batch(*this);
    if (scheduleStartAtMs() != 0) {
        write(kScheduleStartAtMs, qint64{0});
    }
    if (scheduleMode() != 0) {
        write(kScheduleMode, 0);
    }
}

void AppSettings::setScheduleWindow(int startMinute, int endMinute, int daysMask) {
    const int clamped_start = std::clamp(startMinute, 0, kMaxScheduleMinute);
    const int clamped_end = std::clamp(endMinute, 0, kMaxScheduleMinute);
    const int masked_days = daysMask & static_cast<int>(downloads::kAllDaysMask);
    const int clamped_days =
        masked_days == 0 ? static_cast<int>(downloads::kAllDaysMask) : masked_days;
    const Batch batch(*this);
    if (scheduleStartMinute() != clamped_start) {
        write(kScheduleStartMinute, clamped_start);
    }
    if (scheduleEndMinute() != clamped_end) {
        write(kScheduleEndMinute, clamped_end);
    }
    if (scheduleDaysMask() != clamped_days) {
        write(kScheduleDaysMask, clamped_days);
    }
    if (scheduleStartAtMs() != 0) {
        write(kScheduleStartAtMs, qint64{0});
    }
    if (scheduleMode() != 1) {
        write(kScheduleMode, 1);
    }
}

void AppSettings::setScheduleStartAt(qint64 epochMs) {
    const Batch batch(*this);
    setScheduleStartAtMs(epochMs);
    setScheduleMode(2);
}

QStringList AppSettings::disabledProviders() const {
    // 1Fichier limits free downloads hard: off until the user turns it on, as on the web.
    return settings_
        .value(kDisabledProviders, QStringList{api::providerKey(api::Provider::OneFichier)})
        .toStringList();
}

bool AppSettings::usable(api::Provider provider) const {
    return downloads::DownloadManager::isNative(provider) || jdownloader() != JDownloader::Off;
}

bool AppSettings::anyUsable(const QStringList& disabled) const {
    return std::ranges::any_of(kAllProviders, [&](api::Provider provider) {
        return usable(provider) && !disabled.contains(api::providerKey(provider));
    });
}

void AppSettings::setDisabledProviders(const QStringList& keys) {
    QStringList known;
    for (const auto& key : keys) {
        if (api::providerFromKey(key) && !known.contains(key))
            known.append(key);
    }
    if (anyUsable(known)) {
        write(kDisabledProviders, known);
    }
}

QVariantList AppSettings::providerSwitches() const {
    const auto disabled = disabledProviders();
    const auto on = [&](api::Provider provider) {
        return usable(provider) && !disabled.contains(api::providerKey(provider));
    };
    const auto count = std::ranges::count_if(kAllProviders, on);
    QVariantList switches;
    for (const auto provider : kAllProviders) {
        const bool checked = on(provider);
        const bool last = checked && count == 1;
        switches.append(QVariantMap{
            {QStringLiteral("key"), api::providerKey(provider)},
            {QStringLiteral("name"), api::providerLabel(provider)},
            {QStringLiteral("direct"), downloads::DownloadManager::isNative(provider)},
            {QStringLiteral("checked"), checked},
            {QStringLiteral("enabled"), usable(provider) && !last},
            {QStringLiteral("reason"), !usable(provider) ? QStringLiteral("Necesita JDownloader")
                                       : last            ? QStringLiteral("Al menos un servidor")
                                                         : QString()}});
    }
    return switches;
}

void AppSettings::setProviderEnabled(const QString& key, bool enabled) {
    auto disabled = disabledProviders();
    disabled.removeAll(key);
    if (!enabled) {
        disabled.append(key);
    }
    setDisabledProviders(disabled);
}

QList<api::Provider> AppSettings::providers() const {
    // The natives in the user's order, then the others.
    auto order = providerOrder();
    for (const auto provider : kAllProviders) {
        if (!order.contains(api::providerKey(provider)))
            order << api::providerKey(provider);
    }
    const auto disabled = disabledProviders();
    QList<api::Provider> providers;
    for (const auto& key : order) {
        if (const auto provider = api::providerFromKey(key);
            provider && usable(*provider) && !disabled.contains(key)) {
            providers.append(*provider);
        }
    }
    return providers;
}

downloads::DownloadSettings AppSettings::downloads() const {
    using downloads::DownloadEngine;
    const auto reach = jdownloader();
    const auto jd = reach == JDownloader::Local    ? DownloadEngine::JDownloaderLocal
                    : reach == JDownloader::Remote ? DownloadEngine::JDownloaderCloud
                                                   : DownloadEngine::Native;
    return {.directory = downloadDirectory(),
            .providers = providers(),
            .audio = dubbed() ? api::Audio::Dub : api::Audio::Sub,
            .maxConcurrent = maxConcurrent(),
            .engine = preferredJDownloader() ? jd : DownloadEngine::Native,
            .otherServers = jd,
            .jdEndpoint = QUrl(jdEndpoint()),
            .jdDeviceId = jdownloaderDevice(),
            .enqueueStartsQueue = enqueueStartsQueue(),
            .heldStart = laterStart(),
            .schedule = downloadSchedule()};
}

bool AppSettings::preferredJDownloader() const {
    return settings_.value(kJDownloaderEngine, false).toBool();
}
void AppSettings::setPreferredJDownloader(bool value) {
    const auto reach = jdownloader();
    if (value && reach == JDownloader::Off) {
        return;
    }
    // How it is reached is its own setting, kept when JDownloader stops being the engine.
    const Batch batch(*this);
    setJdownloader(reach);
    write(kJDownloaderEngine, value);
}
QString AppSettings::jdEndpoint() const {
    return settings_.value(kJDownloaderEndpoint, QStringLiteral("http://127.0.0.1:3128"))
        .toString();
}
void AppSettings::setJdEndpoint(const QString& value) {
    const QUrl url(value.trimmed());
    if (url.scheme() == QStringLiteral("http") &&
        (url.host() == QStringLiteral("127.0.0.1") || url.host() == QStringLiteral("::1")) &&
        url.userInfo().isEmpty())
        write(kJDownloaderEndpoint, url.toString());
}
QString AppSettings::jdExecutable() const {
    return settings_.value(kJDownloaderExecutable).toString();
}
void AppSettings::setJdExecutable(const QString& value) {
    write(kJDownloaderExecutable, value);
}
int AppSettings::remoteProfileRevision(const QByteArray& fingerprint) {
    auto revision = settings_.value(QStringLiteral("remote/profileRevision"), 0).toInt();
    if (settings_.value(QStringLiteral("remote/profileFingerprint")).toByteArray() != fingerprint ||
        revision < 1) {
        ++revision;
        settings_.setValue(QStringLiteral("remote/profileRevision"), revision);
        settings_.setValue(QStringLiteral("remote/profileFingerprint"), fingerprint);
        settings_.sync();
    }
    return revision;
}

QUrl AppSettings::bundledFile(const QString& name) const {
    const QFileInfo file(QDir(QCoreApplication::applicationDirPath()).filePath(name));
    return file.isFile() ? QUrl::fromLocalFile(file.absoluteFilePath()) : QUrl();
}

QVariant AppSettings::value(const QString& key, const QVariant& fallback) const {
    return settings_.value(QStringLiteral("ui/") + key, fallback);
}

void AppSettings::setValue(const QString& key, const QVariant& value) {
    settings_.setValue(QStringLiteral("ui/") + key, value);
}

QVariant AppSettings::proxyValue(const QString& key, const QVariant& fallback) const {
    return settings_.value(kProxyGroup + key, fallback);
}

void AppSettings::setProxyValues(const QVariantMap& values) {
    const Batch batch(*this);
    for (const auto& [key, value] : values.asKeyValueRange()) {
        write(kProxyGroup + key, value);
    }
}

} // namespace animehub::app
