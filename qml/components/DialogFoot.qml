import QtQuick
import AnimeHub.Controls

// The buttons of a dialog, as one bar at its right edge and in one order everywhere: the main action
// (`highlighted`), the others and the way out, which Esc takes too. The main one has the keyboard
// when the dialog opens, unless there is something to write or choose first: Enter works it from
// there. A button that does not apply now says `wanted`, as in any Bar.
Item {
    default property alias buttons: line.pieces

    implicitWidth: line.implicitWidth + 2 * line.anchors.rightMargin
    implicitHeight: line.height + 28

    Bar {
        id: line
        anchors.right: parent.right
        anchors.rightMargin: 24
        y: 4
    }
}
