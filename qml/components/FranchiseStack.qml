pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// The works of a franchise behind its poster, in their order: "side", the next ones look out from
// behind it; "books", they stand by it as volumes on a shelf. Under the pointer or with the keyboard
// they open into the gap beside the poster, and the poster stays where it is with its corner. Those at
// the side open again as a fan, over the next card, for a pointer that stays on them or rests on the
// poster, or the keyboard inside, until it leaves both: one on its way to the next card never meets it.
// Where there is no room for it the poster goes to the left by what is missing, over the card before, as
// far as a pointer that is on it lets it. They are entered by what is seen of them, and the one that is
// pressed there comes forward. From then on the right side of the poster under its corner is their ground
// too, until the pointer leaves them, and none moves away from under it. Until then the poster, where it
// is drawn, is all of the franchise.
//
// As large as the poster's place, and under it: the poster is `frontWidth` wide. `above`, an item over
// the poster that goes on over the gap, holds what comes forward and what is pressed. It is a child of
// the card itself: Qt looks once whether what answers the pointer in an item goes out of it, by its
// children, and from then on nothing out there would.
Item {
    id: root

    required property Item above
    // The ones after the first, {title, posterUrl, place}, and how many the franchise has with it.
    property var works: []
    property int total: works.length + 1
    property string way: "side"
    // The room beside the poster's place, which is of no card.
    property real gap: Theme.posterGap
    // How far past the poster's place the fan may go.
    property real room: 0
    // How far the poster may go to the left for the fan, where that is too little.
    property real before: 0
    // How far down the right side of the poster is of its corner.
    property real corner: 0
    // How far that corner is turned down: there what is behind it is seen.
    property real fold: 0
    // The card is under the pointer or has the keyboard; and where in the window the pointer is.
    property bool wanted: false
    property point hand
    // Others are chosen: a press on one of them chooses it. At the side none comes forward, over the marks of
    // the others: the one pointed at is lit.
    property bool selecting: false
    // Which of its works are, where some is.
    property var picks: []
    // All of them, with the first: at rest the corner of the poster says it.
    property bool whole: false
    // The poster has come and is on view: the ones behind may come too.
    property bool loads: false
    // The card is becoming another, out of view: closed, with no motion.
    property bool away: false
    onAwayChanged: {
        if (away)
            open = fanned = false
    }

    readonly property bool books: way === "books"
    readonly property int most: books ? 6 : 3
    // Theirs, taken out once: each look into `works` makes the whole list anew.
    readonly property list<url> posters: works.map(work => work.posterUrl)
    readonly property int shown: Math.min(posters.length, most)
    readonly property int remaining: total - 1 - shown
    readonly property bool hovered: area.containsMouse
    readonly property bool pointing: InputModality.pointing
    // The one pointed at, by the pointer or the keyboard, the last of the two that moved: its place in
    // `works`, or -1. It comes forward.
    readonly property int pointed: !open ? -1 : pointing ? area.under : focused
    property int focused: -1
    readonly property var pointedWork: pointed < 0 ? null : works[pointed] ?? null

    // A press on the franchise itself.
    signal pressed(int modifiers)
    signal opened(int index)
    // It alone, with Ctrl or Shift or while choosing.
    signal workChosen(int index, int modifiers)
    // -1, the franchise's; the anchor, from the keyboard.
    signal menuRequested(int index, Item anchor)
    // The keyboard goes back to the card.
    signal leave()

    onPointingChanged: if (pointing && focused >= 0) leave()
    onSelectingChanged: if (selecting && focused >= 0) leave()

    property bool open: false
    onOpenChanged: open ? area.enter() : area.holds = false
    readonly property bool opens: wanted && shown > 0 && (!selecting || pointing)
    // The pointer or the keyboard is with the works.
    readonly property bool inside: open && (pointing ? area.holds : focused >= 0)
    property bool fanned: false
    // There is room for more than what the gap gives.
    readonly property bool fans: !books && each > strip + 4
    // Where the pointer is, from here. At the left of the card only `area` knows it.
    readonly property point at: area.containsMouse ? Qt.point(area.mouseX + area.x, area.mouseY) : mapFromItem(null, hand)
    readonly property bool onPoster: open && wanted && pointing && !inside && at.x >= Math.min(0, lean) && at.x < brink && at.y >= 0 && at.y < height
    onInsideChanged: {
        // How long the pointer stays is told from here on.
        pace.begins = true
        if (!inside) {
            Qt.callLater(settle)
        } else if (!pointing) {
            fanWhole()
        }
    }
    onOnPosterChanged: if (!onPoster) Qt.callLater(settle)
    onAtChanged: {
        pace.refused = false
        if (fanned && onPoster)
            part(at.x)
    }
    // Looked at once all have been told where the pointer is.
    function settle() {
        if (!inside && !onPoster)
            fanned = false
    }
    // A pointer on its way to somewhere else opens nothing: it has to slow down first. Told by the frames
    // and not by a Timer: one that comes late brings with it all that the pointer moved.
    NumberAnimation {
        target: pace
        property: "now"
        from: 0
        to: 3600000
        duration: 3600000
        running: root.open ? root.fans && !root.fanned && (root.inside || (root.onPoster && !pace.refused)) : root.opens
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
        // On the poster it has to rest, and not on its corner: a hand that comes to press sees nothing move.
        property point place
        property real rested: 0
        // There is no room for the fan with the pointer where it is.
        property bool refused: false
        onNowChanged: {
            if (now === 0)
                return
            // A frame that comes late may do so before what the pointer moved meanwhile: it says little.
            spent = begins ? 0 : spent + Math.min(34, now - before)
            before = now
            if (begins) {
                last = place = hand
                rested = 0
            }
            begins = false
            if (spent < (root.open ? 120 : 60))
                return
            // Under 150 px in a second to open, 200 for the fan: one at 300 opens nothing in passing, though
            // what tells of it, 60 times in a second or more, comes late now and then.
            const slow = Math.hypot(hand.x - last.x, hand.y - last.y) < (root.open ? 0.2 : 0.15) * spent
            if (!root.open) {
                root.open = slow
            } else if (root.inside) {
                if (slow)
                    root.openFan()
            } else {
                rested += spent
                if (Math.hypot(hand.x - place.x, hand.y - place.y) > 4 || (root.at.y < root.corner && root.at.x >= root.brink - root.corner)) {
                    place = hand
                    rested = 0
                } else if (rested > 340) {
                    root.openFan()
                    refused = !root.fanned
                }
            }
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
    property real fan: fanned ? 1 : 0
    Behavior on fan { enabled: !root.away && !root.jumps; NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
    // Where in the fan the right side of the poster goes, and that of each, from that of the poster at rest.
    // None goes by the pointer: it follows one that goes away from it, and those past it share what there is,
    // until they reach their place. Those the pointer goes to stay where they are seen.
    property list<real> sidesAt: [0, 0, 0, 0]
    // How far each is by now from where it is with no fan.
    component Side: QtObject {
        required property int place
        property real off: root.fanned ? root.sidesAt[place] - root.gapAt(place) : 0
        Behavior on off { enabled: !root.away && !root.jumps; NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
    }
    readonly property list<Side> sides: [Side { place: 0 }, Side { place: 1 }, Side { place: 2 }, Side { place: 3 }]
    // How much of what the last one says, as there is room in it.
    readonly property real tail: fan === 0 ? 0 : fan * Math.max(0, Math.min(1, (asideAt(shown) - asideAt(shown - 1) - 18) / 12))
    // The shelf goes over the poster while one of its volumes is pointed at.
    property real unfold: books && pointed >= 0 ? 1 : 0
    Behavior on unfold { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
    // How much the one in front is there, and which it is, or was while it goes.
    property real ahead: !books && !selecting && pointed >= 0 ? 1 : 0
    Behavior on ahead { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }
    property real spot: !books && selecting && pointed >= 0 ? 1 : 0
    Behavior on spot { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }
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
    readonly property real frontWidth: shown === 0 ? width : books ? width + peek - shown * spine - 1 : width - peek

    // Their ground, from here to the end. On the shelf it is room enough to see what is in a cover.
    readonly property real start: books ? Math.round(width * 0.58) : Math.min(frontWidth, end - 24 * shown)

    // Where the first of them is seen from once open, and how much of each.
    readonly property real edge: books ? frontWidth + 1 : frontWidth
    readonly property real strip: books ? (end - edge) / Math.max(1, shown) : Math.max(peek, (end - edge) / Math.max(1, shown))

    // How much of each there is room for in a fan. And once it is open, how much of each, and how far to the
    // left the poster goes for it.
    readonly property real beside: width + room - edge
    readonly property real each: Math.min(40, (beside + before) / Math.max(1, shown))
    property real wing: 0
    property real missing: 0
    function measure() {
        wing = each
        missing = Math.max(0, shown * each - beside)
        within = -2
        heading = 0
    }
    function placeOf(place: int): real { return place * wing - missing }
    // How far the poster is there, and its right side.
    readonly property real lean: asideAt(0)
    readonly property real brink: frontWidth + lean

    function openFan() {
        measure()
        sidesAt = [0, 1, 2, 3].map(asideAt)
        last = at.x
        part(at.x)
        fanned = inside || sidesAt[1] - sidesAt[0] > strip + 4
    }
    // With the keyboard nothing is in its way.
    function fanWhole() {
        measure()
        sidesAt = [0, 1, 2, 3].map(placeOf)
        fanned = fans
    }
    // The window is another size, or the franchise has others: it goes to its new places at once, or closes
    // under a pointer, which opens it again if it stays.
    onBesideChanged: Qt.callLater(refit)
    onEachChanged: Qt.callLater(refit)
    onShownChanged: Qt.callLater(refit)
    property bool jumps: false
    function refit() {
        if (!fanned)
            return
        jumps = true
        fanned = false
        if (inside && !pointing)
            fanWhole()
        jumps = false
    }
    // To the right, 1, or to the left, -1.
    property int heading: 0
    property real last: 0
    // The one the pointer is in, or -1, the poster, and how far from its sides it came into it.
    property int within: -2
    property real toLeft: 0
    property real toRight: 0
    // Each side the pointer leaves behind, as near to its place in the fan as it lets it. All of them when
    // it is still: they open.
    function part(at: real) {
        const to = Math.sign(at - last), turned = to !== 0 && to !== heading
        last = at
        if (turned)
            heading = to
        const next = turned ? [0, 1, 2, 3].map(asideAt) : [...sidesAt]
        const on = inside ? area.look() : -1, x = at - edge
        if (on !== within) {
            within = on
            toLeft = Math.max(6, x - (next[on] ?? 0))
            // On the poster the hand has some more room.
            toRight = on < 0 ? 12 : Math.max(6, next[on + 1] - x)
        }
        for (let i = on + 1; i <= shown && to <= 0; ++i) {
            const least = i === on + 1 ? x + toRight : next[on + 1] + (placeOf(shown) - next[on + 1]) * (i - on - 1) / (shown - on - 1)
            next[i] = Math.max(placeOf(i), Math.min(next[i], least))
        }
        for (let i = on; i >= 0 && to >= 0; --i) {
            const most = i === on ? x - toLeft : placeOf(0) + (next[on] - placeOf(0)) * i / on
            next[i] = Math.min(placeOf(i), Math.max(next[i], most))
        }
        // The last one only grows.
        next[shown] = Math.max(next[shown], placeOf(shown))
        sidesAt = next
    }

    // How far to the side each looks out from behind the poster: in the gap, and as it is drawn.
    function gapAt(place: int): real { return Math.min(end - edge, place * strip) }
    function asideAt(place: int): real {
        return mix(peek * Math.min(place, 2), gapAt(place), spread) + (sides[place]?.off ?? 0)
    }
    // Where what is seen of each begins. All that is drawn on them and what answers the pointer go by it.
    function beginsAt(index: int): real {
        return books ? (volumes.itemAt(index) as Item)?.x ?? 0 : edge + asideAt(index)
    }

    component Cover: Picture {
        radius: 8
        decoded: Qt.size(root.width, root.height)
        // A rim of light: a dark cover on a dark canvas is still a card.
        edge: Tokens.dark && !Tokens.contrast ? Qt.rgba(1, 1, 1, 0.28) : Tokens.pictureEdge
    }

    // The farthest first, under the nearer ones. As many as there may be, as on the shelf: a card that
    // scrolls in with another franchise makes none anew.
    Repeater {
        model: root.books ? 0 : root.most

        Item {
            id: back

            required property int index
            readonly property int at: root.most - 1 - index
            readonly property int place: at + 1

            x: root.asideAt(place)
            y: Math.round(root.height * 0.028 * place)
            width: root.frontWidth
            height: root.height - 2 * y
            // What looks out of it from behind the one before.
            readonly property real out: root.asideAt(place) - root.asideAt(place - 1)
            // Past the second they are only there once open.
            visible: at < root.shown && (place <= 2 || root.spread > 0)

            SheetShadow {
                visible: !Tokens.contrast
                size: Qt.size(back.width, back.height)
                radius: 8
                drop: 1
                blur: 12
                color: Tokens.dark ? Qt.rgba(0, 0, 0, 0.60) : Qt.rgba(0.1, 0.1, 0.16, 0.28)
                reach: back.out + radius + (back.place === 1 ? 1.2 * root.fold : 0)
            }
            Cover {
                anchors.fill: parent
                marked: false
                source: root.loads && (back.place <= 2 || root.wanted || root.spread > 0) ? root.posters[back.at] ?? "" : ""
                // Its rounded corners show some more, and the poster's own corner turned down.
                covered: Math.max(0, width - back.out - 10 - (back.place === 1 ? 1.2 * root.fold : 0))
                readonly property real rest: root.mix(root.mix((Tokens.dark ? 0.12 : 0.02) + 0.10 * back.place, 0.05 * back.place, root.spread), back.place === root.shown && root.remaining > 0 ? 0.64 * root.tail : 0, root.fan)
                shade: root.mix(rest, back.at === root.latest ? 0 : Math.max(rest, 0.40), root.spot)
            }
        }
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
            model: root.books ? root.most : 0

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

                Cover {
                    id: cover
                    anchors.fill: parent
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

    // Fanned, the last one says how many more there are after it, in the middle of what is seen of it.
    Loader {
        active: root.remaining > 0 && root.tail > 0
        x: (root.beginsAt(root.shown - 1) + area.end - width) / 2
        y: (root.height - height) / 2
        opacity: root.tail * (root.latest === root.shown - 1 ? 1 - root.spot : 1)
        sourceComponent: Label {
            text: "+" + root.remaining
            font.pixelSize: Tokens.metaSize
            font.weight: Font.DemiBold
            color: Tokens.artInk
            Accessible.ignored: true
        }
    }

    // On each that is chosen, where it is seen. A volume is too thin for one: each has it at a height of its
    // own, as the tabs of an index, under the corner of the poster. With all of them chosen, once open.
    Repeater {
        parent: root.above
        model: root.picks.length

        Rectangle {
            required property int index
            readonly property real begins: root.beginsAt(index)
            readonly property real seen: (index === root.shown - 1 ? area.end : root.beginsAt(index + 1)) - begins

            z: 1
            opacity: root.whole ? root.spread : 1
            visible: root.picks[index] === true && index < root.shown && (root.books || seen >= 4) && opacity > 0
            x: begins + (seen - width) / 2
            y: root.books ? 52 + 20 * index : 8 + root.height * 0.028 * (index + 1)
            width: root.books ? 18 : Math.min(20, seen - 1)
            height: root.books ? 18 : 20
            radius: Math.min(4, width / 4)
            color: Tokens.accentFill
            border.width: Tokens.contrast ? 1 : 0
            border.color: Tokens.contrastInk

            Glyph {
                anchors.centerIn: parent
                glyph: Theme.icon.check
                size: Math.min(12, parent.width)
                color: Tokens.accentInk
            }
        }
    }

    // ---- Over the poster

    // The one pointed at, whole. From one to the next it changes at once, as the pages of a book under
    // the thumb.
    Loader {
        parent: root.above
        active: root.ahead > 0
        opacity: root.ahead
        x: root.asideAt(root.latest + 1)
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
                source: root.posters[root.latest] ?? ""
            }
        }
    }

    // How many more there are, in the last one when it is in front: what looks out of it is too little.
    Loader {
        parent: root.above
        z: 2
        active: root.remaining > 0 && root.latest === root.shown - 1 && Math.max(root.ahead, root.unfold, root.spot) > 0
        x: area.end - width - 4
        y: root.height - height - 6
        sourceComponent: Rectangle {
            implicitWidth: more.implicitWidth + 12
            implicitHeight: more.implicitHeight + 4
            radius: height / 2
            opacity: Math.max(root.ahead, root.unfold, root.spot)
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

    // What the keyboard goes to while they are open: one for each, where it is drawn. Closed because the
    // card is out of view, the one it is at stays, and opens them again when it comes back.
    Repeater {
        id: stops
        parent: root.above
        model: root.open || root.focused >= 0 ? root.shown : 0

        Item {
            id: stop

            required property int index
            readonly property Item volume: root.books ? volumes.itemAt(index) : null

            z: 3
            x: volume?.x ?? root.asideAt(index + 1)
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

        // It begins at the left of the card, where the poster goes in the last column, and does not move: from
        // the poster's place, where the pointer is. Asked each time: `mouseX` is told after `containsMouse`.
        function here(): real { return mouseX + x }
        // The pointer came to them, and is with them since.
        property bool holds: false
        function enter() {
            const at = here()
            if (!containsMouse || !root.open)
                return
            // Past them on the poster, where it went to the left of the card.
            holds = at >= (holds ? ground : front)
            if (!holds)
                return
            look()
            if (root.fanned)
                root.part(at)
        }
        onMouseXChanged: enter()
        onContainsMouseChanged: containsMouse ? enter() : holds = false
        onHoldsChanged: look()

        // The one that is drawn where the pointer is, also as they move under it. One that trembles between two,
        // by as much as this from where it came to one, stays on it: a volume has the room for it.
        readonly property real tremble: 5
        property real cameAt: 0
        property int under: -1
        function look(): int {
            const at = here(), last = holds ? root.shown - 1 : -1
            const slack = under < 0 || root.books || Math.abs(at - cameAt) > tremble ? 0 : tremble / 2
            let index = Math.min(0, last)
            while (index < last && at >= root.beginsAt(index + 1) + (index < under ? -slack : slack))
                ++index
            if (index !== under)
                cameAt = at
            return under = index
        }
        // Once all of them are where the frame draws them, and not in the middle of it.
        readonly property var drawn: holds ? Array.from({ length: root.shown }, (_, index) => root.beginsAt(index)) : null
        onDrawnChanged: Qt.callLater(look)

        // Where the first of them begins, also while the shelf goes back; where their ground does, and where the
        // last one ends.
        readonly property real front: Math.min(root.brink, shelf.begins)
        readonly property real ground: Math.min(root.brink - tremble, root.books ? shelf.begins : Math.max(0, root.start + root.lean))
        readonly property real end: root.books ? root.mix(root.width + root.peek, root.end, root.spread) : root.edge + root.asideAt(root.shown)
        // The gap, which is of nobody else, is theirs from the moment they open into it.
        readonly property real reach: root.open ? Math.max(end, root.end) : end

        parent: root.above
        z: 4
        visible: root.shown > 0
        x: -root.width
        width: reach - x
        height: root.height
        // Of the poster, what is out of the card, and their ground once they have the pointer, but not its
        // corner. One that trembles on the side of the poster stays with them too.
        containmentMask: QtObject {
            function contains(point: point): bool {
                const at = point.x + area.x
                const slack = area.holds ? area.tremble : 0
                return at >= Math.min(0, root.lean) && at < area.reach && point.y >= 0 && point.y < area.height
                        && (at < 0 || at >= root.brink - slack || (point.y >= root.corner - slack && at >= (area.holds && (root.books || !root.selecting) ? area.ground : area.front)))
            }
        }
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: mouse => {
            if (mouse.button === Qt.RightButton)
                root.menuRequested(under, null)
            else if (under < 0)
                root.pressed(mouse.modifiers)
            else if (root.selecting || (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)))
                root.workChosen(under, mouse.modifiers)
            else
                root.opened(under)
        }
    }
}
