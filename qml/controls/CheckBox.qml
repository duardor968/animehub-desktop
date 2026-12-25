import QtQuick
import QtQuick.Templates as T

T.CheckBox {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding,
                             implicitIndicatorHeight + topPadding + bottomPadding)
    leftPadding: text !== "" ? 6 : 0
    rightPadding: text !== "" ? 8 : 0
    spacing: 10
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    Accessible.onPressAction: click()

    indicator: Rectangle {
        implicitWidth: 20
        implicitHeight: 20
        x: control.mirrored ? control.width - width - control.rightPadding : control.leftPadding
        y: (control.height - height) / 2
        radius: 6
        scale: control.down ? 0.9 : 1
        color: control.checked
               ? (!control.enabled ? Qt.alpha(Tokens.accent, 0.30)
                  : control.hovered ? Tokens.accentFillHover : Tokens.accentFill)
               : Tokens.layer(!control.enabled ? 0 : control.down ? 0.12 : control.hovered ? 0.06 : 0)
        border.width: control.checked ? Tokens.outline : 2
        border.color: Tokens.edge(!control.enabled ? 0.18 : control.hovered && !control.down ? 0.70 : 0.42)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }
        Behavior on scale { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        Icon {
            anchors.centerIn: parent
            visible: control.checked
            size: 12
            source: "image://glyph/e73e"
            color: control.enabled ? Tokens.accentInk : Tokens.edge(0.5)
        }
    }

    contentItem: Text {
        leftPadding: control.indicator && !control.mirrored ? control.indicator.width + control.spacing : 0
        rightPadding: control.indicator && control.mirrored ? control.indicator.width + control.spacing : 0
        text: control.text
        textFormat: Text.PlainText
        font: control.font
        color: !control.enabled ? Tokens.inkAt(0.34) : control.down ? Tokens.inkAt(0.72) : Tokens.ink
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Item {
        implicitHeight: 32
        FocusRing { target: control; radiusInside: 6 }
    }
}
