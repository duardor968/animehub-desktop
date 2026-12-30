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

    // To go on and to try again are two: neither comes where the other was pressed.
    component Main: Button {
        id: main
        required property bool applies
        property string said

        wanted: applies || root.hand === main
        enabled: applies || root.hand !== main
        width: implicitWidth - root.lacking
        highlighted: true
        text: applies ? root.selection.mainText : said
        icon.width: 14
        icon.height: 14
        onClicked: {
            said = text
            root.selection.act()
        }
    }

    Button {
        id: first
        wanted: root.inLine && root.selection.canMoveFirst || root.hand === first
        enabled: root.selection.canMoveFirst || root.hand !== first
        flat: true
        text: "Mover al principio"
        onClicked: root.selection.moveFirst()
    }
    Button {
        id: pause
        wanted: root.inLine && root.selection.canPause || root.hand === pause
        enabled: root.selection.canPause || root.hand !== pause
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
    Main {
        applies: root.selection.mainAction === DownloadsSelection.Resume
        icon.source: Theme.source(Theme.icon.play)
    }
    Main {
        applies: ![DownloadsSelection.Nothing, DownloadsSelection.Resume].includes(root.selection.mainAction)
        icon.source: Theme.source(root.selection.mainAction === DownloadsSelection.Start ? Theme.icon.download
                                                                                        : Theme.icon.retry)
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
