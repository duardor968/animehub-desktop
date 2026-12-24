import QtQuick
import AnimeHub
import AnimeHub.Controls

// One of a few looks to choose from, as a picture of itself with its name under it: a radio button.
AbstractButton {
    id: root

    required property bool on
    // Of the picture's height to its width.
    property real ratio: 0.62
    property real margin: 5
    default property alias sample: inner.data

    height: frame.height + name.height + 10
    focusPolicy: Qt.StrongFocus
    // Where the keyboard comes in.
    focus: on
    Accessible.role: Accessible.RadioButton
    Accessible.name: text
    Accessible.checkable: true
    Accessible.checked: on
    Accessible.onPressAction: click()
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()

    contentItem: Item {
        Rectangle {
            id: frame
            width: parent.width
            height: Math.round(width * root.ratio)
            radius: Tokens.pictureRadius
            color: "transparent"
            border.width: 2
            border.color: root.on ? Tokens.accent : Tokens.edge(root.hovered ? 0.35 : 0.12)

            // Held inside the frame: a square cut under its round corners would show.
            Item {
                id: inner
                anchors.fill: parent
                anchors.margins: root.margin
            }
            Rectangle {
                visible: root.on
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: 11
                width: 20
                height: 20
                radius: 10
                color: Tokens.accentFill

                Glyph {
                    anchors.centerIn: parent
                    glyph: Theme.icon.check
                    size: 11
                    color: Tokens.accentInk
                }
            }
            FocusRing { target: root; radiusInside: Tokens.pictureRadius }
        }
        Label {
            id: name
            anchors.top: frame.bottom
            anchors.topMargin: 10
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: root.text
            color: root.on ? Tokens.ink : Tokens.secondary
            font.weight: root.on ? Font.DemiBold : Font.Normal
            Accessible.ignored: true
        }
    }
}
