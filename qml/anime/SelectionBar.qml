import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with the chosen episodes, floating over the foot of the page. Where it does not
// fit, all but downloading goes to its «⋯».
Rectangle {
    id: root

    required property AnimeView view
    // The widest it may be.
    property real available: 10000

    readonly property EpisodeModel episodes: view.episodes
    readonly property int count: episodes.selectedCount
    readonly property bool allChosen: count === episodes.total
    readonly property bool paged: episodes.pageCount > 1
    readonly property bool tight: available < 760

    signal cleared()

    width: line.implicitWidth + 20
    height: 52
    radius: 26
    color: Tokens.overlay
    border.width: 1
    border.color: Tokens.overlayEdge
    Accessible.role: Accessible.ToolBar
    Accessible.name: amount.text

    // Presses on its empty parts stay here.
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = false
    }

    component Choice: Button {
        anchors.verticalCenter: parent.verticalCenter
        flat: true
    }

    Row {
        id: line
        anchors.centerIn: parent
        height: parent.height
        spacing: 6

        ToolButton {
            anchors.verticalCenter: parent.verticalCenter
            icon.source: Theme.source(Theme.icon.cancel)
            icon.width: 14
            display: AbstractButton.IconOnly
            text: "Salir de la selección (Esc)"
            onClicked: root.cleared()
        }
        Label {
            id: amount
            anchors.verticalCenter: parent.verticalCenter
            rightPadding: 8
            text: root.count === 0 ? "Elige episodios" : root.count === 1 ? "1 seleccionado" : root.count + " seleccionados"
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
        }
        Choice {
            visible: !root.allChosen && !root.tight
            text: "Seleccionar todo"
            onClicked: root.episodes.selectAll()
        }
        Choice {
            visible: !root.tight
            enabled: root.count > 0
            text: "Marcar como visto"
            onClicked: root.view.markSelection(true)
        }
        Choice {
            visible: !root.tight
            enabled: root.count > 0
            text: "Marcar como no visto"
            onClicked: root.view.markSelection(false)
        }
        Button {
            anchors.verticalCenter: parent.verticalCenter
            highlighted: true
            enabled: root.episodes.selectedMissing > 0
            text: enabled ? "Descargar " + root.episodes.selectedMissingText : "Descargar"
            icon.source: Theme.source(Theme.icon.download)
            onClicked: root.view.downloadSelection()
        }
        ToolButton {
            id: more
            visible: root.tight || root.paged
            anchors.verticalCenter: parent.verticalCenter
            icon.source: Theme.source(Theme.icon.more)
            display: AbstractButton.IconOnly
            text: "Más opciones"
            Accessible.role: Accessible.ButtonMenu
            onClicked: overflowMenu.show(more, true)
        }
    }

    ActionMenu {
        id: overflowMenu

        entries: [allEntry, pageEntry, markSeparator, watchedEntry, unwatchedEntry]

        MenuEntry {
            id: allEntry
            wanted: root.tight && !root.allChosen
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
            id: markSeparator
            property bool separator: true
        }
        MenuEntry {
            id: watchedEntry
            wanted: root.tight && root.count > 0
            text: "Marcar como visto"
            onTriggered: root.view.markSelection(true)
        }
        MenuEntry {
            id: unwatchedEntry
            wanted: root.tight && root.count > 0
            text: "Marcar como no visto"
            onTriggered: root.view.markSelection(false)
        }
    }
}
