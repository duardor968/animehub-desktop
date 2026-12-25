import QtQuick
import QtQuick.Templates as T

// With a text it is a control of its own, box and text, alone or in a Bar; without one it is as wide
// as its track, flush with whatever it is aligned to.
T.Switch {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding,
                            implicitIndicatorWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding,
                             implicitIndicatorHeight + topPadding + bottomPadding)
    leftPadding: text !== "" ? 14 : 0
    rightPadding: text !== "" ? 16 : 0
    spacing: 10
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold

    Accessible.onPressAction: click()

    indicator: Rectangle {
        implicitWidth: 40
        implicitHeight: 22
        x: control.mirrored ? control.width - width - control.rightPadding : control.leftPadding
        y: (control.height - height) / 2
        radius: height / 2
        color: !control.checked ? "transparent"
               : !control.enabled ? Qt.alpha(Tokens.accent, 0.30)
               : control.hovered ? Tokens.accentFillHover : Tokens.accentFill
        border.width: control.checked ? Tokens.outline : 2
        border.color: Tokens.edge(!control.enabled ? 0.18 : control.hovered && !control.down ? 0.70 : 0.42)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        Rectangle {
            readonly property real start: 5
            readonly property real end: parent.width - width - (control.checked ? 4 : 5)

            x: start + control.visualPosition * (end - start)
            anchors.verticalCenter: parent.verticalCenter
            width: height + (control.down ? 4 : 0)
            height: control.checked ? 14 : 12
            radius: height / 2
            color: control.checked ? (control.enabled ? Tokens.accentInk : Tokens.edge(0.25))
                                   : Tokens.edge(!control.enabled ? 0.25 : control.hovered && !control.down ? 0.95 : 0.72)
            Behavior on x {
                enabled: !control.down
                NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic }
            }
            Behavior on width { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }
        }
    }

    contentItem: Text {
        visible: control.text !== ""
        leftPadding: control.text !== "" && !control.mirrored ? control.indicator.width + control.spacing : 0
        rightPadding: control.text !== "" && control.mirrored ? control.indicator.width + control.spacing : 0
        text: control.text
        textFormat: Text.PlainText
        font: control.font
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.34)
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Item {
        readonly property int tone: cell.tone

        implicitHeight: control.text !== "" ? Tokens.controlHeight : 0
        Face {
            id: cell
            anchors.fill: parent
            visible: control.text !== ""
            target: control
            over: control.hovered
            down: control.down
        }
        FocusRing { target: control; wanted: control.text === ""; radiusInside: 11 }
    }
}
