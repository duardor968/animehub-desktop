import QtQuick
import QtQuick.Templates as T

// One choice of a few that are all on view, side by side in a SegmentedControl. The page says
// which is `selected`: a click only asks for it.
T.AbstractButton {
    id: control

    property bool selected: false
    readonly property bool truncated: caption.truncated

    implicitWidth: Math.max(implicitBackgroundWidth, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight, implicitContentHeight + topPadding + bottomPadding)
    horizontalPadding: 13
    focusPolicy: Qt.StrongFocus
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold

    Accessible.role: Accessible.RadioButton
    Accessible.name: text
    Accessible.checkable: true
    Accessible.checked: selected
    Accessible.onPressAction: click()
    Keys.onReturnPressed: event => {
        if (!event.isAutoRepeat)
            click()
    }
    Keys.onEnterPressed: event => {
        if (!event.isAutoRepeat)
            click()
    }

    contentItem: Text {
        id: caption
        text: control.text
        textFormat: Text.PlainText
        font: control.font
        color: !control.enabled ? Tokens.inkAt(0.34)
               : control.selected ? (Tokens.contrast ? Tokens.contrastPickInk : Tokens.ink)
               : control.hovered ? Tokens.ink : Tokens.secondary
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Rectangle {
        implicitWidth: 48
        implicitHeight: 30
        radius: height / 2
        color: control.selected ? (Tokens.contrast ? (control.enabled ? Tokens.contrastPick : Tokens.contrastBase) : Tokens.dark ? Tokens.layer(0.16) : Tokens.overlay)
               : Tokens.layer(control.down ? 0.04 : control.hovered ? 0.06 : 0)
        border.width: control.selected && (Tokens.contrast || !Tokens.dark) ? 1 : 0
        border.color: Tokens.contrast ? Tokens.outlineOf(control.enabled) : Tokens.hairline
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        FocusRing { target: control; radiusInside: parent.radius; anchors.margins: -3 }
    }
}
