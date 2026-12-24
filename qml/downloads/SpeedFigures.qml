pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// How fast it goes, large, with how many run at once, whose speed is whose and the session's
// figures; or how it went at the `moment` looked at on the horizon. In one line less where there is
// width for it, and then from the right.
Column {
    id: root

    required property DownloadsView downloads
    property speedMoment moment
    // JDownloader has a part in what the horizon shows.
    property bool shared: false
    property bool narrow: false

    readonly property int side: narrow ? Qt.LeftToRight : Qt.RightToLeft

    spacing: narrow ? 4 : 6

    component Figure: Label {
        color: Tokens.inkAt(0.80)
        font.pixelSize: Tokens.metaSize
        font.features: ({ "tnum": 1 })
        textFormat: Text.PlainText
    }

    Row {
        anchors.right: root.narrow ? undefined : parent.right
        layoutDirection: root.side
        spacing: root.narrow ? 14 : 18

        Label {
            id: speed
            text: root.moment.valid ? root.moment.totalText : root.downloads.totalSpeedText
            font.family: Tokens.display
            font.pixelSize: root.narrow ? Tokens.titleSize : Tokens.displaySize
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
            Accessible.name: "Velocidad actual: " + root.downloads.totalSpeedText
        }
        Label {
            anchors.baseline: speed.baseline
            text: root.moment.valid ? root.moment.agoText : root.downloads.activeSlotsText
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
            Accessible.name: root.downloads.activeSlotsText
        }
    }
    Grid {
        anchors.right: root.narrow ? undefined : parent.right
        layoutDirection: root.side
        columns: root.narrow ? 1 : 2
        columnSpacing: 18
        rowSpacing: 4

        Figure {
            text: "Máx. " + root.downloads.peakText + " · Sesión " + root.downloads.totalText
            Accessible.name: "Velocidad máxima: " + root.downloads.peakText + ", descargado en esta sesión: "
                             + root.downloads.totalText
        }
        Row {
            visible: root.downloads.jdActive || root.shared
            spacing: 12

            Repeater {
                model: [
                    { tone: Tokens.accent, name: "AnimeHub", spoken: "AnimeHub" },
                    { tone: Tokens.muted, name: "JD", spoken: "JDownloader" }
                ]

                Row {
                    id: engine
                    required property var modelData
                    required property int index
                    readonly property string now: index === 0 ? root.downloads.nativeSpeedText : root.downloads.jdSpeedText
                    readonly property string then: index === 0 ? root.moment.nativeText : root.moment.jdText
                    spacing: 5

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 7
                        height: 7
                        radius: 2
                        color: engine.modelData.tone
                    }
                    Figure {
                        text: engine.modelData.name + " " + (root.moment.valid ? engine.then : engine.now)
                        Accessible.name: engine.modelData.spoken + ": " + engine.now
                    }
                }
            }
        }
    }
}
