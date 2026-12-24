import QtQuick
import QtQuick.Templates as T

// Text on whatever is behind, with a short accent line under the current one.
T.TabButton {
    id: control

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: Math.max(implicitBackgroundHeight, implicitContentHeight + topPadding + bottomPadding)
    width: implicitWidth
    horizontalPadding: 12
    spacing: 8
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold
    icon.width: 16
    icon.height: 16

    Accessible.onPressAction: click()
    Keys.onReturnPressed: event => {
        if (!event.isAutoRepeat)
            click()
    }
    Keys.onEnterPressed: event => {
        if (!event.isAutoRepeat)
            click()
    }

    contentItem: ButtonLabel {
        target: control
        color: !control.enabled ? Tokens.inkAt(0.30)
               : control.down ? Tokens.inkAt(0.60)
               : control.checked || control.hovered ? Tokens.ink : Tokens.inkAt(0.74)
    }

    background: Item {
        implicitHeight: 40

        Rectangle {
            visible: control.checked
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 2
            width: 20
            height: 3
            radius: 1.5
            color: Tokens.accent
        }
        // Inside: the bar lies against the window's edge.
        FocusRing { target: control; radiusInside: 8; inset: true }
    }
}
