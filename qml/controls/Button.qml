import QtQuick
import QtQuick.Templates as T

// `highlighted` is the view's main action, `flat` a quiet one, that alone shows its shape under the
// pointer, and `checked` a toggle that is on. Side by side they go in a Bar, which joins them. Its
// tooltip is its `hint`, or its text where that is not on view or is cut. Enter works it as Space does.
T.Button {
    id: control

    // The icon after the text: a chevron.
    property bool trailingIcon: false
    property string hint
    // What it does cannot be undone: its text in red.
    property bool destructive: false

    // As a piece of a Bar, which says what they are; `narrowed`, down to its icon.
    property bool wanted: true
    property bool keepsIcon: false
    readonly property BarLine barLine: parent as BarLine
    readonly property bool folded: barLine !== null && barLine.folded.includes(control)
    readonly property bool narrowed: barLine !== null && iconWidth < fullWidth
                                     && (barLine.narrow || barLine.narrowed.includes(control))
    readonly property real fullWidth: display === T.AbstractButton.IconOnly ? Tokens.controlHeight
                                      : Math.max(Tokens.controlHeight, label.whole + 2 * margin)
    readonly property real iconWidth: label.iconShown ? Tokens.controlHeight : fullWidth

    readonly property bool primary: highlighted && !flat
    readonly property alias ink: label.color
    readonly property bool bare: display === T.AbstractButton.IconOnly || narrowed
    property real margin: primary ? 22 : flat ? 14 : 18

    visible: wanted ? !folded : barLine !== null && barLine.overflow === control && barLine.folded.length > 0
    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    horizontalPadding: bare ? 8 : margin
    spacing: 8
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold
    icon.width: 16
    icon.height: 16

    T.ToolTip.visible: (hint !== "" || bare || label.cut) && T.ToolTip.text !== ""
                       && (hovered && !worked || (activeFocus && Tokens.keyboardInUse)) && !down
    T.ToolTip.delay: Tokens.tooltipDelay
    T.ToolTip.timeout: Tokens.tooltipTimeout
    T.ToolTip.text: hint !== "" ? hint : text

    // Pressed, it says no more until the pointer comes back: what it opened is over it.
    property bool worked: false
    onClicked: worked = true
    onHoveredChanged: if (!hovered) worked = false

    Accessible.onPressAction: click()
    Keys.onReturnPressed: event => {
        if (!event.isAutoRepeat)
            click()
    }
    Keys.onEnterPressed: event => {
        if (!event.isAutoRepeat)
            click()
    }

    contentItem: ButtonLabel {
        id: label
        target: control
        bare: control.bare
        trailingIcon: control.trailingIcon
        color: control.primary ? (control.enabled ? face.ink : Tokens.inkAt(0.45))
               : !control.enabled ? Tokens.inkAt(0.34)
               : control.destructive ? Tokens.danger
               : control.flat && !control.checked && !control.hovered && !control.down && !(control.bare && control.barLine !== null) ? Tokens.secondary
               : Tokens.ink
    }

    background: Face {
        id: face
        implicitWidth: implicitHeight
        implicitHeight: control.flat && control.barLine === null ? Tokens.quietHeight : Tokens.controlHeight
        target: control
        main: control.primary
        on: control.checked && !control.primary
        over: control.hovered
        down: control.down
        quiet: control.flat && !control.checked
    }
}
