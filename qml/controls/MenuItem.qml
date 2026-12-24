import QtQuick
import QtQuick.Templates as T

// Its icon or its check mark in one column, and every text of the menu in the next.
T.MenuItem {
    id: control

    readonly property bool marked: checkable || icon.source.toString() !== ""

    implicitWidth: Math.max(implicitBackgroundWidth, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight, implicitContentHeight + topPadding + bottomPadding)
    horizontalPadding: 12
    spacing: 10
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    implicitTextPadding: marked ? 16 + spacing : 0

    Accessible.onPressAction: click()

    indicator: Icon {
        x: control.mirrored ? control.width - width - control.rightPadding : control.leftPadding
        y: (control.height - height) / 2
        size: 16
        visible: control.checkable ? control.checked : control.marked
        source: control.checkable ? "image://glyph/e73e" : control.icon.source
        color: control.enabled ? Tokens.secondary : Tokens.inkAt(0.30)
    }
    arrow: Icon {
        x: control.mirrored ? control.leftPadding : control.width - width - control.rightPadding
        y: (control.height - height) / 2
        size: 12
        visible: control.subMenu !== null
        source: control.mirrored ? "image://glyph/e76b" : "image://glyph/e76c"
        color: control.enabled ? Tokens.secondary : Tokens.inkAt(0.30)
    }

    contentItem: Text {
        leftPadding: control.mirrored ? (control.subMenu ? 22 : 0) : control.textPadding
        rightPadding: control.mirrored ? control.textPadding : (control.subMenu ? 22 : 0)
        text: control.text
        textFormat: Text.PlainText
        font: control.font
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.30)
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Rectangle {
        implicitWidth: 220
        implicitHeight: Tokens.controlHeight
        radius: 6
        color: Tokens.layer(!control.enabled ? 0 : control.down ? 0.05
                            : control.highlighted || control.hovered ? 0.08 : 0)
        border.width: control.highlighted ? Tokens.outline : 0
        border.color: Tokens.outlineOf(control.enabled)
    }
}
