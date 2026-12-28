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

    // What it tells of is under a modal dialog. It may have been open, or about to, or open now
    // because its text has changed down there, with the pointer or the keyboard where they were.
    readonly property bool under: visible && isUnder(parent)
    onUnderChanged: if (under) Qt.callLater(leave)
    function leave() {
        if (under)
            close()
    }
    function isUnder(item) {
        const layers = T.Overlay.overlay?.children ?? []
        while (item && item.parent !== T.Overlay.overlay)
            item = item.parent
        for (let i = layers.length - 1; i >= 0 && layers[i] !== item; --i) {
            if (layers[i] instanceof Veil && layers[i].z >= (item?.z ?? 0))
                return true
        }
        return false
    }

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
