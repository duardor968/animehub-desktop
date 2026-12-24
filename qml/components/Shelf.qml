pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// A titled row of whole cards; the arrows page through the rest. What is declared inside it (a
// button acting on the whole row) goes beside the title. For the keyboard the row is one stop: ←
// and → walk its cards and page with them, Enter opens one.
//
// The cards are posters of a CardModel. Others (EpisodeCard) come in `card`, a component with
// `required property var model` and `required property int index` that sets `width: ListView.view.cardWidth`
// and `focusPolicy: Qt.ClickFocus`; say their `itemTarget`, `ratio` and `textHeight` too. With fewer
// than `tileBelow` items, and than its columns, the row becomes `tile`s: WideTile components with the
// same two properties.
Item {
    id: root

    property var model: null
    property string title
    // After the title, muted; below 0, nothing.
    property int count: -1
    property Component card: posterCard
    property Component tile: null
    property int tileBelow: 0
    // The width a card aims at, its picture's height per width, and the room for its text.
    property real itemTarget: Theme.posterWidth
    property real ratio: 1.42
    property real textHeight: Theme.posterTextHeight
    default property alias actions: actionsRow.data

    signal activated(string slug, real episode)
    // A card's disc: play the episode or download what it lists.
    signal acted(string slug, real episode, string action)
    // ← pressed on the first card.
    signal reachedStart()
    // The last card left, and it had the keyboard.
    signal emptied()

    readonly property int gap: Theme.posterGap
    readonly property int columns: Math.max(1, Math.round((width + gap) / (itemTarget + gap)))
    // Never below 0, as a page not laid out yet would say: the list would build every card.
    readonly property real cardWidth: Math.max(0, (width - (columns - 1) * gap) / columns)
    readonly property bool tiled: tile !== null && list.count > 0 && list.count < Math.min(tileBelow, columns)
    // The first whole card on view; kept across resizes so the row never stops mid-card.
    property int first: 0
    property bool paging: false
    // How wide what goes beside the title can be with the title whole.
    readonly property real actionsRoom: width - titleLabel.Layout.maximumWidth
                                        - (countLabel.visible ? countLabel.implicitWidth + heading.spacing : 0)
                                        - (previous.visible ? previous.implicitWidth + next.implicitWidth + 2 * heading.spacing : 0)
                                        - actionsRow.Layout.leftMargin - 2 * heading.spacing

    function show(index, animated) {
        first = Math.max(0, Math.min(index, list.count - columns))
        paging = animated
        if (list.count > 0) {
            list.positionViewAtIndex(first, ListView.Beginning)
            // A list whose cards all left it while they changed width, and already there, makes none.
            if (!list.itemAtIndex(first)) {
                list.contentX += 1
                list.positionViewAtIndex(first, ListView.Beginning)
            }
        }
        paging = false
    }
    function page(step) { show(first + step * columns, true) }
    // The keyboard on the row: on that card, or on the one that had it last.
    function focusRow(index) {
        if (list.count === 0)
            return
        const place = index >= 0 ? Math.min(index, list.count - 1) : -1
        if (tiled) {
            let tile = tileRows.itemAt(Math.max(0, place))
            for (let i = 0; place < 0 && i < tileRows.count; ++i) {
                if (tileRows.itemAt(i).focus)
                    tile = tileRows.itemAt(i)
            }
            tile.forceActiveFocus(InputModality.reason)
            return
        }
        if (place >= 0)
            list.currentIndex = place
        list.forceActiveFocus(InputModality.reason)
    }
    // The card with the keyboard, or -1.
    function heldCard() {
        for (let i = 0; tiles.activeFocus && i < tileRows.count; ++i) {
            if (tileRows.itemAt(i)?.activeFocus)
                return i
        }
        return list.activeFocus ? list.currentIndex : -1
    }
    // It stays in the row when its card leaves, and when cards turn into tiles or back.
    property int held: -1
    function hold() {
        if (held < 0)
            held = heldCard()
        if (held >= 0)
            holding.restart()
    }
    Timer {
        id: holding
        interval: 0
        onTriggered: {
            const place = root.held
            root.held = -1
            const item = root.Window.activeFocusItem
            const elsewhere = item?.parent && item.visible && !tiles.activeFocus && !list.activeFocus
            if (elsewhere || root.heldCard() >= 0 && item !== list && item?.visible)
                return
            if (list.count > 0)
                root.focusRow(place)
            else
                root.emptied()
        }
    }

    // Once the cards have their new width too: placed before that, the row stops mid-card. As
    // Qt.callLater does, but gone with the row when that leaves before its turn.
    Timer {
        id: staying
        triggeredOnStart: true
        onTriggered: {
            stop()
            root.show(root.first, false)
        }
    }
    onCardWidthChanged: staying.start()
    onTiledChanged: hold() // some time after the row has one less or one more

    implicitHeight: heading.height + 14 + (tiled ? tiles.height : list.height)
    visible: list.count > 0

    Component {
        id: posterCard

        PosterCard {
            required property var model
            required property int index

            width: ListView.view.cardWidth
            text: model.title
            posterUrl: model.posterUrl
            caption: model.caption
            progress: model.progress
            fresh: model.fresh
            quickAction: model.action ?? ""
            owned: model.owned ?? false
            // The row is the keyboard's stop, not each card.
            focusPolicy: Qt.ClickFocus
            onClicked: {
                ListView.view.currentIndex = index
                root.activated(model.slug, model.episode)
            }
            onActed: root.acted(model.slug, model.episode, model.action)
        }
    }

    RowLayout {
        id: heading
        width: root.width
        height: Math.max(implicitHeight, Tokens.controlHeight)
        spacing: 10

        Label {
            id: titleLabel
            Layout.fillWidth: true
            Layout.preferredWidth: Math.ceil(implicitWidth) + 1
            Layout.maximumWidth: Math.ceil(implicitWidth) + 1
            Layout.minimumWidth: 0
            text: root.title
            font.family: Tokens.display
            font.pixelSize: Tokens.sectionSize
            font.weight: Font.DemiBold
            elide: Text.ElideRight
            Accessible.role: Accessible.Heading
            Accessible.name: root.count >= 0 ? root.title + ", " + root.count : root.title
            ToolTip.visible: titleHover.hovered && truncated
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: text

            HoverHandler { id: titleHover }
        }
        Label {
            id: countLabel
            visible: root.count >= 0
            text: root.count
            color: Tokens.muted
            font.family: Tokens.display
            font.pixelSize: Tokens.sectionSize
            Accessible.ignored: true
        }
        // A nested layout would fill the row by default.
        RowLayout {
            id: actionsRow
            visible: children.length > 0
            Layout.fillWidth: false
            Layout.leftMargin: implicitWidth > 0 ? 8 : 0
            spacing: 8
        }
        Item { Layout.fillWidth: true }
        ToolButton {
            id: previous
            visible: !root.tiled && list.count > root.columns
            enabled: root.first > 0
            icon.source: Theme.source(Theme.icon.chevronLeft)
            display: AbstractButton.IconOnly
            text: "Anteriores"
            onClicked: root.page(-1)
        }
        ToolButton {
            id: next
            visible: !root.tiled && list.count > root.columns
            enabled: root.first + root.columns < list.count
            icon.source: Theme.source(Theme.icon.chevronRight)
            display: AbstractButton.IconOnly
            text: "Siguientes"
            onClicked: root.page(1)
        }
    }

    FocusScope {
        id: tiles
        y: heading.height + 14
        width: root.width
        height: flow.height
        visible: root.tiled

        Flow {
            id: flow
            width: parent.width
            spacing: root.gap

            Repeater {
                id: tileRows
                model: root.tiled ? root.model : null
                delegate: root.tile
                // Two across; one alone, or the last of three, takes the whole row.
                onItemAdded: (index, item) => {
                    item.focus = index === 0
                    item.width = Qt.binding(() =>
                        list.count > 1 && root.width >= 640 && !(index === list.count - 1 && list.count % 2 === 1)
                        ? Math.floor((root.width - root.gap) / 2) : root.width)
                }
            }
        }
    }

    // Clips the cards of other pages, a little outside the row: the keyboard's ring and a lifted
    // card stay whole, and the gap keeps the neighbours out.
    Item {
        x: -8
        y: heading.height + 14 - 8
        width: root.width + 16
        height: list.height + 12
        clip: true
        visible: !root.tiled

        ListView {
            id: list

            readonly property real cardWidth: root.cardWidth

            x: 8
            y: 8
            width: root.width
            // Fixed so the row exists before its cards; nothing while the row has no width.
            height: root.cardWidth > 0 ? Math.round(root.cardWidth * root.ratio) + root.textHeight : 0
            model: root.model
            orientation: ListView.Horizontal
            spacing: root.gap
            interactive: false
            highlightRangeMode: ListView.NoHighlightRange
            // The row pages itself; it never stops between two cards.
            highlightFollowsCurrentItem: false
            keyNavigationEnabled: true
            activeFocusOnTab: true
            Accessible.name: root.title
            delegate: root.card
            Behavior on contentX {
                enabled: root.paging
                NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic }
            }

            // The card with the keyboard stays on view: the row pages to it.
            onCurrentIndexChanged: {
                if (currentIndex < 0)
                    return
                if (currentIndex < root.first)
                    root.show(currentIndex, true)
                else if (currentIndex >= root.first + root.columns)
                    root.show(currentIndex - root.columns + 1, true)
            }
            Keys.onLeftPressed: event => {
                event.accepted = currentIndex <= 0
                if (event.accepted)
                    root.reachedStart()
            }
            // A row reached by keyboard starts at the first card on view.
            onActiveFocusChanged: {
                if (activeFocus && (currentIndex < root.first || currentIndex >= root.first + root.columns))
                    currentIndex = root.first
            }

            // Keep the current page across card updates, clamping if the row shrinks (it resets to
            // 0 when emptied for a different anime or query). Once the list has heard of the change
            // too: moved before that, it would make cards from places that are no longer theirs.
            Connections {
                target: list.model
                ignoreUnknownSignals: true
                function onModelAboutToBeReset() { root.hold() }
                function onRowsAboutToBeRemoved(parent, first, last) {
                    root.hold()
                    if (root.held > last)
                        root.held -= last - first + 1
                }
                function onRowsAboutToBeInserted() { root.hold() }
                function onModelReset() { staying.start() }
                function onRowsRemoved() { staying.start() }
                function onRowsInserted() { if (root.first > 0) staying.start() }
            }

            WheelHandler {
                // Sideways gestures page the row; the vertical wheel keeps scrolling the page.
                orientation: Qt.Horizontal
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: event => {
                    if (event.angleDelta.x !== 0 && list.count > root.columns)
                        root.page(event.angleDelta.x < 0 ? 1 : -1)
                }
            }
        }
    }
}
