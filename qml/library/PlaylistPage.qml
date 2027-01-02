pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The playlist whole: its rows in order, moved by dragging them or with Alt+↑ and Alt+↓, what is
// left of it, and playing it from its first or from any of them.
Item {
    id: root

    required property AppController app

    readonly property UpNextView list: app.upNext
    readonly property bool underTabs: true
    readonly property bool empty: list.count === 0

    // As an anime's page: where the window was before, by its name.
    readonly property var origin: ApplicationWindow.window?.origin // qmllint disable missing-property
                                  ?? { text: "Inicio", go: () => root.homeRequested() }

    signal homeRequested()
    // Esc goes back as the window's ← does.
    signal back()
    signal opened(string slug, real number)

    function enter(reason) { if (!empty) rows.forceActiveFocus(reason) }

    Keys.onEscapePressed: {
        if (rows.carrying)
            rows.release()
        else
            back()
    }

    // What had the keyboard went with the last row: the page keeps it, until there are rows again.
    function keepKeyboard() {
        const item = ApplicationWindow.window?.activeFocusItem ?? null
        if (visible && empty && (!item?.parent || !item.visible))
            root.forceActiveFocus(InputModality.reason)
        else if (visible && !empty && item === root)
            rows.forceActiveFocus(InputModality.reason)
    }
    onEmptyChanged: Qt.callLater(keepKeyboard)

    PlaylistMenu {
        id: menu
        list: root.list
        onOpened: (slug, number) => root.opened(slug, number)
    }

    // In the header; and the main one alone (`brief`), in the bar that stays once the header is gone.
    component Tools: Bar {
        id: tools
        property bool brief: false

        // Of its line, what the title leaves, or all of it with the title over it.
        readonly property real line: root.width - 2 * Theme.section
        readonly property real room: line < 760 ? line
                                     : line - 28 - titled.advanceWidth("Lista de reproducción" + Theme.count(root.list.count))
        FontMetrics { id: titled; font.family: Tokens.display; font.pixelSize: Tokens.titleSize; font.weight: Font.DemiBold }

        function enter(reason) { shown.find(item => item.enabled)?.forceActiveFocus(reason) }
        // From the bar to the row the list is at, over the header that is out of sight.
        function onward(event) {
            event.accepted = brief
            if (brief)
                rows.forceActiveFocus(Qt.TabFocusReason)
        }

        Button {
            id: play
            objectName: tools.brief ? "playPlaylistBar" : "playPlaylistPage"
            wanted: !tools.brief || root.list.playable
            highlighted: true
            enabled: root.list.playable
            text: "Reproducir"
            icon.source: Theme.source(Theme.icon.play)
            icon.width: 14
            icon.height: 14
            Accessible.description: root.list.blocked
            Keys.onTabPressed: event => tools.onward(event)
            onClicked: root.list.play()
        }
        Button {
            id: ask
            objectName: tools.brief ? "" : "downloadPlaylist"
            wanted: root.list.missingCount > 1 && (!tools.brief || !root.list.playable)
            readonly property string whole: Theme.downloadLabel(Theme.count(root.list.missingCount) + " episodios")
            readonly property bool fits: tools.brief
                || play.fullWidth + clear.fullWidth + leftPadding + icon.width + spacing
                   + Math.ceil(measure.advanceWidth(whole)) + rightPadding <= tools.room
            FontMetrics { id: measure; font: ask.font }
            text: fits ? whole : Theme.downloadLabel(Theme.count(root.list.missingCount))
            icon.source: Theme.source(Theme.icon.download)
            Accessible.name: whole
            Keys.onTabPressed: event => tools.onward(event)
            onClicked: root.list.downloadMissing()
        }
        Button {
            id: clear
            objectName: tools.brief ? "" : "clearPlaylist"
            wanted: !tools.brief
            flat: true
            text: "Vaciar"
            Accessible.name: "Vaciar la lista de reproducción"
            onClicked: root.list.clear()
        }
    }

    component Head: Column {
        id: head
        readonly property bool roomy: width >= 760
        // How far down its actions end.
        readonly property real toolsEnd: height - bottomPadding
        function enterTools(reason) { tools.enter(reason) }

        topPadding: Tokens.topBarHeight + 8
        bottomPadding: 18
        spacing: 12

        BackLink {
            x: -leftPadding
            text: root.origin.text
            onClicked: root.origin.go()
        }
        PageHeading {
            width: parent.width
            title: "Lista de reproducción"
            count: root.empty ? "" : Theme.count(root.list.count)
            detail: [root.list.blocked, root.list.totalText].filter(part => part !== "").join(" · ")

            Item {
                id: aside
                visible: head.roomy && !root.empty
                width: tools.width
                height: tools.height

                // One in both places, for the keyboard to go with it.
                Tools {
                    id: tools
                    parent: head.roomy ? aside : under
                }
            }
        }
        Item {
            id: under
            visible: !head.roomy && !root.empty
            width: tools.width
            height: tools.height
        }
    }
    component Lead: Item {
        readonly property Head head: heading

        height: heading.height

        Head {
            id: heading
            x: Theme.section
            width: parent.width - 2 * Theme.section
        }
    }

    PinnedBar {
        id: bar
        readonly property Head head: (rows.headerItem as Lead)?.head ?? null

        y: Tokens.topBarHeight
        shown: !root.empty && head !== null && head.toolsEnd - (rows.contentY - rows.originY) <= y + height
        title: "Lista de reproducción"
        posterUrl: root.list.posterUrl
        margin: Theme.section
        actions: Tools { brief: true }
        onYielded: reason => root.empty ? root.forceActiveFocus(reason) : head?.enterTools(reason)
    }

    ListView {
        id: rows
        objectName: "playlistRows"

        readonly property int pitch: 90
        readonly property real veil: Math.max(0, Math.min(1, (contentY - originY) / 60))
        // What the bar covers.
        readonly property real pinnedTop: Tokens.topBarHeight + bar.reach

        // A row is dragged: a copy of it, as it was when taken, follows the pointer, for the row
        // may leave the view. Where it began and would go, and how far down the view the copy is.
        property bool carrying: false
        property var said: ({})
        property int from: -1
        property int to: -1
        property real grabbed: 0
        property real floatY: 0
        // Its row, still out of sight while the copy settles on it.
        property int landing: -1

        // The rows a change moved come to their place from where they were: `glide` goes to 0.
        property real glide: 0
        property int glideFrom: -1
        property int glideTo: -1

        function shiftOf(index) {
            if (carrying)
                return index > from && index <= to ? -pitch : index < from && index >= to ? pitch : 0
            if (glide === 0)
                return 0
            if (index === glideTo && index >= 0)
                return Math.max(-height, Math.min(height, (glideFrom - glideTo) * pitch)) * glide
            // Without a row of its own, those after the one that left or came.
            if (glideTo < 0)
                return index >= glideFrom ? pitch * glide : 0
            return index >= glideFrom && index < glideTo ? pitch * glide
                 : index <= glideFrom && index > glideTo ? -pitch * glide : 0
        }
        function slide(first, last) {
            glideFrom = first
            glideTo = last
            gliding.restart()
        }
        NumberAnimation {
            id: gliding
            target: rows
            property: "glide"
            from: 1
            to: 0
            duration: Tokens.medium
            easing.type: Easing.OutCubic
        }

        function reveal(index) {
            wheelScroll.cancelAnimation()
            positionViewAtIndex(index, ListView.Contain)
            const row = itemAtIndex(index)
            if (row && row.y - contentY < pinnedTop + 8)
                contentY = Math.max(originY, row.y - pinnedTop - 8)
        }
        function step(index, by) {
            const place = index + by
            if (place < 0 || place >= count)
                return
            root.list.move(index, place)
            reveal(place)
        }

        // From the row under the pointer.
        function take(y) {
            const row = itemAt(width / 2, contentY + y) as PlaylistRow
            if (!row)
                return
            wheelScroll.cancelAnimation()
            settle.stop()
            gliding.stop()
            glide = 0
            from = row.index
            to = row.index
            grabbed = row.y - contentY
            floatY = grabbed
            said = { slug: row.slug, number: row.number, title: row.title, label: row.label, detail: row.detail,
                     stillUrl: row.stillUrl, progress: row.progress, problem: row.problem,
                     action: row.action, actionText: row.actionText }
            carrying = true
        }
        function follow(offset) {
            if (!carrying)
                return
            const start = itemStart()
            floatY = Math.max(start - contentY, Math.min(start - contentY + (count - 1) * pitch, grabbed + offset))
            to = Math.max(0, Math.min(count - 1, Math.round((floatY + contentY - start) / pitch)))
            const above = floatY - pinnedTop - 16
            const below = floatY + 88 + 16 - height
            edge.pace = above < 0 ? Math.max(-1, above / 80) : below > 0 ? Math.min(1, below / 80) : 0
        }
        // Where the first row is in the content.
        function itemStart() { return originY + (headerItem?.height ?? 0) }
        // Dropped where it is, or back to its place.
        function release(dropped) {
            if (!carrying)
                return
            const start = from
            const place = dropped ? to : from
            edge.pace = 0
            carrying = false
            from = -1
            to = -1
            if (place !== start)
                root.list.move(start, place)
            // The copy goes the rest of the way over its row.
            gliding.stop()
            glide = 0
            landing = place
            settle.from = floatY
            settle.to = itemStart() + place * pitch - contentY
            settle.start()
        }

        anchors.fill: parent
        visible: !root.empty
        focus: true
        model: root.list
        clip: true
        spacing: 2
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        acceptedButtons: Qt.NoButton
        bottomMargin: 24
        reuseItems: true
        keyNavigationEnabled: true
        highlightFollowsCurrentItem: false
        Accessible.role: Accessible.List
        Accessible.name: "Lista de reproducción"
        ScrollBar.vertical: ScrollBar { topPadding: Tokens.topBarHeight + 3 }
        WheelScroll { id: wheelScroll }
        // At its top it stays there when what is over the rows takes another height.
        property bool started: true
        onOriginYChanged: {
            if (started)
                contentY = originY
        }
        onContentYChanged: {
            started = contentY < originY + 1
            if (carrying)
                follow(sorter.activeTranslation.y)
        }

        header: Lead { width: rows.width }

        delegate: PlaylistRow {
            id: row

            width: rows.width
            margin: Theme.section - 8
            span: width - 2 * margin
            sortable: rows.count > 1
            current: ListView.isCurrentItem
            // Its copy is over it.
            opacity: (rows.carrying && index === rows.from) || index === rows.landing ? 0 : 1
            // Kept for another episode, or gone, it is nowhere: not for a screen reader either.
            property bool pooled: false
            visible: !pooled && index >= 0
            ListView.onPooled: pooled = true
            ListView.onReused: pooled = false
            onHoveredChanged: rows.under = hovered ? index : rows.under === index ? -1 : rows.under
            onActed: root.list.act(index)
            onMenuRequested: anchor => menu.openFor(row, anchor)
            onActiveFocusChanged: if (activeFocus) rows.currentIndex = index
            Keys.onDeletePressed: root.list.remove(index)
            // And back to the bar.
            Keys.onBacktabPressed: event => {
                event.accepted = bar.shown
                if (bar.shown)
                    (bar.actionsItem as Tools).enter(Qt.BacktabFocusReason)
            }
            Keys.onPressed: event => {
                if (!(event.modifiers & Qt.AltModifier) || (event.key !== Qt.Key_Up && event.key !== Qt.Key_Down))
                    return
                event.accepted = true
                rows.step(index, event.key === Qt.Key_Up ? -1 : 1)
            }
            transform: Translate {
                y: rows.shiftOf(row.index)
                Behavior on y {
                    enabled: rows.carrying
                    NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic }
                }
            }
        }

        // The row the pointer is on: dragged from there, and nothing else is.
        property int under: -1

        Connections {
            target: root.list
            // What changes under a dragged row leaves it where it was.
            function onRowsAboutToBeMoved() { rows.release(false) }
            function onRowsAboutToBeInserted() { rows.release(false) }
            function onRowsAboutToBeRemoved() { rows.release(false) }
            function onModelReset() { rows.release(false) }
            function onRowsMoved(parent, start, end, destination, place) {
                if (root.visible)
                    rows.slide(start, place > start ? place - 1 : place)
            }
            function onRowsRemoved(parent, first, last) {
                if (root.visible && first === last)
                    rows.slide(first, -1)
            }
        }
    }

    // The page's, not a row's: that one may go out of view meanwhile.
    DragHandler {
        id: sorter
        enabled: active || (rows.under >= 0 && rows.count > 1)
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        xAxis.enabled: false
        dragThreshold: 6
        grabPermissions: PointerHandler.CanTakeOverFromAnything | PointerHandler.TakeOverForbidden
        cursorShape: Qt.ClosedHandCursor
        onActiveTranslationChanged: if (active) rows.follow(activeTranslation.y)
        onActiveChanged: {
            if (active)
                rows.take(centroid.pressPosition.y)
            else
                rows.release(true)
        }
    }
    FrameAnimation {
        id: edge
        property real pace: 0

        running: rows.carrying && pace !== 0
        onTriggered: {
            const most = Math.max(rows.originY, rows.originY + rows.contentHeight + rows.bottomMargin - rows.height)
            rows.contentY = Math.max(rows.originY, Math.min(most, rows.contentY + pace * frameTime * 900))
        }
    }

    Loader {
        active: rows.carrying || rows.landing >= 0
        y: rows.floatY
        width: rows.width
        sourceComponent: PlaylistRow {
            readonly property var said: rows.said

            index: -1
            slug: said.slug
            number: said.number
            title: said.title
            label: said.label
            detail: said.detail
            stillUrl: said.stillUrl
            progress: said.progress
            problem: said.problem
            action: said.action
            actionText: said.actionText
            margin: Theme.section - 8
            span: width - 2 * margin
            sortable: true
            floating: true
            Accessible.ignored: true
        }
    }
    NumberAnimation {
        id: settle
        target: rows
        property: "floatY"
        duration: Tokens.medium
        easing.type: Easing.OutCubic
        onStopped: rows.landing = -1
    }

    Head {
        visible: root.empty
        x: Theme.section
        width: parent.width - 2 * Theme.section
    }
    EmptyState {
        visible: root.empty
        anchors.centerIn: parent
        width: Math.min(parent.width - 2 * Theme.section, 560)
        title: "La lista de reproducción está vacía"
        detail: "Añade episodios desde su menú, en Inicio o en la ficha de un anime."
        action: "Ir a Inicio"
        onActed: root.homeRequested()
    }

    TabsScrim {
        width: parent.width
        veil: root.empty ? 0 : rows.veil
    }
}
