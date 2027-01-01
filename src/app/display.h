#ifndef ANIMEHUB_APP_DISPLAY_H
#define ANIMEHUB_APP_DISPLAY_H

#include "api/api_types.h"
#include "downloads/download_types.h"
#include "library/library_service.h"

#include <QDateTime>
#include <QString>

#include <map>
#include <optional>

// Spanish wording shared by the views: numbers, sizes, durations and states.
namespace animehub::app::display {

[[nodiscard]] QString episodeNumber(double number); // "12", "12,5"
// How many there are of something: "12", "2.214". A number that names, as an episode's, is not one.
[[nodiscard]] QString count(qint64 number);
[[nodiscard]] QString episode(double number);      // "Episodio 12"
[[nodiscard]] QString shortEpisode(double number); // "Ep. 12"
[[nodiscard]] QString bytes(qint64 value);         // "350 MB", "1,2 GB"
// Enough of a file to be said: less than this reads "0 KB".
[[nodiscard]] bool begun(qint64 bytes);
// "76 MB de 183 MB"; only the total while nothing has arrived.
[[nodiscard]] QString amount(qint64 done, qint64 total);
[[nodiscard]] QString speed(qint64 bytes_per_second);
// «hace 1 min 20 s»; «ahora» at none.
[[nodiscard]] QString secondsAgo(qint64 seconds);
[[nodiscard]] QString clock(qint64 ms);          // "8:12", "1:02:03"
[[nodiscard]] QString remaining(qint64 seconds); // "4 min", "1 h", "1 h 5 min"
// "queda menos de un minuto", "queda 1 min", "quedan 4 min", "queda 1 h", "quedan 2 h".
[[nodiscard]] QString remainingPhrase(qint64 seconds, bool capitalized = false);
// An anime's public page on AnimeHub Web, to share it.
[[nodiscard]] QString webPage(const QString& slug);
// "queda 1 s", "quedan 45 s", "queda 1 min", "quedan 4 min", "queda 1 h"; empty when <= 0, or
// past the hundred hours, which is no time to wait for a download.
[[nodiscard]] QString shortRemainingPhrase(qint64 seconds);
// Translates raw English SQLite / repository / queue errors into Spanish while keeping Spanish
// messages intact.
[[nodiscard]] QString storageError(const QString& raw);
// Translates raw aria2 speed-limit RPC/network errors into Spanish (never leaks raw English).
[[nodiscard]] QString speedLimitError(const QString& raw);
// Why a video of the library is not where it was.
[[nodiscard]] QString absence(library::FileState why);
// Why the folder of its videos cannot be opened.
[[nodiscard]] QString folderAbsence(library::FileState why);
// The same of what is being undone, which waits for its disk; `text` told what it was, and
// `count` how many undos wait in all.
[[nodiscard]] QString undoWaits(library::FileState why, const QString& text, int count = 1);
// Why a file does not play: where it is, or what the player says.
[[nodiscard]] QString notPlayed(library::FileState why, const QString& error);
[[nodiscard]] QString withoutPeriod(QString text);
// Why files were left on disk, together: "2 en uso, 1 no cabe en la Papelera"; and as what came
// of moving them: "Un archivo sigue en el disco: no cabe en la Papelera.". Empty with none.
[[nodiscard]] QString keptText(const std::map<library::Kept, int>& kept);
[[nodiscard]] QString leftOnDisk(const std::map<library::Kept, int>& kept);
[[nodiscard]] QString status(api::AnimeStatus status);
// What the work is, as cards name it: "TV" for "TV Anime", since everything here is anime.
[[nodiscard]] QString category(const QString& name);
[[nodiscard]] QString provider(api::Provider provider);
[[nodiscard]] QString issue(downloads::TaskIssue issue);
// As above, naming the server a connection issue is about: "Se cortó la conexión con MEGA.".
[[nodiscard]] QString issue(const downloads::Task& task);
// What the line has does not fit on the disk, and how much is missing (DownloadManager::
// missingSpace); empty when it does. For who adds something: it goes in anyway.
[[nodiscard]] QString spaceProblem(qint64 missing);
// Where a download is, worded the same in every view: "En pausa · 143 MB de 348 MB".
[[nodiscard]] QString download(const downloads::Task& task);
// Dates and times, worded one way across the app: "27 oct" this year, "27 oct 2025" before;
// "12:26" on the 24-hour clock.
[[nodiscard]] QString date(const QDateTime& at, const QDate& today = QDate::currentDate());
[[nodiscard]] QString time(const QDateTime& at);
// A day to come, as it reads at the start of a line: "Hoy", "Mañana", its weekday within the
// coming week ("Martes"), its date from then on ("7 nov"); a day gone by, its date.
[[nodiscard]] QString day(const QDate& day, const QDate& today);
// That day and the time: "Martes 11:42", "Hoy 22:00", "7 nov, 11:42".
[[nodiscard]] QString when(const QDateTime& at, const QDateTime& now);
// An hour to come: "Hoy a las 18:35", "Mañana a las 02:00". Both of the same time zone.
[[nodiscard]] QString nextHour(const QDateTime& at, const QDateTime& now);
// When a queue that waits for its hour starts: "Hoy a las 18:35, una sola vez". Both of the same
// time zone.
[[nodiscard]] QString singleStart(const QDateTime& at, const QDateTime& now);
// Why some episodes do not go, after how many they are: "2 sin espacio", "1 sin conexión con MEGA"
// (`server`, for a connection issue); `whole`, "2 sin espacio en el disco".
[[nodiscard]] QString issueCount(downloads::TaskIssue issue, qsizetype count,
                                 std::optional<api::Provider> server = {}, bool whole = false);
// When a waiting download tries again: "Se reintenta a las 11:40".
[[nodiscard]] QString retry(const QDateTime& at);
// How long something was watched: "Menos de 1 min", "24 min", "1 h 5 min", "312 h".
[[nodiscard]] QString duration(qint64 ms);
// A day gone by, as a heading: "Hoy", "Ayer", "Lunes, 21 dic", "21 dic 2025".
[[nodiscard]] QString pastDay(const QDate& day, const QDate& today);
// What a button that asks for episodes says: "Descargar ep. 5", "Descargar todo (12)"; when that
// leaves them for later, "Añadir ep. 5 a descargas", "Añadir todo a descargas (12)".
[[nodiscard]] QString downloadLabel(bool later, const QString& what = {}, int count = 0);
// When what waits for its hour starts: "Empieza a las 23:00", "Empiezan a las 23:00".
[[nodiscard]] QString startsAt(int count, const QDateTime& at);
// When it only goes in line: "Pasa a la cola a las 23:00", "Pasan a la cola a las 23:00".
[[nodiscard]] QString joinsQueueAt(int count, const QDateTime& at);
// The same with its day, for an hour being chosen: "Pasan a la cola mañana a las 02:00".
[[nodiscard]] QString joinsQueueAt(int count, const QDateTime& at, const QDateTime& now);
// "1 episodio", "12 episodios"; "1 anime", "8 animes".
[[nodiscard]] QString episodes(int count);
[[nodiscard]] QString animes(qsizetype count);
// What cancelling deletes, in full: `bytes` of as many `episodes`, or of the `one`, as it is named
// in a sentence ("episodio 7"), and how many whole ones stay. Empty when nothing is deleted.
[[nodiscard]] QString lostWithCancel(qint64 bytes, int episodes, const QString& one, int kept);
// MEGA's quota and what the episode does meanwhile: "MEGA llegó a su límite · se libera a las
// 15:20 · sigue con Pixeldrain"; without MEGA's time, "MEGA llegó a su límite · sigue con…".
[[nodiscard]] QString megaQuota(const QDateTime& until, bool known, const QString& meanwhile);

} // namespace animehub::app::display

#endif // ANIMEHUB_APP_DISPLAY_H
