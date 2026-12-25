import QtQuick
import QtQuick.Templates as T

T.TextField {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    implicitWidth: implicitBackgroundWidth + leftInset + rightInset
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             contentHeight + topPadding + bottomPadding)
    leftPadding: 14
    rightPadding: 14
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    color: enabled ? Tokens.ink : Tokens.inkAt(0.34)
    placeholderTextColor: !enabled ? Tokens.inkAt(0.30) : hovered ? Tokens.secondary : Tokens.muted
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

    // Its line says that it has the keyboard, whatever brought it.
    background: Face {
        implicitWidth: 200
        implicitHeight: Tokens.controlHeight
        target: control
        over: control.hovered && !control.activeFocus
        on: control.activeFocus
        ringed: false
    }
}
