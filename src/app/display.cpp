#include "display.h"

#include <QLocale>
#include <QStringList>
#include <QUrl>

#include <cmath>

namespace animehub::app::display {
namespace {

const QLocale& spanish() {
    static const QLocale kSpanish(QLocale::Spanish, QLocale::Spain);
    return kSpanish;
}

// A download that would take longer than this is not said to: it hardly goes.
constexpr qint64 kLongestWait = 100LL * 3600;

} // namespace

QString episodeNumber(double number) {
    if (number == std::trunc(number)) {
        return QString::number(static_cast<qint64>(number));
    }
    return spanish().toString(number, 'g', 6);
}

QString count(qint64 number) {
    auto text = QString::number(number);
    // Every three, four digits included, which Spanish alone would leave without their point.
    for (auto at = text.size() - 3; at > (number < 0 ? 1 : 0); at -= 3) {
        text.insert(at, u'.');
    }
    return text;
}

QString episode(double number) {
    return QStringLiteral("Episodio ") + episodeNumber(number);
}

QString shortEpisode(double number) {
    return QStringLiteral("Ep. ") + episodeNumber(number);
}

QString bytes(qint64 value) {
    if (value < 1000 * 1000) {
        return spanish().toString(std::max<qint64>(value, 0) / 1000) + QStringLiteral(" KB");
    }
    if (value < 10 * 1000 * 1000) {
        return spanish().toString(static_cast<double>(value) / 1e6, 'f', 1) + QStringLiteral(" MB");
    }
    if (value < 1000LL * 1000 * 1000) {
        return spanish().toString(value / (1000 * 1000)) + QStringLiteral(" MB");
    }
    return spanish().toString(static_cast<double>(value) / 1e9, 'f', 1) + QStringLiteral(" GB");
}

bool begun(qint64 bytes) {
    return bytes >= 1000;
}

QString amount(qint64 done, qint64 total) {
    return (begun(done) ? bytes(done) + QStringLiteral(" de ") : QString()) + bytes(total);
}

QString speed(qint64 bytes_per_second) {
    if (bytes_per_second < 1000 * 1000) {
        return spanish().toString(bytes_per_second / 1000) + QStringLiteral(" KB/s");
    }
    return spanish().toString(static_cast<double>(bytes_per_second) / 1e6, 'f', 1) +
           QStringLiteral(" MB/s");
}

QString secondsAgo(qint64 seconds) {
    if (seconds <= 0) {
        return QStringLiteral("ahora");
    }
    if (seconds < 60) {
        return QStringLiteral("hace %1 s").arg(seconds);
    }
    const qint64 rest = seconds % 60;
    const auto minutes = QStringLiteral("hace %1 min").arg(seconds / 60);
    return rest == 0 ? minutes : minutes + QStringLiteral(" %1 s").arg(rest);
}

QString clock(qint64 ms) {
    const qint64 total = std::max<qint64>(ms, 0) / 1000;
    const qint64 hours = total / 3600;
    const qint64 minutes = (total % 3600) / 60;
    const qint64 seconds = total % 60;
    if (hours > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hours)
            .arg(minutes, 2, 10, QLatin1Char('0'))
            .arg(seconds, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2").arg(minutes).arg(seconds, 2, 10, QLatin1Char('0'));
}

QString remaining(qint64 seconds) {
    if (seconds < 60) {
        return QStringLiteral("menos de un minuto");
    }
    if (seconds < 3600) {
        const qint64 minutes = (seconds + 59) / 60;
        return minutes >= 60 ? QStringLiteral("1 h") : QStringLiteral("%1 min").arg(minutes);
    }
    const qint64 hours = seconds / 3600;
    const qint64 minutes = (seconds % 3600) / 60;
    return minutes == 0 ? QStringLiteral("%1 h").arg(hours)
                        : QStringLiteral("%1 h %2 min").arg(hours).arg(minutes);
}

QString remainingPhrase(qint64 seconds, bool capitalized) {
    const auto singular = capitalized ? QStringLiteral("Queda ") : QStringLiteral("queda ");
    const auto plural = capitalized ? QStringLiteral("Quedan ") : QStringLiteral("quedan ");
    if (seconds < 60) {
        return singular + QStringLiteral("menos de un minuto");
    }
    if (seconds < 3600) {
        const qint64 minutes = (seconds + 59) / 60;
        if (minutes >= 60) {
            return singular + QStringLiteral("1 h");
        }
        return (minutes == 1 ? singular : plural) + QStringLiteral("%1 min").arg(minutes);
    }
    const qint64 hours = seconds / 3600;
    const qint64 minutes = (seconds % 3600) / 60;
    const auto duration = minutes == 0 ? QStringLiteral("%1 h").arg(hours)
                                       : QStringLiteral("%1 h %2 min").arg(hours).arg(minutes);
    return (hours == 1 ? singular : plural) + duration;
}

QString shortRemainingPhrase(qint64 seconds) {
    if (seconds <= 0 || seconds > kLongestWait) {
        return {};
    }
    if (seconds < 60) {
        return seconds == 1 ? QStringLiteral("queda 1 s")
                            : QStringLiteral("quedan %1 s").arg(seconds);
    }
    return remainingPhrase(seconds, false);
}

QString storageError(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("Error al acceder a la biblioteca local.");
    }
    const QString lower = trimmed.toLower();
    if (lower.contains(QLatin1StringView("written by a newer")) ||
        lower.contains(QLatin1StringView("newer animehub"))) {
        return QStringLiteral("La biblioteca fue creada por una versión más reciente de AnimeHub.");
    }
    if (lower.contains(QLatin1StringView("schema version"))) {
        return QStringLiteral("No se pudo leer el formato de la biblioteca.");
    }
    if (lower.contains(QLatin1StringView("database is locked")) ||
        lower.contains(QLatin1StringView("table is locked")) ||
        lower.contains(QLatin1StringView("sqlite_busy")) ||
        lower.contains(QLatin1StringView("busy"))) {
        return QStringLiteral("La biblioteca está ocupada. Vuelve a intentarlo.");
    }
    if (lower.contains(QLatin1StringView("disk is full")) ||
        lower.contains(QLatin1StringView("disk full")) ||
        lower.contains(QLatin1StringView("no space")) ||
        lower.contains(QLatin1StringView("sqlite_full"))) {
        return QStringLiteral("No queda espacio en el disco.");
    }
    if (lower.contains(QLatin1StringView("readonly")) ||
        lower.contains(QLatin1StringView("read-only")) ||
        lower.contains(QLatin1StringView("permission denied")) ||
        lower.contains(QLatin1StringView("access is denied")) ||
        lower.contains(QLatin1StringView("unable to open database"))) {
        return QStringLiteral(
            "No se pudo escribir en la biblioteca. Comprueba los permisos de la carpeta.");
    }
    if (lower.contains(QLatin1StringView("malformed")) ||
        lower.contains(QLatin1StringView("not a database")) ||
        lower.contains(QLatin1StringView("corrupt")) ||
        lower.contains(QLatin1StringView("file is encrypted"))) {
        return QStringLiteral("El archivo de la biblioteca está dañado.");
    }
    if (lower.contains(QLatin1StringView("unknown personal anime")) ||
        lower.contains(QLatin1StringView("unknown anime")) ||
        lower.contains(QLatin1StringView("no such anime"))) {
        return QStringLiteral("Este anime ya no está en la biblioteca.");
    }
    if (lower.contains(QLatin1StringView("empty franchise title"))) {
        return QStringLiteral("El nombre de la franquicia no puede estar vacío.");
    }
    if (lower.contains(QLatin1StringView("unknown franchise"))) {
        return QStringLiteral("Esta franquicia ya no existe.");
    }
    if (lower.contains(QLatin1StringView("invalid media path"))) {
        return QStringLiteral("No se pudo registrar el archivo de vídeo.");
    }
    if (lower.contains(QLatin1StringView("the disk of the files is not there"))) {
        return absence(library::FileState::Away);
    }
    if (lower.contains(QLatin1StringView("vanished"))) {
        return QStringLiteral("La descarga ya no existe.");
    }
    if (lower.contains(QLatin1StringView("destination outside"))) {
        return QStringLiteral("La ruta de descarga no es válida.");
    }
    if (lower.contains(QLatin1StringView("foreign key")) ||
        lower.contains(QLatin1StringView("constraint failed")) ||
        lower.contains(QLatin1StringView("sqlite")) ||
        lower.contains(QLatin1StringView("no such table")) ||
        lower.contains(QLatin1StringView("no such column")) ||
        lower.contains(QLatin1StringView("syntax error")) ||
        lower.contains(QLatin1StringView("unable to")) ||
        lower.contains(QLatin1StringView("failed")) ||
        lower.contains(QLatin1StringView("cannot ")) ||
        lower.contains(QLatin1StringView("invalid ")) ||
        lower.startsWith(QLatin1StringView("error:"))) {
        return QStringLiteral("No se pudo completar la operación en la biblioteca local.");
    }
    return trimmed;
}

QString speedLimitError(const QString& raw) {
    const QString lower = raw.trimmed().toLower();
    if (lower.contains(QLatin1StringView("connection")) ||
        lower.contains(QLatin1StringView("refused")) ||
        lower.contains(QLatin1StringView("closed")) ||
        lower.contains(QLatin1StringView("timeout")) ||
        lower.contains(QLatin1StringView("timed out")) ||
        lower.contains(QLatin1StringView("not running")) ||
        lower.contains(QLatin1StringView("stopped")) ||
        lower.contains(QLatin1StringView("unreachable"))) {
        return QStringLiteral(
            "No se pudo aplicar el límite de velocidad: el motor de descargas no respondió.");
    }
    return QStringLiteral("No se pudo aplicar el límite de velocidad en el motor de descargas.");
}

QString absence(library::FileState why) {
    switch (why) {
    case library::FileState::Away:
        return issue(downloads::TaskIssue::DiskAway);
    case library::FileState::Replaced:
        return QStringLiteral("En esa carpeta hay otro disco.");
    case library::FileState::Lost:
        return QStringLiteral("El archivo no está en su carpeta.");
    case library::FileState::Unknown:
        return QStringLiteral("No se puede leer el archivo.");
    case library::FileState::Here:
    case library::FileState::BeingWritten:
    case library::FileState::Deleted:
        break;
    }
    return QStringLiteral("El archivo ya no está en el disco.");
}

QString folderAbsence(library::FileState why) {
    return library::isAway(why) ? absence(why)
                                : QStringLiteral("La carpeta ya no está en el disco.");
}

QString undoWaits(library::FileState why, const QString& text, int count) {
    auto line =
        absence(why) +
        (why == library::FileState::Replaced ? QStringLiteral(" Se deshará al volver el suyo · ")
                                             : QStringLiteral(" Se deshará al conectarlo · ")) +
        text;
    if (count > 1) {
        line += QStringLiteral(" · %1 más en espera").arg(display::count(count - 1));
    }
    return line;
}

QString notPlayed(library::FileState why, const QString& error) {
    return why == library::FileState::Here ? storageError(error) : absence(why);
}

QString withoutPeriod(QString text) {
    if (text.endsWith(QLatin1Char('.'))) {
        text.chop(1);
    }
    return text;
}

namespace {

QString left(library::Kept reason, int count) {
    using library::Kept;
    switch (reason) {
    case Kept::Unwatched:
        return QStringLiteral("sin ver");
    case Kept::Shared:
        return QStringLiteral("con varios episodios en un archivo");
    case Kept::Queued:
        return QStringLiteral("en la cola de descargas");
    case Kept::Outside:
        return QStringLiteral("fuera de la carpeta de descargas");
    case Kept::InUse:
        return QStringLiteral("en uso");
    case Kept::TooBig:
        return count == 1 ? QStringLiteral("no cabe en la Papelera")
                          : QStringLiteral("no caben en la Papelera");
    case Kept::NoBin:
        return QStringLiteral("en un disco sin Papelera");
    case Kept::Away:
        return QStringLiteral("en un disco que no está conectado");
    case Kept::Replaced:
        return QStringLiteral("con otro disco en la carpeta");
    case Kept::Missing:
        break; // nothing is left
    }
    return {};
}

} // namespace

QString keptText(const std::map<library::Kept, int>& kept) {
    QStringList parts;
    for (const auto& [reason, count] : kept) {
        if (const auto why = left(reason, count); !why.isEmpty()) {
            parts.append(QStringLiteral("%1 %2").arg(display::count(count), why));
        }
    }
    return parts.join(QStringLiteral(", "));
}

QString leftOnDisk(const std::map<library::Kept, int>& kept) {
    int files = 0;
    for (const auto& [reason, count] : kept) {
        files += count;
    }
    if (files == 0) {
        return {};
    }
    const auto [reason, count] = *kept.begin();
    if (kept.size() == 1 && reason == library::Kept::Away) {
        return absence(library::FileState::Away);
    }
    if (kept.size() == 1 && reason == library::Kept::Replaced) {
        return absence(library::FileState::Replaced);
    }
    // Being somewhere, and not fitting: "está en uso", "no cabe en la Papelera".
    const auto why = kept.size() > 1                   ? keptText(kept)
                     : reason == library::Kept::TooBig ? left(reason, count)
                     : reason == library::Kept::Shared
                         ? (count == 1 ? QStringLiteral("contiene otros episodios")
                                       : QStringLiteral("contienen otros episodios"))
                     : count == 1 ? QStringLiteral("está ") + left(reason, count)
                                  : QStringLiteral("están ") + left(reason, count);
    return (files == 1
                ? QStringLiteral("Un archivo sigue en el disco: ")
                : QStringLiteral("%1 archivos siguen en el disco: ").arg(display::count(files))) +
           why + u'.';
}

QString status(api::AnimeStatus status) {
    switch (status) {
    case api::AnimeStatus::Airing:
        return QStringLiteral("En emisión");
    case api::AnimeStatus::Finished:
        return QStringLiteral("Finalizado");
    case api::AnimeStatus::Upcoming:
        return QStringLiteral("Próximamente");
    case api::AnimeStatus::Paused:
        return QStringLiteral("En pausa");
    case api::AnimeStatus::Unknown:
        break;
    }
    return {};
}

QString category(const QString& name) {
    const auto suffix = QStringLiteral(" Anime");
    return name.endsWith(suffix) ? name.chopped(suffix.size()) : name;
}

QString provider(api::Provider provider) {
    return api::providerLabel(provider);
}

QString issue(downloads::TaskIssue issue) {
    using downloads::TaskIssue;
    switch (issue) {
    case TaskIssue::None:
        return {};
    case TaskIssue::NoSource:
        return QStringLiteral("Sin servidores disponibles.");
    case TaskIssue::SourceRemoved:
        return QStringLiteral("El servidor ya no tiene este archivo.");
    case TaskIssue::Quota:
        return QStringLiteral("MEGA llegó a su límite.");
    case TaskIssue::RateLimited:
        return QStringLiteral("El servidor de AnimeHub pidió esperar.");
    case TaskIssue::Network:
        return QStringLiteral("No hay conexión con AnimeHub.");
    case TaskIssue::Connection:
        return QStringLiteral("Se cortó la conexión con el servidor.");
    case TaskIssue::NoSpace:
        return QStringLiteral("No queda espacio en el disco.");
    case TaskIssue::Storage:
        return QStringLiteral("No se puede escribir en la carpeta de descargas.");
    case TaskIssue::DiskAway:
        return QStringLiteral("El disco no está conectado.");
    case TaskIssue::Integrity:
        return QStringLiteral("El archivo llegó dañado varias veces.");
    case TaskIssue::Engine:
        return QStringLiteral("El motor de descargas se detuvo.");
    }
    return {};
}

QString issue(const downloads::Task& task) {
    // After a restart only the server it was downloading from is known.
    if (const auto server = task.issueProvider ? task.issueProvider : task.provider;
        task.issue == downloads::TaskIssue::Connection && server) {
        return QStringLiteral("Se cortó la conexión con %1.").arg(provider(*server));
    }
    if (task.issue == downloads::TaskIssue::Quota &&
        task.issueDetail == downloads::kTransferItQuota) {
        return QStringLiteral("%1 llegó a su límite.").arg(provider(api::Provider::TransferIt));
    }
    if (task.issue == downloads::TaskIssue::DiskAway &&
        task.issueDetail == downloads::kAnotherDisk) {
        return absence(library::FileState::Replaced);
    }
    return issue(task.issue);
}

QString issueCount(downloads::TaskIssue issue, qsizetype count, std::optional<api::Provider> server,
                   bool whole) {
    using downloads::TaskIssue;
    const auto what = [&]() -> QString {
        switch (issue) {
        case TaskIssue::None:
            return QStringLiteral("con error");
        case TaskIssue::NoSource:
            return QStringLiteral("sin servidores disponibles");
        case TaskIssue::SourceRemoved:
            return count == 1 ? QStringLiteral("retirado del servidor")
                              : QStringLiteral("retirados del servidor");
        case TaskIssue::Quota:
            return QStringLiteral("en espera de ") + provider(server.value_or(api::Provider::Mega));
        case TaskIssue::RateLimited:
            return QStringLiteral("en espera de AnimeHub");
        case TaskIssue::Network:
            return QStringLiteral("sin conexión con AnimeHub");
        case TaskIssue::Connection:
            return QStringLiteral("sin conexión con ") +
                   (server ? provider(*server) : QStringLiteral("el servidor"));
        case TaskIssue::NoSpace:
            return whole ? QStringLiteral("sin espacio en el disco")
                         : QStringLiteral("sin espacio");
        case TaskIssue::Storage:
            return whole ? QStringLiteral("sin acceso a la carpeta de descargas")
                         : QStringLiteral("sin acceso a la carpeta");
        case TaskIssue::DiskAway:
            return QStringLiteral("en espera del disco");
        case TaskIssue::Integrity:
            return count == 1 ? QStringLiteral("dañado") : QStringLiteral("dañados");
        case TaskIssue::Engine:
            return QStringLiteral("con el motor de descargas detenido");
        }
        return {};
    }();
    return display::count(count) + QLatin1Char(' ') + what;
}

namespace {

QString dayDate(const QDate& day, const QDate& today) {
    auto month = spanish().monthName(day.month(), QLocale::ShortFormat);
    if (month.endsWith(QLatin1Char('.'))) {
        month.chop(1);
    }
    auto text = QString::number(day.day()) + QLatin1Char(' ') + month;
    if (day.year() != today.year()) {
        text += QLatin1Char(' ') + QString::number(day.year());
    }
    return text;
}

} // namespace

QString date(const QDateTime& at, const QDate& today) {
    return at.isValid() ? dayDate(at.toLocalTime().date(), today) : QString();
}

QString time(const QDateTime& at) {
    return at.isValid() ? spanish().toString(at.toLocalTime().time(), QStringLiteral("HH:mm"))
                        : QString();
}

QString day(const QDate& day, const QDate& today) {
    const auto days = today.daysTo(day);
    if (days == 0) {
        return QStringLiteral("Hoy");
    }
    if (days == 1) {
        return QStringLiteral("Mañana");
    }
    // The same weekday a week on would read as this week's: from then on, the date.
    if (days < 0 || days >= 7) {
        return dayDate(day, today);
    }
    auto name = spanish().dayName(day.dayOfWeek());
    name[0] = name[0].toUpper();
    return name;
}

QString when(const QDateTime& at, const QDateTime& now) {
    if (!at.isValid()) {
        return {};
    }
    const auto name = day(at.toLocalTime().date(), now.toLocalTime().date());
    return name + (name.front().isDigit() ? QStringLiteral(", ") : QStringLiteral(" ")) + time(at);
}

QString nextHour(const QDateTime& at, const QDateTime& now) {
    return QStringLiteral("%1 a las %2")
        .arg(day(at.date(), now.date()), at.time().toString(QStringLiteral("HH:mm")));
}

QString singleStart(const QDateTime& at, const QDateTime& now) {
    if (at <= now) {
        return QStringLiteral("La hora ya ha pasado: empieza al cerrar");
    }
    return nextHour(at, now) + QStringLiteral(", una sola vez");
}

QString retry(const QDateTime& at) {
    return QStringLiteral("Se reintenta a las ") + time(at);
}

QString duration(qint64 ms) {
    if (ms <= 0) {
        return QStringLiteral("0 min");
    }
    const qint64 minutes = (ms + 30'000) / 60'000;
    if (minutes == 0) {
        return QStringLiteral("Menos de 1 min");
    }
    const qint64 hours = minutes / 60;
    if (hours == 0) {
        return QStringLiteral("%1 min").arg(minutes);
    }
    return minutes % 60 == 0 || hours >= 100
               ? spanish().toString(hours >= 100 ? (minutes + 30) / 60 : hours) +
                     QStringLiteral(" h")
               : QStringLiteral("%1 h %2 min").arg(hours).arg(minutes % 60);
}

QString pastDay(const QDate& day, const QDate& today) {
    const auto days = day.daysTo(today);
    if (days == 0) {
        return QStringLiteral("Hoy");
    }
    if (days == 1) {
        return QStringLiteral("Ayer");
    }
    const auto date = dayDate(day, today);
    if (day.year() != today.year()) {
        return date;
    }
    auto name = spanish().dayName(day.dayOfWeek());
    name[0] = name[0].toUpper();
    return name + QStringLiteral(", ") + date;
}

QString downloadLabel(bool later, const QString& what, int count) {
    const auto object = what.isEmpty() ? QString() : QLatin1Char(' ') + what;
    return (later ? QStringLiteral("Añadir") + object + QStringLiteral(" a descargas")
                  : QStringLiteral("Descargar") + object) +
           (count > 0 ? QStringLiteral(" (%1)").arg(display::count(count)) : QString());
}

QString startsAt(int count, const QDateTime& at) {
    return (count == 1 ? QStringLiteral("Empieza a las ") : QStringLiteral("Empiezan a las ")) +
           time(at);
}

QString joinsQueueAt(int count, const QDateTime& at) {
    return (count == 1 ? QStringLiteral("Pasa a la cola a las ")
                       : QStringLiteral("Pasan a la cola a las ")) +
           time(at);
}

QString joinsQueueAt(int count, const QDateTime& at, const QDateTime& now) {
    auto when = nextHour(at, now);
    when.front() = when.front().toLower();
    return (count == 1 ? QStringLiteral("Pasa a la cola ") : QStringLiteral("Pasan a la cola ")) +
           when;
}

QString episodes(int count) {
    return count == 1 ? QStringLiteral("1 episodio")
                      : display::count(count) + QStringLiteral(" episodios");
}

QString animes(qsizetype count) {
    return count == 1 ? QStringLiteral("1 anime")
                      : display::count(count) + QStringLiteral(" animes");
}

QString lostWithCancel(qint64 bytes, int episodes, const QString& one, int kept) {
    if (episodes == 0) {
        return {};
    }
    auto text = QStringLiteral("Se borrarán los %1 descargados ").arg(display::bytes(bytes)) +
                (episodes == 1 ? QStringLiteral("del ") + one
                               : QStringLiteral("de ") + display::episodes(episodes)) +
                QLatin1Char('.');
    if (kept > 0) {
        text += kept == 1 ? QStringLiteral(" El episodio completo se queda.")
                          : QStringLiteral(" Los %1 episodios completos se quedan.")
                                .arg(display::count(kept));
    }
    return text;
}

QString megaQuota(const QDateTime& until, bool known, const QString& meanwhile) {
    QStringList parts{QStringLiteral("MEGA llegó a su límite")};
    if (known) {
        parts.append(QStringLiteral("se libera a las ") + time(until));
    }
    if (!meanwhile.isEmpty()) {
        parts.append(meanwhile);
    }
    return parts.join(QStringLiteral(" · "));
}

QString spaceProblem(qint64 missing) {
    return missing > 0 ? QStringLiteral("No cabe todo en el disco. Faltan aprox. ") + bytes(missing)
                       : QString();
}

QString download(const downloads::Task& task) {
    using downloads::TaskState;
    const auto size = task.bytesTotal > 0 ? amount(task.bytesDone, task.bytesTotal) : QString();
    switch (task.state) {
    case TaskState::Queued:
        return QStringLiteral("En cola");
    case TaskState::Resolving:
        // A hand-over waits for the JDownloader AnimeHub started.
        return task.enginePhase == u"launching" ? QStringLiteral("Abriendo JDownloader…")
                                                : QStringLiteral("Buscando el archivo…");
    case TaskState::Downloading: {
        // Nothing is said of a speed that is none, nor of the time it would take.
        const bool moves = begun(task.bytesPerSecond);
        QStringList parts{moves ? QString() : QStringLiteral("Descargando"), size};
        if (moves) {
            parts.append(speed(task.bytesPerSecond));
            if (const auto seconds = (task.bytesTotal - task.bytesDone) / task.bytesPerSecond;
                task.bytesTotal > task.bytesDone && seconds <= kLongestWait) {
                parts.append(remainingPhrase(seconds));
            }
        }
        parts.removeAll(QString());
        return parts.join(QStringLiteral(" · "));
    }
    case TaskState::Verifying:
        return QStringLiteral("Comprobando el archivo…");
    case TaskState::Paused: {
        const auto state = task.held ? QStringLiteral("En Descargas") : QStringLiteral("En pausa");
        return size.isEmpty()
                   ? state
                   : state + QStringLiteral(" · ") +
                         (task.held && task.bytesDone == 0 ? bytes(task.bytesTotal) : size);
    }
    case TaskState::Waiting:
        // The time MEGA stated is said as the header says it.
        if (task.issue == downloads::TaskIssue::Quota &&
            task.issueDetail == downloads::kMegaStatedTime) {
            return megaQuota(task.retryAt, true, {});
        }
        if (task.issue == downloads::TaskIssue::DiskAway) {
            return issue(task); // it goes on when the disk is back, not at a time
        }
        return issue(task) + QLatin1Char(' ') + retry(task.retryAt) + QLatin1Char('.');
    case TaskState::Completed: {
        QStringList parts{bytes(task.bytesTotal)};
        if (task.provider) {
            parts.append(provider(*task.provider));
        }
        return parts.join(QStringLiteral(" · "));
    }
    case TaskState::Failed:
        return issue(task);
    case TaskState::Cancelled:
        return QStringLiteral("Cancelado");
    }
    return {};
}

QString webPage(const QString& slug) {
    return QStringLiteral("https://animehub.duardo.dev/anime/") +
           QString::fromLatin1(QUrl::toPercentEncoding(slug));
}

} // namespace animehub::app::display
