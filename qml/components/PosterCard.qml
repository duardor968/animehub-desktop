import QtQuick
import AnimeHub
import AnimeHub.Controls

// An anime as its poster, with its title on up to two lines and one caption under it; a cut title
// shows whole in a tooltip. Its disc shows under the pointer or the keyboard, or always with
// `quickAtRest`. A franchise is the first of its works, with the next ones behind it (FranchiseStack):
// each is one press away. Where several can be chosen (`selectable`) it is by its corner, or with Ctrl or
// Mayús held.
Card {
    id: root

    property url posterUrl
    // A second line under the caption ("Siguiente: Ep. 5"), for a page that needs one.
    property string detail
    // The caption in fewer letters, for when it does not fit.
    property string brief
    // 0..1 of its episodes watched; nothing at 0 or below, nor once it is over.
    property real progress: -1
    property bool owned: false
    property bool quickAtRest: false
    // A franchise: its other works, {title, posterUrl, place}, how many it has with the first, and how
    // they show.
    property var inside: []
    property int workCount: inside.length + 1
    property string stacking: "side"
    // How far past its right side they may open, over the next cards.
    property real room: 0
    readonly property bool fanned: fan?.fanned ?? false
    // Those of the card beside it are over this one.
    property bool covered: false
    // Which of `inside` are chosen, where some is.
    property var picks: []
    // Theirs come after the poster, and only on view.
    property bool onView: true
    // It does not go by under the pointer, as with the wheel: a franchise that does is not opened.
    property bool still: true
    // It is becoming another anime, out of view, as a grid that reuses its cards does.
    property bool away: false
    signal workOpened(int index)
    signal workChosen(int index, bool extend)
    signal workMenuRequested(int index, Item anchor)
    // Of the caption: "bad" for a download that failed.
    property string mood: ""
    // What the disc does, when there is more to say than its kind: «Continuar ep. 5».
    property string quickName

    property bool selectable: false
    property bool selected: false
    // Some of the works of a franchise are chosen, not all.
    property bool partly: false
    // Others are chosen: the whole card chooses, each work of a franchise itself, and its corner is a little
    // down.
    property bool selecting: false
    signal chosen(bool extend)

    readonly property bool several: inside.length > 0
    readonly property FranchiseStack fan: behind.item as FranchiseStack
    readonly property var workAhead: fan?.pointedWork ?? null
    readonly property bool pointed: hovered || disc.hovered || mark.hovered || ribbonHover.hovered || (fan?.hovered ?? false)
    readonly property bool lit: pointed || focusShown || (fan?.focused ?? -1) >= 0

    // A place of the window is at its height: a card that was scrolled away from under the pointer may not
    // know it yet.
    function level(place: point): bool {
        const at = mapFromItem(null, place).y
        return at >= 0 && at < height
    }

    // The shadow of what comes forward, over the cards beside it.
    z: (fan?.fan ?? 0) > 0 ? 3 : (fan?.spread ?? 0) > 0 ? 2 : 0
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Left || event.key === Qt.Key_Right)
            fan?.walk(event)
    }
    implicitWidth: Theme.posterWidth
    implicitHeight: Theme.posterCardHeight(width) + (detail !== "" ? 18 : 0)
    Accessible.name: [text, caption, detail, fresh ? "nuevo" : "", owned ? "en tu biblioteca" : ""]
                     .filter(part => part !== "").join(", ")
    Accessible.description: quickAction !== "" ? disc.text + " (Mayús+Intro)"
                            : several && !selecting ? "Ver sus animes (Ctrl+Flecha derecha)"
                            : ""
    Accessible.checkable: selectable && selecting
    Accessible.checked: selected
    readonly property bool cut: (hovered || focusShown || workAhead !== null) && !disc.hovered && !ribbonHover.hovered && title.truncated
    ToolTip.visible: cut
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: title.text
    // From one work to another. Qt says the name it had when it began to wait.
    ToolTip.onTextChanged: if (cut) ToolTip.show(ToolTip.text)

    HoverHandler { id: pointer }

    contentItem: Item {
        id: art
        readonly property real tall: Math.round(width * 1.42)

        Loader {
            id: behind
            // Once made it stays, for a card that scrolls in with another franchise.
            Binding on active { when: root.several; value: true; restoreMode: Binding.RestoreNone }
            active: false
            visible: root.several
            width: parent.width
            height: art.tall
            sourceComponent: FranchiseStack {
                above: over
                works: root.inside
                total: root.workCount
                way: root.stacking
                // Over the corner and a little around it, where it lifts.
                corner: root.selectable ? mark.height + mark.reach / 2 : 0
                fold: frame.fold
                // By the last to move, the pointer or the keyboard: one at a time is open.
                wanted: InputModality.pointing ? root.pointed && root.still && root.level(hand)
                                               : root.onView && ((root.focusShown && root.still) || focused >= 0)
                hand: pointer.point.scenePosition
                selecting: root.selecting
                picks: root.picks
                whole: root.selected
                room: root.room
                // Its corner stays in the card.
                before: root.room > 0 ? frontWidth - mark.width : 0
                loads: root.onView && frame.settled
                away: root.away
                onPressed: modifiers => {
                    if (modifiers & (Qt.ControlModifier | Qt.ShiftModifier))
                        root.chosen(modifiers & Qt.ShiftModifier)
                    else
                        root.click()
                }
                onOpened: index => root.workOpened(index)
                onWorkChosen: (index, modifiers) => root.workChosen(index, modifiers & Qt.ShiftModifier)
                onMenuRequested: (index, anchor) => root.workMenuRequested(index, anchor)
                onLeave: root.forceActiveFocus(Qt.TabFocusReason)
            }
        }
        PictureFrame {
            id: frame
            x: root.fan ? root.fan.asideAt(0) : 0
            width: root.fan?.frontWidth ?? parent.width
            height: art.tall
            radius: 8
            radii: root.several && root.stacking === "books" ? Qt.vector4d(8, 2, 2, 8) : Qt.vector4d(8, 8, 8, 8)
            decoded: Qt.size(art.width, art.tall)
            piled: root.several
            back: root.workAhead !== null && root.stacking !== "books"
            lit: root.lit
            source: root.posterUrl
            marked: !disc.visible
            corner: root.selectable ? mark : null

            SelectionMark {
                id: mark
                visible: root.selectable
                checked: root.selected
                partly: root.partly
                hand: pointer
                pointed: pointer.hovered && !(root.fan?.hovered ?? false)
                focused: root.focusShown
                selecting: root.selecting
                away: root.away
                Accessible.name: "Seleccionar " + root.text
                onChosen: extend => root.chosen(extend)
            }
            LibraryRibbon {
                visible: root.owned
                anchors.right: parent.right
                anchors.rightMargin: 14
                y: -2
                HoverHandler { id: ribbonHover }
            }
            NewBadge {
                visible: root.fresh && opacity > 0
                x: 8
                y: 8
                // What comes over the poster would leave a piece of it: it goes and comes back with it.
                property real clear: root.covered ? 0 : 1
                Behavior on clear { enabled: !root.away; NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
                opacity: clear * (1 - (root.fan?.ahead ?? 0))
            }
            PlayDisc {
                id: disc
                anchors.centerIn: parent
                visible: root.quickAction !== "" && !root.selecting && (root.quickAtRest || root.lit)
                kind: root.quickAction || "play"
                text: root.quickName || look.text
                emphasized: root.lit
                Accessible.name: text + ", " + root.text
                onClicked: root.acted()
            }
            EdgeProgress {
                anchors.fill: parent
                visible: root.progress > 0 && root.progress < 1
                radius: 8
                value: root.progress
                Accessible.name: root.caption
            }
            // Under the pointer it is the pointer that leads.
            FocusRing { target: root; radiusInside: 8; wanted: !(InputModality.pointing && root.pointed) }
        }

        Label {
            id: title
            anchors.top: frame.bottom
            anchors.topMargin: 8
            width: parent.width
            text: root.workAhead?.title ?? root.text
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            lineHeight: 0.95
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
        Label {
            id: line
            anchors.top: title.bottom
            anchors.topMargin: 3
            width: parent.width
            // Between the two it shows the first that fits.
            text: root.workAhead ? root.workAhead.place + " de " + root.workCount
                  : root.brief !== "" ? root.caption + "\u009c" + root.brief : root.caption
            // What failed is said whole, in the room a short title leaves.
            wrapMode: Text.Wrap
            maximumLineCount: root.mood === "bad" && title.lineCount < 2 ? 2 : 1
            elide: Text.ElideRight
            color: root.mood === "bad" && !root.workAhead ? Tokens.danger : Tokens.muted
            font.pixelSize: Tokens.metaSize
            Accessible.ignored: true
        }
        Label {
            anchors.top: line.bottom
            anchors.topMargin: 2
            width: parent.width
            visible: root.detail !== ""
            text: root.detail
            elide: Text.ElideRight
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
            Accessible.ignored: true
        }
    }

    // What of a franchise goes over its poster, and over what is beside it.
    Item {
        id: over
        z: 1
        width: root.width * 2
        height: art.tall
    }

    // A click that chooses, as in any list; the rest goes on to the card.
    MouseArea {
        anchors.fill: parent
        enabled: root.selectable
        onPressed: mouse => mouse.accepted = (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) !== 0
        onClicked: mouse => root.chosen(mouse.modifiers & Qt.ShiftModifier)
    }
}
