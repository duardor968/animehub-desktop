import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with a work from its card, the same on every page: a right click opens it at the
// pointer, the Menu key on the card. `work`: {slug, title, posterUrl, episode}, the episode only
// if the card is about one that is out (-1 otherwise).
Item {
    id: root

    required property AppController app
    property var work: ({})
    property var known: ({})

    readonly property var missing: known.missing ?? []
    readonly property bool several: missing.length > 1
    // The card's episode, or the only one missing.
    readonly property real episode: (known.episode ?? -1) >= 0 ? known.episode
                                    : missing.length === 1 ? missing[0] : -1

    // On the pages that put the library in order, it also takes part in franchises.
    property bool organises: false
    // Lines of the page's own, before the last ones.
    default property list<QtObject> extra

    // «Ver ficha».
    signal opened(string slug)
    signal createFranchiseRequested(string slug, string title)

    function openFor(work, anchor) {
        root.work = work
        known = app.library.workState(work.slug, work.episode ?? -1)
        if (!anchor) {
            menu.showAtPointer()
            return
        }
        menu.rebuild()
        menu.popup(anchor, 12, 40)
    }

    function download(numbers) {
        app.library.downloadWork(work.slug, work.title, work.posterUrl, numbers)
    }

    ActionMenu {
        id: menu
        objectName: "workMenu"
        entries: [playEntry, openEntry, downloadsLine, episodeEntry, missingEntry, keepLine, favoriteEntry,
                  laterEntry, createEntry, detachEntry, libraryLine, addEntry, restoreEntry, removeEntry,
                  deleteEntry, copyLine, ...root.extra, copyEntry]

        // «Ver ep. 5», with it on disk.
        MenuEntry {
            id: playEntry
            wanted: Boolean(root.known.playText)
            text: root.known.playText ?? ""
            onTriggered: root.app.continueWatching(root.work.slug)
        }
        MenuEntry {
            id: openEntry
            text: "Ver ficha"
            onTriggered: root.opened(root.work.slug)
        }
        MenuSeparator {
            id: downloadsLine
            property bool separator: true
        }
        MenuEntry {
            id: episodeEntry
            wanted: root.episode >= 0
            text: root.known.single ? "Descargar" : "Descargar ep. " + String(root.episode).replace(".", ",")
            onTriggered: root.download([root.episode])
        }
        MenuEntry {
            id: missingEntry
            wanted: root.several
            text: "Descargar no vistos (" + root.missing.length + ")"
            onTriggered: {
                // As on its page: a long series asks first.
                if (root.missing.length < 25)
                    root.download(root.missing)
                else
                    question.active = true
            }
        }
        MenuSeparator {
            id: keepLine
            property bool separator: true
        }
        MenuEntry {
            id: favoriteEntry
            wanted: root.known.inLibrary === true
            text: root.known.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
            onTriggered: root.app.library.setFavorite([root.work.slug], !root.known.favorite)
        }
        MenuEntry {
            id: laterEntry
            wanted: root.known.inLibrary === true
            text: root.known.watchLater ? "Quitar de Ver más tarde" : "Ver más tarde"
            onTriggered: root.app.library.setWatchLater([root.work.slug], !root.known.watchLater)
        }
        MenuEntry {
            id: createEntry
            wanted: root.organises && root.known.inLibrary === true && !root.known.franchise
            text: "Crear franquicia…"
            onTriggered: root.createFranchiseRequested(root.work.slug, root.work.title)
        }
        MenuEntry {
            id: detachEntry
            wanted: root.organises && Boolean(root.known.franchise)
            text: "Quitar de la franquicia"
            onTriggered: {
                if (!root.app.library.setFranchiseMember(root.known.franchise, root.work.slug, false))
                    root.app.message(root.app.library.error, true)
            }
        }
        MenuSeparator {
            id: libraryLine
            property bool separator: true
        }
        MenuEntry {
            id: addEntry
            wanted: !root.known.inLibrary && !root.known.archived
            text: "Añadir a la biblioteca"
            onTriggered: root.app.library.addWork(root.work.slug, root.work.title, root.work.posterUrl)
        }
        MenuEntry {
            id: restoreEntry
            wanted: root.known.archived === true
            text: "Restaurar a la biblioteca"
            onTriggered: {
                if (!root.app.library.archive([root.work.slug], false))
                    root.app.message(root.app.library.error, true)
            }
        }
        MenuEntry {
            id: removeEntry
            wanted: root.known.inLibrary === true
            text: "Quitar de la biblioteca…"
            onTriggered: removal.active = true
        }
        MenuEntry {
            id: deleteEntry
            wanted: root.known.archived === true
            text: "Eliminar…"
            onTriggered: removal.active = true
        }
        MenuSeparator {
            id: copyLine
            property bool separator: true
        }
        MenuEntry {
            id: copyEntry
            text: "Copiar título"
            onTriggered: {
                root.app.copyToClipboard(root.work.title)
                root.app.message("Título copiado", false)
            }
        }
    }

    // Made when asked for: most menus end without them.
    Loader {
        id: question
        active: false
        sourceComponent: ConfirmDialog {
            onClosed: question.active = false
        }
        onLoaded: (item as ConfirmDialog).ask(
                      "¿Descargar " + root.missing.length + " episodios de " + root.work.title + "?",
                      "Se guardarán en " + root.app.settings.downloadDirectory + ".",
                      "Descargar", "Cancelar", () => root.download(root.missing))
    }
    Loader {
        id: removal
        active: false
        sourceComponent: LibraryRemovalDialog {
            model: root.app.library
            onClosed: removal.active = false
        }
        onLoaded: (item as LibraryRemovalDialog).show([root.work.slug], root.work.title,
                                                          root.known.archived === true)
    }
}
