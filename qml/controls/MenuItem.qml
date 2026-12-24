import QtQuick
import QtQuick.Templates as T

// Its icon or its check mark in one column, and every text of the menu in the next. Its fill goes
// from side to side of the menu, and the first and the last follow its corners.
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

    background: LineFace {
        readonly property int count: control.menu?.count ?? 0

        implicitWidth: 220
        implicitHeight: 40
        lit: control.highlighted || control.hovered
        pressed: control.down
        first: count > 0 && control.menu.itemAt(0) === control
        last: count > 0 && control.menu.itemAt(count - 1) === control
    }
}
