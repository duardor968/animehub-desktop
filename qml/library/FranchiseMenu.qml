pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// What can be done with a franchise, the same in the list, among the posters and on its page.
// `group`: {id, title, works}, the works its row or its page shows, by slug.
Item {
    id: root

    required property AppController app
    property var group: ({ id: 0, title: "", works: [] })
    // Read as it opens: what it goes on with (LibraryModel.franchiseNext), and what its works are.
    property var next: ({})
    property var facts: ({})
    // Its own page is where «Ver franquicia» goes.
    property bool opens: true
    // Lines of the page's own, after that one.
    default property list<QtObject> extra

    // In the menu from the first moment, where nothing of them shows until it opens.
    Component.onCompleted: extra.forEach(entry => menu.addItem(entry))

    readonly property LibraryModel library: app.library
    readonly property bool archive: library.archivedOnly

    signal opened(var id)
    // Its works are out of the library, put away or deleted.
    signal removed(var id)

    // Under `anchor`, or at the pointer without one.
    function openFor(group, anchor) {
        root.group = group
        next = library.franchiseNext(group.id)
        facts = library.selection(group.works)
        if (anchor)
            menu.show(anchor, false)
        else
            menu.showAtPointer()
    }
    // What the button of its page does.
    function goOn(id) {
        const step = library.franchiseNext(id)
        if (step.action !== undefined && step.action !== "busy")
            app.continueWatching(step.slug)
    }
    function addTo(group) {
        root.group = group
        joining.active = true
    }

    ActionMenu {
        id: menu
        objectName: "franchiseMenu"
        entries: [nextEntry, openEntry, keepLine, favoriteEntry, laterEntry, addEntry,
                  copyLine, ...root.extra, copyEntry, removeLine, restoreEntry, removeEntry]

        MenuEntry {
            id: nextEntry
            wanted: root.opens && !root.archive && root.next.action !== undefined && root.next.action !== "busy"
            text: root.next.text ?? ""
            onTriggered: root.goOn(root.group.id)
        }

        MenuEntry {
            id: openEntry
            wanted: root.opens
            text: "Ver franquicia"
            onTriggered: root.opened(root.group.id)
        }
        MenuSeparator {
            id: keepLine
            property bool separator: true
        }
        MenuEntry {
            id: favoriteEntry
            wanted: !root.archive && root.group.works.length > 0
            text: root.facts.favorite ? "Quitar de favoritos" : "Añadir a favoritos"
            onTriggered: root.library.setFavorite(root.group.works, !root.facts.favorite)
        }
        MenuEntry {
            id: laterEntry
            wanted: !root.archive && root.group.works.length > 0
            text: root.facts.watchLater ? "Quitar de Ver más tarde" : "Añadir a Ver más tarde"
            onTriggered: root.library.setWatchLater(root.group.works, !root.facts.watchLater)
        }
        MenuEntry {
            id: addEntry
            text: "Añadir anime…"
            onTriggered: root.addTo(root.group)
        }
        MenuSeparator {
            id: copyLine
            property bool separator: true
        }
        MenuEntry {
            id: copyEntry
            text: "Copiar título"
            onTriggered: {
                root.app.copyToClipboard(root.group.title)
                root.app.message("Título copiado", false)
            }
        }
        MenuSeparator {
            id: removeLine
            property bool separator: true
        }
        MenuEntry {
            id: restoreEntry
            wanted: root.archive && root.group.works.length > 0
            text: "Restaurar a la biblioteca"
            onTriggered: {
                if (!root.library.archive(root.group.works, false))
                    root.app.message(root.library.error, true)
            }
        }
        MenuEntry {
            id: removeEntry
            wanted: root.group.works.length > 0
            text: root.archive ? "Eliminar…" : "Quitar de la biblioteca…"
            onTriggered: removal.active = true
        }
    }

    // Made when asked for, as those of a work.
    Loader {
        id: removal
        active: false
        sourceComponent: LibraryRemovalDialog {
            model: root.library
            onCompleted: root.removed(root.group.id)
            onClosed: removal.active = false
        }
        onLoaded: (item as LibraryRemovalDialog).show(root.group.works, root.group.title, root.archive)
    }
    Loader {
        id: joining
        active: false
        sourceComponent: ModalDialog {
            id: dialog
            property string failure: ""

            width: 480
            title: "Añadir a la franquicia"
            onOpened: (choices.count > 0 ? choices : cancelButton).forceActiveFocus(InputModality.reason)
            onClosed: joining.active = false

            Column {
                width: dialog.availableWidth
                spacing: 12

                ComboBox {
                    id: choices
                    visible: count > 0
                    width: parent.width
                    model: root.library.memberChoices(root.group.id)
                    textRole: "title"
                    valueRole: "slug"
                    Accessible.name: "Anime de la biblioteca"
                    // Closed, Enter works the main button from here too.
                    Keys.onReturnPressed: event => {
                        event.accepted = !popup.visible
                        if (event.accepted)
                            addButton.click()
                    }
                    Keys.onEnterPressed: event => {
                        event.accepted = !popup.visible
                        if (event.accepted)
                            addButton.click()
                    }
                }
                Label {
                    width: parent.width
                    visible: choices.count === 0
                    text: "Todos los animes de la biblioteca están en esta franquicia."
                    color: Tokens.secondary
                    lineHeight: 1.2
                    wrapMode: Text.Wrap
                }
                Notice {
                    width: parent.width
                    visible: text !== ""
                    tone: Tokens.danger
                    text: dialog.failure
                }
            }
            footer: DialogFoot {
                Button {
                    id: addButton
                    highlighted: true
                    text: "Añadir"
                    enabled: choices.currentIndex >= 0
                    onClicked: {
                        if (root.library.setFranchiseMember(root.group.id, choices.currentValue, true))
                            dialog.close()
                        else
                            dialog.failure = root.library.error
                    }
                }
                Button {
                    id: cancelButton
                    text: "Cancelar"
                    onClicked: dialog.reject()
                }
            }
        }
        onLoaded: (item as ModalDialog).open()
    }
}
