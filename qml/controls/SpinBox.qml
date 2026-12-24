import QtQuick
import QtQuick.Templates as T

// Less on the left, more on the right, the number between them.
T.SpinBox {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    leftPadding: 36
    rightPadding: 36
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    validator: IntValidator {
        locale: control.locale.name
        bottom: Math.min(control.from, control.to)
        top: Math.max(control.from, control.to)
    }

    contentItem: TextInput {
        id: figure
        text: control.displayText
        font: control.font
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.34)
        selectionColor: Tokens.accentFill
        selectedTextColor: Tokens.accentInk
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        readOnly: !control.editable
        validator: control.validator
        inputMethodHints: control.inputMethodHints
        clip: width < implicitWidth
        T.ContextMenu.menu: EditMenu { editor: figure }
    }

    component Step: Rectangle {
        property string glyph
        property bool hovered
        property bool usable

        implicitWidth: 36
        implicitHeight: 36
        radius: Tokens.fieldRadius
        color: Tokens.layer(usable && hovered ? 0.08 : 0)

        Icon {
            anchors.centerIn: parent
            size: 12
            source: "image://glyph/" + parent.glyph
            color: parent.usable ? Tokens.secondary : Tokens.edge(0.25)
        }
    }

    down.indicator: Step {
        height: control.height
        x: control.mirrored ? control.width - width : 0
        glyph: "e921"
        hovered: control.down.hovered
        usable: control.enabled && (control.value > control.from || control.wrap)
    }
    up.indicator: Step {
        height: control.height
        x: control.mirrored ? 0 : control.width - width
        glyph: "e710"
        hovered: control.up.hovered
        usable: control.enabled && (control.value < control.to || control.wrap)
    }

    background: Rectangle {
        implicitWidth: 150
        implicitHeight: Tokens.controlHeight
        radius: Tokens.fieldRadius
        color: Tokens.layer(control.enabled ? 0.07 : 0.04)
        border.width: 1
        border.color: control.activeFocus ? (Tokens.contrast ? Tokens.accent : Qt.alpha(Tokens.accent, 0.85))
                      : Tokens.contrast ? Tokens.outlineOf(control.enabled) : "transparent"
    }
}
