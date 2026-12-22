import QtQuick
import QtQuick.Controls
import AnimeHub

// A download's bar, the same on every row that shows one: how far it is, or Fluent's sweep while
// that is unknown. The name should say the figures, since it is what a screen reader gets.
Item {
    id: root

    property real value: 0
    // Under way with nothing to measure yet.
    property bool busy: false
    property color tone: Theme.accent

    implicitWidth: 120
    implicitHeight: 4
    Accessible.role: Accessible.ProgressBar

    ProgressLine {
        anchors.fill: parent
        visible: !root.busy
        value: root.value
        tone: root.tone
    }

    ProgressBar {
        anchors.verticalCenter: parent.verticalCenter
        width: parent.width
        // Fluent times its sweep by the width it starts with; wait until laid out.
        visible: root.busy && width > 0
        indeterminate: visible
        Accessible.ignored: true
    }
}
