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
    // Room for the first row's focus ring.
    topPadding: 4
    leftPadding: margin
    rightPadding: margin
    bottomPadding: 24

    ColumnLayout {
        id: column
        width: page.availableWidth
        spacing: 0
    }
}
