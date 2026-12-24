import QtQuick
import QtQuick.Templates as T

// Centred over a dimmed window, its title over the text it heads, its buttons at the end.
T.Dialog {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth, implicitContentWidth + leftPadding + rightPadding,
                            implicitHeaderWidth, implicitFooterWidth)
    implicitHeight: Math.max(implicitBackgroundHeight,
                             implicitContentHeight + topPadding + bottomPadding
                             + implicitHeaderHeight + implicitFooterHeight)
    parent: T.Overlay.overlay
    anchors.centerIn: parent
    modal: true
    focus: true
    margins: 16
    padding: 24
    topPadding: header ? 0 : 24
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.fast } }
    exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Tokens.fast } }

    header: Text {
        visible: control.title !== ""
        text: control.title
        textFormat: Text.PlainText
        topPadding: 22
        leftPadding: 24
        rightPadding: 24
        bottomPadding: 10
        wrapMode: Text.Wrap
        color: Tokens.ink
        font.family: Tokens.display
        font.pixelSize: Tokens.sectionSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.Heading
        Accessible.name: text
    }
    footer: DialogButtonBox { visible: count > 0 }

    background: Surface {
        radius: 16
        blur: 56
        drop: 18
        strength: Tokens.dark ? 0.65 : 0.30
    }

    T.Overlay.modal: Rectangle {
        color: Tokens.veil
        Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
    }
}
