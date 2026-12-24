import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The head of the episode list: how many there are, the span on view of a long series, the watched
// ones folded away, and choosing several.
RowLayout {
    id: root

    required property AnimeView view
    property bool selecting: false
    readonly property EpisodeModel episodes: view.episodes

    signal moved()
    signal selectionToggled()

    spacing: 6

    Label {
        text: "Episodios"
        font.family: Tokens.display
        font.pixelSize: Tokens.sectionSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.Heading
    }
    Label {
        Layout.leftMargin: 6
        visible: root.episodes.total > 0
        text: root.episodes.total.toLocaleString(Qt.locale("es-ES"), "f", 0)
        color: Tokens.muted
        font.family: Tokens.display
        font.pixelSize: Tokens.sectionSize
    }
    BusyIndicator {
        Layout.leftMargin: 6
        Layout.preferredWidth: 18
        Layout.preferredHeight: 18
        running: root.view.refreshing
        visible: running
    }
    Item { Layout.fillWidth: true }
    Bar {
        PageBox {
            visible: root.episodes.pageCount > 1
            episodes: root.episodes
            onMoved: root.moved()
        }
        Button {
            visible: root.episodes.watchedBefore > 0
            flat: true
            text: (root.episodes.showWatched ? "Ocultar " : "Mostrar ")
                  + (root.episodes.watchedBefore === 1 ? "el visto" : "los " + root.episodes.watchedBefore + " vistos")
            onClicked: root.episodes.showWatched = !root.episodes.showWatched
        }
        ToolButton {
            visible: root.episodes.total > 1
            icon.source: Theme.source(Theme.icon.multiSelect)
            display: AbstractButton.IconOnly
            text: root.selecting ? "Salir de la selección (Esc)" : "Seleccionar episodios"
            checked: root.selecting
            onClicked: root.selectionToggled()
        }
    }
}
