import QtQuick
import QtQuick.Templates as T

// The search box: a magnifier, and a cross while there is something to clear.
T.SearchField {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    readonly property bool editing: activeFocus || contentItem.activeFocus

    implicitWidth: implicitBackgroundWidth + leftInset + rightInset
    implicitHeight: implicitBackgroundHeight + topInset + bottomInset
    leftPadding: mirrored ? 40 : 42
    rightPadding: mirrored ? 42 : 40
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    Accessible.name: placeholderText

    searchIndicator.indicator: Icon {
        x: control.mirrored ? control.width - width - 16 : 16
        y: (control.height - height) / 2
        size: 16
        source: "image://glyph/e721"
        color: control.enabled ? Tokens.secondary : Tokens.inkAt(0.30)
    }

    clearIndicator.indicator: Rectangle {
        implicitWidth: 32
        implicitHeight: 32
        x: control.mirrored ? 6 : control.width - width - 6
        y: (control.height - height) / 2
        visible: control.text !== ""
        radius: 6
        color: Tokens.layer(control.clearIndicator.pressed ? 0.05 : control.clearIndicator.hovered ? 0.13 : 0)
        Accessible.role: Accessible.Button
        Accessible.name: "Limpiar búsqueda"
        Accessible.onPressAction: field.clear()
        T.ToolTip.visible: control.clearIndicator.hovered && visible
        T.ToolTip.delay: Tokens.tooltipDelay
        T.ToolTip.timeout: Tokens.tooltipTimeout
        T.ToolTip.text: "Limpiar búsqueda"

        Icon {
            anchors.centerIn: parent
            size: 12
            source: "image://glyph/e711"
            color: control.clearIndicator.hovered ? Tokens.ink : Tokens.secondary
        }
    }

    contentItem: T.TextField {
        id: field
        // Whoever gives the control the keyboard gives it to the text, whatever the reason.
        focus: true
        text: control.text
        font: control.font
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.34)
        placeholderText: control.placeholderText
        selectByMouse: control.selectTextByMouse
        selectionColor: Tokens.accentFill
        selectedTextColor: Tokens.accentInk
        verticalAlignment: TextInput.AlignVCenter
        Accessible.name: control.placeholderText
        T.ContextMenu.menu: EditMenu { editor: field }

        Text {
            anchors.fill: parent
            visible: field.length === 0 && field.preeditText === ""
            text: control.placeholderText
            textFormat: Text.PlainText
            font: control.font
            color: !control.enabled ? Tokens.inkAt(0.30) : control.hovered ? Tokens.secondary : Tokens.muted
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            Accessible.ignored: true
        }
    }

    background: Face {
        implicitWidth: 200
        implicitHeight: Tokens.controlHeight
        target: control
        over: control.hovered && !control.editing
        on: control.editing
        ringed: false
    }
}
