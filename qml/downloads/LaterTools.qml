import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with all of "Más tarde": an hour for it to start by itself, starting it now, and
// the rest under «⋯».
Row {
    id: root

    required property LaterView later
    // The section's rows are on view.
    property bool unfolded: true

    spacing: 2
    rightPadding: -10 // ends where its rows do

    Button {
        id: hour
        flat: true
        text: root.later.startMinute < 0 ? "Empezar a las…" : root.later.startText
        icon.source: Theme.source(Theme.icon.clock)
        icon.width: 14
        icon.height: 14
        onClicked: start.visible ? start.close() : start.open()

        LaterStart {
            id: start
            y: hour.height + 8
            later: root.later
        }
    }
    Button {
        visible: root.later.ready > 1 && !(root.unfolded && root.later.series.count === 1) // its row has it
        flat: true
        text: "Descargar todo (" + root.later.ready + ")"
        icon.source: Theme.source(Theme.icon.download)
        icon.width: 14
        icon.height: 14
        onClicked: root.later.start()
    }
    ToolButton {
        id: more
        anchors.verticalCenter: parent.verticalCenter
        display: AbstractButton.IconOnly
        icon.source: Theme.source(Theme.icon.more)
        text: "Más opciones"
        Accessible.name: "Más opciones de Más tarde"
        Accessible.role: Accessible.ButtonMenu
        onClicked: menu.show(more, true)
    }

    ActionMenu {
        id: menu

        entries: [force, line, remove]

        MenuEntry {
            id: force
            wanted: root.later.ready > 0
            text: "Forzar descarga"
            onTriggered: root.later.start("", true)
        }
        MenuSeparator {
            id: line
            property bool separator: true
        }
        MenuEntry {
            id: remove
            text: "Quitar todo"
            onTriggered: root.later.remove()
        }
    }
}
