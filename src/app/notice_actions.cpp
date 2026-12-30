#include "notice_actions.h"

#include "display.h"

#include <algorithm>
#include <optional>

namespace animehub::app {
namespace {

using downloads::Task;
using downloads::TaskState;

const auto kAnimeGone = QStringLiteral("Este anime ya no está en la biblioteca.");

template <typename T> std::optional<T> found(library::Stored<std::optional<T>> stored) {
    return stored ? std::move(*stored) : std::nullopt;
}

} // namespace

void NoticeActions::run(const QString& text) const {
    using Kind = NoticeTarget::Kind;
    const auto target = NoticeTarget::parse(text).value_or(NoticeTarget{});
    switch (target.kind) {
    case Kind::Window:
        host_.showWindow();
        return;
    case Kind::Anime:
        host_.showAnime(target.items.first().slug);
        return;
    case Kind::Library:
        host_.showLibrary();
        return;
    case Kind::Downloads:
        host_.showDownloads();
        return;
    case Kind::About:
        host_.showUpdates();
        return;
    case Kind::Play:
        play(target.items.first());
        return;
    case Kind::Download:
        download(target.items);
        return;
    case Kind::Reveal:
        reveal(target.items.first());
        return;
    case Kind::Folder:
        if (const auto why = host_.openFolder(); !why.isEmpty()) {
            host_.showDownloads();
            host_.say(why, true);
        }
        return;
    case Kind::Retry:
        retry(target.items);
        return;
    case Kind::ApplyUpdate:
        // Closed since, AnimeHub has to look for it again.
        if (!host_.applyUpdate()) {
            host_.showUpdates();
        }
        return;
    case Kind::DownloadUpdate:
        if (!host_.downloadUpdate()) {
            host_.showUpdates();
        }
        return;
    }
}

QStringList NoticeActions::worksOf(const QString& text) {
    using Kind = NoticeTarget::Kind;
    const auto target = NoticeTarget::parse(text).value_or(NoticeTarget{});
    QStringList slugs;
    if (target.kind == Kind::Play || target.kind == Kind::Download || target.kind == Kind::Reveal) {
        for (const auto& item : target.items) {
            slugs.append(item.slug);
        }
    }
    return slugs;
}

void NoticeActions::play(const NoticeTarget::Episodes& item) const {
    const auto anime = found(host_.library.entry(item.slug));
    const auto episode = found(host_.library.episode(item.slug, item.numbers.first()));
    if (!anime || !episode || episode->filePath.isEmpty()) {
        explain({item},
                anime && anime->inLibrary ? display::absence(library::FileState::Deleted)
                                          : kAnimeGone,
                true);
        return;
    }
    if (const auto started = host_.play(*anime, *episode); !started) {
        host_.showAnime(item.slug);
        host_.say(display::storageError(started.error()), true);
    }
}

library::FileState
NoticeActions::stateOf(const std::optional<library::EpisodeRecord>& episode) const {
    return !episode || episode->filePath.isEmpty() ? library::FileState::Deleted
                                                   : host_.missed(episode->filePath);
}

void NoticeActions::reveal(const NoticeTarget::Episodes& item) const {
    const auto episode = found(host_.library.episode(item.slug, item.numbers.first()));
    if (const auto state = stateOf(episode); library::isThere(state)) {
        host_.reveal(episode->filePath);
    } else {
        explain({item}, display::absence(state), true);
    }
}

void NoticeActions::download(const QList<NoticeTarget::Episodes>& items) const {
    auto& downloads = host_.downloads;
    QList<DownloadRequests::Work> works;
    int episodes = 0;
    bool moves = false; // something of it goes in, or on
    int away = 0;       // works on a disk that is not there
    auto why = library::FileState::Away;
    bool held = false;
    int there = 0; // works on disk
    int gone = 0;  // works out of the library
    for (const auto& item : items) {
        const auto anime = found(host_.library.entry(item.slug));
        if (!anime || !anime->inLibrary) {
            ++gone;
            continue;
        }
        QList<double> missing;
        bool waits = false;
        for (const auto number : item.numbers) {
            const auto state = stateOf(found(host_.library.episode(item.slug, number)));
            if (library::isAway(state)) {
                waits = true; // it comes back with its disk
                why = state;
            }
            if (library::isThere(state) || library::isAway(state)) {
                continue;
            }
            missing.append(number);
            const auto task = downloads.activeTaskFor(item.slug, number);
            // The notice is not where what was left for later starts, while that is what it does.
            const bool kept = task && task->held && host_.requests.later();
            held = held || kept;
            moves = moves || !task || task->state == TaskState::Failed ||
                    (task->state == TaskState::Paused && !kept);
        }
        if (missing.isEmpty()) {
            ++(waits ? away : there);
            continue;
        }
        episodes += static_cast<int>(missing.size());
        works.append({.slug = item.slug,
                      .title = anime->title,
                      .numbers = missing,
                      .single = anime->episodeCount.value_or(0) == 1,
                      // Asked first, it is done once these actions are gone.
                      .join = [follow = host_.follow, slug = item.slug]() -> library::Stored<void> {
                          follow(slug);
                          return {};
                      }});
    }
    if (!works.isEmpty()) {
        // Where what waits says why, and what has to be asked first is asked.
        const bool waits = held || host_.requests.later() || !downloads.queueRunning() ||
                           downloads.scheduleBlocked() || !downloads.transfersEnabled() ||
                           episodes >= DownloadRequests::kConfirmFrom;
        if (waits || !moves) {
            host_.showDownloads();
        }
        if (moves) {
            host_.requests.ask(works); // it says how it went; its end makes another notice
        } else if (!waits) {
            host_.say(episodes == 1 ? QStringLiteral("El episodio ya está en la cola")
                                    : QStringLiteral("Los episodios ya están en la cola"),
                      false);
        }
        return;
    }
    const bool one = items.size() == 1 && items.first().numbers.size() == 1;
    if (away > 0) {
        explain(items, display::absence(why), true);
    } else if (gone == 0) {
        explain(items, one ? QStringLiteral("El episodio ya está descargado")
                           : QStringLiteral("Los episodios ya están descargados"));
    } else if (there == 0) {
        explain(items,
                items.size() == 1 ? kAnimeGone
                                  : QStringLiteral("Estos animes ya no están en la biblioteca."),
                true);
    } else {
        explain(items, QStringLiteral("No queda nada por descargar"));
    }
}

void NoticeActions::retry(const QList<NoticeTarget::Episodes>& items) const {
    const auto any = [this, &items](auto&& matches) {
        return std::ranges::any_of(host_.downloads.tasks(), [&](const Task& task) {
            return std::ranges::contains(items, task.slug, &NoticeTarget::Episodes::slug) &&
                   matches(task);
        });
    };
    const auto failed = [](const Task& task) { return task.state == TaskState::Failed; };
    const bool stopped = any(
        [&failed](const Task& task) { return failed(task) || task.state == TaskState::Waiting; });
    if (!stopped) {
        explain(items, QStringLiteral("No quedan descargas con error"));
        return;
    }
    for (const auto& item : items) {
        host_.downloads.retryFailed(item.slug);
    }
    const bool held = !host_.downloads.queueRunning() || !host_.downloads.scheduleAllowsNormal();
    // Held by the queue, or not one that can be tried again: Descargas says why.
    if (any(failed) || (held && any([](const Task& task) {
                            return task.state == TaskState::Queued && !task.forced;
                        }))) {
        host_.showDownloads();
    }
}

void NoticeActions::explain(const QList<NoticeTarget::Episodes>& items, const QString& why,
                            bool problem) const {
    if (items.size() == 1) {
        host_.showAnime(items.first().slug);
    } else {
        host_.showDownloads();
    }
    host_.say(why, problem);
}

} // namespace animehub::app
