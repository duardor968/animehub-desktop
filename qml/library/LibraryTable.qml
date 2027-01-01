pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The library as a list: of each anime what is going on with it, what is watched and on disk,
// whether it airs, and its one action by its name. A franchise adds its works up and folds them
// under it, as in the list beside the page. The heads of the columns stay on view.
ListView {
    id: root

    required property LibraryModel library
    property Component heading
    property var picked: ({})
    property bool selecting: false

    readonly property real span: width - 2 * Theme.section
    readonly property real veil: Math.max(0, Math.min(1, (contentY - originY) / 60))
    // By what the titles are left with.
    readonly property bool roomy: span >= 700 + actionWidth
    readonly property bool narrow: span < 480 + actionWidth
    readonly property int seenWidth: 84
    readonly property int diskWidth: roomy ? 130 : 84
    // Its longest state whole.
    readonly property int airWidth: roomy ? Math.ceil(Theme.bodyMetrics.advanceWidth("Próximamente")) + 16 : 0
    // Its longest one with its icon, whichever is said for a download.
    readonly property int actionWidth: Math.ceil(actionMetrics.advanceWidth(Theme.downloadLabel("restantes") + " (999)")) + 38
    // What the figures and the action take at the end of a line; of a narrow one, its own action.
    readonly property int tail: seenWidth + diskWidth + airWidth + actionWidth
    readonly property int headsHeight: narrow ? 0 : 34
    // Covered over the lines, for the keyboard's focus to come into view under it.
    readonly property real pinnedTop: Tokens.topBarHeight + headsHeight

    // What the bar of the chosen ones covers.
    readonly property real pinnedBottom: selecting ? 60 : 0

    FontMetrics {
        id: actionMetrics
        font.family: Tokens.text
        font.pixelSize: Tokens.bodySize
        font.weight: Font.DemiBold
    }

    signal opened(string slug, var group)
    signal acted(string slug, string action)
    // With the franchise's own next work.
    signal advanced(var group)
    signal chosen(string key, var works, bool extend)
    signal menuRequested(var row, Item anchor)

    function toStart() {
        wheelScroll.cancelAnimation()
        cancelFlick()
        forceLayout()
        contentY = originY
        currentIndex = 0
    }
    // At its start it stays there when the heading grows, as it does for the Archivo.
    property bool started: true
    onContentYChanged: started = contentY < originY + 1
    onOriginYChanged: {
        if (started)
            contentY = originY
    }

    model: library
    add: moves.add
    remove: moves.remove
    displaced: moves.displaced
    FoldTransitions { id: moves; library: root.library }
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    flickableDirection: Flickable.VerticalFlick
    acceptedButtons: Qt.NoButton
    bottomMargin: 24 + pinnedBottom
    reuseItems: true
    keyNavigationEnabled: true
    highlightFollowsCurrentItem: false
    Accessible.name: "Animes"
    ScrollBar.vertical: ScrollBar { topPadding: root.pinnedTop + 3 }
    WheelScroll { id: wheelScroll }

    component Figure: Label {
        anchors.verticalCenter: parent?.verticalCenter
        color: Tokens.secondary
        elide: Text.ElideRight
        font.features: ({ "tnum": 1 })
        Accessible.ignored: true
    }
    // Sorts by its column, and the other way round when it already does.
    component Head: AbstractButton {
        id: head
        required property int order
        readonly property bool sorted: root.library.order === order

        height: heads.height - 1
        padding: 0
        focusPolicy: Qt.StrongFocus
        font.family: Tokens.text
        font.pixelSize: Tokens.metaSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.ColumnHeader
        Accessible.name: "Ordenar por " + text
        Accessible.description: !sorted ? "" : root.library.ascending ? "Orden ascendente" : "Orden descendente"
        Accessible.onPressAction: click()
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        onClicked: {
            root.library.sortBy(order)
            forceActiveFocus(InputModality.reason) // the new rows take it
        }

        contentItem: Row {
            spacing: 5
            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: head.text
                font: head.font
                color: head.sorted || head.hovered ? Tokens.ink : Tokens.muted
                Accessible.ignored: true
            }
            Glyph {
                visible: head.sorted
                anchors.verticalCenter: parent.verticalCenter
                glyph: root.library.ascending ? Theme.icon.chevronUp : Theme.icon.chevronDown
                size: 9
                color: Tokens.ink
            }
        }
        background: Item {
            FocusRing { target: head; radiusInside: 4 }
        }
    }

    header: Column {
        width: root.width

        Loader {
            x: Theme.section
            width: root.span
            sourceComponent: root.heading
        }
        // Where the heads are until they reach the tabs.
        Item { width: 1; height: root.headsHeight }
    }

    // The heads, over the lines.
    Item {
        parent: root
        z: 2
        visible: !root.narrow && root.count > 0
        y: Math.max(Tokens.topBarHeight, (root.headerItem?.height ?? 0) - height - (root.contentY - root.originY))
        width: root.width
        height: root.headsHeight
        readonly property bool stuck: y === Tokens.topBarHeight

        Rectangle {
            visible: parent.stuck
            y: -parent.y
            width: parent.width
            height: parent.y + parent.height
            color: Tokens.canvas

            // What scrolls by under them is not there for the pointer.
            MouseArea {
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.AllButtons
                onWheel: wheel => wheel.accepted = false
            }
        }
        Item {
            id: heads
            x: Theme.section
            y: 8
            width: root.span
            height: 26
            readonly property real figures: width - root.tail

            Head { text: "Título"; order: LibraryModel.Title }
            Head { x: heads.figures; text: "Vistos"; order: LibraryModel.Seen }
            Head { x: heads.figures + root.seenWidth; text: "En disco"; order: LibraryModel.Disk }
            Head {
                visible: root.roomy
                x: heads.figures + root.seenWidth + root.diskWidth
                text: "Emisión"
                order: LibraryModel.Status
            }
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Tokens.hairline
            }
        }
    }

    delegate: ItemDelegate {
        id: row

        required property int index
        required property string slug
        required property string title
        required property url posterUrl
        required property string key
        required property string caption
        required property string line
        required property bool bad
        required property string facts
        required property bool plain
        required property bool news
        required property bool fresh
        required property bool favorite
        required property bool isGroup
        required property var groupId
        required property int depth
        required property bool expanded
        required property string seenText
        required property real seen
        required property int disk
        required property string diskText
        required property string status
        required property string quick
        required property string quickText
        required property var works

        readonly property bool picked: root.selecting && works.length > 0
                                       && works.every(slug => root.picked[slug] === true)
        readonly property bool current: ListView.isCurrentItem
        // «Continuar ep. 5», which its button says.
        readonly property bool repeated: quick === "play" && line === caption && !news && !root.selecting
        // Unfolded, its works say what fails; and what the figures or the button say is not said again.
        readonly property string said: isGroup && expanded ? caption
                                       : repeated || (plain && !root.narrow) ? facts : line

        width: root.width
        height: 60
        ListView.onReused: opacity = 1 // after it faded out with its franchise
        leftInset: Theme.section - 10
        rightInset: Theme.section - 10
        horizontalPadding: 0
        highlighted: picked
        ticked: false // the mark of its corner says it
        // As on the posters: Tab's stop is the one the arrows are at.
        focusPolicy: ListView.isCurrentItem || activeFocus ? Qt.StrongFocus : Qt.ClickFocus
        text: title
        Accessible.name: [title, fresh ? "nuevo" : "", favorite ? "favorito" : "", said,
                          seenText !== "" ? seenText.replace("/", " de ") + " vistos" : "",
                          disk > 0 ? Theme.count(disk) + " en disco" : "", status].filter(part => part !== "").join(", ")
        Accessible.description: quickText !== "" ? quickText + " (Mayús+Intro)" : ""
        ToolTip.visible: (hovered || (activeFocus && InputModality.keyboard)) && !doer.hovered && name.truncated
        ToolTip.delay: Tokens.tooltipDelay
        ToolTip.timeout: Tokens.tooltipTimeout
        ToolTip.text: title

        function fold() { root.library.toggleGroup(groupId) }
        function act() {
            if (isGroup)
                root.advanced(groupId)
            else
                root.acted(slug, quick)
        }
        function open(event) {
            event.accepted = true
            if ((event.modifiers & Qt.ShiftModifier) && doer.enabled && quick !== "")
                act()
            else
                root.opened(slug, groupId)
        }

        // A franchise opens its page as on the posters and in the list beside; its arrow shows its
        // works under it.
        onClicked: {
            root.currentIndex = index
            if (root.selecting)
                root.chosen(key, works, false)
            else
                root.opened(slug, groupId)
        }
        Keys.onReturnPressed: event => open(event)
        Keys.onEnterPressed: event => open(event)
        // With the pointer the keyboard comes along, for Esc and the space bar.
        function choose(extend) {
            forceActiveFocus(Qt.MouseFocusReason)
            root.chosen(key, works, extend)
        }
        Keys.onSpacePressed: event => root.chosen(key, works, event.modifiers & Qt.ShiftModifier)
        Keys.onLeftPressed: event => {
            event.accepted = isGroup && expanded
            if (event.accepted)
                fold()
        }
        Keys.onRightPressed: event => {
            event.accepted = isGroup && !expanded
            if (event.accepted)
                fold()
        }
        Keys.onMenuPressed: root.menuRequested(row, row)
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: root.menuRequested(row, null)
        }

        HoverHandler { id: pointer }

        contentItem: Item {
            Picture {
                id: poster
                x: Theme.section + row.depth * 28
                anchors.verticalCenter: parent.verticalCenter
                width: 31
                height: 44
                radius: 4
                source: row.posterUrl
                corner: mark

                SelectionMark {
                    id: mark
                    size: 22
                    reach: 24
                    checked: row.picked
                    hand: pointer
                    focused: row.activeFocus && InputModality.keyboard
                    selecting: root.selecting
                    Accessible.name: "Seleccionar " + row.title
                    onChosen: extend => row.choose(extend)
                }
            }
            Column {
                anchors.left: poster.right
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - Theme.section - x - 12
                       - (!root.narrow ? root.tail : doer.visible ? doer.width - doer.leftPadding : 0)
                spacing: 2

                Row {
                    id: heading
                    width: parent.width
                    height: name.implicitHeight // the button that folds is taller
                    spacing: 8
                    readonly property real marks: (chevron.visible ? chevron.width : 0) + (star.visible ? 20 : 0)
                                                  + (badge.visible ? badge.width + 8 : 0)

                    Label {
                        id: name
                        width: Math.min(Math.ceil(implicitWidth), heading.width - heading.marks)
                        text: row.title
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        font.weight: Font.DemiBold
                        Accessible.ignored: true
                    }
                    AbstractButton {
                        id: chevron
                        visible: row.isGroup
                        anchors.verticalCenter: parent.verticalCenter
                        width: 28
                        height: 28
                        focusPolicy: Qt.NoFocus // the arrows of the keyboard do it
                        text: row.expanded ? "Contraer " + row.title : "Expandir " + row.title
                        Accessible.onPressAction: click()
                        onClicked: row.fold()

                        contentItem: Item {
                            Glyph {
                                anchors.centerIn: parent
                                glyph: row.expanded ? Theme.icon.chevronUp : Theme.icon.chevronDown
                                size: 10
                                color: chevron.hovered ? Tokens.ink : Tokens.secondary
                            }
                        }
                    }
                    Glyph {
                        id: star
                        visible: row.favorite
                        anchors.verticalCenter: parent.verticalCenter
                        glyph: Theme.icon.starFilled
                        size: 12
                        color: Tokens.secondary
                    }
                    NewBadge {
                        id: badge
                        visible: row.fresh
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
                Label {
                    width: parent.width
                    text: row.said
                    elide: Text.ElideRight
                    color: row.bad && !(row.isGroup && row.expanded) ? Tokens.danger : Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    Accessible.ignored: true
                }
            }
            Item {
                id: figures
                visible: !root.narrow
                x: parent.width - Theme.section - root.tail
                width: root.tail - root.actionWidth
                height: parent.height

                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 5

                    Label {
                        text: row.seenText
                        color: Tokens.secondary
                        font.features: ({ "tnum": 1 })
                        Accessible.ignored: true
                    }
                    ProgressBar {
                        visible: row.seenText !== ""
                        width: 56
                        value: row.seen
                        Accessible.ignored: true
                    }
                }
                Figure {
                    x: root.seenWidth
                    width: root.diskWidth - 12
                    text: root.roomy ? row.diskText : row.disk > 0 ? Theme.count(row.disk) : ""
                }
                Figure {
                    visible: root.roomy
                    x: root.seenWidth + root.diskWidth
                    width: root.airWidth - 8
                    text: row.status
                }
            }
            Button {
                id: doer
                visible: !root.selecting && row.quick !== ""
                enabled: row.quick !== "busy"
                anchors.right: parent.right
                anchors.rightMargin: Theme.section - 14
                anchors.verticalCenter: parent.verticalCenter
                flat: true
                // One stop with its line: Tab goes from the line to it, and then out of the list.
                focusPolicy: row.current ? Qt.TabFocus : Qt.NoFocus
                text: row.quickText
                icon.source: Theme.source(row.quick === "play" ? Theme.icon.play
                                          : row.quick === "retry" ? Theme.icon.retry : Theme.icon.download)
                icon.width: 14
                icon.height: 14
                Accessible.name: text + ", " + row.title
                onClicked: row.act()
            }
        }
        // With Ctrl or Mayús a click chooses, as in any list.
        MouseArea {
            anchors.fill: parent
            onPressed: mouse => mouse.accepted = (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) !== 0
            onClicked: mouse => {
                root.currentIndex = row.index
                row.choose(mouse.modifiers & Qt.ShiftModifier)
            }
        }
    }
}
