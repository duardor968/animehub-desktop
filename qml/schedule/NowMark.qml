import QtQuick
import AnimeHub.Controls

// Where the clock stands among a day's posters: a line down the gap between two, with the hour on
// it. `room`: how far the hour may reach to each side of the line before the window ends.
Item {
    id: root

    property string time
    property real before: 100
    property real after: 100

    width: 2
    Accessible.role: Accessible.StaticText
    Accessible.name: "Ahora, " + time

    Rectangle {
        anchors.fill: parent
        radius: 1
        color: Tokens.accent
    }
    Rectangle {
        x: Math.round(Math.max(-root.before, Math.min(root.after - width, (root.width - width) / 2)))
        y: -10
        width: hour.implicitWidth + 14
        height: 20
        radius: 10
        color: Tokens.accentFill

        Label {
            id: hour
            anchors.centerIn: parent
            text: root.time
            color: Tokens.accentInk
            font.pixelSize: Tokens.metaSize
            font.weight: Font.DemiBold
            font.features: ({ "tnum": 1 })
            Accessible.ignored: true
        }
    }
}
