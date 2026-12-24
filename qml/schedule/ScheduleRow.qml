import QtQuick
import AnimeHub
import AnimeHub.Controls

// An airing in the week's list: its hour, the poster, the anime, the episode and how it went.
Card {
    id: root

    // One of LibraryModel.weeklySchedule.
    required property var item

    readonly property string happened: item.state === "upcoming" ? "" : item.stateLabel ?? ""
    readonly property bool out: item.state === "aired" || item.state === "finale"
    readonly property bool followed: item.inLibrary === true

    text: item.title ?? ""
    caption: "Ep. " + (item.episode ?? "") + (item.until ? " · " + item.until : item.category ? " · " + item.category : "")
    implicitHeight: 72
    padding: 0
    Accessible.name: [text, "episodio " + (item.episode ?? ""), item.time ?? "", item.until || happened,
                      followed ? "en tu biblioteca" : ""]
                     .filter(part => part !== "").join(", ")
    ToolTip.visible: (hovered || focusShown) && title.truncated
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: text

    background: Rectangle {
        radius: Tokens.pictureRadius
        color: Tokens.layer(root.down ? 0.035 : root.hovered ? 0.06 : 0)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        FocusRing { target: root; radiusInside: Tokens.pictureRadius; inset: true }
    }
    contentItem: Item {
        Label {
            id: hour
            x: 12
            anchors.verticalCenter: parent.verticalCenter
            width: 56
            text: root.item.time ?? ""
            color: root.out ? Tokens.muted : Tokens.ink
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
            Accessible.ignored: true
        }
        Picture {
            id: poster
            anchors.left: hour.right
            anchors.verticalCenter: parent.verticalCenter
            width: 40
            height: 56
            radius: 5
            source: root.item.posterUrl ?? ""
        }
        Column {
            anchors.left: poster.right
            anchors.leftMargin: 14
            anchors.right: ribbon.visible ? ribbon.left : parent.right
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 4

            Label {
                id: title
                width: parent.width
                text: root.text
                elide: Text.ElideRight
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
            // How it went goes with the episode it is about, not at the far end of the row.
            Row {
                spacing: 8

                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.caption
                    color: Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    Accessible.ignored: true
                }
                StateChip {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.happened
                    Accessible.ignored: true
                }
            }
        }
        Glyph {
            id: ribbon
            visible: root.followed
            anchors.right: parent.right
            anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            glyph: Theme.icon.bookmarkRibbon
            size: 14
            color: Tokens.accent
            ToolTip.visible: ribbonHover.hovered
            ToolTip.delay: Tokens.tooltipDelay
            ToolTip.timeout: Tokens.tooltipTimeout
            ToolTip.text: "En tu biblioteca"

            HoverHandler { id: ribbonHover }
        }
    }
}
