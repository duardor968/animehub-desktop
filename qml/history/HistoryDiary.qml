pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// What was watched, day by day, the latest first: one line per sitting, and a quieter one for what
// was marked at once. For the keyboard it is one stop: the arrows walk the lines, Enter opens one,
// Supr takes it out. Lines that arrive above never move what is being read; at the top, they show.
Item {
    id: root

    required property HistoryView history
    property real topInset: 0
    property real sidePadding: Theme.section

    signal opened(string slug, real episode)

    // The day in hand stays at the top while its lines go under it.
    readonly property int dayHeight: 42

    ListView {
        id: list

        function reveal(row) {
            positionViewAtIndex(row, ListView.Contain)
            const item = itemAtIndex(row)
            if (item && item.y - contentY < root.dayHeight)
                contentY = Math.max(originY, item.y - root.dayHeight)
        }
        function go(row) {
            if (count === 0)
                return
            currentIndex = Math.max(0, Math.min(row, count - 1))
            reveal(currentIndex)
        }
        // The lines wholly on view, to page by them.
        function perPage() { return Math.max(1, Math.floor((height - root.dayHeight) / 60)) }
        function open(row) {
            const item = itemAtIndex(row) as HistoryRow
            if (item)
                root.opened(item.slug, item.episode)
        }

        objectName: "historyList"
        anchors.fill: parent
        anchors.topMargin: root.topInset
        visible: count > 0
        clip: true
        model: root.history
        bottomMargin: 24
        cacheBuffer: 480
        reuseItems: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}
        activeFocusOnTab: true
        highlightFollowsCurrentItem: false
        Accessible.role: Accessible.List
        Accessible.name: "Historial"

        // Reached with Tab, it starts at a line on view.
        onActiveFocusChanged: {
            if (!activeFocus || !Tokens.keyboardInUse || count === 0)
                return
            const item = itemAtIndex(currentIndex)
            if (!item || item.y + item.height <= contentY + root.dayHeight || item.y >= contentY + height)
                currentIndex = Math.max(0, indexAt(width / 2, contentY + root.dayHeight + 1))
            reveal(currentIndex)
        }
        Keys.onPressed: event => {
            const to = ({ [Qt.Key_Up]: currentIndex - 1, [Qt.Key_Down]: currentIndex + 1,
                          [Qt.Key_PageUp]: currentIndex - perPage(), [Qt.Key_PageDown]: currentIndex + perPage(),
                          [Qt.Key_Home]: 0, [Qt.Key_End]: count - 1 })[event.key]
            // Alt+arrows are the window's.
            if (event.modifiers & (Qt.AltModifier | Qt.ControlModifier))
                return
            event.accepted = true
            if (to !== undefined)
                go(to)
            else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                open(currentIndex)
            else if (event.key === Qt.Key_Delete)
                root.history.remove(currentIndex)
            else if (event.key === Qt.Key_Menu)
                rowMenu.openFor(currentIndex, itemAtIndex(currentIndex))
            else
                event.accepted = false
        }

        section.property: "day"
        section.labelPositioning: ViewSection.InlineLabels | ViewSection.CurrentLabelAtStart
        section.delegate: Rectangle {
            id: day

            required property string section

            width: ListView.view.width
            height: root.dayHeight
            color: Tokens.canvas

            Label {
                x: root.sidePadding
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 6
                text: day.section
                font.family: Tokens.display
                font.pixelSize: Tokens.subSize
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
            }
        }

        delegate: HistoryRow {
            width: ListView.view.width
            sidePadding: root.sidePadding
            focused: ListView.isCurrentItem && list.activeFocus && Tokens.keyboardInUse
            onClicked: {
                hold()
                root.opened(slug, episode)
            }
            onRemoveRequested: root.history.remove(index)
            onMenuRequested: {
                hold()
                rowMenu.openFor(index, null)
            }

            // The keyboard goes on from the line that was pressed.
            function hold() {
                list.currentIndex = index
                list.forceActiveFocus(Qt.MouseFocusReason)
            }
        }
    }

    ActionMenu {
        id: rowMenu
        objectName: "historyMenu"

        property int row: -1

        function openFor(index, anchor) {
            row = index
            if (anchor)
                show(anchor)
            else
                showAtPointer()
        }
        entries: [openEntry, separator, removeEntry]

        MenuEntry {
            id: openEntry
            text: "Ver ficha"
            onTriggered: list.open(rowMenu.row)
        }
        MenuSeparator {
            id: separator
            property bool separator: true
        }
        MenuEntry {
            id: removeEntry
            text: "Quitar del historial"
            detail: "Supr"
            onTriggered: root.history.remove(rowMenu.row)
        }
    }
    Connections {
        target: root.history

        property bool atTop: false

        function onRowsAboutToBeInserted(parent, first) { atTop = first === 0 && list.atYBeginning }
        function onRowsInserted() {
            if (atTop)
                Qt.callLater(list.positionViewAtBeginning)
        }
    }
    // Lines that come or go while the menu is open: it is still about the same one.
    Connections {
        target: root.history
        enabled: rowMenu.visible
        function onRowsInserted(parent, first, last) {
            if (first <= rowMenu.row)
                rowMenu.row += last - first + 1
        }
        function onRowsRemoved(parent, first, last) {
            if (first <= rowMenu.row && rowMenu.row <= last)
                rowMenu.close()
            else if (last < rowMenu.row)
                rowMenu.row -= last - first + 1
        }
    }

    EmptyState {
        anchors.horizontalCenter: parent.horizontalCenter
        y: root.topInset + Math.max(24, (parent.height - root.topInset - height) * 0.4)
        width: Math.min(parent.width - 2 * root.sidePadding, 480)
        visible: root.history.active && !list.visible
        glyph: root.history.empty ? "e81c" : Theme.icon.warning
        title: root.history.empty ? root.history.emptyText : "No se pudo leer el historial"
        detail: root.history.empty ? "Lo que veas aparecerá aquí, día a día." : ""
        action: root.history.empty ? "" : "Reintentar"
        // It reads as it comes on view.
        onActed: {
            root.history.active = false
            root.history.active = true
        }
    }
}
