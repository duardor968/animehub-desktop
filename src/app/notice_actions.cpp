#include "notice_actions.h"

#include "display.h"

#include <QFileInfo>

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

bool onDisk(const std::optional<library::EpisodeRecord>& episode) {
    return episode && !episode->filePath.isEmpty() && QFileInfo(episode->filePath).isFile();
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
        if (!host_.openFolder()) {
            host_.showDownloads();
            host_.say(QStringLiteral("La carpeta de descargas no está disponible."), true);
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
    return onDisk(episode)                           ? library::FileState::Here
           : !episode || episode->filePath.isEmpty() ? library::FileState::Deleted
                                                     : host_.missed(episode->filePath);
}

void NoticeActions::reveal(const NoticeTarget::Episodes& item) const {
    const auto episode = found(host_.library.episode(item.slug, item.numbers.first()));
    if (const auto state = stateOf(episode); state == library::FileState::Here) {
        host_.reveal(episode->filePath);
    } else {
        explain({item}, display::absence(state), true);
    }
}

void NoticeActions::download(const QList<NoticeTarget::Episodes>& items) const {
    int going = 0;   // new in the queue, or going on
    int waiting = 0; // works already in the queue
    int there = 0;   // works on disk
    int away = 0;    // works on a disk that is not there
    int gone = 0;    // works out of the library
    auto why = library::FileState::Away;
    bool held = false;
    QString problem;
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
            } else if (state != library::FileState::Here) {
                missing.append(number);
            }
        }
        if (missing.isEmpty()) {
            ++(waits ? away : there);
            continue;
        }
        const auto queued = host_.downloads.enqueueMany(item.slug, missing, anime->title,
                                                        downloads::TaskOrigin::Manual);
        if (!queued) {
            problem = display::storageError(queued.error());
            continue;
        }
        host_.follow(item.slug);
        const auto moved = queued->added + queued->restarted;
        going += moved;
        waiting += moved == 0 ? 1 : 0;
        held = held || !queued->started;
    }
    if (!problem.isEmpty() || held) {
        host_.showDownloads(); // where the queue says why it waits
        if (!problem.isEmpty()) {
            host_.say(problem, true);
        }
        return;
    }
    if (going > 0) {
        return; // its end makes another notice
    }
    const bool one = items.size() == 1 && items.first().numbers.size() == 1;
    if (waiting > 0) {
        host_.showDownloads();
        host_.say(one ? QStringLiteral("El episodio ya está en la cola")
                      : QStringLiteral("Los episodios ya están en la cola"),
                  false);
    } else if (away > 0) {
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
