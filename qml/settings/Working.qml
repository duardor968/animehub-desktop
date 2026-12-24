import QtQuick
import QtQuick.Layouts
import AnimeHub.Controls

// What is being done, in words. Something that ends at once does not show at all.
RowLayout {
    id: working

    property bool active: false
    property string text
    property bool late: false

    spacing: 10
    visible: active && late
    onActiveChanged: late = false
    Accessible.role: Accessible.StaticText
    Accessible.name: text

    Timer {
        interval: 300
        running: working.active
        onTriggered: working.late = true
    }
    BusyIndicator {
        Layout.preferredWidth: 20
        Layout.preferredHeight: 20
        running: working.visible
    }
    Label {
        Layout.fillWidth: true
        text: working.text
        color: Tokens.secondary
        wrapMode: Text.Wrap
        Accessible.ignored: true
    }
}
