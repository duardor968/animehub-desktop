import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// A category of Ajustes: its rows, which scroll when the dialog is shorter than they are. Ajustes
// makes it when it is first opened, keeps it as it was left and says when it is on view and how much
// room to leave at its sides.
ScrollView {
    id: page

    required property AppController app
    property bool shown: false
    property int margin: 36
    default property alias rows: column.data

    // A path as the system writes it: every path in Ajustes reads one way.
    function nativePath(path) {
        return Qt.platform.os === "windows" ? path.replace(/\//g, "\\") : path
    }

    contentWidth: availableWidth
    clip: true
    // In the margin: the rows keep one right edge with a bar or without. It stays on view while
    // there is more below.
    ScrollBar.vertical.policy: ScrollBar.AlwaysOn
    // The focus ring stands out of its control by this much, and what scrolls is cut at its edge.
    readonly property int ringRoom: 4
    topPadding: ringRoom
    leftPadding: margin - ringRoom
    rightPadding: margin - ringRoom
    bottomPadding: 24

    ColumnLayout {
        id: column
        x: page.ringRoom
        width: page.availableWidth - 2 * page.ringRoom
        spacing: 0
    }
}
