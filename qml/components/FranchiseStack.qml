pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The works of a franchise behind its poster, in their order, standing by it as volumes on a shelf
// («Tomos»). Under the pointer or with the keyboard they open into the gap beside the poster, and
// the poster stays where it is with its corner. They are entered by what is seen of them, and the
// one pointed at unfolds the shelf over the right side of the poster, under its corner. While
// `selecting`, the franchise acts as one card and its volumes stay closed.
//
// As large as the poster's place, and under it: the poster is `frontWidth` wide. `above`, an item over
// the poster that goes on over the gap, holds what unfolds and what is pressed. It is a child of
// the card itself: Qt looks once whether what answers the pointer in an item goes out of it, by its
// children, and from then on nothing out there would.
Item {
    id: root

    required property Item above
    // The ones after the first, {title, posterUrl, place}, and how many the franchise has with it.
    property var works: []
    property int total: works.length + 1
    // The room beside the poster's place, which is of no card.
    property real gap: Theme.posterGap
    // How far down the right side of the poster is of its corner.
    property real corner: 0
    // The card is under the pointer or has the keyboard; and where in the window the pointer is.
    property bool wanted: false
    property point hand
    // Others are chosen: the franchise is chosen whole as one card, so its volumes stay closed.
    property bool selecting: false
    // The poster has come and is on view: the ones behind may come too.
    property bool loads: false
    // The card is becoming another, out of view: closed, with no motion.
    property bool away: false
    onAwayChanged: {
        if (away)
            open = false
    }

    readonly property int most: 6
    // Theirs, taken out once: each look into `works` makes the whole list anew.
    readonly property list<url> posters: works.map(work => work.posterUrl)
    readonly property int shown: Math.min(posters.length, most)
    readonly property int remaining: total - 1 - shown
    readonly property bool hovered: area.containsMouse
    readonly property bool pointing: InputModality.pointing
    // The one pointed at, by the pointer or the keyboard, the last of the two that moved: its place in
    // `works`, or -1.
    readonly property int pointed: !open ? -1 : pointing ? area.under : focused
    property int focused: -1
    readonly property var pointedWork: pointed < 0 ? null : works[pointed] ?? null

    // A press on the franchise itself.
    signal pressed(int modifiers)
    signal opened(int index)
    // -1, the franchise's; the anchor, from the keyboard.
    signal menuRequested(int index, Item anchor)
    // The keyboard goes back to the card.
    signal leave()

    onPointingChanged: if (pointing && focused >= 0) leave()
    onSelectingChanged: {
        if (selecting) {
            open = false
            if (focused >= 0)
                leave()
        }
    }

    property bool open: false
    onOpenChanged: open ? area.enter() : area.holds = false
    readonly property bool opens: wanted && shown > 0 && !selecting
    // The pointer or the keyboard is with the works.
    readonly property bool inside: open && (pointing ? area.holds : focused >= 0)

    // A pointer on its way to somewhere else opens nothing: it has to slow down first. Told by the frames
    // and not by a Timer: one that comes late brings with it all that the pointer moved.
    NumberAnimation {
        target: pace
        property: "now"
        from: 0
        to: 3600000
        duration: 3600000
        running: !root.open && root.opens
        onStarted: pace.begins = true
    }
    QtObject {
        id: pace

        readonly property point hand: area.containsMouse ? area.mapToItem(null, area.mouseX, area.mouseY) : root.hand
        property point last
        // Until its first frame: when it starts the hand may still be told where it left the card before.
        property bool begins: false
        // Milliseconds.
        property real now: 0
        property real before: 0
        property real spent: 0
        onNowChanged: {
            if (now === 0)
                return
            // A frame that comes late may do so before what the pointer moved meanwhile: it says little.
            spent = begins ? 0 : spent + Math.min(34, now - before)
            before = now
            if (begins)
                last = hand
            begins = false
            if (spent < 60)
                return
            // Under 150 px in a second to open: one at 300 opens nothing in passing, though what tells
            // of it, 60 times in a second or more, comes late now and then.
            if (Math.hypot(hand.x - last.x, hand.y - last.y) < 0.15 * spent)
                root.open = true
            last = hand
            spent = 0
        }
    }
    // From the poster to its works it leaves the one before it is over the other.
    Timer {
        interval: 80
        running: root.open && !root.opens
        onTriggered: root.open = false
    }
    property real spread: open ? 1 : 0
    Behavior on spread { enabled: !root.away; NumberAnimation { duration: Tokens.medium * 1.2; easing.type: Easing.OutCubic } }
    // The shelf goes over the poster while one of its volumes is pointed at.
    property real unfold: pointed >= 0 ? 1 : 0
    Behavior on unfold { enabled: !root.away; NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
    property int latest: 0
    onPointedChanged: if (pointed >= 0) latest = pointed
    function mix(from: real, to: real, how: real): real { return from + (to - from) * how }

    // Into the works with Ctrl+Right, along them, and back out to the card.
    function walk(event) {
        const next = focused + (event.key === Qt.Key_Right ? 1 : -1)
        if (!(event.modifiers & Qt.ControlModifier) || selecting || shown === 0 || next < -1)
            return
        event.accepted = true
        open = true
        if (next < 0)
            leave()
        else if (next < shown)
            stops.itemAt(next).forceActiveFocus(Qt.TabFocusReason)
    }

    // How much looks out at rest, and where all of it ends once open, just short of the next card.
    readonly property real peek: Math.min(10, width / 15)
    readonly property real end: width + gap - 2
    // On the shelf each stands on its spine.
    readonly property real spine: Math.min(peek, width * 0.22 / Math.max(1, shown))
    readonly property real frontWidth: shown === 0 ? width : width + peek - shown * spine - 1

    // Their ground, from here to the end: room enough to see what is in a cover.
    readonly property real start: Math.round(width * 0.58)

    // Where the first of them is seen from once open, and how much of each.
    readonly property real edge: frontWidth + 1
    readonly property real strip: (end - edge) / Math.max(1, shown)

    // Where what is seen of each begins. All that is drawn on them and what answers the pointer go by it.
    function beginsAt(index: int): real {
        return (volumes.itemAt(index) as Item)?.x ?? 0
    }

    Item {
        id: shelf

        // The volumes at rest, a little apart once open, and over the poster.
        readonly property real begins: root.mix(root.edge, root.start, root.unfold)

        parent: root.unfold > 0 ? root.above : root
        width: root.width
        height: root.height

        // Between them what is seen is the page, not the poster.
        Rectangle {
            x: shelf.begins
            width: Math.max(0, root.edge - x)
            height: parent.height
            visible: root.unfold > 0
            color: Tokens.canvas
        }
        // The shade it leaves on the poster.
        Rectangle {
            x: shelf.begins - width
            width: 16
            height: parent.height
            visible: root.unfold > 0 && !Tokens.contrast
            opacity: root.unfold
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: "transparent" }
                GradientStop { position: 1; color: Qt.rgba(0, 0, 0, 0.45) }
            }
        }

        Repeater {
            id: volumes
            model: root.most

            Item {
                id: volume

                required property int index
                // The one pointed at, or the last one while the shelf goes back, has all that the poster
                // gives: those after it do not move.
                property real wide: root.strip + (root.latest === index ? root.edge - root.start : 0)
                Behavior on wide { enabled: root.unfold > 0; NumberAnimation { duration: Tokens.fast * 1.2; easing.type: Easing.OutCubic } }
                readonly property real taken: root.mix(root.spine, root.strip, root.spread) + (wide - root.strip) * root.unfold

                x: {
                    // A card that scrolls in has every spine the same.
                    if (root.spread === 0)
                        return shelf.begins + index * root.spine
                    let from = shelf.begins
                    for (let i = 0; i < index; ++i)
                        from += (volumes.itemAt(i) as Item)?.taken ?? 0 // qmllint disable missing-property
                    return from
                }
                // The last one ends where the shelf does, however far along each of the others is.
                width: Math.max(1, index === root.shown - 1 ? area.end - 1 - x : taken - 1)
                height: root.height
                visible: index < root.shown

                Picture {
                    id: cover
                    anchors.fill: parent
                    decoded: Qt.size(root.width, root.height)
                    marked: width > 40
                    radius: 1
                    radii: volume.index === root.shown - 1 ? Qt.vector4d(1, 6, 6, 1) : Qt.vector4d(1, 1, 1, 1)
                    edge: Tokens.contrast ? Tokens.contrastInk : "transparent"
                    source: root.loads ? root.posters[volume.index] ?? "" : ""
                    shade: root.mix(0.10, root.pointed === volume.index ? 0 : root.pointed < 0 ? 0.04 : 0.34, root.spread)
                    Behavior on shade { NumberAnimation { duration: Tokens.fast } }
                }
                // Rounded as the back of a book, less so the wider it is.
                Rectangle {
                    anchors.fill: parent
                    visible: !Tokens.contrast
                    topRightRadius: cover.radii.y
                    bottomRightRadius: cover.radii.z
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0; color: Qt.rgba(0, 0, 0, root.mix(0.30, 0.16, root.unfold)) }
                        GradientStop { position: 0.35; color: "transparent" }
                        GradientStop { position: 0.60; color: "transparent" }
                        GradientStop { position: 1; color: Qt.rgba(0, 0, 0, root.mix(0.58, 0.38, root.unfold)) }
                    }
                }
            }
        }
    }

    // ---- Over the poster

    // How many more there are, in the last one when it is in front: what looks out of it is too little.
    Loader {
        parent: root.above
        z: 2
        active: root.remaining > 0 && root.latest === root.shown - 1 && root.unfold > 0
        x: area.end - width - 4
        y: root.height - height - 6
        sourceComponent: Rectangle {
            implicitWidth: more.implicitWidth + 12
            implicitHeight: more.implicitHeight + 4
            radius: height / 2
            opacity: root.unfold
            color: Tokens.contrast ? Tokens.contrastBase : Qt.rgba(0, 0, 0, 0.78)
            border.width: Tokens.contrast ? 1 : 0
            border.color: Tokens.contrastInk

            Label {
                id: more
                anchors.centerIn: parent
                text: "+" + root.remaining
                font.pixelSize: Tokens.metaSize
                font.weight: Font.DemiBold
                color: Tokens.contrast ? Tokens.contrastInk : Tokens.artInk
                Accessible.ignored: true
            }
        }
    }

    // Persistent anchor for keyboard-opened volume menus: `stops` items are torn down 80 ms after
    // losing focus to the popup, which would otherwise close a menu anchored to `stop`.
    Item {
        id: menuAnchor
        parent: root.above
        width: 1
        height: 1
    }

    // What the keyboard goes to while they are open: one for each, where it is drawn. Closed because the
    // card is out of view, the one it is at stays, and opens them again when it comes back.
    Repeater {
        id: stops
        parent: root.above
        model: root.open || root.focused >= 0 ? root.shown : 0

        Item {
            id: stop

            required property int index
            readonly property Item volume: volumes.itemAt(index)

            z: 3
            x: volume?.x ?? 0
            width: volume?.width ?? 0
            height: root.height
            Accessible.role: Accessible.Button
            Accessible.name: (root.works[index]?.title ?? "") + ", " + (root.works[index]?.place ?? 0) + " de " + root.total
            Accessible.focusable: true
            Accessible.onPressAction: root.opened(index)
            onActiveFocusChanged: {
                if (activeFocus)
                    root.focused = index
                else if (root.focused === index)
                    root.focused = -1
            }
            Keys.onReturnPressed: root.opened(index)
            Keys.onEnterPressed: root.opened(index)
            Keys.onMenuPressed: event => {
                event.accepted = true
                const at = index
                menuAnchor.x = stop.x
                menuAnchor.y = 0
                root.leave()
                root.menuRequested(at, menuAnchor)
            }
            Keys.onEscapePressed: root.leave()

            FocusRing { target: stop; radiusInside: 2 }
        }
    }

    MouseArea {
        id: area

        // The pointer came to them, and is with them since.
        property bool holds: false
        function enter() {
            if (!containsMouse || !root.open)
                return
            holds = mouseX >= (holds ? ground : front)
            if (holds)
                look()
        }
        onMouseXChanged: enter()
        onContainsMouseChanged: containsMouse ? enter() : holds = false
        onHoldsChanged: look()

        // The one that is drawn where the pointer is, also as they move under it.
        readonly property real tremble: 5
        property int under: -1
        function look(): int {
            const last = holds ? root.shown - 1 : -1
            let index = Math.min(0, last)
            while (index < last && mouseX >= root.beginsAt(index + 1))
                ++index
            return under = index
        }
        // Once all of them are where the frame draws them, and not in the middle of it.
        readonly property var drawn: holds ? Array.from({ length: root.shown }, (_, index) => root.beginsAt(index)) : null
        onDrawnChanged: Qt.callLater(look)

        // Where the first of them begins, also while the shelf goes back; where their ground does, and where the
        // last one ends.
        readonly property real front: Math.min(root.frontWidth, shelf.begins)
        readonly property real ground: Math.min(root.frontWidth - tremble, shelf.begins)
        readonly property real end: root.mix(root.width + root.peek, root.end, root.spread)
        // The gap, which is of nobody else, is theirs from the moment they open into it.
        readonly property real reach: root.open ? Math.max(end, root.end) : end

        parent: root.above
        z: 4
        visible: root.shown > 0 && !root.selecting
        x: 0
        width: reach
        height: root.height
        // Their ground once they have the pointer, but never the poster's corner. One that trembles on the
        // side of the poster stays with them too.
        containmentMask: QtObject {
            function contains(point: point): bool {
                const slack = area.holds ? area.tremble : 0
                return point.x >= 0 && point.x < area.reach && point.y >= 0 && point.y < area.height
                        && (point.x >= root.frontWidth - slack
                            || (point.y >= root.corner - slack && point.x >= (area.holds ? area.ground : area.front)))
            }
        }
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: mouse => {
            if (mouse.button === Qt.RightButton)
                root.menuRequested(under, null)
            else if (under < 0 || (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)))
                root.pressed(mouse.modifiers)
            else
                root.opened(under)
        }
    }
}
