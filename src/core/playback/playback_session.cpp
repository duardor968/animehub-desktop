#include "playback_session.h"

#include "platform/player_window.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <algorithm>
#include <utility>

namespace animehub::playback {
namespace {

constexpr qint64 kSaveIntervalMs = 5000;
// How far before its start position a player may begin (a keyframe), and how long it is given to
// get there.
constexpr qint64 kStartMarginMs = 1500;
constexpr qint64 kStartWaitMs = 5000;
// Between two asks for a player to go there: one still opening the file may lose the first.
constexpr qint64 kSeekAgainMs = 900;
// A jump into the ending is not watching it: two positions in a row have to be there, this far
// apart (players asked once a second; mpv tells dozens). In the last moment one is enough, as the
// player goes on to the next file before saying another.
constexpr qint64 kSeenWaitMs = 800;
constexpr qint64 kAtEndMs = 1500;
// How long a player says that nothing plays before it is so, and not a change of file.
constexpr qint64 kSilenceMs = 3000;

QString episodeKey(const QString& slug, double number) {
    return slug + QLatin1Char('\n') + QString::number(number, 'g', 15);
}

// Whether `file` tells no more than a name: that alone, or a path only the player sees, as Flatpak
// gives a sandbox its files in /run/user/<id>/doc/<key>/.
bool isOnlyName(const QString& file) {
#ifdef Q_OS_LINUX
    if (file.startsWith(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) +
                        QStringLiteral("/doc/"))) {
        return true;
    }
#endif
    return !QFileInfo(file).isAbsolute();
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
    : QObject(parent), library_(library), items_(std::move(items)),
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
                                 QList<PlaylistItem> items, QObject* parent)
    : QObject(parent), library_(library), items_(std::move(items)), folders_(std::move(folders)) {}

PlaybackSession::~PlaybackSession() {
    if (following_) {
        save(true);
    }
}

void PlaybackSession::finish() {
    if (following_) {
        save(true);
        following_ = false;
        announce();
    }
    stopFollowing();
}

void PlaybackSession::close() {
    if (following_) {
        save(true);
        following_ = false;
        announce();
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
    if (auto* left = episode_ ? itemOf(*episode_) : nullptr) {
        // Gone back to, it goes on there. As save(): opened and not watched, it stays as it was.
        if (reached_end_ || seen_) {
            left->startMs = 0;
        } else if (library::countsAsStarted(position_ms_, duration_ms_)) {
            left->startMs = position_ms_;
        }
    }
    episode_ = episode;
    position_ms_ = -1;
    duration_ms_ = 0;
    reached_end_ = false;
    seen_ = false;
    ending_.invalidate();
    saved_at_ = {};
    const auto* item = episode_ ? itemOf(*episode_) : nullptr;
    start_ms_ = item ? item->startMs : 0;
    starting_.invalidate();
    asked_.invalidate();
    return true;
}

PlaylistItem* PlaybackSession::itemOf(const Episode& episode) {
    const auto item = std::ranges::find_if(items_, [&episode](const PlaylistItem& each) {
        return each.slug == episode.slug && each.number == episode.number;
    });
    return item == items_.end() ? nullptr : &*item;
}

void PlaybackSession::setDuration(qint64 ms) {
    duration_ms_ = ms;
}

void PlaybackSession::setPosition(qint64 ms) {
    playing_ = true;
    silent_.invalidate();
    announce();
    if (start_ms_ > 0) {
        if (!starting_.isValid()) {
            starting_.start();
        }
        if (ms + kStartMarginMs < start_ms_ && !starting_.hasExpired(kStartWaitMs)) {
            if (!asked_.isValid() || asked_.hasExpired(kSeekAgainMs)) {
                asked_.start();
                seek(start_ms_);
            }
            return;
        }
        start_ms_ = 0;
    }
    position_ms_ = ms;
    if (!countsAsWatched(ms, duration_ms_)) {
        ending_.invalidate();
        seen_ = false;
    } else if (duration_ms_ - ms <= kAtEndMs) {
        seen_ = true;
    } else if (!ending_.isValid()) {
        ending_.start();
    } else if (ending_.elapsed() >= kSeenWaitMs) {
        seen_ = true;
    }
    save(false);
}

void PlaybackSession::setPaused(bool paused) {
    paused_ = paused;
    if (playing_) {
        announce();
    }
}

void PlaybackSession::nothingPlaying(bool certain) {
    if (!playing_) {
        return;
    }
    if (!silent_.isValid()) {
        silent_.start();
    }
    if (certain || silent_.elapsed() >= kSilenceMs) {
        playing_ = false;
        announce();
    }
}

void PlaybackSession::announce() {
    const auto now = following_ && playing_ ? episode_ : std::nullopt;
    const bool paused = now && paused_;
    if (now == announced_ && paused == announced_paused_) {
        return;
    }
    announced_ = now;
    announced_paused_ = paused;
    emit playbackChanged(now ? now->slug : QString(), now ? now->number : 0, paused);
}

void PlaybackSession::reachedEnd() {
    reached_end_ = true;
    save(true);
}

// What is kept of a playback: the only place that decides it, for every player. The order matters:
// each rule goes in its place.
void PlaybackSession::save(bool final_save) {
    if (!following_ || !episode_ || (!reached_end_ && position_ms_ < 0)) {
        return;
    }
    const auto& [slug, number] = *episode_;
    // 1. Whether it is seen.
    const bool seen = reached_end_ || seen_;
    // 2. What every position leaves behind, one seen before included: how long it is played.
    const auto marked = library_.recordPlayback({.slug = slug,
                                                 .number = number,
                                                 .positionMs = position_ms_,
                                                 .durationMs = duration_ms_,
                                                 .finished = seen,
                                                 .closed = final_save});
    if (!marked) {
        qWarning("playback: %s", qPrintable(marked.error().message));
    }
    // The others of the list in its file, whatever is known of the one it plays for.
    if (seen) {
        watchSharing();
    }
    // 3. Seen already, by this playback or because the person said so meanwhile: it stays so.
    const QString key = episodeKey(slug, number);
    if (watched_.contains(key) || marked.value_or(false)) {
        if (final_save) {
            emit progressChanged(slug, number); // how long it was watched
        }
        return;
    }
    // 4. Opened and not watched: it stays as it was.
    if (!seen && !library::countsAsStarted(position_ms_, duration_ms_)) {
        return;
    }
    // 5. Not too often. mpv tells the position a moment before the length.
    const auto now = QDateTime::currentDateTimeUtc();
    if (!final_save &&
        (duration_ms_ <= 0 || (saved_at_.isValid() && saved_at_.msecsTo(now) < kSaveIntervalMs))) {
        return;
    }
    saved_at_ = now;
    // 6. Its state.
    const auto stored = seen ? library_.setWatchState(slug, number, library::WatchState::Watched)
                             : library_.setWatchState(slug, number, library::WatchState::Watching,
                                                      position_ms_, duration_ms_);
    if (!stored) {
        qWarning("playback: %s", qPrintable(stored.error().message));
        return;
    }
    if (seen) {
        watched_.insert(key);
    }
    emit progressChanged(slug, number);
}

void PlaybackSession::watchSharing() {
    const auto* item = itemOf(*episode_);
    if (!item) {
        return;
    }
    const auto sharing = item->sharing;
    for (const auto& other : sharing) {
        const auto key = episodeKey(other.slug, other.number);
        if (watched_.contains(key)) {
            continue;
        }
        if (const auto stored = markPlayed(library_, other); !stored) {
            qWarning("playback: %s", qPrintable(stored.error().message));
            continue; // the next position tries again
        }
        watched_.insert(key);
        emit progressChanged(other.slug, other.number);
    }
}

qsizetype PlaybackSession::itemOf(const QString& file) const {
    const bool by_name = isOnlyName(file);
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
    // One of the list is the episode it is there for, whatever else its file holds.
    if (const auto item = itemOf(path); item >= 0) {
        return Episode{.slug = items_.at(item).slug, .number = items_.at(item).number};
    }
    if (const auto mappings = library_.episodeFileMappings(path);
        mappings && !mappings->isEmpty()) {
        const auto& [slug, number] = mappings->first();
        return Episode{.slug = slug, .number = number};
    }
    return std::nullopt;
}

// Two episodes of that name: neither.
std::optional<PlaybackSession::Episode> PlaybackSession::episodeNamed(const QString& name) const {
    QList<Episode> found;
    const auto add = [&found](const std::optional<Episode>& episode) {
        if (episode && !found.contains(*episode)) {
            found.append(*episode);
        }
    };
    const auto file_name = QFileInfo(name).fileName();
    for (const auto& item : items_) {
        if (fileKey(QFileInfo(item.filePath).fileName()) == fileKey(file_name)) {
            add(Episode{.slug = item.slug, .number = item.number});
        }
    }
    // A title with a bar in it (PotPlayer's window) names no file of a folder.
    if (QFileInfo(name).isAbsolute() || file_name == name) {
        for (const auto& folder : folders_) {
            add(episodeAt(QDir(folder).filePath(file_name)));
        }
    }
    return found.size() == 1 ? std::optional(found.first()) : std::nullopt;
}

std::optional<PlaybackSession::Episode> PlaybackSession::episodeFor(const QString& file) {
    const QString trimmed = file.trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }
    const bool only_name = isOnlyName(trimmed);
    if (const auto item = only_name ? -1 : itemOf(file); item >= 0) {
        return Episode{.slug = items_.at(item).slug, .number = items_.at(item).number};
    }
    // Only what is found is remembered: a file may be recorded in the library while it plays.
    if (const auto it = known_.constFind(trimmed); it != known_.cend()) {
        return *it;
    }
    const auto found = only_name ? episodeNamed(trimmed) : episodeAt(trimmed);
    if (found) {
        known_.insert(trimmed, *found);
    }
    return found;
}

} // namespace animehub::playback
