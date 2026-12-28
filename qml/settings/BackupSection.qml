pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Dialogs
import AnimeHub
import AnimeHub.Controls

// Ajustes › Biblioteca › Copia de seguridad: saving the library, putting it back, and finding its
// videos again when they are in another folder or on another PC.
ColumnLayout {
    id: section
    objectName: "backupSection"

    required property AppController app
    property bool shown: false

    readonly property BackupView backup: app.backup
    readonly property bool idle: backup.activity === BackupView.None
    // What went wrong was asked here, not in one of the dialogs, which say it themselves.
    property bool askedHere: false

    function look() {
        if (!shown)
            return
        backup.refreshCopies()
        backup.refreshFiles()
    }
    // What the system's own dialogs answer.
    function saveIn(file: url) {
        askedHere = true
        backup.create(file)
    }
    function restoreFrom(file: url) {
        askedHere = false
        restoreDialog.check(file)
    }
    function searchIn(folder: url) {
        askedHere = false
        searchDialog.search(folder)
    }

    spacing: 0
    onShownChanged: look()
    Component.onCompleted: look()

    Connections {
        target: section.backup
        function onCreated(path) {
            section.app.message("Copia guardada en " + (Qt.platform.os === "windows" ? path.replace(/\//g, "\\") : path),
                                false)
            section.backup.refreshCopies()
        }
        function onLinked() {
            searchDialog.linked = true
            searchDialog.close()
        }
    }

    Label {
        Layout.fillWidth: true
        Layout.topMargin: 28
        Layout.bottomMargin: 4
        text: "Copia de seguridad"
        font.family: Tokens.display
        font.pixelSize: Tokens.subSize
        font.weight: Font.DemiBold
        Accessible.role: Accessible.Heading
    }

    SettingRow {
        readonly property bool failed: section.backup.automaticProblem !== ""

        label: "Crear una copia"
        info: section.backup.leftOutText
        detail: creating.visible ? "" : failed ? section.backup.automaticProblem : section.backup.automaticText
        detailColor: failed ? Tokens.warning : Tokens.muted
        sentence: true

        Working {
            id: creating
            active: section.backup.activity === BackupView.Creating
            text: section.backup.activityText
        }
        Button {
            highlighted: !creating.visible
            text: creating.visible ? "Cancelar" : "Crear copia…"
            onClicked: {
                if (creating.visible) {
                    section.backup.cancel()
                    return
                }
                saveDialog.selectedFile = section.backup.suggestedFile()
                saveDialog.open()
            }
        }
    }

    SettingRow {
        label: "Restaurar una copia"

        Button {
            id: restore
            text: "Restaurar…"
            enabled: section.idle
            onClicked: {
                section.askedHere = false
                section.backup.refreshCopies()
                restoreDialog.open()
            }
        }
    }

    SettingRow {
        label: "Episodios descargados"
        detail: section.backup.missingText
        detailColor: Tokens.warning
        sentence: true

        Bar {
            Button {
                id: finding
                text: "Buscar en este equipo…"
                Accessible.name: "Buscar tus episodios en este equipo"
                enabled: section.idle
                onClicked: folderDialog.open()
            }
            ToolButton {
                wanted: section.backup.missingEpisodes > 0
                display: AbstractButton.IconOnly
                icon.source: Theme.source(Theme.icon.cancel)
                icon.width: 14
                icon.height: 14
                text: "Descartar el aviso"
                onClicked: {
                    finding.forceActiveFocus(InputModality.reason)
                    section.backup.dismissMissing()
                }
            }
        }
    }

    SettingRow {
        visible: section.backup.linkedText !== ""
        label: section.backup.linkedText

        Bar {
            Button {
                id: undoLink
                text: "Deshacer"
                onVisibleChanged: if (visible && finding.activeFocus && searchDialog.linked) searchDialog.leave()
                enabled: section.idle
                onClicked: {
                    finding.forceActiveFocus(InputModality.reason)
                    section.askedHere = true
                    section.backup.undoLink()
                }
            }
            ToolButton {
                display: AbstractButton.IconOnly
                icon.source: Theme.source(Theme.icon.cancel)
                icon.width: 14
                icon.height: 14
                enabled: section.idle
                text: "Conservar los enlaces"
                onClicked: {
                    finding.forceActiveFocus(InputModality.reason)
                    section.backup.keepLink()
                }
            }
        }
    }

    Label {
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: section.askedHere && text !== ""
        text: section.backup.problem
        color: Tokens.danger
        wrapMode: Text.Wrap
        Accessible.role: Accessible.AlertMessage
    }

    Label {
        Layout.fillWidth: true
        Layout.topMargin: 16
        visible: text !== ""
        text: section.backup.portableText
        color: Tokens.muted
        font.pixelSize: Tokens.metaSize
        lineHeight: 1.2
        wrapMode: Text.Wrap
    }

    RestoreDialog {
        id: restoreDialog
        backup: section.backup
        onFileAsked: openDialog.open()
        onClosed: restore.forceActiveFocus(InputModality.reason)
    }
    EpisodeSearchDialog {
        id: searchDialog
        backup: section.backup
        downloads: section.app.settings.downloadDirectory
        onFolderAsked: folderDialog.open()
        // The keyboard goes to what takes back what was linked, which shows a moment later.
        property bool linked: false
        function leave() {
            (linked && undoLink.visible ? undoLink : finding).forceActiveFocus(InputModality.reason)
        }
        onAboutToShow: linked = false
        onClosed: leave()
    }

    FileDialog {
        id: saveDialog
        title: "Crear copia de seguridad"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "ahbackup"
        nameFilters: ["Copias de AnimeHub (*.ahbackup)"]
        onAccepted: section.saveIn(selectedFile)
    }
    FileDialog {
        id: openDialog
        title: "Elegir una copia de seguridad"
        nameFilters: ["Copias de AnimeHub (*.ahbackup)", "Todos los archivos (*)"]
        onAccepted: section.restoreFrom(selectedFile)
    }
    FolderDialog {
        id: folderDialog
        title: "Buscar episodios en"
        onAccepted: section.searchIn(selectedFolder)
    }
}
