import QtQuick
import QtQuick.Templates as T

// A thin line; `indeterminate` sweeps it while there is nothing to measure.
T.ProgressBar {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    property color tone: Tokens.accent

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)

    contentItem: Item {
        implicitHeight: 3
        clip: control.indeterminate

        Rectangle {
            id: line
            // Without motion, the whole line, dimmed: under way, no figure.
            readonly property bool sweeps: control.indeterminate && control.visible && !Tokens.reducedMotion
            property real sweep: 0

            x: sweeps ? parent.width * (sweep * 1.35 - 0.35) : control.mirrored ? parent.width - width : 0
            width: sweeps ? parent.width * 0.35
                   : control.indeterminate ? parent.width : parent.width * control.position
            height: parent.height
            radius: height / 2
            opacity: control.indeterminate && !sweeps ? 0.5 : 1
            color: control.enabled ? control.tone : Tokens.layer(0.30)

            NumberAnimation on sweep {
                running: line.sweeps
                from: 0
                to: 1
                duration: 1400
                loops: Animation.Infinite
                easing.type: Easing.InOutSine
            }
        }
    }

    background: Rectangle {
        implicitWidth: 120
        implicitHeight: 3
        radius: height / 2
        color: Tokens.layer(0.16)
        border.width: Tokens.outline
        border.color: Tokens.outlineOf(control.enabled)
    }
}
