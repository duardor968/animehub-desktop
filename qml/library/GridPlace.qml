import QtQuick

// Keeps the cards under the tabs where they were when the window changes size and, with it, the
// columns of the grid: which one was first, how far it had gone, and in what grid.
QtObject {
    id: root

    required property GridView view
    required property int columns

    property int first: -1
    property real passed: 0
    property int seenColumns: 0
    property real seenHeight: 0
    property bool placing: false
    // Where the first row is: the grid moves its origin as it grows and shrinks.
    readonly property real rowsTop: view.originY + (view.headerItem?.height ?? 0)

    readonly property real contentY: view.contentY
    readonly property real cellHeight: view.cellHeight

    function note() {
        if (placing || columns !== seenColumns || cellHeight !== seenHeight)
            return
        const top = contentY - rowsTop
        // The same one while its row stays: going back to a width goes back to the place.
        if (top < 0)
            first = -1
        else if (first < 0 || Math.floor(first / columns) !== Math.floor(top / cellHeight))
            first = Math.floor(top / cellHeight) * columns
        passed = top < 0 ? 0 : top % cellHeight / cellHeight
    }
    function keep() {
        seenColumns = columns
        seenHeight = cellHeight
        if (first < 0)
            return
        placing = true
        view.forceLayout()
        view.contentY = Math.min(rowsTop + (Math.floor(first / columns) + passed) * cellHeight,
                                 Math.max(view.originY, view.originY + view.contentHeight
                                                        + view.bottomMargin - view.height))
        placing = false
    }

    onContentYChanged: note()
    onColumnsChanged: Qt.callLater(keep)
    onCellHeightChanged: Qt.callLater(keep)
    Component.onCompleted: {
        seenColumns = columns
        seenHeight = cellHeight
    }
}
