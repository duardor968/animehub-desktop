import QtQuick
import QtQuick.Templates as T

T.ToolTip {
    id: control

    x: parent ? (parent.width - implicitWidth) / 2 : 0
    y: -implicitHeight - 6
    // Long texts wrap before they cross the window.
    implicitWidth: Math.min(360, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: implicitContentHeight + topPadding + bottomPadding
    margins: 8
    horizontalPadding: 10
    verticalPadding: 6
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    closePolicy: T.Popup.CloseOnEscape | T.Popup.CloseOnPressOutsideParent
                 | T.Popup.CloseOnReleaseOutsideParent

    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.fast } }
    exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Tokens.fast } }

    contentItem: Text {
        text: control.text
        textFormat: Text.PlainText
        font: control.font
        color: Tokens.ink
        wrapMode: Text.Wrap
    }
    background: Surface {
        radius: 6
        blur: 14
        drop: 4
        strength: Tokens.dark ? 0.45 : 0.18
    }
}
