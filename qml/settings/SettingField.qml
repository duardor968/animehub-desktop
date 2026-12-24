import QtQuick
import QtQuick.Layouts
import AnimeHub.Controls

// A text of a setting, as wide as its lists.
TextField {
    property int room: 240

    Layout.fillWidth: true
    Layout.minimumWidth: 0
    Layout.preferredWidth: room
    Layout.maximumWidth: room
}
