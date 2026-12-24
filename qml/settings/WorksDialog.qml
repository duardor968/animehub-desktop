import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// What is about to change, anime by anime, before anything is written: `accepted` is the yes. What
// it shows follows the source while it is open, so the yes is to what is on view.
ModalDialog {
    id: dialog

    // [{poster, title, detail}]
    property var source: []
    property var rows: []
    property string detail
    property string acceptText

    // Compared: the source is told anew at every step of the synchronisation.
    function follow() {
        if (!opened && !visible)
            return
        if (source.length === 0)
            close()
        else if (JSON.stringify(source) !== JSON.stringify(rows))
            rows = source
    }

    width: 560
    onAboutToShow: {
        rows = source
        list.positionViewAtBeginning()
    }
    onSourceChanged: follow()
    onOpened: accept.forceActiveFocus(InputModality.reason)

    ColumnLayout {
        width: dialog.availableWidth
        spacing: 14

        Label {
            Layout.fillWidth: true
            text: dialog.detail
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }
        WorkList {
            id: list
            objectName: "changesList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, 360,
                                             dialog.parent ? dialog.parent.height - 280 : 360)
            rows: dialog.rows
            Accessible.name: dialog.title
        }
    }

    footer: DialogButtonBox {
        defaultButton: accept
        Button {
            id: accept
            text: dialog.acceptText
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
        Button {
            text: "Cancelar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
