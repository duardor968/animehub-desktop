pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// The genres, the most watched first, on one base: the first ones, and the rest when asked for.
Column {
    id: root

    property var genres: []
    property bool whole: false
    readonly property int few: 7
    readonly property var shown: whole ? genres : genres.slice(0, few)
    // As wide as the longest on view.
    readonly property real nameWidth: Math.min(width * 0.45, widest(genre => genre.name))
    readonly property real valueWidth: widest(genre => genre.timeText || genre.episodesText)

    function widest(textOf) {
        return shown.reduce((most, genre) => Math.max(most, Math.ceil(metrics.advanceWidth(textOf(genre)))), 0) + 1
    }
    FontMetrics {
        id: metrics
        font.family: Tokens.text
        font.pixelSize: Tokens.bodySize
        font.features: ({ "tnum": 1 })
    }

    spacing: 12

    PageHeading {
        width: parent.width
        section: true
        title: "Géneros"
    }
    Column {
        width: parent.width

        Repeater {
            model: root.shown.length

            Item {
                id: line

                required property int index
                readonly property var genre: root.shown[index] ?? ({ name: "", timeText: "", episodesText: "", share: 0 })

                width: parent.width
                height: 32
                Accessible.role: Accessible.StaticText
                Accessible.name: [genre.name, genre.timeText, genre.episodesText].filter(part => part !== "").join(", ")
                ToolTip.visible: pointer.hovered
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: (name.truncated ? genre.name + " · " : "") + genre.episodesText

                HoverHandler { id: pointer }

                Label {
                    id: name
                    width: root.nameWidth
                    anchors.verticalCenter: parent.verticalCenter
                    text: line.genre.name
                    elide: Text.ElideRight
                    Accessible.ignored: true
                }
                Rectangle {
                    // What moves is the share: the room it is a part of is given at once.
                    property real share: line.genre.share
                    x: root.nameWidth + 16
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(3, (parent.width - x - root.valueWidth - 16) * share)
                    height: 8
                    visible: line.genre.share > 0
                    topRightRadius: 4
                    bottomRightRadius: 4
                    color: Tokens.accent
                    Behavior on share { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }
                }
                Label {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    text: line.genre.timeText || line.genre.episodesText
                    color: Tokens.secondary
                    font.features: ({ "tnum": 1 })
                    Accessible.ignored: true
                }
            }
        }
    }
    Button {
        visible: root.genres.length > root.few
        x: -14
        flat: true
        text: root.whole ? "Mostrar menos" : "Mostrar los " + Theme.count(root.genres.length)
        onClicked: root.whole = !root.whole
    }
}
