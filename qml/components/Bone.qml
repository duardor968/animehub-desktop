import QtQuick
import AnimeHub.Controls

// A piece of what is on its way, in its place; it breathes while it waits.
Rectangle {
    id: root

    property real pulse: 1

    radius: 6
    color: Tokens.placeholder
    border.width: Tokens.outline
    border.color: Tokens.contrastFaint
    opacity: 0.55 + 0.45 * pulse

    SequentialAnimation on pulse {
        running: root.visible && !Tokens.reducedMotion
        loops: Animation.Infinite
        NumberAnimation { to: 0; duration: 800; easing.type: Easing.InOutSine }
        NumberAnimation { to: 1; duration: 800; easing.type: Easing.InOutSine }
    }
}
