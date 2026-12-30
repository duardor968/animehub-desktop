pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The episodes of a series in Descargas. There can be a thousand, and the page is what scrolls: the
// list is only as tall as the view and goes along with it, so that only the rows on view exist.
// One of them takes the keyboard, with its buttons; ↑ and ↓ go to the next one.
Item {
    id: root

    required property DownloadEpisodesModel episodes
    required property DownloadsView downloads
    // In "Más tarde".
    property LaterView later: null
    property string slug
    property bool compact: false
    property bool narrow: false
    // Something is chosen in Descargas: the bar acts, not the buttons of each one.
    property bool selecting: false
    // How far down the page's view starts, from the list's top, and its height.
    property real viewTop: 0
    property real viewHeight: 0

    readonly property int rowHeight: compact ? 36 : 70
    // The keyboard is on one of its rows.
    readonly property bool entered: list.activeFocus

    signal menuRequested(EpisodeLine episode, Item anchor)
    signal cancelRequested(EpisodeLine episode)

    // From the row above.
    function enter() {
        list.currentIndex = 0
        focusCurrent(Qt.TabFocusReason)
    }
    function focusCurrent(reason) { (list.currentItem as EpisodeLine)?.focusLine(reason) }

    implicitHeight: episodes.count * rowHeight

    // In the table every bar ends before the widest buttons a row of the queue can have.
    readonly property real barWidth: {
        const room = width - (narrow ? 330 : 400) - 24 - 2 * (more.implicitWidth + 2)
        const held = !downloads.queueRunning || downloads.scheduleBlocked
        const buttons = held ? Math.max(retry.implicitWidth, force.implicitWidth + 2 + resume.implicitWidth)
                             : retry.implicitWidth
        return Math.max(0, Math.min(420, room - buttons))
    }
    component Measure: Button {
        visible: false
        flat: true
        icon.width: 13
        icon.height: 13
    }
    Measure {
        id: retry
        text: "Reintentar ahora"
        icon.source: Theme.source(Theme.icon.retry)
    }
    Measure {
        id: force
        text: "Forzar descarga"
        icon.source: Theme.source(Theme.icon.force)
    }
    Measure {
        id: resume
        text: "Reanudar"
        icon.source: Theme.source(Theme.icon.download)
    }
    ToolButton {
        id: more
        visible: false
        display: AbstractButton.IconOnly
        icon.source: Theme.source(Theme.icon.more)
        icon.width: 14
        icon.height: 14
    }

    ListView {
        id: list

        // It moves by whole rows, not with every pixel, with some to spare above and below.
        readonly property int spare: 4

        width: parent.width
        height: Math.min(root.implicitHeight,
                         (Math.ceil(root.viewHeight / root.rowHeight) + 1 + 2 * spare) * root.rowHeight)
        y: Math.max(0, Math.min(root.implicitHeight - height,
                                (Math.floor(root.viewTop / root.rowHeight) - spare) * root.rowHeight))
        interactive: false
        keyNavigationEnabled: false
        highlightFollowsCurrentItem: false
        reuseItems: true
        cacheBuffer: 0
        model: root.episodes
        currentIndex: 0

        // Its rows lie where they would in the whole list, whoever moves it to show one.
        function place() {
            contentX = 0
            contentY = originY + y
        }
        onContentXChanged: place()
        onContentYChanged: place()
        onYChanged: place()
        onHeightChanged: place()
        onOriginYChanged: place()
        onCountChanged: Qt.callLater(place)

        // The row that had the keyboard is gone: the one in its place takes it.
        onCurrentItemChanged: {
            if (activeFocus && !currentItem?.activeFocus)
                Qt.callLater(root.focusCurrent, InputModality.reason)
        }
        Keys.onPressed: event => {
            const step = event.key === Qt.Key_Up ? -1 : event.key === Qt.Key_Down ? 1 : 0
            const line = currentItem as EpisodeLine
            if (line !== null && event.key === Qt.Key_Menu) {
                event.accepted = true
                root.menuRequested(line, line.menuAnchor)
                return
            }
            if (step === 0 || line === null)
                return
            if (event.modifiers & Qt.AltModifier) {
                event.accepted = true
                if (!root.later)
                    root.downloads.moveEpisode(line.taskId, step < 0 ? DownloadsView.Up : DownloadsView.Down)
            } else if (currentIndex + step >= 0 && currentIndex + step < count) {
                event.accepted = true
                currentIndex += step
                root.focusCurrent(step < 0 ? Qt.BacktabFocusReason : Qt.TabFocusReason)
            }
        }

        delegate: EpisodeLine {
            id: line
            width: ListView.view.width
            height: root.rowHeight
            downloads: root.downloads
            later: root.later
            slug: root.slug
            compact: root.compact
            narrow: root.narrow
            selecting: root.selecting
            barWidth: root.barWidth
            current: ListView.isCurrentItem
            onActiveFocusChanged: if (activeFocus) list.currentIndex = index
            onMenuRequested: anchor => root.menuRequested(line, anchor)
            onCancelRequested: root.cancelRequested(line)
        }
    }
}
