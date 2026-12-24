import QtQuick
import AnimeHub.Controls

// Why there is nothing here, and the way on: an empty page, a search without results or a page that
// did not load (`action: "Reintentar"`).
Column {
    id: root

    property string glyph
    property string title
    property string detail
    property string action
    property bool primary: true
    property bool busy: false

    signal acted()

    spacing: 8

    Glyph {
        anchors.horizontalCenter: parent.horizontalCenter
        visible: glyph !== ""
        glyph: root.glyph
        size: 36
        color: Tokens.muted
    }
    Item {
        visible: root.glyph !== ""
        width: 1
        height: 4
    }
    Label {
        width: root.width
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: root.title
        font.family: Tokens.display
        font.pixelSize: Tokens.titleSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.Heading
    }
    Label {
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(root.width, 460)
        visible: text !== ""
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: root.detail
        color: Tokens.secondary
        lineHeight: 1.2
    }
    Item {
        visible: root.action !== ""
        width: 1
        height: 8
    }
    Button {
        anchors.horizontalCenter: parent.horizontalCenter
        visible: root.action !== ""
        enabled: !root.busy
        highlighted: root.primary
        text: root.action
        onClicked: root.acted()
    }
}
