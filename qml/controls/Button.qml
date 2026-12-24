import QtQuick
import QtQuick.Effects
import QtQuick.Templates as T

// A pill. `highlighted` is the view's primary action, `flat` a quiet one that shows its shape
// under the pointer, and `checked` a toggle that is on. `onArt` gives it a backing of its own over a
// picture. Enter works it as Space does.
T.Button {
    id: control

    // The icon after the text: a chevron.
    property bool trailingIcon: false
    property bool onArt: false
    // What it does cannot be undone: its text in red.
    property bool destructive: false
    // The edge at which it keeps its round corners, as one half of a SplitButton.
    property int half: 0
    readonly property bool primary: highlighted && !flat

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    leftPadding: half === Qt.RightEdge ? 11 : primary ? 22 : flat ? 14 : 18
    rightPadding: half === Qt.RightEdge ? 13 : half === Qt.LeftEdge ? 14 : primary ? 22 : flat ? 14 : 18
    spacing: 8
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold
    icon.width: 16
    icon.height: 16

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
        target: control
        trailingIcon: control.trailingIcon
        color: control.primary ? (control.enabled ? Tokens.accentInk : Tokens.inkAt(0.45))
               : !control.enabled ? Tokens.inkAt(control.flat ? 0.30 : 0.34)
               : control.checked ? Tokens.selectedInk
               : control.destructive ? Tokens.danger
               : control.flat ? (control.hovered || control.down ? Tokens.ink : Tokens.secondary)
               : control.down ? Tokens.inkAt(0.72) : Tokens.ink
    }

    background: Rectangle {
        implicitWidth: control.half === Qt.RightEdge ? 36 : 64
        implicitHeight: control.primary ? Tokens.primaryHeight : Tokens.controlHeight
        radius: height / 2
        topRightRadius: control.half === Qt.LeftEdge ? 4 : radius
        bottomRightRadius: topRightRadius
        topLeftRadius: control.half === Qt.RightEdge ? 4 : radius
        bottomLeftRadius: topLeftRadius
        color: control.primary
               ? (!control.enabled ? (Tokens.contrast ? Tokens.canvas : Qt.alpha(Tokens.accent, 0.28))
                  : control.down ? Tokens.accentFillPressed
                  : control.hovered ? Tokens.accentFillHover : Tokens.accentFill)
               : control.checked ? (control.hovered ? Tokens.selectedHover : Tokens.selected)
               : control.onArt ? (control.down ? Tokens.onArtPressed : control.hovered && control.enabled ? Tokens.onArtHover : Tokens.onArt)
               : control.flat ? Tokens.layer(!control.enabled ? 0 : control.down ? 0.05 : control.hovered ? 0.10 : 0)
               : Tokens.layer(!control.enabled ? 0.05 : control.down ? 0.06 : control.hovered ? 0.16 : 0.10)
        border.width: control.checked && !control.primary ? 1 : control.flat ? 0 : Tokens.outline
        border.color: control.checked && !control.primary ? Tokens.selectedEdge : Tokens.outlineOf(control.enabled)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        // The primary action lifts under the pointer.
        RectangularShadow {
            z: -1
            anchors.fill: parent
            visible: opacity > 0
            opacity: !control.primary || !control.enabled || Tokens.contrast ? 0
                     : control.down ? 0.2 : control.hovered ? 0.45 : 0
            radius: parent.radius
            color: Tokens.glow
            blur: 18
            offset: Qt.vector2d(0, 4)
            Behavior on opacity { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }
        }
        FocusRing { target: control; radiusInside: parent.radius }
    }
}
