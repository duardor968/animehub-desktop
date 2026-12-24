import QtQuick
import AnimeHub
import AnimeHub.Controls

// A question before something large or that cannot be undone: what happens, the action by its name
// and the way back. `ask` opens it.
ModalDialog {
    id: dialog

    property string detail
    property string acceptText
    property string rejectText: "Cancelar"
    property var action: null

    function ask(question, detail, acceptText, rejectText, action) {
        dialog.title = question
        dialog.detail = detail
        dialog.acceptText = acceptText
        dialog.rejectText = rejectText
        dialog.action = action
        open()
    }

    width: 460
    onOpened: acceptButton.forceActiveFocus(InputModality.reason)
    onAccepted: if (action) action()

    Label {
        width: dialog.availableWidth
        wrapMode: Text.Wrap
        color: Tokens.secondary
        lineHeight: 1.2
        text: dialog.detail
    }

    footer: DialogButtonBox {
        defaultButton: acceptButton
        Button {
            id: acceptButton
            text: dialog.acceptText
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
        Button {
            text: dialog.rejectText
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
