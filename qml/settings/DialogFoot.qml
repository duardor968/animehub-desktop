import QtQuick
import QtQuick.Layouts
import AnimeHub.Controls

// The buttons of a dialog whose choices change with what it shows; DialogButtonBox keeps the same
// ones. At the right edge, the main action first.
Item {
    id: foot

    default property alias buttons: line.data

    implicitWidth: line.implicitWidth + 48
    implicitHeight: Tokens.primaryHeight + 28

    RowLayout {
        id: line
        anchors.right: parent.right
        anchors.rightMargin: 24
        y: 4
        height: Tokens.primaryHeight
        spacing: 8
    }
}
