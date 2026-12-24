import QtQuick
import QtQuick.Templates as T

// Over the content: out of sight at rest, shown while the view moves or the pointer is on it, and
// for a moment after; the view may `show` it for other reasons. `policy: AlwaysOn` keeps it while there is something to scroll.
T.ScrollBar {
    id: control

    readonly property bool wanted: policy === T.ScrollBar.AlwaysOn || active || hovered || pressed || linger.running

    function show() { linger.restart() }

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding
    padding: 3
    visible: policy !== T.ScrollBar.AlwaysOff && size < 1
    minimumSize: 24 / Math.max(24, orientation === Qt.Horizontal ? availableWidth : availableHeight)

    onActiveChanged: if (!active) show()
    onHoveredChanged: if (!hovered) show()

    Timer {
        id: linger
        interval: 1000
    }

    contentItem: Rectangle {
        implicitWidth: 6
        implicitHeight: 6
        radius: 3
        opacity: control.wanted ? 1 : 0
        color: Tokens.contrast ? Tokens.outlineOf(control.enabled)
               : Tokens.layer(!control.enabled ? 0.08 : control.pressed ? 0.52 : control.hovered ? 0.36 : 0.20)
        Behavior on opacity { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
        Behavior on color { ColorAnimation { duration: Tokens.fast } }
    }
}
