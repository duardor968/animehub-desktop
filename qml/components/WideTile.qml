import QtQuick
import AnimeHub
import AnimeHub.Controls

// A section with only a few items shows them as wide tiles, straight on the canvas: a specific
// episode keeps its still with the disc; an anime (`poster`) its poster and a button.
Card {
    id: root

    property url pictureUrl
    property bool poster: false
    property real progress: -1
    // The caption in fewer letters, for when it does not fit.
    property string brief
    // What the action does, when there is more to say than its kind: «Continuar ep. 5».
    property string quickName

    readonly property bool lit: hovered || disc.hovered || button.hovered || focusShown
    readonly property bool narrow: width < art.width + 18 + 200 + (button.visible ? button.implicitWidth + 24 : 0)
    readonly property real textLeft: art.width + 18

    implicitWidth: 520
    implicitHeight: 112
    topInset: -10
    bottomInset: -10
    leftInset: -10
    rightInset: -10
    Accessible.description: quickAction !== "" ? disc.text + " (Mayús+Intro)" : ""

    background: Rectangle {
        radius: 14
        color: Tokens.layer(root.down ? 0.03 : root.hovered ? 0.05 : 0)
        Behavior on color { ColorAnimation { duration: Tokens.fast } }
        FocusRing { target: root; radiusInside: 14; inset: true }
    }
    contentItem: Item {
        PictureFrame {
            id: art
            width: Math.round(root.poster ? height / 1.42 : Math.min(height * 16 / 9, root.width * 0.42))
            height: parent.height
            radius: 8
            lit: root.lit
            source: root.pictureUrl
            marked: !disc.visible

            PlayDisc {
                id: disc
                visible: !root.poster && root.quickAction !== ""
                anchors.centerIn: parent
                kind: root.quickAction || "play"
                text: root.quickName || look.text
                emphasized: root.lit
                Accessible.name: text + ", " + root.text
                onClicked: root.acted()
            }
            NewBadge {
                visible: root.fresh
                x: 8
                y: 8
            }
            EdgeProgress {
                anchors.fill: parent
                visible: root.progress > 0 && root.progress < 1
                radius: 8
                value: root.progress
                Accessible.name: root.caption
            }
        }
        Column {
            id: words
            x: root.textLeft
            y: Math.round((parent.height - height - (button.visible && root.narrow ? button.height + 10 : 0)) / 2)
            width: parent.width - x - 8 - (button.visible && !root.narrow ? button.width + 16 : 0)
            spacing: 3

            Label {
                width: parent.width
                text: root.text
                wrapMode: Text.Wrap
                maximumLineCount: button.visible && root.narrow ? 1 : 2
                elide: Text.ElideRight
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
            Label {
                width: parent.width
                text: root.brief !== "" ? root.caption + "\u009c" + root.brief : root.caption
                elide: Text.ElideRight
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
        }
        Button {
            id: button
            visible: root.poster && root.quickAction !== ""
            x: root.narrow ? root.textLeft : parent.width - width - 8
            y: root.narrow ? words.y + words.height + 10 : Math.round((parent.height - height) / 2)
            text: disc.text
            icon.source: Theme.source(disc.look.glyph)
            Accessible.name: text + ", " + root.text
            onClicked: root.acted()
        }
    }
}
