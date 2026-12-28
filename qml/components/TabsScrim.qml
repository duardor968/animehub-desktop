import QtQuick
import AnimeHub.Controls

// Over a page that runs under the window's tabs: enough shade for their text on any art, and solid
// once content is under them (`veil`, 0..1), with a soft edge so that nothing is cut. The shade goes
// away little by little, well past the tabs: where it ended at once it drew a band over a light art.
Item {
    id: root

    property real veil: 0

    height: Tokens.topBarHeight + 24

    Rectangle {
        width: parent.width
        height: 2.2 * Tokens.topBarHeight
        opacity: 1 - root.veil
        visible: opacity > 0
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.alpha(Tokens.canvas, 0.80) }
            GradientStop { position: 0.22; color: Qt.alpha(Tokens.canvas, 0.71) }
            GradientStop { position: 0.44; color: Qt.alpha(Tokens.canvas, 0.46) }
            GradientStop { position: 0.64; color: Qt.alpha(Tokens.canvas, 0.22) }
            GradientStop { position: 0.82; color: Qt.alpha(Tokens.canvas, 0.06) }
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
