import QtQuick
import AnimeHub.Controls

// Over a page that runs under the window's tabs: enough shade for their text on any art, and solid
// once content is under them (`veil`, 0..1), with a soft edge so that nothing is cut.
Item {
    id: root

    property real veil: 0

    height: Tokens.topBarHeight + 24

    Rectangle {
        anchors.fill: parent
        opacity: 1 - root.veil
        visible: opacity > 0
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.alpha(Tokens.canvas, 0.80) }
            GradientStop { position: 0.55; color: Qt.alpha(Tokens.canvas, 0.58) }
            GradientStop { position: 1.0; color: Qt.alpha(Tokens.canvas, 0) }
        }
    }
    Rectangle {
        width: parent.width
        height: Tokens.topBarHeight + 18
        opacity: root.veil
        visible: opacity > 0
        gradient: Gradient {
            GradientStop { position: 0.0; color: Tokens.canvas }
            GradientStop { position: 0.64; color: Tokens.canvas }
            GradientStop { position: 1.0; color: Qt.alpha(Tokens.canvas, 0) }
        }
    }
}
