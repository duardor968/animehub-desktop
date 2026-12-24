import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Asked when the window closes until a choice is saved: keep running in the tray, quit, or
// leave the window open (Esc).
ModalDialog {
    id: dialog

    required property AppController app

    function choose(action) {
        close()
        app.closeTo(action, remember.checked)
    }

    // Three buttons of equal width that fit "Seguir en la bandeja".
    width: Math.min(580, parent ? parent.width - 48 : 580)
    title: "¿Seguir en la bandeja?"
    onAboutToShow: remember.checked = false
    // The main button has the keyboard, as in a Windows dialog: Enter takes it, Tab moves on.
    onOpened: stay.forceActiveFocus(InputModality.reason)

    ColumnLayout {
        width: dialog.availableWidth
        spacing: Theme.pad
        // Enter on the check box takes the main button too.
        Keys.onReturnPressed: event => {
            event.accepted = true
            dialog.choose(AppSettings.Tray)
        }
        Keys.onEnterPressed: event => {
            event.accepted = true
            dialog.choose(AppSettings.Tray)
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: Theme.ink
            font.pixelSize: Theme.body
            text: "Las descargas y los avisos siguen en segundo plano."
                  + (dialog.app.quitNote !== "" ? " " + dialog.app.quitNote : "")
        }

        CheckBox {
            id: remember
            text: "No volver a preguntar"
        }
    }

    // Windows order: the main action, the other one, then Cancelar.
    footer: DialogButtonBox {
        defaultButton: stay
        Button {
            id: stay
            highlighted: true
            text: "Seguir en la bandeja"
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: dialog.choose(AppSettings.Tray)
        }
        Button {
            id: quitButton
            text: "Salir"
            DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
            onClicked: dialog.choose(AppSettings.Quit)
        }
        Button {
            id: cancelButton
            text: "Cancelar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
