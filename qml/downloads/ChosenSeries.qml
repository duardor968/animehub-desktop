import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with the series chosen in Descargas, with the words of their own menus: in line,
// for later or finished.
ChosenBar {
    id: root

    required property DownloadsSelection selection

    readonly property bool inLine: selection.section === DownloadsSelection.Line

    text: selection.text
    everything: selection.everything
    onCleared: selection.clear()
    onEverythingChosen: selection.chooseAll()
    yields: [removal, pause, first]
    overflow: more

    Button {
        id: first
        wanted: root.inLine && root.selection.canMoveFirst
        flat: true
        text: "Mover al principio"
        onClicked: root.selection.moveFirst()
    }
    Button {
        id: pause
        wanted: root.inLine && root.selection.canPause
        flat: true
        text: "Pausar"
        onClicked: root.selection.pause()
    }
    Button {
        id: removal
        wanted: !root.inLine
        flat: true
        text: root.selection.removeText
        onClicked: root.selection.remove()
    }
    Button {
        wanted: root.selection.mainAction !== DownloadsSelection.Nothing
        width: implicitWidth - root.lacking
        highlighted: true
        text: root.selection.mainText
        icon.source: Theme.source({
            [DownloadsSelection.Resume]: Theme.icon.play,
            [DownloadsSelection.Start]: Theme.icon.download
        }[root.selection.mainAction] ?? Theme.icon.retry)
        icon.width: 14
        icon.height: 14
        onClicked: root.selection.act()
    }
    ToolButton {
        id: more
        wanted: root.inLine
        icon.source: Theme.source(Theme.icon.more)
        display: AbstractButton.IconOnly
        text: "Más opciones"
        Accessible.role: Accessible.ButtonMenu
        onClicked: menu.show(more, true)
    }

    ActionMenu {
        id: menu

        entries: [allEntry, nowEntry, retryEntry, forceEntry, firstEntry, lastEntry, laterEntry, pauseEntry, removalLine, removeEntry]

        MenuEntry {
            id: allEntry
            wanted: root.every.folded
            text: "Seleccionar todo"
            onTriggered: root.everythingChosen()
        }
        MenuEntry {
            id: nowEntry
            wanted: root.inLine && root.selection.canRetryNow
            text: "Reintentar ahora"
            onTriggered: root.selection.retryNow()
        }
        MenuEntry {
            id: retryEntry
            wanted: root.inLine && text !== ""
            text: root.selection.retryText
            onTriggered: root.selection.retry()
        }
        MenuEntry {
            id: forceEntry
            wanted: root.inLine && root.selection.canForce
            text: "Forzar descarga"
            onTriggered: root.selection.force()
        }
        MenuEntry {
            id: firstEntry
            wanted: first.folded
            text: first.text
            onTriggered: root.selection.moveFirst()
        }
        MenuEntry {
            id: lastEntry
            wanted: root.inLine && root.selection.canMoveLast
            text: "Mover al final"
            onTriggered: root.selection.moveLast()
        }
        MenuEntry {
            id: laterEntry
            wanted: root.inLine && root.selection.canMoveToLater
            text: "Mover a Más tarde"
            onTriggered: root.selection.moveToLater()
        }
        MenuEntry {
            id: pauseEntry
            wanted: pause.folded
            text: pause.text
            onTriggered: root.selection.pause()
        }
        MenuSeparator {
            id: removalLine
            property bool separator: true
        }
        MenuEntry {
            id: removeEntry
            wanted: root.inLine || removal.folded
            text: root.selection.removeText
            onTriggered: root.selection.remove()
        }
    }
}
