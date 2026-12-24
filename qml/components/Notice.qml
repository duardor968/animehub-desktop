import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// A problem the page goes on despite, in one line with its way out: the queue held, a part that did
// not load. See OfflineNotice for no connection.
Rectangle {
    id: root

    property string glyph: Theme.icon.warning
    property string text
    property color tone: Tokens.warning
    property string action
    property bool busy: false

    signal acted()

    implicitWidth: line.implicitWidth + 22
    implicitHeight: Math.max(48, line.implicitHeight + 12)
    radius: Tokens.pictureRadius
    // Reads on the canvas and over art.
    color: Tokens.contrast ? Tokens.canvas
           : Qt.tint(Qt.alpha(Tokens.canvas, 0.74), Qt.alpha(tone, Tokens.dark ? 0.16 : 0.12))
    border.width: Tokens.outline
    border.color: Tokens.contrastInk
    Accessible.role: Accessible.AlertMessage
    Accessible.name: text

    RowLayout {
        id: line
        anchors.fill: parent
        anchors.leftMargin: 16
        anchors.rightMargin: 6
        spacing: 12

        Glyph {
            glyph: root.glyph
            color: root.tone
        }
        Label {
            Layout.fillWidth: true
            Layout.topMargin: 6
            Layout.bottomMargin: 6
            text: root.text
            wrapMode: Text.Wrap
            Accessible.ignored: true
        }
        Button {
            visible: root.action !== ""
            enabled: !root.busy
            text: root.action
            onClicked: root.acted()
        }
    }
}
