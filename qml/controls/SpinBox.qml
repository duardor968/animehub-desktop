import QtQuick
import QtQuick.Templates as T

// Less on the left, more on the right, the number between them.
T.SpinBox {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    leftPadding: 44
    rightPadding: 44
    bottomPadding: Math.ceil(letters.height) % 2 // as in ComboBox
    FontMetrics { id: letters; font: control.font }
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold
    font.features: ({ "tnum": 1 })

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

    component Step: Face {
        id: step
        property string glyph
        property bool usable

        implicitWidth: 44
        implicitHeight: 44
        barLine: null
        quiet: true
        ringed: false

        Icon {
            anchors.centerIn: parent
            size: 12
            source: "image://glyph/" + step.glyph
            color: step.usable ? Tokens.ink : Tokens.inkAt(0.34)
        }
    }

    down.indicator: Step {
        height: control.height
        x: control.mirrored ? control.width - width : 0
        target: control
        glyph: "e921"
        usable: control.enabled && (control.value > control.from || control.wrap)
        over: usable && control.down.hovered
        down: usable && control.down.pressed
        roundStart: whole.roundStart
        roundEnd: false
    }
    up.indicator: Step {
        height: control.height
        x: control.mirrored ? 0 : control.width - width
        target: control
        glyph: "e710"
        usable: control.enabled && (control.value < control.to || control.wrap)
        over: usable && control.up.hovered
        down: usable && control.up.pressed
        roundStart: false
        roundEnd: whole.roundEnd
    }

    background: Face {
        id: whole
        implicitWidth: 150
        implicitHeight: Tokens.controlHeight
        target: control
        on: control.activeFocus
        ringed: false
        tone: control.up.hovered || control.down.hovered ? Face.Lit : Face.Rest
    }
}
