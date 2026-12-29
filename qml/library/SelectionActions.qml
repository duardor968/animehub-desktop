import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with the chosen anime.
ChosenBar {
    id: root

    required property AppController app
    property var slugs: []

    readonly property LibraryModel library: app.library
    readonly property bool archive: library.archivedOnly
    // Read again as the library changes.
    readonly property var facts: library.total >= 0 ? library.selection(slugs) : ({})

    signal franchiseRequested(var slugs, string title)
    signal removalRequested(var slugs, string title)

    function restore() {
        if (!library.archive(slugs, false))
            app.message(library.error, true)
    }

    function toggleFavorite() { library.setFavorite(slugs, !facts.favorite) }
    function toggleLater() { library.setWatchLater(slugs, !facts.watchLater) }
    function remove() { removalRequested(slugs, facts.title) }

    text: facts.chosen ?? ""
    brief: facts.animes ?? ""
    everything: slugs.length >= library.shownCount
    yields: [later, star, removal]
    overflow: more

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
    Button {
        wanted: !root.archive && root.facts.missing > 0
        width: implicitWidth - root.lacking
        highlighted: true
        text: root.facts.downloadText ?? ""
        icon.source: Theme.source(Theme.icon.download)
        onClicked: root.library.downloadWorks(root.slugs, false)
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

    ActionMenu {
        id: menu

        entries: [allEntry, wholeEntry, favoriteEntry, laterEntry, franchiseEntry, removalLine, removeEntry]

        MenuEntry {
            id: allEntry
            wanted: root.every.folded
            text: "Seleccionar todo"
            onTriggered: root.everythingChosen()
        }
        // The button leaves out what is watched.
        MenuEntry {
            id: wholeEntry
            wanted: !root.archive && text !== ""
            text: root.facts.wholeText ?? ""
            onTriggered: root.library.downloadWorks(root.slugs, true)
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
            text: root.facts.watchLater ? "Quitar de Ver más tarde" : "Añadir a Ver más tarde"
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
}
