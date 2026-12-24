import QtQuick

// `late` once `waiting` has lasted: a wait too short to be felt is never shown.
Timer {
    property bool waiting: false
    property bool late: false

    interval: 250
    running: waiting
    onWaitingChanged: late = false
    onTriggered: late = true
}
