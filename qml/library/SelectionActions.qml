import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// What can be done with the chosen anime, floating over the foot of the page. Where it does not
// fit, all but the main one goes to its «⋯», from the end.
Item {
    id: root

    required property AppController app
    property var slugs: []
    // The widest it may be.
    property alias available: line.available

    readonly property LibraryModel library: app.library
    readonly property bool archive: library.archivedOnly
    // Read again as the library changes.
    readonly property var facts: library.total >= 0 ? library.selection(slugs) : ({})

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
        yields: [later, star, removal, every]
        overflow: more

        ToolButton {
            id: close
            icon.source: Theme.source(Theme.icon.cancel)
            icon.width: 14
            icon.height: 14
            display: AbstractButton.IconOnly
            text: "Salir de la selección (Esc)"
            onClicked: root.cleared()
        }
        Label {
            id: amount
            // Where the franchises too do not fit, the animes they come to.
            readonly property bool brief: root.available < close.fullWidth + leftPadding + rightPadding
                                                           + Math.ceil(measure.advanceWidth(root.facts.chosen ?? ""))
                                                           + (get.wanted ? get.fullWidth : 0) + more.fullWidth

            height: parent.height
            leftPadding: 16
            rightPadding: 16
            verticalAlignment: Text.AlignVCenter
            text: (brief ? root.facts.animes : root.facts.chosen) ?? ""
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })

            FontMetrics { id: measure; font: amount.font }
        }
        Button {
            id: every
            wanted: root.slugs.length < root.library.shownCount
            flat: true
            text: "Seleccionar todo"
            onClicked: root.everythingChosen()
        }
        Button {
            id: star
            wanted: !root.archive
            flat: true
            text: favoriteEntry.text
            onClicked: root.toggleFavorite()
        }
        Button {
            id: later
            wanted: !root.archive
            flat: true
            text: laterEntry.text
            onClicked: root.toggleLater()
        }
        Button {
            id: removal
            wanted: root.archive
            flat: true
            text: "Eliminar…"
            onClicked: root.remove()
        }
        // As on the page of an anime.
        SplitButton {
            id: get
            wanted: !root.archive && root.facts.missing > 0
            width: implicitWidth - line.lacking
            highlighted: true
            text: root.facts.downloadText ?? ""
            iconSource: Theme.source(Theme.icon.download)
            menu: root.facts.whole > root.facts.missing ? watchedMenu : null
            menuText: "Elegir qué descargar"
            onClicked: root.download(false)
            onMenuRequested: watchedMenu.rebuild()
        }
        Button {
            wanted: root.archive
            highlighted: true
            text: "Restaurar"
            Accessible.name: "Restaurar a la biblioteca"
            onClicked: root.restore()
        }
        ToolButton {
            id: more
            wanted: !root.archive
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
            wanted: every.folded
            text: "Seleccionar todo"
            onTriggered: root.everythingChosen()
        }
        MenuEntry {
            id: favoriteEntry
            wanted: star.folded
            text: root.facts.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
            onTriggered: root.toggleFavorite()
        }
        MenuEntry {
            id: laterEntry
            wanted: later.folded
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
            wanted: removal.folded || !root.archive
            text: root.archive ? "Eliminar…" : "Quitar de la biblioteca…"
            onTriggered: root.remove()
        }
    }

    ConfirmDialog { id: confirm }
}
