import QtQuick
import AnimeHub
import AnimeHub.Controls

// The hour "Más tarde" starts by itself, or none. It applies with its button.
Popup {
    id: root

    required property LaterView later

    readonly property bool timed: later.startMinute >= 0
    property int minute: 0
    // What it would do, by the clock and the queue as they are.
    property string said

    function tell() { said = later.chosenText(minute, Date.now()) }

    padding: 20
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
    onAboutToShow: {
        minute = timed ? later.startMinute : 23 * 60
        tell()
    }
    onMinuteChanged: tell()
    onOpened: apply.forceActiveFocus(InputModality.reason)

    Timer {
        running: root.visible
        repeat: true
        onTriggered: root.tell()
    }
    // The queue is paused, or its hours change, with this open.
    Connections {
        target: root.later
        function onStartChanged() { root.tell() }
    }

    contentItem: Column {
        spacing: 16

        HourField {
            id: hour
            name: "Inicio"
            word: "Empezar a las"
            value: root.minute
            onChosen: value => root.minute = value
        }
        Label {
            color: Tokens.secondary
            font.pixelSize: Tokens.metaSize
            text: root.said
        }
        Bar {
            anchors.right: parent.right

            Button {
                id: apply
                highlighted: true
                text: "Aplicar"
                Accessible.name: "Aplicar la hora"
                onClicked: {
                    hour.take()
                    root.later.setStart(root.minute)
                    root.close()
                }
            }
            Button {
                text: root.timed ? "Quitar la hora" : "Cancelar"
                onClicked: {
                    if (root.timed)
                        root.later.setStart(-1)
                    root.close()
                }
            }
        }
    }
}
