import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with a series of "Más tarde", or with one episode of it.
ActionMenu {
    id: root

    required property LaterView later
    // Of what it was opened for, as it was then.
    property string slug
    property bool forceable
    // One episode, or 0.
    property var taskId: 0
    property bool chosen

    signal animeRequested(string slug)
    signal chooseRequested(string slug)

    // Without an anchor, at the pointer.
    function showFor(row: SeriesRow, anchor: Item) {
        slug = row.slug
        forceable = row.hasForceable
        taskId = 0
        chosen = row.chosen
        appear(anchor)
    }
    function showForEpisode(episode: EpisodeLine, anchor: Item) {
        slug = episode.slug
        forceable = episode.canForce
        taskId = episode.taskId
        appear(anchor)
    }
    function appear(anchor: Item) {
        if (anchor)
            show(anchor, true)
        else
            showAtPointer()
    }

    entries: [force, anime, choose, line, remove]

    MenuEntry {
        id: force
        wanted: root.forceable
        text: "Forzar descarga"
        onTriggered: root.taskId ? root.later.startEpisode(root.taskId, true) : root.later.start(root.slug, true)
    }
    MenuEntry {
        id: anime
        wanted: !root.taskId
        text: "Ver ficha"
        onTriggered: root.animeRequested(root.slug)
    }
    MenuEntry {
        id: choose
        wanted: !root.taskId
        text: root.chosen ? "Quitar de la selección" : "Seleccionar"
        onTriggered: root.chooseRequested(root.slug)
    }
    MenuSeparator {
        id: line
        property bool separator: true
    }
    MenuEntry {
        id: remove
        text: "Quitar de Más tarde"
        onTriggered: root.taskId ? root.later.removeEpisode(root.taskId) : root.later.remove(root.slug)
    }
}
