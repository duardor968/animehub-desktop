import QtQuick
import AnimeHub
import AnimeHub.Controls

// An anime in a list of Ajustes: its poster, its title and what is said of it, with its controls at
// the right edge.
Item {
    id: line

    property url poster
    // Without one it is a file, and keeps no room for it.
    property bool pictured: true
    property string title
    property string detail
    property color detailColor: Tokens.muted
    // The detail goes on to a second line; otherwise it keeps to one.
    property bool sentence: false
    default property alias content: slot.data

    implicitHeight: Math.max(60, lines.height + 16)
    Accessible.role: Accessible.ListItem
    Accessible.name: line.title
    Accessible.description: line.detail

    Picture {
        id: picture
        anchors.verticalCenter: parent.verticalCenter
        width: 32
        height: 45
        visible: line.pictured
        source: line.poster
    }
    Column {
        id: lines
        anchors.left: line.pictured ? picture.right : parent.left
        anchors.leftMargin: line.pictured ? 14 : 0
        anchors.right: slot.left
        anchors.rightMargin: slot.width > 0 ? 16 : 0
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2

        Label {
            width: parent.width
            text: line.title
            textFormat: Text.PlainText
            elide: Text.ElideRight
            Accessible.ignored: true
        }
        Label {
            width: parent.width
            visible: text !== ""
            text: line.detail
            textFormat: Text.PlainText
            color: line.detailColor
            font.pixelSize: Tokens.metaSize
            wrapMode: line.sentence ? Text.Wrap : Text.NoWrap
            maximumLineCount: line.sentence ? 2 : 1
            elide: Text.ElideRight
            Accessible.ignored: true
        }
    }
    Row {
        id: slot
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: 4
    }
}
