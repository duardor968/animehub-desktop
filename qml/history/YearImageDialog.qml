import QtQuick
import QtQuick.Dialogs
import AnimeHub
import AnimeHub.Controls

// The image of a year as it will be sent, in the theme the person picks: to save or to copy.
ModalDialog {
    id: root

    required property YearView view
    property bool light: false
    readonly property real room: Math.max(220, (parent?.height ?? 720) - 280)

    function draw(asLight) {
        light = asLight
        view.prepareImage(asLight)
    }

    objectName: "yearImageDialog"
    title: "Resumen de " + view.year
    width: 460
    onAboutToShow: draw(!Tokens.dark)
    onOpened: save.forceActiveFocus(InputModality.reason)
    // The year on view can end up with nothing in it, its history gone.
    Connections {
        target: root.view
        enabled: root.visible
        function onChanged() { if (root.view.empty) root.close() }
    }

    Column {
        width: root.availableWidth
        spacing: 16

        Item {
            width: parent.width
            height: root.room

            Bone {
                anchors.centerIn: parent
                width: Math.min(parent.width, height * 0.8)
                height: parent.height
                radius: 12
                visible: picture.status !== Image.Ready
            }
            Image {
                id: picture
                anchors.fill: parent
                source: root.view.imageUrl
                asynchronous: true
                // The other theme takes its place at once, without a gap.
                retainWhileLoading: true
                fillMode: Image.PreserveAspectFit
                mipmap: true
                Accessible.role: Accessible.Graphic
                Accessible.name: "Imagen de " + root.view.year + " en anime"
            }
            Rectangle {
                anchors.centerIn: parent
                width: picture.paintedWidth
                height: picture.paintedHeight
                visible: picture.status === Image.Ready
                color: "transparent"
                border.width: 1
                border.color: Tokens.hairline
            }
        }
        ViewSwitch {
            anchors.horizontalCenter: parent.horizontalCenter
            name: "Tema de la imagen"
            options: [{ text: "Oscuro", value: false }, { text: "Claro", value: true }]
            value: root.light
            onChosen: value => root.draw(value)
        }
    }

    footer: DialogButtonBox {
        defaultButton: save
        Button {
            id: save
            text: "Guardar imagen"
            enabled: root.view.imageReady
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                file.currentFile = root.view.suggestedFile
                file.open()
            }
        }
        Button {
            text: "Copiar imagen"
            enabled: root.view.imageReady
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: root.view.copyImage()
        }
        Button {
            text: "Cerrar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }

    FileDialog {
        id: file
        title: "Guardar imagen"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "png"
        nameFilters: ["Imagen PNG (*.png)"]
        onAccepted: {
            root.view.saveImage(selectedFile)
            root.close()
        }
    }
}
