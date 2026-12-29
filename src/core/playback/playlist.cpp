#include "playlist.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>

#include <algorithm>
#include <utility>

namespace animehub::playback {
namespace {

constexpr qsizetype kCommandLineBudget = 30'000;

// The most a command line grows by with `argument`: a space, quotes, and an escape for each quote
// and backslash in it.
qsizetype commandLineCost(const QString& argument) {
    return argument.size() + 3 + argument.count(u'"') + argument.count(u'\\');
}

QString nativeFile(const QString& path) {
    return QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
}

} // namespace

QString fileKey(const QString& file) {
    const auto clean = QDir::cleanPath(QDir::fromNativeSeparators(file));
#ifdef Q_OS_WIN
    return clean.toCaseFolded();
#else
    return clean;
#endif
}

QString labelOf(double number, const EpisodeLabel& label) {
    return label ? label(number) : QStringLiteral("Episodio ") + QString::number(number);
}

QList<PlaylistItem> playlistFor(library::LibraryRepository& library, const PlayRequest& request,
                                const EpisodeLabel& label) {
    QList<PlaylistItem> items{{.slug = request.slug,
                               .number = request.number,
                               .filePath = nativeFile(request.filePath),
                               .title = request.title,
                               .startMs = request.startMs}};
    const auto is_there = [&request](const QString& file) {
        return QFileInfo(file).isFile() && (!request.isThere || request.isThere(file));
    };
    if (request.then) {
        QHash<QString, qsizetype> files{{fileKey(items.first().filePath), 0}};
        for (auto item : *request.then) {
            item.filePath = nativeFile(item.filePath);
            const auto file = fileKey(item.filePath);
            if (const auto same = files.constFind(file); same != files.cend()) {
                items[*same].sharing.append({.slug = item.slug, .number = item.number});
            } else if (is_there(item.filePath)) {
                files.insert(file, items.size());
                items.append(std::move(item));
            }
        }
        return items;
    }
    // "Show · Episodio 3" for the next ones, from the series name the first one's title carries.
    QString series = request.title;
    if (const auto suffix = QStringLiteral(" · ") + labelOf(request.number, label);
        series.endsWith(suffix)) {
        series.chop(suffix.size());
    }
    if (const auto episodes = library.episodes(request.slug)) {
        auto later = *episodes;
        std::ranges::sort(later, {}, &library::EpisodeRecord::number);
        for (const auto& episode : later) {
            if (episode.number <= request.number || episode.state == library::WatchState::Watched ||
                episode.filePath.isEmpty() || !is_there(episode.filePath)) {
                continue;
            }
            items.append(
                {.slug = request.slug,
                 .number = episode.number,
                 .filePath = nativeFile(episode.filePath),
                 .title = series + QStringLiteral(" · ") + labelOf(episode.number, label)});
        }
    }
    return items;
}

storage::Stored<void> markPlayed(library::LibraryRepository& library,
                                 const library::EpisodeKey& episode) {
    if (auto recorded = library.recordPlayback(
            {.slug = episode.slug, .number = episode.number, .finished = true, .closed = true});
        !recorded) {
        qWarning("playback: %s", qPrintable(recorded.error().message));
    }
    return library.setWatchState(episode.slug, episode.number, library::WatchState::Watched);
}

CommandLine::CommandLine(const QString& program, QStringList arguments)
    : arguments_(std::move(arguments)), length_(commandLineCost(program)) {
    for (const auto& argument : std::as_const(arguments_)) {
        length_ += commandLineCost(argument);
    }
}

bool CommandLine::addFile(const QStringList& arguments) {
    qsizetype cost = 0;
    for (const auto& argument : arguments) {
        cost += commandLineCost(argument);
    }
    if (full_ || (files_ > 0 && length_ + cost > kCommandLineBudget)) {
        full_ = true;
        return false;
    }
    arguments_ << arguments;
    length_ += cost;
    ++files_;
    return true;
}

} // namespace animehub::playback
