import QtQuick
import QtQuick.Effects

// What floats over the page: a menu, a list's options, a dialog, a tooltip.
Item {
    id: surface

    property real radius: Tokens.overlayRadius
    property real blur: 28
    property real drop: 10
    property real strength: Tokens.dark ? 0.55 : 0.22

    RectangularShadow {
        anchors.fill: parent
        visible: !Tokens.contrast
        color: Tokens.shadow
        opacity: surface.strength
        radius: surface.radius
        blur: surface.blur
        offset: Qt.vector2d(0, surface.drop)
    }
    Rectangle {
        anchors.fill: parent
        radius: surface.radius
        color: Tokens.overlay
        border.width: 1
        border.color: Tokens.overlayEdge
    }
}
