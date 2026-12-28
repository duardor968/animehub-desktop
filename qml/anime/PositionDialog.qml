import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The minute an episode was left at, watched somewhere else.
ModalDialog {
    id: root

    required property AnimeView view
    property real number: 0
    // "Episodio 3", or a film's title.
    property string label

    readonly property string problem: view.clockProblem(number, minute.text)
    readonly property bool valid: view.clockValid(number, minute.text)

    width: 360
    title: "¿Dónde te quedaste?"
    onOpened: {
        // The one it has, chosen: typing another takes its place.
        minute.text = view.positionText(number)
        minute.selectAll()
        minute.forceActiveFocus(InputModality.reason)
    }
    onAccepted: view.continueFrom(number, minute.text)

    // Fixed widths: a Dialog loops when its content follows it.
    ColumnLayout {
        width: 312
        spacing: 8

        Label {
            Layout.fillWidth: true
            text: root.label + ", minuto"
            textFormat: Text.PlainText
            elide: Text.ElideRight
            Accessible.ignored: true
        }
        TextField {
            id: minute
            Layout.fillWidth: true
            placeholderText: "12:34"
            inputMethodHints: Qt.ImhPreferNumbers
            Accessible.name: root.label + ", minuto"
            Accessible.description: root.problem
            onAccepted: if (root.valid) root.accept()
        }
        Label {
            Layout.fillWidth: true
            visible: text !== ""
            text: root.problem
            color: Tokens.danger
            font.pixelSize: Tokens.metaSize
            wrapMode: Text.Wrap
        }
    }

    footer: DialogFoot {
        Button {
            id: saveButton
            highlighted: true
            text: "Guardar"
            enabled: root.valid
            onClicked: root.accept()
        }
        Button {
            text: "Cancelar"
            onClicked: root.reject()
        }
    }
}
