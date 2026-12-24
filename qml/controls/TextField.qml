import QtQuick
import QtQuick.Templates as T

T.TextField {
    id: control

    implicitWidth: implicitBackgroundWidth + leftInset + rightInset
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             contentHeight + topPadding + bottomPadding)
    leftPadding: 12
    rightPadding: 12
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    color: enabled ? Tokens.ink : Tokens.inkAt(0.34)
    placeholderTextColor: enabled ? Tokens.muted : Tokens.inkAt(0.30)
    selectionColor: Tokens.accentFill
    selectedTextColor: Tokens.accentInk
    verticalAlignment: TextInput.AlignVCenter

    T.ContextMenu.menu: EditMenu { editor: control }

    Text {
        x: control.leftPadding
        width: control.width - control.leftPadding - control.rightPadding
        height: control.height
        visible: control.length === 0 && control.preeditText === ""
        text: control.placeholderText
        textFormat: Text.PlainText
        font: control.font
        color: control.placeholderTextColor
        horizontalAlignment: control.horizontalAlignment
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    // The keyboard shows on its own edge, whatever brought it.
    background: Rectangle {
        implicitWidth: 200
        implicitHeight: Tokens.controlHeight
        radius: Tokens.fieldRadius
        color: Tokens.layer(!control.enabled ? 0.04 : control.hovered ? 0.10 : 0.07)
        border.width: Tokens.contrast && control.activeFocus ? 2 : 1
        border.color: control.activeFocus ? (Tokens.contrast ? Tokens.accent : Qt.alpha(Tokens.accent, 0.85))
                      : Tokens.contrast ? Tokens.outlineOf(control.enabled) : Tokens.edge(0.10)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }
    }
}
