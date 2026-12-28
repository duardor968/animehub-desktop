import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with one episode of Descargas: only what applies.
ActionMenu {
    id: root

    required property DownloadsView downloads
    // Of the episode it was opened for, as it was then.
    property var taskId: 0
    property string slug
    property var task: ({})

    signal cancelRequested(var taskId, string label, string partial)

    // Without an anchor, at the pointer.
    function showFor(episode: EpisodeLine, anchor: Item) {
        taskId = episode.taskId
        slug = episode.slug
        task = {
            label: episode.label, partial: episode.partial, completed: episode.completed, file: episode.hasFile,
            retry: episode.canRetry, retryNow: episode.canRetryNow, force: episode.canForce && !episode.completed,
            up: episode.canMoveUp, down: episode.canMoveDown, later: downloads.canMoveToLater(episode.slug, episode.taskId), pause: episode.canPause, resume: episode.canResume,
            cancel: episode.canCancel, remove: episode.canRemove || episode.completed
        }
        if (anchor)
            show(anchor, true)
        else
            showAtPointer()
    }

    entries: [watch, folder, now, retry, force, first, last, later, pause, resume, line, cancel, remove]

    MenuEntry {
        id: watch
        wanted: root.task.file === true
        text: "Ver"
        onTriggered: root.downloads.play(root.taskId)
    }
    MenuEntry {
        id: folder
        wanted: root.task.file === true
        text: "Mostrar en la carpeta"
        onTriggered: root.downloads.showFile(root.taskId)
    }
    MenuEntry {
        id: now
        wanted: root.task.retryNow === true
        text: "Reintentar ahora"
        onTriggered: root.downloads.retry(root.taskId)
    }
    MenuEntry {
        id: retry
        wanted: root.task.retry === true
        text: "Reintentar"
        onTriggered: root.downloads.retry(root.taskId)
    }
    MenuEntry {
        id: force
        wanted: root.task.force === true
        text: "Forzar descarga"
        onTriggered: root.downloads.forceTask(root.taskId)
    }
    MenuEntry {
        id: first
        wanted: root.task.up === true
        text: "Mover al principio"
        onTriggered: root.downloads.moveEpisode(root.taskId, DownloadsView.First)
    }
    MenuEntry {
        id: last
        wanted: root.task.down === true
        text: "Mover al final"
        onTriggered: root.downloads.moveEpisode(root.taskId, DownloadsView.Last)
    }
    MenuEntry {
        id: later
        wanted: root.task.later === true
        text: "Mover a Más tarde"
        onTriggered: root.downloads.moveToLater(root.slug, root.taskId)
    }
    MenuEntry {
        id: pause
        wanted: root.task.pause === true
        text: "Pausar"
        onTriggered: root.downloads.pause(root.taskId)
    }
    MenuEntry {
        id: resume
        wanted: root.task.resume === true
        text: "Reanudar"
        onTriggered: root.downloads.resume(root.taskId)
    }
    MenuSeparator {
        id: line
        property bool separator: true
    }
    MenuEntry {
        id: cancel
        wanted: root.task.cancel === true
        text: "Cancelar la descarga" + (root.task.partial ? "…" : "")
        onTriggered: root.cancelRequested(root.taskId, root.task.label, root.task.partial)
    }
    MenuEntry {
        id: remove
        wanted: root.task.remove === true
        text: "Quitar de la lista"
        onTriggered: root.downloads.forget(root.taskId)
    }
}
