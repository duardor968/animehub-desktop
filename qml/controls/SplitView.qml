pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Templates as T

// Its handle takes no room of its own: a line that shows only while it can be dragged.
T.SplitView {
    id: control

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding

    handle: Item {
        id: grip

        readonly property bool lit: T.SplitHandle.hovered || T.SplitHandle.pressed

        implicitWidth: 1
        implicitHeight: 1
        containmentMask: Item {
            x: control.orientation === Qt.Horizontal ? -4 : 0
            y: control.orientation === Qt.Horizontal ? 0 : -4
            width: grip.width + (control.orientation === Qt.Horizontal ? 8 : 0)
            height: grip.height + (control.orientation === Qt.Horizontal ? 0 : 8)
        }

        Rectangle {
            anchors.fill: parent
            color: grip.lit ? Tokens.accent : Tokens.contrast ? Tokens.hairline : "transparent"
            Behavior on color { ColorAnimation { duration: Tokens.fast } }
        }
    }
}
