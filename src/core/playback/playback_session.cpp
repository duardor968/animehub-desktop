#include "playback_session.h"

#include "platform/player_window.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <utility>

namespace animehub::playback {
namespace {

constexpr qint64 kSaveIntervalMs = 5000;
// How far before its start position a player may begin (a keyframe), and how long it is given to
// get there.
constexpr qint64 kStartMarginMs = 1500;
constexpr qint64 kStartWaitMs = 5000;

QString episodeKey(const QString& slug, double number) {
    return slug + QLatin1Char('\n') + QString::number(number, 'g', 15);
}

QString fileKey(const QString& file) {
    const auto clean = QDir::cleanPath(QDir::fromNativeSeparators(file));
#ifdef Q_OS_WIN
    return clean.toCaseFolded();
#else
    return clean;
#endif
}

} // namespace

bool countsAsWatched(qint64 position_ms, qint64 duration_ms) {
    if (duration_ms <= 0 || position_ms <= 0) {
        return false;
    }
    const qint64 remaining = duration_ms - position_ms;
    return position_ms * 10 >= duration_ms * 9 ||
           (duration_ms > 10 * 60'000 && remaining <= 2 * 60'000);
}

PlaybackSession::PlaybackSession(library::LibraryRepository& library, const PlayRequest& request,
                                 QList<PlaylistItem> items, QObject* parent)
    : QObject(parent), library_(library), slug_(request.slug), items_(std::move(items)),
      episode_(Episode{.slug = request.slug, .number = request.number}),
      start_ms_(request.startMs) {
    for (const auto& item : std::as_const(items_)) {
        if (const auto folder = QFileInfo(item.filePath).absolutePath();
            !folders_.contains(folder)) {
            folders_.append(folder);
        }
    }
    file_ = items_.isEmpty() ? QString() : items_.first().filePath;
}

PlaybackSession::PlaybackSession(library::LibraryRepository& library, QStringList folders,
                                 QObject* parent)
    : QObject(parent), library_(library), folders_(std::move(folders)) {}

PlaybackSession::~PlaybackSession() {
    if (following_) {
        save(true);
    }
}

void PlaybackSession::finish() {
    if (following_) {
        save(true);
        following_ = false;
    }
    stopFollowing();
}

void PlaybackSession::close() {
    if (following_) {
        save(true);
        following_ = false;
    }
    closePlayer();
}

void PlaybackSession::watchProcess(qint64 pid) {
    process_ = platform::watchExit(pid, [this] {
        process_.release()->deleteLater(); // this is its signal
        playerExited();
    });
}

void PlaybackSession::playerExited() {
    emit gone();
}

bool PlaybackSession::playing(const QString& file) {
    if (!following_ || (file == file_ && episode_)) {
        return false;
    }
    const auto episode = episodeFor(file);
    const bool changed = file != file_ && (!episode || episode != episode_);
    file_ = file;
    if (!changed) {
        episode_ = episode; // not in the library until now, or named in another way
        return false;
    }
    save(true); // the one it left, where it was
    episode_ = episode;
    position_ms_ = -1;
    duration_ms_ = 0;
    reached_end_ = false;
    saved_at_ = {};
    start_ms_ = 0;
    return true;
}

void PlaybackSession::setDuration(qint64 ms) {
    duration_ms_ = ms;
}

void PlaybackSession::setPosition(qint64 ms) {
    if (start_ms_ > 0) {
        if (!starting_.isValid()) {
            starting_.start();
        }
        if (ms + kStartMarginMs < start_ms_ && !starting_.hasExpired(kStartWaitMs)) {
            return;
        }
        start_ms_ = 0;
    }
    position_ms_ = ms;
    save(false);
}

void PlaybackSession::reachedEnd() {
    reached_end_ = true;
    save(true);
}

void PlaybackSession::save(bool final_save) {
    if (!following_ || !episode_ || (!reached_end_ && position_ms_ < 0)) {
        return;
    }
    const auto& [slug, number] = *episode_;
    const bool watched = reached_end_ || countsAsWatched(position_ms_, duration_ms_);
    const auto marked = library_.recordPlayback({.slug = slug,
                                                 .number = number,
                                                 .positionMs = position_ms_,
                                                 .durationMs = duration_ms_,
                                                 .finished = watched,
                                                 .closed = final_save});
    if (!marked) {
        qWarning("playback: %s", qPrintable(marked.error().message));
    }
    // Watched already, by this playback or because the person said so meanwhile.
    const QString key = episodeKey(slug, number);
    if (watched_.contains(key) || marked.value_or(false)) {
        if (final_save) {
            emit progressChanged(slug, number); // how long it was watched
        }
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    // mpv tells the position a moment before the length.
    if (!final_save &&
        (duration_ms_ <= 0 || (saved_at_.isValid() && saved_at_.msecsTo(now) < kSaveIntervalMs))) {
        return;
    }
    saved_at_ = now;
    const auto stored = watched
                            ? library_.setWatchState(slug, number, library::WatchState::Watched)
                            : library_.setWatchState(slug, number, library::WatchState::Watching,
                                                     position_ms_, duration_ms_);
    if (!stored) {
        qWarning("playback: %s", qPrintable(stored.error().message));
        return;
    }
    if (watched) {
        watched_.insert(key);
    }
    emit progressChanged(slug, number);
}

qsizetype PlaybackSession::itemOf(const QString& file) const {
    // A name alone, or a path only the player sees: Flatpak gives a sandbox its files in
    // /run/user/<id>/doc/<key>/.
    bool by_name = !QFileInfo(file).isAbsolute();
#ifdef Q_OS_LINUX
    by_name = by_name ||
              file.startsWith(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) +
                              QStringLiteral("/doc/"));
#endif
    const auto wanted = fileKey(by_name ? QFileInfo(file).fileName() : file);
    qsizetype found = -1;
    for (qsizetype i = 0; i < items_.size(); ++i) {
        const auto& path = items_.at(i).filePath;
        if (fileKey(by_name ? QFileInfo(path).fileName() : path) != wanted) {
            continue;
        }
        if (!by_name) {
            return i;
        }
        if (found >= 0) {
            return -1; // two files of the same name: neither
        }
        found = i;
    }
    return found;
}

std::optional<PlaybackSession::Episode> PlaybackSession::episodeAt(const QString& path) const {
    if (!QFileInfo(path).isFile()) {
        return std::nullopt;
    }
    if (const auto mappings = library_.episodeFileMappings(path);
        mappings && !mappings->isEmpty()) {
        const auto& [slug, number] = mappings->first();
        return Episode{.slug = slug, .number = number};
    }
    return std::nullopt;
}

std::optional<PlaybackSession::Episode> PlaybackSession::episodeFor(const QString& file) {
    const QString trimmed = file.trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }
    if (const auto item = itemOf(file); item >= 0) {
        return Episode{.slug = slug_, .number = items_.at(item).number};
    }
    // Only what is found is remembered: a file may be recorded in the library while it plays.
    if (const auto it = known_.constFind(trimmed); it != known_.cend()) {
        return *it;
    }
    std::optional<Episode> found;
    if (QFileInfo(trimmed).isAbsolute()) {
        found = episodeAt(trimmed);
    } else if (!trimmed.contains(QLatin1Char('/')) && !trimmed.contains(QLatin1Char('\\')) &&
               trimmed != QLatin1StringView(".") && trimmed != QLatin1StringView("..")) {
        for (const auto& folder : std::as_const(folders_)) {
            if (found = episodeAt(QDir(folder).filePath(trimmed)); found) {
                break;
            }
        }
    }
    if (found) {
        known_.insert(trimmed, *found);
    }
    return found;
}

} // namespace animehub::playback
