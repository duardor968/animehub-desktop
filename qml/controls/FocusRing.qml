import QtQuick
import QtQuick.Templates as T

// The keyboard's focus: 2 px, 2 px away from the control, or just inside it for what sits in a
// clipped list. A click never shows it.
Rectangle {
    required property Item target
    property bool wanted: true
    property real radiusInside: 0
    property bool inset: false

    anchors.fill: parent
    anchors.margins: inset ? 1 : -4
    visible: wanted && (((target as T.Control)?.visualFocus ?? false) || (target.activeFocus && Tokens.keyboardInUse))
    radius: Math.max(0, radiusInside + (inset ? -1 : 4))
    color: "transparent"
    border.width: 2
    border.color: Tokens.focusRing
}
