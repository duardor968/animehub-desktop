import QtQuick
import AnimeHub.Controls

// The corner of a picture that chooses it. It is the picture's own: the picture is told of it by its
// `corner` and draws itself with it turned down, in one sheet. It lies flat until the pointer comes
// near it, and turns down as much as it is near; chosen, it stays down and shows its blue back with
// the check, or a dash when only some of it is. It goes inside the picture, at its top right: it is only where a press chooses, never
// past the picture, and how near the pointer is comes from the card's own hover, so that what is
// around the card keeps its pointer.
Item {
    id: root

    property bool checked: false
    // Some of what the picture stands for is chosen, not all.
    property bool partly: false
    // Of the whole card, where the pointer is felt.
    required property HoverHandler hand
    // The card is under the pointer, has the keyboard's focus, or others are chosen.
    property bool pointed: hand.hovered
    property bool focused: false
    property bool selecting: false
    // Its picture is becoming another's, out of view: it is then as it has to be, with no motion.
    property bool away: false
    // The sides of the corner once chosen, and how far from what is pressed it feels the pointer.
    property real size: 46
    property real reach: 48

    readonly property bool hovered: area.containsMouse
    // 0..1, all of it where a press chooses.
    readonly property real near: {
        if (!pointed)
            return 0
        // By where its picture is now: it may move under a pointer that is still.
        const at = parent.parent.mapFromItem(null, hand.point.scenePosition)
        at.x -= parent.x + root.x
        at.y -= parent.y + root.y
        const x = Math.max(-at.x, 0, at.x - width)
        const y = Math.max(-at.y, 0, at.y - height)
        const left = Math.max(0, 1 - Math.hypot(x, y) / reach)
        return left * left * (3 - 2 * left)
    }

    // What the picture draws of it.
    property real fold: size * (checked ? 1 + 0.05 * near
                                        : Math.max(0.80 * near, partly ? 0.80 : focused ? 0.72 : 0, selecting ? 0.36 : 0))
                        + (area.pressed ? 0.06 * size : 0)
    readonly property real bend: 0.25 + 0.04 * fold
    readonly property real mark: Math.max(0, Math.min(1, (fold / size - 0.5) / 0.18))
    readonly property real dash: partly && !checked ? 1 : 0
    property color back: checked || partly
                         ? (area.pressed ? Tokens.accentFillPressed : hovered ? Tokens.accentFillHover : Tokens.accentFill)
                         : Tokens.contrast ? Tokens.contrastBase : area.pressed ? "#d5d8e0" : "#eceef2"
    readonly property color ink: checked || partly ? Tokens.accentInk : Tokens.contrast ? Tokens.contrastInk : "#30343d"
    readonly property color rim: Tokens.contrast ? Tokens.contrastInk : Qt.rgba(0, 0, 0, 0.10)

    // Shift was held: the click extends the selection over a span.
    signal chosen(bool extend)

    // It ends slowly and never begins so: it goes with the pointer, however it moves.
    Behavior on fold { enabled: !root.away; NumberAnimation { duration: root.pointed ? Tokens.fast : Tokens.fast * 1.5; easing.type: Easing.OutCubic } }
    Behavior on back { enabled: !root.away; ColorAnimation { duration: Tokens.fast } }

    // The corner that is turned down and, when that is little for a hand, some more of the picture.
    anchors.right: parent?.right
    width: Math.min((size + Math.max(44, size)) / 2, parent?.width ?? 0)
    height: Math.min((size + Math.max(44, size)) / 2, parent?.height ?? 0)
    Accessible.role: Accessible.CheckBox
    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.checkStateMixed: partly && !checked
    Accessible.onPressAction: chosen(false)
    Accessible.onToggleAction: chosen(false)

    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: mouse => root.chosen(mouse.modifiers & Qt.ShiftModifier)
    }
}
