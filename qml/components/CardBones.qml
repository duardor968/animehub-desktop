pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub

// Cards on their way: the row or the grid they will fill. `ratio`, a picture's height per width.
Grid {
    id: root

    property int lines: 2
    property int perRow: 6
    property real cardWidth: 160
    property real ratio: 1.42

    columns: perRow
    columnSpacing: Theme.posterGap
    rowSpacing: 26
    Accessible.role: Accessible.StaticText
    Accessible.name: "Cargando"

    Repeater {
        model: root.lines * root.perRow

        Column {
            spacing: 10
            Bone { width: root.cardWidth; height: Math.round(root.cardWidth * root.ratio); radius: 8 }
            Bone { width: root.cardWidth * 0.85; height: 12 }
            Bone { width: root.cardWidth * 0.5; height: 10 }
        }
    }
}
