pragma ComponentBehavior: Bound

import QtQuick

// What goes together, as one bar: a page writes the list of its pieces and the bar joins them.
//
//     Bar {
//         available: page.width              // the widest it may be; its own width is that of its pieces
//         yields: [folder, bell, download]  // what makes room, the first one first
//         overflow: moreButton              // «⋯», where those that leave are
//
//         Button { highlighted: true; text: "Continuar ep. 5" }
//         Button { id: download; keepsIcon: true; text: "Descargar"; icon.source: … }
//         Button { id: folder; wanted: page.hasFolder; text: "Abrir la carpeta" }
//         ToolButton { id: bell; … }
//         ToolButton { id: moreButton; … }  // its menu: MenuEntry { wanted: folder.folded; … }
//     }
//
// What a piece is, for whoever writes the list:
// - Any control of this module, a MenuField or another Bar (a SegmentedControl), written in
//   it or made by a Repeater. Anything else (a Loader, a page's own item) goes in a Bar of its own, and
//   is as wide as 0 when it does not apply. «⋯» is a Button. All of them are 44 px high.
// - `wanted` says when it applies, never `visible`. `folded` says that it left for «⋯».
// - In `yields` it leaves, unless it `keepsIcon`: then its text goes and its icon stays. So does, by
//   itself, one with an icon in a bar without `overflow`. A Bar that keeps its icon keeps those of its
//   pieces, and whole the ones that have none.
// - What is still missing then is `lacking`. The main one gives it: `width: implicitWidth - bar.lacking`,
//   and an input, `readonly property real fullWidth: 240; width: fullWidth - bar.lacking`.
// - A Button is as wide as its text: no other width is counted.
// - What has no body of its own (CheckBox, a Switch without text) says its padding and
//   `height: parent.height`; a Label, its padding and `anchors.verticalCenter: parent.verticalCenter`,
//   which leaves its text on the line of those of the buttons at any scale.
// - Between the pieces of a Bar in another there is no line: a name and its SpinBox go so.
// - The keyboard on a piece that leaves goes to «⋯», and on one that no longer applies, to its neighbour.
// What cannot be done of all this is told in the log.
Item {
    id: bar

    default property alias pieces: line.data
    property real available: Infinity
    property list<Item> yields
    property alias overflow: line.overflow
    // Whether a line goes between its pieces: not between the options of one choice.
    property bool divided: true
    // What all of them take, whole and as icons. Apart from `fit`, so that a page may measure
    // `available` by it.
    readonly property real fullWidth: sum(item => told(item, "fullWidth") ?? item.width)
    readonly property real iconWidth: sum(item => told(item, "iconWidth") ?? told(item, "fullWidth") ?? item.width)
    readonly property real lacking: fit.lacking

    // As a piece of another: the body and the divisions are that one's.
    property bool wanted: true
    property bool keepsIcon: false
    readonly property BarLine outer: parent as BarLine
    readonly property bool folded: outer !== null && outer.folded.includes(bar)
    // The control at each end, however many bars it is in.
    readonly property Item startPiece: end(line.first, "startPiece")
    readonly property Item endPiece: end(line.last, "endPiece")

    // How many times its pieces changed places: nothing else tells of it.
    property int turns: 0
    readonly property var shown: onView(turns)
    // Not before all of them are made: one asked for its width while it is being made says another
    // at once, and Qt calls that a loop.
    property bool made: false
    readonly property var fit: {
        if (!made)
            return { folded: [], narrowed: [], lacking: 0 }
        let room = fullWidth
        const folded = []
        const narrowed = []
        let opened = overflow === null || told(overflow, "wanted")
        for (const item of yields) {
            if (room <= available)
                break
            if (!yielding(item) || !item.wanted) // qmllint disable missing-property
                continue
            const whole = told(item, "fullWidth") ?? item.width
            if (staying(item)) {
                narrowed.push(item)
                room -= whole - (told(item, "iconWidth") ?? whole)
                continue
            }
            folded.push(item)
            room -= whole
            if (!opened) {
                room += told(overflow, "fullWidth")
                opened = true
            }
        }
        return { folded: folded, narrowed: narrowed, lacking: Math.max(0, room - available) }
    }
    // The piece that has the keyboard.
    property Item held: null
    property bool holding: false

    // What a piece says of itself, if it is one that says it.
    function told(item: var, what: string): var { return item?.[what] }
    function yielding(item: Item): bool { return item?.parent === line && told(item, "wanted") !== undefined }
    function staying(item: Item): bool { return overflow === null || told(item, "keepsIcon") === true }
    function end(item: Item, side: string): Item { return told(item, side) ?? item }
    function tone(item: Item): int { return told(told(item, "background"), "tone") ?? Face.Rest }
    function blue(item: Item): bool { return item !== null && item.enabled && tone(item) === Face.Main }
    function sum(size: var): real {
        let whole = 0
        for (const item of line.children) {
            // Never by what is on view: it would take less room for having left.
            if (told(item, "wanted") ?? true)
                whole += size(item)
        }
        return whole
    }
    function onView(turns: int): var {
        const items = []
        for (const item of line.children) {
            if (item.visible && item.width > 0)
                items.push(item)
        }
        return items
    }
    function pieceOf(item: Item): Item {
        while (item !== null && item.parent !== line)
            item = item.parent
        return item
    }

    // The keyboard never stays on what is not seen, nor is lost with a piece that is no more.
    function keepFocus() {
        if (!visible)
            return
        const now = Window.activeFocusItem
        const piece = pieceOf(now)
        let left = piece !== null && !shown.includes(piece)
        if (piece === null && holding && pieceOf(held) === null) {
            let above = parent
            while (above !== null && above !== now)
                above = above.parent
            left = above === now
        }
        if (!left) {
            held = piece
            holding = piece !== null
            return
        }
        const from = piece ?? bar
        const next = from.nextItemInFocusChain(true)
        const to = told(piece, "folded") ? overflow
                   : [next, from.nextItemInFocusChain(false)].find(item => pieceOf(item) !== null) ?? next
        to?.forceActiveFocus(Qt.OtherFocusReason)
    }
    // What the page asks for and there is no way to do.
    function check() {
        if (!visible)
            return
        for (const item of yields) {
            if (item !== null && !yielding(item))
                console.warn(`Bar: ${item} yields and is no piece of it that can: put it in a Bar of its own`)
            else if (told(item, "wanted") && staying(item) && !(told(item, "iconWidth") < told(item, "fullWidth")))
                console.warn(`Bar: ${item} yields and has neither an icon to stay as nor «overflow» to leave for`)
        }
        for (const item of line.children) {
            if ((told(item, "wanted") ?? item.width > 0) && !item.visible && !told(item, "folded"))
                console.warn(`Bar: ${item} is hidden by «visible» and its room is still counted: say «wanted»`)
            if (told(item, "fullWidth") < item.width)
                console.warn(`Bar: ${item} is wider than what it says and only that is counted: leave it its own width`)
        }
    }

    visible: wanted && !folded
    implicitWidth: shown.reduce((sum, item) => sum + item.width, 0)
    implicitHeight: Tokens.controlHeight

    Component.onCompleted: made = true
    onShownChanged: {
        Qt.callLater(keepFocus)
        Qt.callLater(check)
    }
    // Also given back by a menu that closes.
    Window.onActiveFocusItemChanged: Qt.callLater(keepFocus)

    // Not under the corners of a blue one, for nothing of it to show around them.
    Rectangle {
        readonly property real from: bar.blue(bar.startPiece) ? Tokens.controlRadius : 0
        readonly property real to: bar.width - (bar.blue(bar.endPiece) ? Tokens.controlRadius : 0)

        visible: bar.outer === null && bar.shown.length > 0
        x: from
        width: to - from
        height: bar.height
        color: Tokens.body
        border.width: 1
        border.color: Tokens.contrast ? Tokens.outlineOf(bar.enabled) : Tokens.bodyEdge
        topLeftRadius: from > 0 ? 0 : Tokens.controlRadius
        bottomLeftRadius: topLeftRadius
        topRightRadius: to < bar.width ? 0 : Tokens.controlRadius
        bottomRightRadius: topRightRadius
        antialiasing: true
    }
    // Under the joint of two blue ones, which may fall between two pixels of the screen.
    Repeater {
        model: Math.max(0, bar.shown.length - 1)

        Rectangle {
            required property int index

            visible: bar.blue(bar.end(bar.shown[index] ?? null, "endPiece"))
                     && bar.blue(bar.end(bar.shown[index + 1] ?? null, "startPiece"))
            x: (bar.shown[index + 1]?.x ?? 0) - width / 2
            width: 1.5
            height: bar.height
            color: Tokens.accentFill
            antialiasing: true
        }
    }
    BarLine {
        id: line
        height: bar.height
        first: bar.shown[0] ?? null
        last: bar.shown[bar.shown.length - 1] ?? null
        roundStart: bar.outer === null || bar.outer.roundStart && bar.outer.first === bar
        roundEnd: bar.outer === null || bar.outer.roundEnd && bar.outer.last === bar
        folded: bar.fit.folded
        narrowed: bar.fit.narrowed
        narrow: bar.outer !== null && (bar.outer.narrow || bar.outer.narrowed.includes(bar))
        onPositioningComplete: {
            if (bar.onView(0).some((item, index) => item !== bar.shown[index]))
                ++bar.turns
        }
    }
    // Between every two, but where a fill divides them by itself: the main one's, and that of what
    // is under the pointer or has the keyboard.
    Repeater {
        model: Math.max(0, bar.shown.length - 1)

        Rectangle {
            required property int index
            readonly property int before: bar.tone(bar.end(bar.shown[index] ?? null, "endPiece"))
            readonly property int after: bar.tone(bar.end(bar.shown[index + 1] ?? null, "startPiece"))

            visible: before === after && before !== Face.Lit && (before === Face.Main || bar.divided && bar.outer === null)
            x: bar.shown[index + 1]?.x ?? 0
            y: (bar.height - height) / 2
            width: line.joint
            height: Tokens.contrast ? bar.height : 24
            color: before === Face.Main ? Qt.alpha(Tokens.accentInk, Tokens.contrast ? 1 : 0.32)
                   : Tokens.contrast ? Tokens.outlineOf(bar.enabled) : Tokens.division
        }
    }
}
