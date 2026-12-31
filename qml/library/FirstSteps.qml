pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The home of a library with nothing in it: from an anime to watching it, in order, each step with
// what it needs settled right here. All of it is in Ajustes too: put away, it does not come back.
ColumnLayout {
    id: root

    required property AppController app
    readonly property AppSettings settings: app.settings
    readonly property bool windows: Qt.platform.os === "windows"
    property bool hidden: String(settings.value("library/firstStepsHidden", false)) === "true"

    signal browseCatalog()

    component Step: Item {
        id: step

        property int number
        property string title
        property string detail
        default property alias controls: line.data

        Layout.fillWidth: true
        implicitHeight: 72
        Accessible.role: Accessible.Grouping
        Accessible.name: number + ". " + [title, detail].filter(part => part !== "").join(", ")

        Rectangle {
            id: badge
            anchors.verticalCenter: parent.verticalCenter
            width: 32
            height: 32
            radius: 16
            color: Tokens.layer(0.08)
            border.width: Tokens.outline
            border.color: Tokens.contrastInk

            Label {
                anchors.centerIn: parent
                text: step.number
                font.family: Tokens.display
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
        }
        Column {
            anchors.left: badge.right
            anchors.leftMargin: 16
            anchors.right: line.left
            anchors.rightMargin: 24
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            Label {
                width: parent.width
                text: step.title
                elide: Text.ElideRight
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
            Label {
                width: parent.width
                visible: text !== ""
                text: step.detail
                elide: Text.ElideMiddle
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
                ToolTip.visible: over.hovered && truncated
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: text
                HoverHandler { id: over }
            }
        }
        Row {
            id: line
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8
        }
        Rectangle {
            visible: step.number < 3
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: Tokens.hairline
        }
    }

    visible: !hidden
    spacing: 0
    Component.onCompleted: if (visible) app.storage.readDisk()

    PageHeading {
        Layout.fillWidth: true
        Layout.bottomMargin: 8
        title: "Tu biblioteca está vacía"

        Button {
            flat: true
            text: "Ocultar"
            Accessible.name: "Ocultar los primeros pasos"
            onClicked: {
                root.settings.setValue("library/firstStepsHidden", true)
                root.hidden = true
            }
        }
    }
    Step {
        number: 1
        title: "Añade un anime"

        Bar {
            Button {
                highlighted: true
                text: "Explorar el catálogo"
                onClicked: root.browseCatalog()
            }
            Button {
                text: "Buscar tus episodios…"
                Accessible.name: "Buscar tus episodios en este equipo"
                onClicked: episodesFolder.open()
            }
        }
    }
    Step {
        number: 2
        title: "Descarga sus episodios"
        detail: ["En " + root.settings.nativeDownloadDirectory, root.app.storage.freeText]
                .filter(part => part !== "").join(" · ")

        Button {
            text: "Cambiar…"
            Accessible.name: "Cambiar la carpeta de descargas"
            onClicked: folder.open()
        }
    }
    Step {
        number: 3
        title: "Míralos en tu reproductor"

        ComboBox {
            id: player
            width: 220
            model: root.settings.playerOptions.filter(
                       option => !option.header && (option.ready || option.key === root.settings.player))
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

    FolderDialog {
        id: folder
        title: "Carpeta de descargas"
        currentFolder: (root.windows ? "file:///" : "file://") + root.settings.downloadDirectory
        onAccepted: root.app.changeDownloadFolder(root.app.localPath(selectedFolder))
    }
    // Who comes from another PC, or lost the library, has the files already.
    FolderDialog {
        id: episodesFolder
        title: "Buscar episodios en"
        onAccepted: search.search(selectedFolder)
    }
    EpisodeSearchDialog {
        id: search
        backup: root.app.backup
        downloads: root.settings.downloadDirectory
        onFolderAsked: episodesFolder.open()
    }
    Connections {
        target: root.app.backup
        function onLinked() { search.close() }
    }
}
