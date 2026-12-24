pragma ComponentBehavior: Bound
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

    // For the playlist, of a work of the library: the card's own, on disk or not; without one, the
    // one it goes on with. And its place there, or -1.
    readonly property real next: !known.inLibrary ? -1 : (work.episode ?? -1) >= 0 ? work.episode : known.next
    property int queued: -1

    // Lines of the page's own, with those that copy.
    default property list<QtObject> extra
    // In the menu from the first moment, where nothing of them shows until it opens.
    Component.onCompleted: extra.forEach(entry => menu.addItem(entry))

    // «Ver ficha».
    signal opened(string slug)
    // Out of the library, put away or deleted.
    signal removed(string slug)

    function openFor(work, anchor) {
        root.work = work
        const state = app.library.workState(work.slug, work.episode ?? -1)
        // The library knows of a film of its own; of the rest, its card in the catalogue.
        if (!state.inLibrary && !state.archived && app.catalog.isFilm(work.slug))
            state.single = true
        known = state
        queued = next >= 0 ? app.upNext.rowOf(work.slug, next) : -1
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
        // What it is for, the playlist, how it is kept, what is taken of it, and apart, what takes it out.
        entries: [playEntry, openEntry, retryEntry, episodeEntry, missingEntry, addEntry, restoreEntry,
                  playlistLine, nextEntry, queueEntry, unqueueEntry, keepLine, favoriteEntry, laterEntry,
                  createEntry, detachEntry, copyLine, ...root.extra, copyEntry, linkEntry, removeLine,
                  removeEntry, deleteEntry]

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
        // What the button of its card does.
        MenuEntry {
            id: retryEntry
            wanted: root.known.failed === true
            text: "Reintentar"
            onTriggered: root.app.library.retryDownloads(root.work.slug)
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
            text: root.known.downloadText ?? ""
            onTriggered: {
                // As on its page: a long series asks first.
                if (root.missing.length < 25)
                    root.download(root.missing)
                else
                    question.active = true
            }
        }
        MenuSeparator {
            id: playlistLine
            property bool separator: true
        }
        MenuEntry {
            id: nextEntry
            wanted: root.next >= 0 && root.queued !== 0
            text: "Reproducir a continuación"
            onTriggered: root.app.upNext.playNext(root.work.slug, root.next)
        }
        MenuEntry {
            id: queueEntry
            wanted: root.next >= 0 && root.queued < 0
            text: "Añadir a la lista de reproducción"
            onTriggered: root.app.upNext.append(root.work.slug, root.next)
        }
        MenuEntry {
            id: unqueueEntry
            wanted: root.queued >= 0
            text: "Quitar de la lista de reproducción"
            onTriggered: root.app.upNext.removeEpisode(root.work.slug, root.next)
        }
        MenuSeparator {
            id: keepLine
            property bool wanted: root.known.inLibrary === true
            property bool separator: true
        }
        MenuEntry {
            id: favoriteEntry
            wanted: root.known.inLibrary === true
            text: root.known.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
            onTriggered: root.app.library.setFavorite([root.work.slug], !root.known.favorite)
        }
        MenuEntry {
            // Kept without being followed, as on its page: without the check, it is followed again.
            id: laterEntry
            wanted: !root.known.archived
            ticks: true
            on: root.known.watchLater === true
            text: "Ver más tarde"
            onTriggered: {
                if (root.known.inLibrary)
                    root.app.library.setWatchLater([root.work.slug], !root.known.watchLater)
                else
                    root.app.library.addForLater(root.work.slug, root.work.title, root.work.posterUrl)
            }
        }
        MenuEntry {
            id: createEntry
            objectName: "createFranchiseEntry"
            wanted: root.known.inLibrary === true && !root.known.franchise
            text: "Crear franquicia…"
            onTriggered: creation.active = true
        }
        MenuEntry {
            id: detachEntry
            wanted: Boolean(root.known.franchise)
            text: "Quitar de la franquicia"
            onTriggered: {
                if (!root.app.library.setFranchiseMember(root.known.franchise, root.work.slug, false))
                    root.app.message(root.app.library.error, true)
            }
        }
        MenuEntry {
            id: addEntry
            wanted: !root.known.inLibrary && !root.known.archived
            text: "Añadir a la biblioteca"
            onTriggered: root.app.library.addWork(root.work.slug, root.work.title, root.work.posterUrl)
        }
        MenuEntry {
            id: restoreEntry
            objectName: "restoreArchivedEntry"
            wanted: root.known.archived === true
            text: "Restaurar a la biblioteca"
            onTriggered: {
                if (!root.app.library.archive([root.work.slug], false))
                    root.app.message(root.app.library.error, true)
            }
        }
        MenuEntry {
            id: removeEntry
            objectName: "removeWorkEntry"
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
        MenuEntry {
            id: linkEntry
            text: "Copiar enlace"
            onTriggered: {
                root.app.copyToClipboard(root.known.link)
                root.app.message("Enlace copiado", false)
            }
        }
        MenuSeparator {
            id: removeLine
            property bool separator: true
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
                      "¿Descargar los " + root.missing.length + " episodios " + (root.known.begun ? "restantes " : "")
                      + "de " + root.work.title + "?",
                      "Se guardarán en " + root.app.settings.nativeDownloadDirectory + ".",
                      "Descargar", "Cancelar", () => root.download(root.missing))
    }
    Loader {
        id: creation
        active: false
        sourceComponent: CreateFranchiseDialog {
            model: root.app.library
            onCreated: id => root.ApplicationWindow.window.openFranchise(id) // qmllint disable missing-property
            onClosed: creation.active = false
        }
        onLoaded: (item as CreateFranchiseDialog).askFor([root.work.slug], root.work.title)
    }
    Loader {
        id: removal
        active: false
        sourceComponent: LibraryRemovalDialog {
            model: root.app.library
            onCompleted: root.removed(root.work.slug)
            onClosed: removal.active = false
        }
        onLoaded: (item as LibraryRemovalDialog).show([root.work.slug], root.work.title,
                                                          root.known.archived === true)
    }
}
