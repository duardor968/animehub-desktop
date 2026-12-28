import QtQuick
import AnimeHub
import AnimeHub.Controls

// A result: an anime or a franchise with its poster and what is of it, or a page, a filter or an
// action. The row in hand says at the right what it does.
ItemDelegate {
    id: root

    required property int index
    required property string kind
    required property string resultId
    required property string title
    required property string detail
    required property url posterUrl
    property string verb
    property string glyph
    readonly property bool pictured: kind !== "action"

    implicitHeight: pictured ? 56 : 44
    focusPolicy: Qt.NoFocus
    Accessible.role: Accessible.ListItem
    Accessible.name: [title, detail, verb].filter(part => part !== "").join(", ")
    Accessible.selected: highlighted

    contentItem: Item {
        Picture {
            id: poster
            visible: root.pictured
            anchors.verticalCenter: parent.verticalCenter
            width: 28
            height: 40
            radius: 4
            source: root.posterUrl
        }
        Icon {
            visible: root.glyph !== ""
            x: (poster.width - width) / 2
            anchors.verticalCenter: parent.verticalCenter
            size: 16
            source: Theme.source(root.glyph)
            color: root.highlighted ? Tokens.ink : Tokens.secondary
        }
        Column {
            x: poster.width + 14
            width: parent.width - x - end.width - 16
            anchors.verticalCenter: parent.verticalCenter
            spacing: 1

            Label {
                width: parent.width
                text: root.title
                elide: Text.ElideRight
                font.weight: root.pictured ? Font.DemiBold : Font.Normal
                Accessible.ignored: true
            }
            Label {
                width: parent.width
                visible: text !== ""
                text: root.detail
                elide: Text.ElideRight
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
        }
        Row {
            id: end
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 10
            // Always in its place, so that the title does not move as the row in hand changes.
            opacity: root.highlighted ? 1 : 0

            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: root.verb
                color: Tokens.secondary
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: key.implicitWidth + 12
                height: 20
                radius: 5
                color: Tokens.layer(0.08)
                border.width: Tokens.outline
                border.color: Tokens.contrastInk

                Label {
                    id: key
                    anchors.centerIn: parent
                    text: "Intro"
                    color: Tokens.secondary
                    font.pixelSize: Theme.micro
                    Accessible.ignored: true
                }
            }
        }
    }
}
