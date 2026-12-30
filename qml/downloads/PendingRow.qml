import QtQuick
import AnimeHub
import AnimeHub.Controls

// An anime of the library with episodes to download.
Item {
    id: root

    required property string slug
    required property string title
    required property url posterUrl
    required property string caption
    property bool compact: false

    signal opened()
    signal downloadRequested()

    function focusRow(reason) { row.forceActiveFocus(reason) }

    height: compact ? 48 : 80

    HoverHandler { id: over }

    // Beside its button, never around it.
    AbstractButton {
        id: row
        x: -10
        width: parent.width + 28 // «Descargar» reaches further than its text
        height: parent.height
        focusPolicy: Qt.StrongFocus
        Accessible.name: root.title + ", " + root.caption
        Accessible.onPressAction: click()
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        onClicked: root.opened()

        background: Rectangle {
            radius: Tokens.controlRadius
            color: Tokens.layer(row.down ? 0.035 : over.hovered ? 0.06 : 0)
            Behavior on color { ColorAnimation { duration: Tokens.fast } }

            FocusRing { target: row; radiusInside: parent.radius; inset: true }
        }
        contentItem: Item {}
    }
    Picture {
        id: cover
        anchors.verticalCenter: parent.verticalCenter
        width: root.compact ? 24 : 44
        height: root.compact ? 34 : 62
        source: root.posterUrl
        Accessible.ignored: true
    }
    Column {
        anchors.left: cover.right
        anchors.leftMargin: 14
        anchors.right: download.left
        anchors.rightMargin: 14
        anchors.verticalCenter: parent.verticalCenter
        spacing: root.compact ? 0 : 5

        Label {
            width: parent.width
            text: root.title
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
        Label {
            width: parent.width
            text: root.caption
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
            Accessible.ignored: true
        }
    }
    Button {
        id: download
        anchors.right: parent.right
        anchors.rightMargin: -margin // its text ends where the page does
        anchors.verticalCenter: parent.verticalCenter
        flat: true
        text: Theme.downloadLabel()
        icon.source: Theme.source(Theme.icon.download)
        icon.width: 14
        icon.height: 14
        Accessible.name: text + ", " + root.title
        onClicked: root.downloadRequested()
    }
}
