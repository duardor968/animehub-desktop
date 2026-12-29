pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A part of Descargas under its heading, which folds it: its series, one under another. In
// "A continuación" they are dragged up and down, and the page follows at its edges.
Column {
    id: root

    required property DownloadsView downloads
    required property DownloadSeriesModel series
    required property DownloadsSelection selection
    // The page's scroll, and how far down this section its view starts.
    required property Flickable view
    property real viewTop: 0
    property string title
    property bool folded: false
    property bool finished: false
    // "Más tarde": what was added without starting.
    property LaterView later: null
    property bool sortable: false
    property bool compact: false
    // Unfolded series, by slug.
    property var unfolded: ({})
    property alias tools: heading.tools
    property alias repeater: rows
    readonly property bool open: series.count > 0 && !folded
    readonly property int part: later ? DownloadsSelection.Later
                                : finished ? DownloadsSelection.Completed : DownloadsSelection.Line

    signal foldToggled()
    signal seriesToggled(string slug)
    signal menuRequested(SeriesRow row, Item anchor)
    signal episodeMenuRequested(string series, EpisodeLine episode, Item anchor)
    signal episodeCancelRequested(string series, EpisodeLine episode)
    // The keyboard goes past the first or the last row.
    signal stepped(int step)
    // The row with the keyboard is not here any more.
    signal focusLeft(string slug, int index)
    signal rowGone(Item row, int index)
    signal reordered()

    // Whether the page keeps in place what is under a row that comes or goes: nothing glides then.
    property var steady: row => false

    function rowAt(index) { return rows.itemAt(index) as SeriesRow }
    function focusRow(index, reason) {
        const row = rowAt(Math.max(0, Math.min(rows.count - 1, index)))
        row?.focusHead(reason)
        return row !== null
    }
    function focusSeries(slug, reason) {
        for (let i = 0; i < rows.count; ++i) {
            if (rowAt(i)?.slug === slug)
                return focusRow(i, reason)
        }
        return false
    }

    // Of the row that holds it, or -1.
    function indexHolding(item) {
        for (let up = item; up !== null && up !== root; up = up.parent) {
            if (up instanceof SeriesRow)
                return up.index
        }
        return -1
    }

    // What is folded away is not there to be chosen.
    onFoldedChanged: selection.fold(series, folded)
    Component.onCompleted: selection.fold(series, folded)

    visible: series.count > 0
    spacing: 2

    SectionHeading {
        id: heading
        width: root.width
        title: root.title
        count: root.series.count
        // Of one work, its row says it.
        details: later && (series.count > 1 || root.folded) ? [[later.summary], [later.problem, Tokens.danger]] : []
        folded: root.folded
        onToggled: root.foldToggled()
    }

    Item {
        id: fold
        property real shown: root.open ? 1 : 0

        width: root.width
        height: Math.round(list.height * shown)
        visible: shown > 0
        opacity: shown
        clip: shown < 1
        Behavior on shown { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }

        Column {
            id: list
            width: parent.width
            spacing: 2
            Accessible.role: Accessible.List
            Accessible.name: root.title
            move: root.shifting ? root.slide : null
            add: root.shifting ? root.fadeIn : null

            Repeater {
                id: rows
                model: root.open || fold.shown > 0 ? root.series : null
                delegate: SeriesRow {
                    id: row
                    width: list.width
                    downloads: root.downloads
                    selection: root.selection
                    part: root.part
                    finished: root.finished
                    later: root.later
                    compact: root.compact
                    deaf: arriving.running
                    sortable: root.sortable && root.series.count > 1
                    expanded: root.unfolded[slug] === true
                    displacement: root.displacement(index)
                    viewTop: root.viewTop - fold.y
                    viewHeight: root.view.height
                    onToggled: root.seriesToggled(slug)
                    onMenuRequested: anchor => root.menuRequested(row, anchor)
                    onEpisodeMenuRequested: (episode, anchor) => root.episodeMenuRequested(title, episode, anchor)
                    onEpisodeCancelRequested: episode => root.episodeCancelRequested(title, episode)
                    onStepRequested: step => {
                        const next = index + step
                        if (next < 0 || next >= rows.count)
                            root.stepped(step)
                        else
                            root.focusRow(next, step < 0 ? Qt.BacktabFocusReason : Qt.TabFocusReason)
                    }
                    onDragged: offset => root.dragTo(row, offset)
                    onDropped: root.drop()
                }
                onItemRemoved: (index, item) => {
                    const gone = item as SeriesRow
                    root.rowGone(gone, index)
                    if (gone.activeFocus && root.open)
                        root.focusLeft(gone.slug, index)
                }
            }
        }
    }

    // The rows glide to their new places when the list changes, not when one unfolds.
    property bool shifting: false
    readonly property Transition slide: Transition {
        NumberAnimation { property: "y"; duration: Tokens.medium; easing.type: Easing.OutCubic }
    }
    readonly property Transition fadeIn: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.medium }
    }
    Timer {
        id: shifted
        interval: Tokens.medium + 60
        onTriggered: root.shifting = false
    }
    function shift() {
        shifting = true
        shifted.restart()
    }
    Timer { id: arriving; interval: 600 }
    Connections {
        target: root.series
        function onRowsRemoved() { arriving.restart() }
        function onRowsInserted() { arriving.restart() }
        function onRowsMoved() { arriving.restart() }
        function onRowsAboutToBeMoved() {
            root.reordered()
            root.shift()
        }
        function onRowsAboutToBeInserted(parent, first) { if (!root.steady(root.rowAt(first))) root.shift() }
        function onRowsAboutToBeRemoved(parent, first) { if (!root.steady(root.rowAt(first))) root.shift() }
    }

    // Dragging a row: from where, to where it would go, and the room the ones between make.
    property SeriesRow taken: null
    property int to: -1
    property real offset: 0
    property real scrolled: 0 // where the page was when it began

    function displacement(index) {
        if (taken === null || to < 0 || index === taken.index)
            return 0
        const room = taken.height + list.spacing
        return index > taken.index && index <= to ? -room : index < taken.index && index >= to ? room : 0
    }
    function dragTo(row, moved) {
        if (taken !== row) {
            taken = row
            scrolled = view.contentY
        }
        offset = moved
        follow()
    }
    function follow() {
        const free = offset + view.contentY - scrolled
        const moved = Math.max(-taken.y, Math.min(list.height - taken.height - taken.y, free))
        taken.drag(moved)
        let place = taken.index
        for (let i = 0; i < rows.count; ++i) {
            const other = rowAt(i)
            const middle = other.y + other.height / 2
            if (i > taken.index && taken.y + moved + taken.height > middle)
                place = i
            else if (i < taken.index && taken.y + moved < middle && i < place)
                place = i
        }
        to = place
        const top = fold.y + taken.y + moved - viewTop
        const above = top - Tokens.topBarHeight - 24
        const below = top + taken.headHeight + 24 - view.height
        edge.pace = above < 0 ? Math.max(-1, above / 80) : below > 0 ? Math.min(1, below / 80) : 0
    }
    function drop() {
        const from = taken?.index ?? -1
        const place = to
        taken = null
        to = -1
        edge.pace = 0
        if (from >= 0 && place >= 0 && place !== from)
            downloads.moveSeries(from, place)
    }
    FrameAnimation {
        id: edge
        property real pace: 0

        running: root.taken !== null && pace !== 0
        onTriggered: {
            const most = Math.max(0, root.view.contentHeight - root.view.height)
            const next = Math.max(0, Math.min(most, root.view.contentY + pace * frameTime * 900))
            if (next === root.view.contentY)
                return
            root.view.contentY = next
            root.follow()
        }
    }
}
