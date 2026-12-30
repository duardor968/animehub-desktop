pragma ComponentBehavior: Bound

import QtQuick

// The shape of a control of the family «Barra»: alone, a body with round corners; in a Bar, its part
// of the bar's, filled up to the joints. What is on has a line along the foot.
Rectangle {
    id: face

    // What a joint is told of each side: whether its fill divides it by itself.
    enum Tone { Rest, Lit, Main }

    required property Item target
    property BarLine barLine: target.parent as BarLine
    property bool roundStart: barLine === null || barLine.roundStart && barLine.first === target
    property bool roundEnd: barLine === null || barLine.roundEnd && barLine.last === target
    // The view's main action.
    property bool main: false
    property bool on: false
    property bool over: false
    property bool down: false
    // Alone, without a body until the pointer is on it.
    property bool quiet: false
    // What is written in says it has the keyboard with its line.
    property bool ringed: true
    // Under high contrast only a full fill does without a line beside it.
    property int tone: main && (enabled || !Tokens.contrast) ? Face.Main : over || down || ring.visible ? Face.Lit
                       : Face.Rest

    // Under high contrast, the main one answers the pointer with its fill and its text swapped.
    readonly property bool swapped: Tokens.contrast && main && enabled && (over || down)
    readonly property color ink: swapped ? Tokens.accentFill : Tokens.accentInk
    readonly property bool bodied: barLine === null && !quiet
    readonly property color fill: main ? (enabled ? (swapped ? Tokens.accentInk : down ? Tokens.accentFillPressed : over ? Tokens.accentFillHover : Tokens.accentFill)
                                                  : Tokens.contrast ? "transparent" : Qt.alpha(Tokens.accent, 0.28))
                                       : Tokens.layer(!enabled ? 0 : down ? 0.05 : over ? 0.13 : 0)

    // Without any, the body's own colour, unseen: from black or white it would come in through grey.
    color: bodied && !(main && enabled) ? Qt.tint(Tokens.body, fill) : fill.a === 0 ? Qt.alpha(Tokens.body, 0) : fill
    border.width: swapped ? 2 : bodied && !(main && enabled) ? 1 : 0
    border.color: swapped ? Tokens.accentFill : Tokens.contrast ? Tokens.outlineOf(enabled) : Tokens.bodyEdge
    topLeftRadius: roundStart ? Tokens.controlRadius : 0
    bottomLeftRadius: topLeftRadius
    topRightRadius: roundEnd ? Tokens.controlRadius : 0
    bottomRightRadius: topRightRadius
    // All of them, for their edges to be one line where the bar begins between two pixels of the screen.
    antialiasing: true
    Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

    // The shape again, of which only the foot is seen: the line ends as the corners do, and begins
    // after the joint, for that of a neighbour that is on too to be another.
    Loader {
        active: face.on
        anchors.bottom: parent.bottom
        x: face.barLine === null || face.roundStart ? 0 : face.barLine.joint
        width: parent.width - x
        sourceComponent: Item {
            // As many of the screen's own pixels everywhere.
            height: Math.round(3 * Screen.devicePixelRatio) / Screen.devicePixelRatio
            clip: true

            Rectangle {
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: face.width
                height: face.height
                topLeftRadius: face.topLeftRadius
                topRightRadius: face.topRightRadius
                bottomLeftRadius: face.bottomLeftRadius
                bottomRightRadius: face.bottomRightRadius
                antialiasing: true
                color: face.enabled ? Tokens.accent : Tokens.contrast ? Tokens.contrastFaint : Qt.alpha(Tokens.accent, 0.4)
            }
        }
    }
    // Inside it: no neighbour covers it.
    FocusRing {
        id: ring
        target: face.target
        wanted: face.ringed
        anchors.margins: 2
        border.color: face.main && face.enabled ? face.ink : Tokens.focusRing
        topLeftRadius: face.roundStart ? Tokens.controlRadius - 2 : 4
        bottomLeftRadius: topLeftRadius
        topRightRadius: face.roundEnd ? Tokens.controlRadius - 2 : 4
        bottomRightRadius: topRightRadius
    }
}
