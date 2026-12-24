import QtQuick
import AnimeHub.Controls

// The corner of a picture that chooses it. It is the picture's own: the picture is told of it by its
// `corner` and draws itself with it turned down, in one sheet. It lies flat until the pointer comes
// near it, and turns down as much as it is near; chosen, it stays down and shows its blue back with
// the check. It goes inside the picture, at its top right, as large as what a hand needs to press.
Item {
    id: root

    property bool checked: false
    // Some of what the picture stands for is chosen, not all.
    property bool partly: false
    // The card is under the pointer, has the keyboard's focus, or others are chosen.
    property bool pointed: false
    property bool focused: false
    property bool selecting: false
    // The sides of the corner once chosen, and how far from what is pressed it feels the pointer.
    property real size: 46
    property real reach: 48

    readonly property bool hovered: area.containsMouse
    // 0..1, all of it where a press chooses.
    readonly property real near: {
        if (!pointed || !sense.hovered)
            return 0
        const at = sense.point.position
        const x = Math.max(reach - at.x, 0, at.x - reach - width)
        const y = Math.max(reach - at.y, 0, at.y - reach - height)
        const left = Math.max(0, 1 - Math.hypot(x, y) / reach)
        return left * left * (3 - 2 * left)
    }

    // What the picture draws of it.
    property real fold: size * (checked ? 1 + 0.05 * near
                                        : Math.max(0.80 * near, focused ? 0.72 : 0, selecting || partly ? 0.36 : 0))
                        + (area.pressed ? 0.06 * size : 0)
    readonly property real bend: 0.25 + 0.04 * fold
    readonly property real mark: Math.max(0, Math.min(1, (fold / size - 0.5) / 0.18))
    property color back: checked || partly
                         ? (area.pressed ? Tokens.accentFillPressed : hovered ? Tokens.accentFillHover : Tokens.accentFill)
                         : Tokens.contrast ? Tokens.contrastBase : area.pressed ? "#d5d8e0" : "#eceef2"
    readonly property color ink: checked ? Tokens.accentInk : Tokens.contrast ? Tokens.contrastInk : "#30343d"
    readonly property color rim: Tokens.contrast ? Tokens.contrastInk : Qt.rgba(0, 0, 0, 0.10)

    // Shift was held: the click extends the selection over a span.
    signal chosen(bool extend)

    // It ends slowly and never begins so: it goes with the pointer, however it moves.
    Behavior on fold { NumberAnimation { duration: root.pointed ? Tokens.fast : Tokens.fast * 1.5; easing.type: Easing.OutCubic } }
    Behavior on back { ColorAnimation { duration: Tokens.fast } }

    width: Math.max(44, size)
    height: width
    // Around the corner that is turned down, beyond the picture when that is small.
    x: (parent?.width ?? 0) - (size + width) / 2
    y: (size - height) / 2
    Accessible.role: Accessible.CheckBox
    Accessible.checkable: true
    Accessible.checked: checked
    Accessible.onPressAction: chosen(false)
    Accessible.onToggleAction: chosen(false)

    Item {
        anchors.fill: parent
        anchors.margins: -root.reach

        HoverHandler { id: sense }

        // Inside: what is hovered is so for what holds it, not for what is beside it.
        MouseArea {
            id: area
            anchors.fill: parent
            anchors.margins: root.reach
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: mouse => root.chosen(mouse.modifiers & Qt.ShiftModifier)
        }
    }
}
