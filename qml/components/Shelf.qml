import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import AnimeHub

// A titled row of whole posters; the arrows page through the rest. Items declared inside it
// (a button acting on the whole row) go beside the title. A `lead` card may open the row, two
// posters wide, as Steam's recent games do with the last one played. For the keyboard the row
// is one stop: ← and → walk its posters and page with them (← from the first reaches the lead),
// Enter opens one.
Item {
    id: root

    property alias model: list.model
    property string title
    // Shown after the title, muted; below 0, nothing.
    property int count: -1
    default property alias actions: actionsRow.data
    property Component lead
    readonly property bool hasLead: lead !== null

    signal activated(string slug, real episode)
    // A poster's own button: play the episode or download what it lists.
    signal acted(string slug, real episode, string action)
    // ← pressed on the first poster when no inline lead card is set.
    signal reachedStart()

    readonly property int gap: Theme.posterGap
    // Columns as if every card were a poster; the lead takes two of them.
    readonly property int allColumns: Theme.posterColumns(width)
    readonly property real cardWidth: (width - (allColumns - 1) * gap) / allColumns
    readonly property int columns: Math.max(1, allColumns - (hasLead ? 2 : 0))
    readonly property real leadWidth: hasLead ? 2 * cardWidth + gap : 0
    // The first whole poster on view; kept across resizes so the row never stops mid-poster.
    property int first: 0
    property bool paging: false

    function show(index, animated) {
        first = Math.max(0, Math.min(index, list.count - columns))
        paging = animated
        if (list.count > 0)
            list.positionViewAtIndex(first, ListView.Beginning)
        paging = false
    }
    function page(step) { show(first + step * columns, true) }
    // The keyboard on the row of posters, from the lead.
    function focusRow() {
        if (list.count > 0)
            list.forceActiveFocus(InputModality.reason)
    }

    onCardWidthChanged: show(first, false)

    // The posters 12 px under the title; the frame's margin around them takes no room.
    implicitHeight: heading.height + 12 + list.height
    visible: list.count > 0 || hasLead

    RowLayout {
        id: heading
        width: root.width
        spacing: 8

        Label {
            id: titleLabel
            Layout.fillWidth: true
            // Pad DemiBold fractional implicitWidth slightly so Qt never falsely elides titles
            // like "Relacionados" -> "Relacionad..." while plenty of horizontal space exists.
            Layout.preferredWidth: Math.ceil(implicitWidth) + 2
            Layout.maximumWidth: Math.ceil(implicitWidth) + 2
            Layout.minimumWidth: 0
            text: root.title
            color: Theme.ink
            font.pixelSize: Theme.subtitle
            font.weight: Font.DemiBold
            elide: Text.ElideRight
            Accessible.role: Accessible.Heading
            ToolTip.visible: titleHover.hovered && truncated
            ToolTip.delay: Theme.tooltipDelay
            ToolTip.timeout: Theme.tooltipTimeout
            ToolTip.text: text

            HoverHandler { id: titleHover }
        }

        Label {
            visible: root.count >= 0
            text: "(" + root.count + ")"
            color: Theme.muted
            font.pixelSize: Theme.subtitle
        }

        // A nested layout would fill the row by default and push the hairline away.
        RowLayout {
            id: actionsRow
            visible: children.length > 0
            Layout.fillWidth: false
            Layout.minimumWidth: 0
            Layout.maximumWidth: Math.max(0, root.width - 180)
            Layout.leftMargin: implicitWidth > 0 ? 4 : 0
            spacing: 8
            clip: true
        }

        // As Steam's shelves: a hairline to the edge, or to the arrows.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            Layout.minimumWidth: 0
            Layout.preferredHeight: 1
            opacity: width >= 12 ? 1 : 0
            color: Theme.stroke
        }

        ToolButton {
            visible: list.count > root.columns
            enabled: root.first > 0
            icon.source: Theme.source(Theme.icon.chevronLeft)
            display: AbstractButton.IconOnly
            text: "Anteriores"
            ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
            ToolTip.delay: Theme.tooltipDelay
            ToolTip.timeout: Theme.tooltipTimeout
            ToolTip.text: text
            Accessible.onPressAction: click()
            onClicked: root.page(-1)
        }

        ToolButton {
            visible: list.count > root.columns
            enabled: root.first + root.columns < list.count
            icon.source: Theme.source(Theme.icon.chevronRight)
            display: AbstractButton.IconOnly
            text: "Siguientes"
            ToolTip.visible: hovered || (activeFocus && InputModality.keyboard)
            ToolTip.delay: Theme.tooltipDelay
            ToolTip.timeout: Theme.tooltipTimeout
            ToolTip.text: text
            Accessible.onPressAction: click()
            onClicked: root.page(1)
        }
    }

    Loader {
        id: leadLoader
        y: heading.height + 12
        active: root.hasLead
        visible: active
        width: root.leadWidth
        height: list.height
        sourceComponent: root.lead
    }

    // Clips the posters of other pages, a little outside the row: the keyboard's frame stays whole
    // and the gap keeps the neighbours out.
    Item {
        x: (root.hasLead ? root.leadWidth + root.gap : 0) - 4
        y: heading.height + 12 - 4
        width: Math.max(0, root.width - (root.hasLead ? root.leadWidth + root.gap : 0)) + 8
        height: list.height + 8
        clip: true

        ListView {
            id: list
            x: 4
            y: 4
            width: Math.max(0, root.width - (root.hasLead ? root.leadWidth + root.gap : 0))
            // Fixed so the row exists before its delegates; nothing while the row has no width.
            height: root.cardWidth > 0 ? Theme.posterCardHeight(root.cardWidth) : 0
            orientation: ListView.Horizontal
            spacing: root.gap
            interactive: false
            highlightRangeMode: ListView.NoHighlightRange
            // The row pages itself; it never stops between two posters.
            highlightFollowsCurrentItem: false
            keyNavigationEnabled: true
            activeFocusOnTab: true
            Accessible.name: root.title
            Behavior on contentX {
                enabled: root.paging
                NumberAnimation { duration: 220; easing.type: Easing.OutCubic }
            }

            // The poster with the keyboard stays on view: the row pages to it.
            onCurrentIndexChanged: {
                if (currentIndex < 0)
                    return
                if (currentIndex < root.first)
                    root.show(currentIndex, true)
                else if (currentIndex >= root.first + root.columns)
                    root.show(currentIndex - root.columns + 1, true)
            }
            // ← from the first poster goes to the lead card, or tells the caller we hit the start.
            Keys.onLeftPressed: event => {
                if (currentIndex <= 0) {
                    if (leadLoader.item !== null) {
                        event.accepted = true
                        leadLoader.item.forceFocus(Qt.BacktabFocusReason)
                    } else {
                        event.accepted = true
                        root.reachedStart()
                    }
                } else {
                    event.accepted = false
                }
            }
            // A row reached by keyboard starts at the first poster on view.
            onActiveFocusChanged: {
                if (activeFocus && (currentIndex < root.first || currentIndex >= root.first + root.columns))
                    currentIndex = root.first
            }

            // Keep the current page across card updates, clamping cleanly if the shelf shrinks
            // (which resets to 0 when emptied for a different anime or query).
            Connections {
                target: list.model
                function onModelReset() { root.show(root.first, false) }
                function onRowsRemoved() { root.show(root.first, false) }
                function onRowsInserted() { if (root.first > 0) root.show(root.first, false) }
            }

            delegate: PosterCard {
                required property var model
                required property int index

                width: root.cardWidth
                text: model.title
                posterUrl: model.posterUrl
                caption: model.caption
                progress: model.progress
                fresh: model.fresh
                quickAction: model.action ?? ""
                owned: model.owned ?? false
                // The row is the keyboard's stop, not each poster.
                focusPolicy: Qt.ClickFocus
                onClicked: {
                    list.currentIndex = index
                    root.activated(model.slug, model.episode)
                }
                onAct: root.acted(model.slug, model.episode, model.action)
            }

            // Wheel and touchpad scroll sideways, a page at a time.
            WheelHandler {
                // Sideways gestures only: vertical wheel keeps scrolling the page.
                orientation: Qt.Horizontal
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: event => {
                    const delta = event.angleDelta.x !== 0 ? event.angleDelta.x : event.angleDelta.y
                    if (delta === 0 || list.count <= root.columns)
                        return
                    root.page(delta < 0 ? 1 : -1)
                }
            }
        }
    }
}
