import QtQuick
import AnimeHub
import AnimeHub.Controls

// A day's airing as a poster: the hour set large on the picture's own shade, how it went once
// something happened, the library's ribbon; under it, the anime and the episode.
Card {
    id: root

    // One of LibraryModel.weeklySchedule.
    required property var item

    readonly property bool lit: hovered || focusShown
    readonly property real posterHeight: Math.round(width * 1.42)
    readonly property string happened: item.state === "upcoming" ? "" : item.stateLabel ?? ""
    readonly property bool followed: item.inLibrary === true

    text: item.title ?? ""
    caption: "Ep. " + (item.episode ?? "") + (item.until ? " · " + item.until : item.category ? " · " + item.category : "")
    implicitWidth: 190
    implicitHeight: posterHeight + Theme.posterTextHeight
    Accessible.name: [text, "episodio " + (item.episode ?? ""), item.time ?? "", item.until || happened,
                      followed ? "en tu biblioteca" : ""]
                     .filter(part => part !== "").join(", ")
    ToolTip.visible: (hovered || focusShown) && title.truncated
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: text

    contentItem: Item {
        PictureFrame {
            id: frame
            width: parent.width
            height: root.posterHeight
            lit: root.lit
            source: root.item.posterUrl ?? ""

            // The shade the hour sits on.
            Rectangle {
                anchors.fill: parent
                radius: frame.radius
                gradient: Gradient {
                    GradientStop { position: 0.56; color: "transparent" }
                    GradientStop { position: 1; color: Qt.alpha(Tokens.artScrim, 0.90) }
                }
            }
            LibraryRibbon {
                visible: root.followed
                anchors.right: parent.right
                anchors.rightMargin: 14
                y: -2
            }
            Label {
                id: hour
                x: 12
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 8
                text: root.item.time ?? ""
                color: Tokens.artInk
                font.family: Tokens.display
                font.pixelSize: 22
                font.weight: Font.DemiBold
                font.features: ({ "tnum": 1 })
                Accessible.ignored: true
            }
            StateChip {
                anchors.right: parent.right
                anchors.rightMargin: 10
                anchors.verticalCenter: hour.verticalCenter
                anchors.verticalCenterOffset: 1
                onArt: true
                text: root.happened
                Accessible.ignored: true
            }
            FocusRing { target: root; radiusInside: frame.radius }
        }

        Label {
            id: title
            anchors.top: frame.bottom
            anchors.topMargin: 10
            width: parent.width
            text: root.text
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            lineHeight: 0.95
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
        Label {
            anchors.top: title.bottom
            anchors.topMargin: 3
            width: parent.width
            text: root.caption
            elide: Text.ElideRight
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
            Accessible.ignored: true
        }
    }
}
