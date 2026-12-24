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
    // With everything in line; else the quiet ones go to the «⋯».
    readonly property bool tight: available < 20 + close.width + amount.whole + (facts.missing > 0 ? get.width + 6 : 0)
                                            + (archive ? [every, removal] : [every, star, later]).reduce((sum, one) => sum + one.implicitWidth + 6, 0)
                                            + more.width + 12

    signal cleared()
    signal everythingChosen()
    signal franchiseRequested(var slugs, string title)
    signal removalRequested(var slugs, string title)

    // As the home's: a large batch asks first.
    function download(watchedToo) {
        const works = slugs
        const count = watchedToo ? facts.whole : facts.missing
        if (count < 25) {
            library.downloadWorks(works, watchedToo)
            return
        }
        confirm.ask(watchedToo ? "¿Descargar " + count + " episodios, también los vistos?"
                               : "¿Descargar los " + count + " episodios" + (facts.begun ? " restantes?" : "?"),
                    "Se guardarán en " + app.settings.nativeDownloadDirectory + ".",
                    "Descargar", "Cancelar", () => library.downloadWorks(works, watchedToo))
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
            id: close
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
            readonly property real whole: Math.ceil(measure.advanceWidth(root.facts.chosen ?? "")) + rightPadding
            // Where the franchises too do not fit, the animes they come to.
            readonly property bool brief: root.available < 20 + close.width + whole + more.width + 12
                                                           + (root.facts.missing > 0 ? get.width + 6 : 0)

            rightPadding: 8
            text: (brief ? root.facts.animes : root.facts.chosen) ?? ""
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })

            FontMetrics { id: measure; font: amount.font }
        }
        Choice {
            id: every
            visible: !root.tight && root.slugs.length < root.library.shownCount
            text: "Seleccionar todo"
            onClicked: root.everythingChosen()
        }
        Choice {
            id: star
            visible: !root.tight && !root.archive
            text: favoriteEntry.text
            onClicked: root.toggleFavorite()
        }
        Choice {
            id: later
            visible: !root.tight && !root.archive
            text: laterEntry.text
            onClicked: root.toggleLater()
        }
        Choice {
            id: removal
            visible: !root.tight && root.archive
            text: "Eliminar…"
            onClicked: root.remove()
        }
        // As on the page of an anime.
        SplitButton {
            id: get
            anchors.verticalCenter: parent.verticalCenter
            highlighted: true
            visible: !root.archive && root.facts.missing > 0
            text: root.facts.downloadText ?? ""
            iconSource: Theme.source(Theme.icon.download)
            menu: root.facts.whole > root.facts.missing ? watchedMenu : null
            menuText: "Elegir qué descargar"
            onClicked: root.download(false)
            onMenuRequested: watchedMenu.rebuild()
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
        id: watchedMenu

        entries: [watchedEntry]

        MenuEntry {
            id: watchedEntry
            text: "Descargar también los vistos (" + root.facts.whole + ")"
            onTriggered: root.download(true)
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
