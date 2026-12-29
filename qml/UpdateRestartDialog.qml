import QtQuick
import AnimeHub
import AnimeHub.Controls

// Confirmation dialog shown ONLY when applying a ready update while active downloads are running.
ModalDialog {
    id: dialog
    objectName: "updateRestartDialog"

    required property AppController app
    readonly property UpdateView updater: app.updater
    readonly property int activeCount: updater.activeDownloadsCount

    width: 460
    title: "Actualizar a " + updater.targetVersion
    closePolicy: Popup.CloseOnEscape
    onOpened: confirmButton.forceActiveFocus(InputModality.reason)
    onAccepted: dialog.updater.applyAndRestart()

    // Fixed width: a Dialog loops when its content follows availableWidth.
    Label {
        width: 412
        visible: dialog.activeCount > 0 // they may end with this open
        wrapMode: Text.Wrap
        color: Tokens.secondary
        lineHeight: 1.2
        text: dialog.activeCount === 1 ? "Se detiene 1 descarga y sigue al volver."
                                       : "Se detienen " + Theme.count(dialog.activeCount) + " descargas y siguen al volver."
    }

    footer: DialogFoot {
        Button {
            id: confirmButton
            highlighted: true
            objectName: "updateRestartConfirmButton"
            text: "Actualizar y reiniciar"
            icon.source: Theme.source(Theme.icon.update)
            onClicked: dialog.accept()
        }
        Button {
            id: laterButton
            text: "Más tarde"
            Accessible.name: "Más tarde"
            onClicked: dialog.reject()
        }
    }
}
