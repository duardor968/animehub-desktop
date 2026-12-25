pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T

// Eight dots that fade round. Without motion they stay, dimmed evenly.
T.BusyIndicator {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding

    contentItem: Item {
        id: dots
        implicitWidth: 24
        implicitHeight: 24
        visible: control.running

        Repeater {
            model: 8
            Rectangle {
                required property int index
                readonly property real angle: index * Math.PI / 4
                readonly property real size: Math.max(2, dots.width * 0.16)

                x: dots.width / 2 + Math.sin(angle) * (dots.width - size) / 2 - size / 2
                y: dots.height / 2 - Math.cos(angle) * (dots.height - size) / 2 - size / 2
                width: size
                height: size
                radius: size / 2
                color: Tokens.accent
                opacity: Tokens.reducedMotion ? 0.7 : 0.15 + 0.85 * index / 7
            }
        }
        RotationAnimator on rotation {
            running: control.running && control.visible && !Tokens.reducedMotion
            from: 0
            to: 360
            duration: 1000
            loops: Animation.Infinite
        }
    }
}
