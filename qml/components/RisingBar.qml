import QtQuick
import AnimeHub.Controls

// Where the bar of the chosen ones of a page goes, from its foot: made with the first choice, it
// rises while `up` and goes back down, answering nothing on its way.
Loader {
    id: root

    property bool up: false
    property real raised: up ? 1 : 0
    Behavior on raised { NumberAnimation { duration: Tokens.medium; easing.type: Easing.OutCubic } }

    active: false
    visible: raised > 0
    enabled: up
    onEnabledChanged: if (enabled) active = true
    anchors.horizontalCenter: parent.horizontalCenter
    anchors.bottom: parent.bottom
    anchors.bottomMargin: raised * 20 - (1 - raised) * (height + 10)
}
