import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Some works of the library as a new franchise, by the name it is given.
ModalDialog {
    id: root

    required property LibraryModel model
    property var slugs: []
    property string failure: ""

    signal created(var id)

    function askFor(works, name) {
        slugs = works
        groupTitle.text = name
        open()
    }
    function submit() {
        if (!groupTitle.text.trim().length)
            return
        if (model.createFranchise(groupTitle.text, slugs)) {
            created(model.franchise.id)
            close()
        } else {
            failure = model.error
        }
    }

    objectName: "createFranchiseDialog"
    width: 480
    title: "Crear franquicia"
    // The title of a single anime is a suggestion: typing replaces it.
    onAboutToShow: {
        failure = ""
        groupTitle.forceActiveFocus(InputModality.reason)
        groupTitle.selectAll()
    }

    ColumnLayout {
        width: 432
        spacing: 12

        TextField {
            id: groupTitle
            objectName: "createFranchiseTitle"
            Layout.fillWidth: true
            placeholderText: "Nombre de la franquicia"
            Accessible.name: "Nombre de la franquicia"
            onAccepted: root.submit()
        }
        RowLayout {
            Layout.fillWidth: true
            visible: root.failure !== ""
            spacing: 6

            Glyph {
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 2
                glyph: Theme.icon.warning
                size: 13
                color: Tokens.danger
            }
            Label {
                Layout.fillWidth: true
                text: root.failure
                wrapMode: Text.Wrap
                color: Tokens.danger
                font.pixelSize: Tokens.metaSize
            }
        }
    }

    footer: DialogButtonBox {
        defaultButton: createButton
        Button {
            id: createButton
            objectName: "createFranchiseConfirm"
            text: "Crear franquicia"
            enabled: groupTitle.text.trim().length > 0
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: root.submit()
        }
        Button {
            text: "Cancelar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
