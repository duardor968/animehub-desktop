pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// What a new installation may want to settle before its first download, changed right here. All of
// it is in Ajustes too: put away, it does not come back.
ColumnLayout {
    id: root

    required property AppController app
    readonly property AppSettings settings: app.settings
    readonly property bool windows: Qt.platform.os === "windows"
    property bool hidden: String(settings.value("library/firstStepsHidden", false)) === "true"

    visible: !hidden
    spacing: 0
    Component.onCompleted: if (visible) app.storage.readDisk()

    RowLayout {
        Layout.fillWidth: true
        Layout.bottomMargin: 4

        PageHeading {
            Layout.fillWidth: true
            section: true
            title: "Primeros pasos"
        }
        Button {
            Layout.rightMargin: -6
            flat: true
            text: "Ocultar"
            Accessible.name: "Ocultar los primeros pasos"
            onClicked: {
                root.settings.setValue("library/firstStepsHidden", true)
                root.hidden = true
            }
        }
    }

    SettingRow {
        label: "Carpeta de descargas"
        detail: root.settings.nativeDownloadDirectory
        value: root.app.storage.freeText

        Button {
            text: "Cambiar…"
            Accessible.name: "Cambiar la carpeta de descargas"
            onClicked: folder.open()
        }
    }
    SettingRow {
        label: "Reproductor"

        ComboBox {
            id: player
            Layout.preferredWidth: 220
            model: root.settings.playerOptions
            textRole: "name"
            valueRole: "key"
            Accessible.name: "Reproductor"
            function sync() { currentIndex = Math.max(0, indexOfValue(root.settings.player)) }
            onModelChanged: sync()
            Component.onCompleted: sync()
            onActivated: root.settings.player = currentValue

            Connections {
                target: root.settings
                function onPlayerChanged() { player.sync() }
            }
        }
    }
    SettingRow {
        label: "Notificaciones"

        Switch {
            checked: root.settings.notifications
            Accessible.name: "Notificaciones"
            onToggled: {
                root.settings.notifications = checked
                checked = Qt.binding(() => root.settings.notifications)
            }
        }
    }
    SettingRow {
        // As Ajustes says it.
        visible: !root.settings.isolated
        label: (root.app.tray ? "Abrir en la bandeja al iniciar " : "Abrir al iniciar ")
               + (root.windows ? "Windows" : "sesión")

        Switch {
            checked: root.settings.startWithWindows
            Accessible.name: "Abrir al iniciar sesión"
            onToggled: {
                root.settings.startWithWindows = checked
                checked = Qt.binding(() => root.settings.startWithWindows)
            }
        }
    }

    FolderDialog {
        id: folder
        title: "Carpeta de descargas"
        currentFolder: (root.windows ? "file:///" : "file://") + root.settings.downloadDirectory
        onAccepted: root.app.changeDownloadFolder(root.app.localPath(selectedFolder))
    }
}
