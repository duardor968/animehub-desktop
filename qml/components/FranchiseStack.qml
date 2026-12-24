pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// The works of a franchise behind its poster, in their order: "side", the next ones look out from
// behind it and open beside it; "books", they stand by it as volumes on a shelf. Under the pointer or
// with the keyboard they open, the one pointed at comes forward and a press goes to it. Where each
// answers the pointer is fixed while they are open, however they are drawn: none runs away from it.
//
// As large as the poster's place, and under it: the poster is `frontWidth` wide. `above`, an item over
// the poster, holds what comes forward and what is pressed. It goes `outset` further than this one at
// each side, and is a child of the card itself: Qt looks once whether what answers the pointer in an
// item goes out of it, by its children, and from then on nothing out there would.
Item {
    id: root

    required property Item above
    // The ones after the first, {title, posterUrl, place}, and how many the franchise has with it.
    property var works: []
    property int total: works.length + 1
    property string way: "side"
    // At the end of a row there is only room at the left.
    property bool opensLeft: false
    // The card is under the pointer or has the keyboard; and the pointer is by the poster's corner,
    // which then stays where it is.
    property bool wanted: false
    property bool held: false
    // Others are chosen: a press is the franchise's, wherever it is.
    property bool selecting: false
    // The poster has come and is on view: the ones behind may come too.
    property bool loads: false

    readonly property bool books: way === "books"
    readonly property int most: books ? 6 : 3
    readonly property int shown: Math.min(works.length, most)
    // What does not fit, said over the last one.
    readonly property int remaining: total - 1 - shown
    readonly property bool hovered: area.containsMouse
    // The one that comes forward, by the pointer or the keyboard: its place in `works`, or -1.
    readonly property int pointed: !open || selecting ? -1 : focused >= 0 ? focused : area.under
    property int focused: -1
    readonly property var pointedWork: works[pointed] ?? null

    // A press on the franchise itself, where its works are closed or while choosing.
    signal pressed(int modifiers)
    signal opened(int index)
    // -1, the franchise's; the anchor, from the keyboard.
    signal menuRequested(int index, Item anchor)
    // The keyboard goes back to the card.
    signal leave()

    property bool open: false
    // A pointer on its way to somewhere else opens nothing.
    Timer {
        interval: 90
        running: root.wanted && !root.open && !root.held && !root.selecting && root.shown > 0
        onTriggered: root.open = true
    }
    // From the poster to its works it leaves the one before it is over the other.
    Timer {
        interval: 80
        running: root.open && !root.wanted
        onTriggered: root.open = false
    }
    property real spread: open ? 1 : 0
    Behavior on spread { NumberAnimation { duration: Tokens.medium * 1.2; easing.type: Easing.OutCubic } }
    function mix(from: real, to: real): real { return from + (to - from) * spread }

    // Into the works with Ctrl and the arrow to their side, along them, and back out to the card.
    function walk(event) {
        const step = (event.key === Qt.Key_Right) !== (opensLeft && !books) ? 1 : -1
        const next = focused + step
        if (!(event.modifiers & Qt.ControlModifier) || selecting || shown === 0 || next < -1)
            return
        event.accepted = true
        open = true
        if (next < 0)
            leave()
        else if (next < shown)
            stops.itemAt(next).forceActiveFocus(Qt.TabFocusReason)
    }

    // ---- Beside it: each looks out so much at rest, and has so much to itself once open.
    readonly property real peek: Math.min(10, width / 15)
    readonly property real band: Math.min(40, width * 0.26)
    readonly property real outset: 3 * band
    // ---- On the shelf, which goes a little into the gap between two posters. The last one is wider
    // when it says how many are left.
    readonly property real spine: Math.min(peek, width * 0.22 / Math.max(1, shown))
    readonly property real end: width + peek
    readonly property real room: end - mix(end - shown * spine, Math.round(width * 0.54))
    readonly property real last: remaining > 0 ? Math.min(24, width * 0.16) : 0
    readonly property real frontWidth: shown === 0 ? width : books ? end - room - 1 : width - peek

    // Which one answers the pointer once open, so far from the poster's side.
    readonly property real shelf: end - Math.round(width * 0.54)
    readonly property real volume: remaining > 0 ? (shelf - last) / (shown - 1) : shelf / Math.max(1, shown)
    function indexAt(along: real): int {
        return along < 0 ? -1 : Math.min(shown - 1, Math.floor(along / (books ? volume : band)))
    }

    component Cover: Picture {
        marked: width > 40
        radius: 8
        decoded: Qt.size(root.width, root.height)
        // A rim of light: a dark cover on a dark canvas is still a card.
        edge: Tokens.dark && !Tokens.contrast ? Qt.rgba(1, 1, 1, 0.28) : Tokens.pictureEdge
    }
    component CoverShadow: RectangularShadow {
        anchors.fill: parent
        visible: !Tokens.contrast
        radius: 8
        blur: 12
        offset.y: 1
        color: Tokens.dark ? Qt.rgba(0, 0, 0, 0.60) : Qt.rgba(0.1, 0.1, 0.16, 0.28)
    }
    component Remaining: Label {
        text: "+" + root.remaining
        font.pixelSize: Tokens.metaSize
        font.weight: Font.DemiBold
        color: Tokens.artInk
        Accessible.ignored: true
    }

    // The farthest first, under the nearer ones.
    Repeater {
        model: root.books ? 0 : root.shown

        Item {
            id: back

            required property int index
            readonly property int at: root.shown - 1 - index
            readonly property int place: at + 1
            readonly property bool counts: root.remaining > 0 && place === root.most

            x: root.mix(root.peek * Math.min(place, 2), root.band * place * (root.opensLeft ? -1 : 1))
            y: Math.round(root.height * 0.028 * place)
            width: root.frontWidth
            height: root.height - 2 * y
            // Past the second they are only there once open.
            visible: place <= 2 || root.spread > 0

            CoverShadow {}
            Cover {
                anchors.fill: parent
                source: root.loads && (back.place <= 2 || root.wanted || root.spread > 0) ? root.works[back.at]?.posterUrl ?? "" : ""
                shade: root.mix((Tokens.dark ? 0.12 : 0.02) + 0.10 * back.place, back.counts ? 0.58 : 0.05 * back.place)
            }
            Remaining {
                visible: back.counts
                opacity: root.spread
                x: Math.round((root.opensLeft ? root.band / 2 : parent.width - root.band / 2) - width / 2)
                y: Math.round((parent.height - height) / 2)
            }
        }
    }

    Repeater {
        id: volumes
        model: root.books ? root.shown : 0

        Item {
            id: volume

            required property int index
            readonly property bool counts: root.remaining > 0 && index === root.most - 1
            // Open, the one pointed at takes the most of the shelf.
            readonly property real share: {
                if (root.pointed < 0 || root.shown === 1)
                    return counts ? root.last : root.volume
                const picked = Math.min(root.shelf * 0.72, 78)
                return root.pointed === index ? picked : (root.shelf - picked) / (root.shown - 1)
            }
            property real wide: share
            Behavior on wide { NumberAnimation { duration: Tokens.fast * 1.2; easing.type: Easing.OutCubic } }
            readonly property real taken: root.mix(root.spine, wide)

            x: {
                let from = root.frontWidth + 1
                for (let i = 0; i < index; ++i)
                    from += (volumes.itemAt(i) as Item)?.taken ?? 0 // qmllint disable missing-property
                return from
            }
            // The last one ends where the shelf does, however far along each of the others is.
            width: Math.max(1, index === root.shown - 1 ? root.end - 1 - x : taken - 1)
            height: root.height

            Cover {
                id: cover
                anchors.fill: parent
                radius: 1
                radii: volume.index === root.shown - 1 ? Qt.vector4d(1, 6, 6, 1) : Qt.vector4d(1, 1, 1, 1)
                edge: Tokens.contrast ? Tokens.contrastInk : "transparent"
                source: root.loads ? root.works[volume.index]?.posterUrl ?? "" : ""
                shade: root.mix(0.10, root.pointed === volume.index ? 0 : volume.counts ? 0.58 : root.pointed < 0 ? 0.04 : 0.34)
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
                    GradientStop { position: 0; color: Qt.rgba(0, 0, 0, root.mix(0.30, 0.16)) }
                    GradientStop { position: 0.35; color: "transparent" }
                    GradientStop { position: 0.60; color: "transparent" }
                    GradientStop { position: 1; color: Qt.rgba(0, 0, 0, root.mix(0.58, 0.38)) }
                }
            }
            Remaining {
                visible: volume.counts
                opacity: root.pointed < 0 ? root.spread : 0
                anchors.centerIn: parent
            }
        }
    }

    // ---- Over the poster

    // The one pointed at, whole.
    Repeater {
        parent: root.above
        model: root.books ? 0 : root.shown

        Loader {
            id: ahead

            required property int index
            readonly property bool on: root.pointed === index
            property real presence: on ? 1 : 0
            Behavior on presence { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

            active: presence > 0
            opacity: presence
            z: on ? 1 : 0
            x: root.outset + root.mix(0, root.band * (index + 1) * (root.opensLeft ? -1 : 1))
            width: root.frontWidth
            height: root.height
            sourceComponent: Item {
                RectangularShadow {
                    anchors.fill: parent
                    visible: !Tokens.contrast
                    radius: 8
                    blur: 24
                    offset.y: 6
                    color: Tokens.liftShadow
                }
                Cover {
                    anchors.fill: parent
                    source: root.works[ahead.index]?.posterUrl ?? ""
                }
            }
        }
    }

    // What the keyboard goes to: one for each, where it is drawn.
    Repeater {
        id: stops
        parent: root.above
        model: root.shown

        Item {
            id: stop

            required property int index
            readonly property Item volume: root.books && volumes.count > index ? volumes.itemAt(index) : null

            z: 2
            visible: root.open
            x: root.outset + (volume?.x ?? root.band * (index + 1) * (root.opensLeft ? -1 : 1))
            width: volume?.width ?? root.frontWidth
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
            Keys.onMenuPressed: root.menuRequested(index, stop)
            Keys.onEscapePressed: root.leave()

            FocusRing { target: stop; radiusInside: root.books ? 2 : 8 }
        }
    }

    MouseArea {
        id: area

        readonly property bool leftwards: root.opensLeft && !root.books && root.open
        readonly property real start: root.books ? root.end - root.shelf : root.frontWidth
        readonly property int under: containsMouse && root.open ? root.indexAt(leftwards ? width - mouseX : mouseX) : -1

        parent: root.above
        z: 3
        visible: root.shown > 0
        x: root.outset + (leftwards ? -width : root.open ? start : root.frontWidth)
        width: !root.open ? root.width + (root.books || root.shown > 1 ? root.peek : 0) - root.frontWidth
               : root.books ? root.shelf : root.band * root.shown
        height: root.height
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        // The last of the two that moves is the one that points.
        onPositionChanged: if (root.focused >= 0) root.leave()
        onClicked: mouse => {
            if (mouse.button === Qt.RightButton)
                root.menuRequested(root.selecting ? -1 : under, null)
            else if (under < 0 || root.selecting || (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)))
                root.pressed(mouse.modifiers)
            else
                root.opened(under)
        }
    }
}
