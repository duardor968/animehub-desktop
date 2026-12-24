pragma ComponentBehavior: Bound

import QtQuick

// What goes together, as one bar: a page lists its pieces and the bar joins them. Any control of this
// module is a piece, and so is another Bar (a SplitButton, a SegmentedControl); a Label is one with
// its own padding and `height: parent.height`. Between the pieces of a Bar in another there is no line:
// a name and its SpinBox go so. A piece that is not visible leaves its place.
//
//     Bar {
//         available: page.width              // the widest it may be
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
// A piece says with `wanted`, and not with `visible`, when it applies: with `visible` its room would
// still be counted.
Item {
    id: bar

    default property alias pieces: line.data
    property real available: Infinity
    property list<Item> yields
    property alias overflow: line.overflow
    // What all of them take, whole. Apart from `fit`, so that a page may measure `available` by it.
    readonly property real fullWidth: {
        let whole = 0
        for (const item of line.children) {
            if (told(item, "wanted") ?? item.visible)
                whole += told(item, "fullWidth") ?? item.width
        }
        return whole
    }
    // What is still missing once all of them have made room: the main one's `width` gives it up, its
    // text is cut and its tooltip has it whole.
    readonly property real lacking: fit.lacking

    // In another bar it is one piece more, that may yield there as a Button does: the body and the
    // divisions are that one's.
    readonly property BarLine outer: parent as BarLine
    property bool wanted: true
    property bool keepsIcon: false
    readonly property bool given: outer !== null && outer.given.includes(bar)
    readonly property bool folded: wanted && given && !keepsIcon
    readonly property int startTone: tone(line.first, "startTone")
    readonly property int endTone: tone(line.last, "endTone")

    readonly property var shown: {
        const shown = []
        for (const item of line.children) {
            if (item.visible && item.width > 0)
                shown.push(item)
        }
        return shown
    }
    readonly property var fit: {
        // The page's part first: while a page is being made, asking for it may still set the pieces.
        const limit = available
        const order = yields
        let room = fullWidth
        const given = []
        let opened = overflow === null || told(overflow, "wanted")
        while (room > limit && given.length < order.length) {
            const item = order[given.length]
            given.push(item)
            if (!told(item, "wanted"))
                continue
            const stays = told(item, "keepsIcon")
            room -= told(item, "fullWidth") - (stays ? told(item, "iconWidth") : 0)
            if (!stays && !opened) {
                room += told(overflow, "fullWidth")
                opened = true
            }
        }
        return { given: given, lacking: Math.max(0, room - limit) }
    }

    // What a piece says of itself, if it is one that says it.
    function told(item: var, what: string): var { return item?.[what] }
    function tone(item: Item, side: string): int {
        return told(item, side) ?? told(told(item, "background"), "tone") ?? Face.Rest
    }

    visible: wanted && !folded
    implicitWidth: shown.reduce((sum, item) => sum + item.width, 0)
    implicitHeight: Tokens.controlHeight

    // Under the blue one there is none: nothing of it shows around its corners.
    Rectangle {
        readonly property real from: bar.startTone === Face.Main && bar.shown[0].enabled ? bar.shown[0].width - 2 : 0
        readonly property real to: bar.endTone === Face.Main && line.last.enabled ? line.last.x + 2 : bar.width

        visible: bar.outer === null && bar.shown.length > 0 && width > 0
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
    BarLine {
        id: line
        height: bar.height
        first: bar.shown[0] ?? null
        last: bar.shown[bar.shown.length - 1] ?? null
        roundStart: bar.outer === null || bar.outer.roundStart && bar.outer.first === bar
        roundEnd: bar.outer === null || bar.outer.roundEnd && bar.outer.last === bar
        given: bar.fit.given
    }
    // Between two that are alike: a fill or a line under one of them divides them by itself.
    Repeater {
        model: Math.max(0, bar.shown.length - 1)

        Rectangle {
            required property int index
            readonly property int before: bar.tone(bar.shown[index] ?? null, "endTone")
            readonly property int after: bar.tone(bar.shown[index + 1] ?? null, "startTone")

            visible: before === after && before !== Face.Lit && (bar.outer === null || before === Face.Main)
            x: bar.shown[index + 1]?.x ?? 0
            y: (parent.height - height) / 2
            // As many of the screen's own pixels at every joint, wherever it is.
            width: Math.max(1, Math.floor(Screen.devicePixelRatio)) / Screen.devicePixelRatio
            height: Tokens.contrast ? parent.height : 24
            color: before === Face.Main ? Qt.alpha(Tokens.accentInk, Tokens.contrast ? 1 : 0.32) : Tokens.division
        }
    }
}
