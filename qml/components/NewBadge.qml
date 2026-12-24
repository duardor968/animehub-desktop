import QtQuick
import AnimeHub.Controls

// «Nuevo» over the picture of an episode just out.
Rectangle {
    implicitWidth: word.implicitWidth + 16
    implicitHeight: 20
    radius: 10
    color: Tokens.accentFill

    Label {
        id: word
        anchors.centerIn: parent
        text: "Nuevo"
        color: Tokens.accentInk
        font.pixelSize: Tokens.metaSize
        font.weight: Font.DemiBold
        Accessible.ignored: true
    }
}
