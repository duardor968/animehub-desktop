import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// What can be done with the chosen episodes, floating over the foot of the page. Where it does not
// fit, all but downloading goes to its «⋯», from the end; what is always there is the playlist.
Item {
    id: root

    required property AnimeView view
    // The widest it may be.
    property alias available: line.available

    readonly property EpisodeModel episodes: view.episodes
    readonly property int count: episodes.selectedCount
    readonly property bool paged: episodes.pageCount > 1
    readonly property UpNextView playlist: ApplicationWindow.window?.app.upNext ?? null // qmllint disable missing-property

    signal cleared()

    implicitWidth: line.implicitWidth
    implicitHeight: line.implicitHeight
    Accessible.role: Accessible.ToolBar
    Accessible.name: amount.text

    RectangularShadow {
        anchors.fill: parent
        visible: !Tokens.contrast
        radius: Tokens.controlRadius
        blur: 28
        offset: Qt.vector2d(0, 10)
        color: Tokens.shadow
        opacity: Tokens.dark ? 0.55 : 0.22
    }
    // It floats over text, which its body alone would let through.
    Rectangle {
        anchors.fill: parent
        anchors.margins: 1
        radius: Tokens.controlRadius - 1
        color: Tokens.overlay
    }
    // Presses on its empty parts stay here.
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = false
    }

    Bar {
        id: line
        yields: [unwatched, watched, everything]
        overflow: more

        ToolButton {
            icon.source: Theme.source(Theme.icon.cancel)
            icon.width: 14
            icon.height: 14
            display: AbstractButton.IconOnly
            text: "Salir de la selección (Esc)"
            onClicked: root.cleared()
        }
        Label {
            id: amount
            height: parent.height
            leftPadding: 16
            rightPadding: 16
            verticalAlignment: Text.AlignVCenter
            text: root.count === 0 ? "Elige episodios" : root.count === 1 ? "1 seleccionado" : Theme.count(root.count) + " seleccionados"
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
        }
        Button {
            id: everything
            wanted: root.count < root.episodes.total
            flat: true
            text: "Seleccionar todo"
            onClicked: root.episodes.selectAll()
        }
        Button {
            id: watched
            flat: true
            enabled: root.count > 0
            text: "Marcar como visto"
            onClicked: root.view.markSelection(true)
        }
        Button {
            id: unwatched
            flat: true
            enabled: root.count > 0
            text: "Marcar como no visto"
            onClicked: root.view.markSelection(false)
        }
        Button {
            highlighted: true
            enabled: root.episodes.selectedMissing > 0
            text: root.episodes.downloadText
            icon.source: Theme.source(Theme.icon.download)
            onClicked: root.view.downloadSelection()
        }
        ToolButton {
            id: more
            icon.source: Theme.source(Theme.icon.more)
            display: AbstractButton.IconOnly
            text: "Más opciones"
            Accessible.role: Accessible.ButtonMenu
            onClicked: overflowMenu.show(more, true)
        }
    }

    ActionMenu {
        id: overflowMenu

        entries: [allEntry, pageEntry, playlistSeparator, nextEntry, queueEntry, markSeparator, watchedEntry,
                  unwatchedEntry]

        MenuEntry {
            id: allEntry
            wanted: everything.folded
            text: "Seleccionar todo"
            onTriggered: root.episodes.selectAll()
        }
        MenuEntry {
            id: pageEntry
            readonly property bool whole: root.episodes.pageSelection === Qt.Checked
            wanted: root.paged
            text: whole ? "Quitar de la selección esta página" : "Seleccionar esta página"
            onTriggered: root.episodes.selectPage(!whole)
        }
        MenuSeparator {
            id: playlistSeparator
            property bool separator: true
        }
        // In the order of the episodes, however they were chosen.
        MenuEntry {
            id: nextEntry
            enabled: root.count > 0
            text: "Reproducir a continuación"
            onTriggered: {
                root.playlist.playNext(root.view.slug, root.episodes.selection())
                root.cleared()
            }
        }
        MenuEntry {
            id: queueEntry
            enabled: root.count > 0
            text: "Añadir a la lista de reproducción"
            onTriggered: {
                root.playlist.append(root.view.slug, root.episodes.selection())
                root.cleared()
            }
        }
        MenuSeparator {
            id: markSeparator
            property bool separator: true
        }
        MenuEntry {
            id: watchedEntry
            wanted: watched.folded
            enabled: root.count > 0
            text: "Marcar como visto"
            onTriggered: root.view.markSelection(true)
        }
        MenuEntry {
            id: unwatchedEntry
            wanted: unwatched.folded
            enabled: root.count > 0
            text: "Marcar como no visto"
            onTriggered: root.view.markSelection(false)
        }
    }
}
