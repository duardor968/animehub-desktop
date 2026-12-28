import QtQuick
import AnimeHub
import AnimeHub.Controls

// A question before something large or that cannot be undone: what happens, the action by its name
// and the way back. `ask` opens it, with `lasting` for what cannot be undone: the keyboard is then born
// on the way back, for an Enter in a hurry to lose nothing.
ModalDialog {
    id: dialog

    property string detail
    property string acceptText
    property string rejectText: "Cancelar"
    property var action: null
    property bool lasting: false

    function ask(question, detail, acceptText, rejectText, action, lasting = false) {
        dialog.title = question
        dialog.detail = detail
        dialog.acceptText = acceptText
        dialog.rejectText = rejectText
        dialog.action = action
        dialog.lasting = lasting
        open()
    }

    width: 460
    onOpened: (lasting ? rejectButton : acceptButton).forceActiveFocus(InputModality.reason)
    onAccepted: if (action) action()

    Label {
        width: dialog.availableWidth
        wrapMode: Text.Wrap
        color: Tokens.secondary
        lineHeight: 1.2
        text: dialog.detail
    }

    footer: DialogFoot {
        Button {
            id: acceptButton
            highlighted: true
            text: dialog.acceptText
            onClicked: dialog.accept()
        }
        Button {
            id: rejectButton
            text: dialog.rejectText
            onClicked: dialog.reject()
        }
    }
}
