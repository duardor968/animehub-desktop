pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Before watched episodes go to the bin: how many, of which animes, what they take and which ones
// stay. It opens and closes with what StorageView has prepared.
ModalDialog {
    id: dialog

    required property StorageView storage
    // As it was asked: it stays on view while the dialog fades.
    property var asked: ({ question: "", detail: "", kept: "", items: [] })
    readonly property var pending: storage.pending

    function follow() {
        if (pending.question === undefined) {
            close()
            return
        }
        asked = pending
        open()
    }

    width: 520
    title: asked.question
    onPendingChanged: follow()
    onOpened: {
        list.positionViewAtBeginning()
        accept.forceActiveFocus(InputModality.reason)
    }
    onAccepted: storage.confirm()
    onRejected: storage.dismiss()

    ColumnLayout {
        width: dialog.availableWidth
        spacing: 14

        Label {
            Layout.fillWidth: true
            text: dialog.asked.detail
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }

        WorkList {
            id: list
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, 240,
                                             dialog.parent ? dialog.parent.height - 330 : 240)
            visible: rows.length > 1
            rows: dialog.asked.items
            Accessible.name: "Animes"
        }

        Label {
            Layout.fillWidth: true
            visible: text !== ""
            text: dialog.asked.kept
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
            wrapMode: Text.Wrap
        }
    }

    footer: DialogButtonBox {
        defaultButton: accept
        Button {
            id: accept
            text: "Mover a la Papelera"
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
        Button {
            text: "Cancelar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
