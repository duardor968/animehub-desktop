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

    // «Ver ficha».
    signal opened(string slug)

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
        entries: [openEntry, downloadsLine, episodeEntry, missingEntry, libraryLine, addEntry, restoreEntry,
                  removeEntry, copyLine, copyEntry]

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
        onLoaded: (item as LibraryRemovalDialog).show([root.work.slug], root.work.title, false)
    }
}
