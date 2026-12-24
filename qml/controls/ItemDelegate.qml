import QtQuick
import QtQuick.Templates as T

// A list's row. `highlighted` is the current one: a fill and an accent mark at its start. A list
// where the arrows only point says which is chosen apart, with `ticked`.
T.ItemDelegate {
    id: control

    property bool ticked: highlighted

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    horizontalPadding: 12
    spacing: 10
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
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
        centered: false
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.30)
    }

    background: Rectangle {
        implicitHeight: 40
        radius: Tokens.fieldRadius
        color: Tokens.layer(control.highlighted ? (control.hovered ? 0.12 : 0.09)
                            : control.down ? 0.035 : control.hovered ? 0.06 : 0)
        border.width: control.highlighted ? Tokens.outline : 0
        border.color: Tokens.outlineOf(control.enabled)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        Rectangle {
            visible: control.ticked
            x: control.mirrored ? parent.width - width : 0
            anchors.verticalCenter: parent.verticalCenter
            width: 3
            height: Math.min(18, parent.height - 16)
            radius: 1.5
            color: Tokens.accent
        }
        FocusRing { target: control; radiusInside: parent.radius; inset: true }
    }
}
