import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with the chosen anime, floating over the foot of the page. Where it does not
// fit, all but the main one goes to its «⋯».
Rectangle {
    id: root

    required property AppController app
    property var slugs: []
    // The widest it may be.
    property real available: 10000

    readonly property LibraryModel library: app.library
    readonly property bool archive: library.archivedOnly
    // Read again as the library changes.
    readonly property var facts: library.total >= 0 ? library.selection(slugs) : ({})
    readonly property bool tight: available < 800

    signal cleared()
    signal everythingChosen()
    signal franchiseRequested(var slugs, string title)
    signal removalRequested(var slugs, string title)

    // As the home's: a large batch asks first.
    function download() {
        const works = slugs
        if (facts.missing < 25) {
            library.downloadWorks(works)
            return
        }
        confirm.ask("¿Descargar " + facts.missing + " episodios?",
                    "Se guardarán en " + app.settings.nativeDownloadDirectory + ".",
                    "Descargar", "Cancelar", () => library.downloadWorks(works))
    }
    function restore() {
        if (!library.archive(slugs, false))
            app.message(library.error, true)
    }

    function toggleFavorite() { library.setFavorite(slugs, !facts.favorite) }
    function toggleLater() { library.setWatchLater(slugs, !facts.watchLater) }
    function remove() { removalRequested(slugs, facts.title) }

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
        anchors.verticalCenter: parent?.verticalCenter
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
            text: root.slugs.length === 1 ? "1 seleccionado" : root.slugs.length + " seleccionados"
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
        }
        Choice {
            visible: !root.tight && root.slugs.length < root.library.shownCount
            text: "Seleccionar todo"
            onClicked: root.everythingChosen()
        }
        Choice {
            visible: !root.tight && !root.archive
            text: favoriteEntry.text
            onClicked: root.toggleFavorite()
        }
        Choice {
            visible: !root.tight && !root.archive
            text: laterEntry.text
            onClicked: root.toggleLater()
        }
        Choice {
            visible: !root.tight && root.archive
            text: "Eliminar…"
            onClicked: root.remove()
        }
        Button {
            anchors.verticalCenter: parent.verticalCenter
            highlighted: true
            visible: !root.archive
            enabled: root.facts.missing > 0
            text: !enabled ? "Descargar" : root.facts.missing === 1 ? "Descargar 1 episodio"
                                         : "Descargar " + root.facts.missing + " episodios"
            icon.source: Theme.source(Theme.icon.download)
            onClicked: root.download()
        }
        Button {
            anchors.verticalCenter: parent.verticalCenter
            highlighted: true
            visible: root.archive
            text: "Restaurar"
            Accessible.name: "Restaurar a la biblioteca"
            onClicked: root.restore()
        }
        ToolButton {
            id: more
            visible: root.tight || !root.archive
            anchors.verticalCenter: parent.verticalCenter
            icon.source: Theme.source(Theme.icon.more)
            display: AbstractButton.IconOnly
            text: "Más opciones"
            Accessible.role: Accessible.ButtonMenu
            onClicked: menu.show(more, true)
        }
    }

    ActionMenu {
        id: menu

        entries: [allEntry, favoriteEntry, laterEntry, franchiseEntry, removalLine, removeEntry]

        MenuEntry {
            id: allEntry
            wanted: root.tight && root.slugs.length < root.library.shownCount
            text: "Seleccionar todo"
            onTriggered: root.everythingChosen()
        }
        MenuEntry {
            id: favoriteEntry
            wanted: root.tight && !root.archive
            text: root.facts.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
            onTriggered: root.toggleFavorite()
        }
        MenuEntry {
            id: laterEntry
            wanted: root.tight && !root.archive
            text: root.facts.watchLater ? "Quitar de Ver más tarde" : "Ver más tarde"
            onTriggered: root.toggleLater()
        }
        MenuSeparator {
            id: removalLine
            property bool separator: true
        }
        MenuEntry {
            id: franchiseEntry
            wanted: !root.archive
            text: "Crear franquicia…"
            onTriggered: root.franchiseRequested(root.slugs, root.facts.title)
        }
        MenuEntry {
            id: removeEntry
            wanted: root.tight || !root.archive
            text: root.archive ? "Eliminar…" : "Quitar de la biblioteca…"
            onTriggered: root.remove()
        }
    }

    ConfirmDialog { id: confirm }
}
