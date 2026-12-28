import QtQuick
import AnimeHub
import AnimeHub.Controls

// What else can be done with one episode, only what applies to it: one menu for all the rows and
// cards of the page, at the pointer or under the «⋯» it was asked from.
Item {
    id: root

    required property AnimeView view

    readonly property UpNextView playlist: ApplicationWindow.window?.app.upNext ?? null // qmllint disable missing-property
    // Its place in the playlist; -1 out of it.
    property int queued: -1
    // Whether there is one before it to watch, and one after it watched or begun.
    property bool pendingBefore: false
    property bool startedAfter: false

    // A card or a row: number, label, watched, hasFile, first and downloadState.
    property var episode: null
    property bool movable: false

    signal selectRequested(real number)

    // Without an `anchor`, at the pointer.
    function show(episode, anchor) {
        root.episode = episode
        movable = view.canMoveToLater(episode.number)
        queued = playlist?.rowOf(view.slug, episode.number) ?? -1
        pendingBefore = view.unwatchedBefore(episode.number)
        startedAfter = view.startedAfter(episode.number)
        if (anchor)
            options.show(anchor, true)
        else
            options.showAtPointer()
    }

    // «Indicar dónde te quedaste…» for one episode, or for a film by its title.
    function askPosition(number, label) {
        position.number = number
        position.label = label
        position.open()
    }

    ActionMenu {
        id: options

        readonly property real number: root.episode?.number ?? 0

        // What removes things, last and apart.
        entries: [watchedEntry, throughEntry, backEntry, positionEntry, selectEntry, playlistSeparator, nextEntry,
                  queueEntry, unqueueEntry, fileSeparator, revealEntry, laterEntry, removalSeparator, cancelEntry,
                  trashEntry]

        MenuEntry {
            id: watchedEntry
            text: root.episode?.watched ? "Marcar como no visto" : "Marcar como visto"
            onTriggered: root.episode.watched ? root.view.markUnwatched(options.number)
                                              : root.view.markWatched(options.number)
        }
        MenuEntry {
            id: throughEntry
            wanted: root.episode !== null && !root.episode.first && (root.pendingBefore || !root.episode.watched)
            text: "Marcar como visto hasta aquí"
            onTriggered: root.view.markWatchedThrough(options.number)
        }
        // Going back to it.
        MenuEntry {
            id: backEntry
            wanted: root.startedAfter && (root.episode?.watched ?? false)
            text: "Marcar como no visto desde aquí"
            onTriggered: root.view.markUnwatchedFrom(options.number)
        }
        MenuEntry {
            id: positionEntry
            text: "Indicar dónde te quedaste…"
            onTriggered: root.askPosition(options.number, root.episode.label)
        }
        MenuEntry {
            id: selectEntry
            text: "Seleccionar"
            onTriggered: root.selectRequested(options.number)
        }
        MenuSeparator {
            id: playlistSeparator
            property bool separator: true
        }
        MenuEntry {
            id: nextEntry
            wanted: root.queued !== 0
            text: "Reproducir a continuación"
            onTriggered: root.playlist.playNext(root.view.slug, [options.number])
        }
        MenuEntry {
            id: queueEntry
            wanted: root.queued < 0
            text: "Añadir a la lista de reproducción"
            onTriggered: root.playlist.append(root.view.slug, [options.number])
        }
        MenuEntry {
            id: unqueueEntry
            wanted: root.queued >= 0
            text: "Quitar de la lista de reproducción"
            onTriggered: root.playlist.removeEpisode(root.view.slug, options.number)
        }
        MenuSeparator {
            id: fileSeparator
            property bool separator: true
        }
        MenuEntry {
            id: revealEntry
            wanted: root.episode?.hasFile ?? false
            text: "Mostrar en la carpeta"
            onTriggered: root.view.showFile(options.number)
        }
        MenuEntry {
            id: laterEntry
            wanted: root.movable
            text: "Mover a Más tarde"
            onTriggered: root.view.moveToLater(options.number)
        }
        MenuSeparator {
            id: removalSeparator
            property bool separator: true
        }
        MenuEntry {
            id: cancelEntry
            wanted: root.episode !== null && root.episode.downloadState !== ""
            text: root.episode?.downloadState === "later" ? "Quitar de Más tarde" : "Cancelar la descarga"
            onTriggered: root.view.cancelDownload(options.number, false)
        }
        MenuEntry {
            id: trashEntry
            wanted: root.episode?.hasFile ?? false
            text: "Mover a la Papelera"
            onTriggered: root.view.trashFile(options.number)
        }
    }

    PositionDialog {
        id: position
        view: root.view
    }
}
