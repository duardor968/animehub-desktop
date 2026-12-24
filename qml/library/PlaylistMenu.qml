import QtQuick
import AnimeHub
import AnimeHub.Controls

// What else can be done with an episode of the playlist, from its row or its card.
Item {
    id: root

    required property UpNextView list
    // {slug, number}: the list may change while the menu is open.
    property var episode: ({ slug: "", number: 0 })
    property int row: -1

    // «Ver ficha», at that episode.
    signal opened(string slug, real number)
    signal closed()

    // Without an `anchor`, at the pointer.
    function openFor(episode, anchor) {
        root.episode = { slug: episode.slug, number: episode.number }
        row = here()
        if (anchor)
            options.show(anchor, true)
        else
            options.showAtPointer()
    }
    function here() { return list.rowOf(episode.slug, episode.number) }

    ActionMenu {
        id: options
        objectName: "playlistMenu"
        entries: [firstEntry, lastEntry, moveLine, openEntry, removeLine, removeEntry]
        // Once the menu has given the keyboard back to its card, which hands it on as it leaves.
        property bool leaves: false
        onClosed: {
            if (leaves)
                root.list.remove(root.here())
            leaves = false
            root.closed()
        }

        MenuEntry {
            id: firstEntry
            wanted: root.row > 0
            text: "Mover al principio"
            onTriggered: root.list.move(root.here(), 0)
        }
        MenuEntry {
            id: lastEntry
            wanted: root.row >= 0 && root.row < root.list.count - 1
            text: "Mover al final"
            onTriggered: root.list.move(root.here(), root.list.count - 1)
        }
        MenuSeparator {
            id: moveLine
            property bool separator: true
        }
        MenuEntry {
            id: openEntry
            text: "Ver ficha"
            onTriggered: root.opened(root.episode.slug, root.episode.number)
        }
        MenuSeparator {
            id: removeLine
            property bool separator: true
        }
        MenuEntry {
            id: removeEntry
            objectName: "removeFromPlaylist"
            text: "Quitar de la lista"
            onTriggered: options.leaves = true
        }
    }
}
