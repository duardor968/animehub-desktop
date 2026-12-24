pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub.Controls

// How far an episode is, watched or downloaded, along the bottom edge of its picture and following
// its corners. Sized as the picture it goes over.
Item {
    id: root

    property real value: 0
    property real radius: Tokens.pictureRadius
    property color tone: Tokens.accent

    Accessible.role: Accessible.ProgressBar

    component Band: Item {
        property alias tone: shape.color

        anchors.left: parent.left
        anchors.bottom: parent.bottom
        height: 4
        clip: true

        Rectangle {
            id: shape
            anchors.bottom: parent.bottom
            width: root.width
            height: root.height
            bottomLeftRadius: root.radius
            bottomRightRadius: root.radius
        }
    }
    Band {
        width: root.width
        tone: Qt.rgba(0, 0, 0, 0.6)
    }
    Band {
        width: Math.round(root.width * Math.max(0, Math.min(1, root.value)))
        tone: root.tone
    }
}
