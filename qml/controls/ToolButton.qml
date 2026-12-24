import QtQuick
import QtQuick.Templates as T

// An icon button: round, quiet until the pointer is on it. Its text names it for screen readers.
T.ToolButton {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    horizontalPadding: display === T.AbstractButton.IconOnly ? 9 : 14
    spacing: 8
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold
    icon.width: 18
    icon.height: 18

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
        color: !control.enabled ? Tokens.inkAt(0.28)
               : control.checked ? Tokens.accentInk
               : control.hovered || control.down ? Tokens.ink : Tokens.secondary
    }

    background: Rectangle {
        implicitWidth: Tokens.controlHeight
        implicitHeight: Tokens.controlHeight
        radius: height / 2
        color: control.checked && control.enabled ? (control.hovered ? Tokens.accentFillHover : Tokens.accentFill)
               : Tokens.layer(!control.enabled ? 0 : control.down ? 0.06 : control.hovered ? 0.12 : 0)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        FocusRing { target: control; radiusInside: parent.radius }
    }
}
