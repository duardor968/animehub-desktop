import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Acerca de: this copy of AnimeHub, its versions, how it updates and what it is made of.
SettingsPage {
    id: page

    readonly property UpdateView updater: app.updater
    // Shipped next to AnimeHub.exe by the installer and the portable zip, not by a build.
    readonly property url licenseFile: app.settings.bundledFile("LICENSE.txt")
    readonly property url noticeFile: app.settings.bundledFile("THIRD-PARTY.txt")

    signal notesRequested()

    // Which copy it is, and the lines an issue asks for.
    RowLayout {
        Layout.fillWidth: true
        Layout.bottomMargin: 14
        spacing: 16

        Image {
            Layout.preferredWidth: 52
            Layout.preferredHeight: 52
            source: "qrc:/qt/qml/AnimeHub/assets/animehub.png"
            sourceSize: Qt.size(Math.ceil(52 * Screen.devicePixelRatio), Math.ceil(52 * Screen.devicePixelRatio))
            mipmap: true
            Accessible.ignored: true
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2

            Label {
                Layout.fillWidth: true
                text: "AnimeHub Desktop"
                font.family: Tokens.display
                font.pixelSize: Tokens.sectionSize
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            Label {
                Layout.fillWidth: true
                text: "Versión " + page.app.version + " · " + page.app.platformLabel
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                elide: Text.ElideRight
            }
        }
        Button {
            id: copy
            property bool copied: false
            text: copied ? "Copiado" : "Copiar información"
            Accessible.name: copied ? text : "Copiar información técnica"
            onClicked: {
                page.app.copyToClipboard(page.app.diagnosticsText())
                copied = true
                copiedTimer.restart()
            }
            Timer {
                id: copiedTimer
                interval: 2000
                onTriggered: copy.copied = false
            }
        }
    }

    UpdateSection {
        id: update
        updater: page.updater
        divided: !progress.visible

        // The download draws the line under the row.
        ProgressBar {
            id: progress
            parent: update
            visible: page.updater.downloading
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            value: page.updater.progress
            Accessible.name: "Descarga de la actualización"
        }
    }

    SettingRow {
        id: updates
        label: "Actualizaciones"
        // A profile opened with --data-dir never updates.
        unavailable: page.app.settings.isolated ? "No disponible en un perfil de prueba" : ""

        SettingChoice {
            model: ["Automáticas", "Solo avisar", "Manuales"]
            syncedIndex: page.app.settings.updateMode
            onActivated: index => page.app.settings.updateMode = index
            Accessible.name: updates.label
        }
    }

    SettingRow {
        objectName: "aboutReleaseNotesRow"
        label: "Novedades"

        RowLayout {
            objectName: "aboutUnreadIndicator"
            visible: page.updater.hasUnreadReleaseNotes
            Layout.rightMargin: 4
            spacing: 7

            Rectangle {
                Layout.preferredWidth: 7
                Layout.preferredHeight: 7
                radius: 3.5
                color: Tokens.accent
            }
            Label {
                text: page.updater.unreadReleaseBadge
                color: Tokens.accentText
                font.weight: Font.DemiBold
            }
        }
        Button {
            text: "Ver"
            Accessible.name: "Ver las novedades"
                             + (page.updater.unreadReleaseBadge !== "" ? ", " + page.updater.unreadReleaseBadge : "")
            onClicked: page.notesRequested()
        }
    }

    SettingSwitch {
        label: "Mostrar las novedades al actualizar"
        on: page.app.settings.autoOpenReleaseNotes
        onSwitched: on => page.app.settings.autoOpenReleaseNotes = on
    }

    SettingRow {
        label: "Carpeta de datos"
        detail: page.nativePath(page.app.dataDirectory)

        Button {
            text: "Abrir"
            Accessible.name: "Abrir la carpeta de datos"
            onClicked: page.app.openDataDirectory()
        }
    }

    SettingRow {
        label: "Repositorio en GitHub"
        detail: page.app.homepageUrl.toString().replace(/^https?:\/\//, "")

        Button {
            text: "Abrir"
            Accessible.name: "Abrir el repositorio en GitHub"
            onClicked: page.app.openUrl(page.app.homepageUrl)
        }
    }

    SettingRow {
        label: "Informar de un error"
        detail: "En GitHub"

        Button {
            text: "Abrir"
            Accessible.name: "Informar de un error en GitHub"
            onClicked: page.app.openUrl(page.app.issuesUrl)
        }
    }

    // On Linux aria2 and mpv are the system's: they have no version of their own here.
    SettingRow {
        label: "Motores y licencias"
        sentence: true
        detail: ["Qt " + page.app.qtVersion,
                 page.app.aria2Version !== "" ? "aria2 " + page.app.aria2Version : "aria2 del sistema",
                 page.app.mpvVersion !== "" ? "mpv " + page.app.mpvVersion : "mpv del sistema",
                 "SQLite " + page.app.sqliteVersion, "GNU GPL 3.0 o posterior"].join(" · ")

        Bar {
            Button {
                wanted: page.licenseFile.toString() !== ""
                text: "Licencia"
                Accessible.name: "Ver la licencia"
                onClicked: page.app.openUrl(page.licenseFile)
            }
            Button {
                wanted: page.noticeFile.toString() !== ""
                text: "Terceros"
                Accessible.name: "Ver las licencias de terceros"
                onClicked: page.app.openUrl(page.noticeFile)
            }
        }
    }
}
