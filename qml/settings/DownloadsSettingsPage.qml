pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Descargas: where they go, how fast, from which servers and through JDownloader.
SettingsPage {
    id: page

    readonly property AppSettings settings: app.settings
    readonly property JDownloaderView jd: app.jdownloader
    // How JDownloader is reached, if it is used at all.
    readonly property bool jdUsed: settings.jdownloader !== AppSettings.Off
    readonly property bool jdAccount: settings.jdownloader === AppSettings.Remote
    readonly property bool jdLocal: settings.jdownloader === AppSettings.Local

    onShownChanged: if (shown) app.storage.readDisk()

    // Some of the servers, and why the ones that cannot be used cannot, on the same line.
    component Servers: Flow {
        id: servers

        required property bool direct
        readonly property var list: page.settings.providerSwitches.filter(entry => entry.direct === direct)
        readonly property var stuck: list.filter(entry => entry.reason !== "")

        Layout.fillWidth: true
        // The boxes' own margin, for the first one to begin where the text does.
        leftPadding: -6
        spacing: 6

        // By number: a box that changes is the same one, with the keyboard still on it.
        Repeater {
            model: servers.list.length

            // One that cannot be used is still a stop for the keyboard, which hears why: a disabled
            // control takes no focus itself.
            Item {
                id: provider
                required property int index
                readonly property var entry: servers.list[index]

                implicitWidth: box.implicitWidth
                implicitHeight: box.implicitHeight
                activeFocusOnTab: !box.enabled
                Accessible.role: Accessible.CheckBox
                Accessible.name: entry.name
                Accessible.description: entry.reason
                Accessible.checkable: true
                Accessible.checked: entry.checked
                Accessible.ignored: box.enabled

                CheckBox {
                    id: box
                    property bool synced: provider.entry.checked

                    anchors.fill: parent
                    text: provider.entry.name
                    enabled: provider.entry.enabled
                    Component.onCompleted: checked = synced
                    onSyncedChanged: checked = synced
                    onToggled: page.settings.setProviderEnabled(provider.entry.key, checked)
                }
                FocusRing { target: provider; radiusInside: 6 }
            }
        }
        Label {
            visible: servers.stuck.length > 0
            height: 32
            leftPadding: 8
            verticalAlignment: Text.AlignVCenter
            text: servers.direct ? servers.stuck[0]?.reason ?? "" : "Necesitan JDownloader"
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
        }
    }

    // The path under the name: it has the row's width, and the buttons keep their column.
    SettingRow {
        label: "Carpeta"
        detail: page.settings.nativeDownloadDirectory
        value: page.app.storage.freeText

        Bar {
            Button {
                text: "Abrir"
                onClicked: if (!page.app.openDownloadFolder()) page.app.message("La carpeta de descargas no está disponible.", true)
                Accessible.name: "Abrir la carpeta de descargas"
            }
            Button {
                // A profile opened with --data-dir keeps its downloads inside it.
                enabled: !page.settings.isolated
                text: "Cambiar…"
                onClicked: folderDialog.open()
                Accessible.name: "Cambiar la carpeta de descargas"
            }
        }
    }

    SettingRow {
        label: "Límite de velocidad"

        NativeSpeedLimit {
            settings: page.settings
        }
    }

    SettingRow {
        id: adding
        label: "Al añadir descargas"
        info: "Los episodios nuevos que se descargan solos empiezan siempre."

        SettingChoice {
            model: ["Empezar", "Dejar para más tarde"]
            syncedIndex: page.settings.enqueueStartsQueue ? 0 : 1
            onActivated: index => page.settings.enqueueStartsQueue = index === 0
            Accessible.name: adding.label
        }
    }

    SettingRow {
        id: parallel
        label: "Descargas paralelas"

        SpinBox {
            property int synced: page.settings.maxConcurrent
            from: 1
            to: 6
            Component.onCompleted: value = synced
            onSyncedChanged: if (value !== synced) value = synced
            onValueModified: page.settings.maxConcurrent = value
            Accessible.name: parallel.label
        }
    }

    SettingRow {
        id: episodes
        label: "Episodios en Descargas"

        SettingChoice {
            model: ["Miniaturas", "Compacta"]
            syncedIndex: page.settings.downloadEpisodesStyle === "compact" ? 1 : 0
            onActivated: index => page.settings.downloadEpisodesStyle = index === 1 ? "compact" : "cards"
            Accessible.name: episodes.label
        }
    }

    SettingRow {
        id: audio
        label: "Audio"

        SettingChoice {
            model: ["Subtitulado", "Doblado"]
            syncedIndex: page.settings.dubbed ? 1 : 0
            onActivated: index => page.settings.dubbed = index === 1
            Accessible.name: audio.label
        }
    }

    SettingRow {
        id: preferred
        label: "Servidor preferido"

        SettingChoice {
            readonly property var keys: ["MEGA", "PIXELDRAIN", "TRANSFERIT"]
            model: ["MEGA", "Pixeldrain", "transfer.it"]
            syncedIndex: Math.max(0, keys.indexOf(page.settings.providerOrder[0]))
            onActivated: index => page.settings.providerOrder =
                         [keys[index]].concat(keys.filter((key, at) => at !== index))
            Accessible.name: preferred.label
        }
    }

    // As the web's preferences: which servers episodes come from.
    SettingRow {
        label: "Servidores"
        below: true

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            Servers { direct: true }
            Servers { direct: false }
        }
    }

    // MP4Upload and 1Fichier only download through it.
    SettingRow {
        id: jdownloader
        label: "JDownloader"
        info: "Descarga MP4Upload y 1Fichier, que AnimeHub no descarga, en la carpeta de AnimeHub; "
              + "su progreso se ve igual en Descargas."

        SettingChoice {
            model: ["No usar", "En este equipo", "Por MyJDownloader"]
            syncedIndex: page.settings.jdownloader
            onActivated: index => page.settings.jdownloader = index
            Accessible.name: jdownloader.label
        }
    }

    SettingRow {
        visible: page.jdUsed
        label: "MEGA, Pixeldrain y transfer.it"
        info: "AnimeHub los descarga por su cuenta. Con JDownloader, todas las descargas pasan por él."

        SettingChoice {
            model: ["Con AnimeHub", "Con JDownloader"]
            syncedIndex: page.settings.preferredJDownloader ? 1 : 0
            onActivated: index => page.settings.preferredJDownloader = index === 1
            Accessible.name: "Descargar MEGA, Pixeldrain y transfer.it"
        }
    }

    SettingRow {
        visible: page.jdLocal
        label: "Dirección local"

        SettingField {
            text: page.settings.jdEndpoint
            onEditingFinished: {
                page.settings.jdEndpoint = text
                text = page.settings.jdEndpoint
            }
            Accessible.name: "Dirección local de JDownloader"
        }
    }

    SettingRow {
        visible: page.jdAccount
        label: "Cuenta de MyJDownloader"
        value: page.jd.account

        // Signed out: the sign-in, in place.
        ColumnLayout {
            visible: page.jd.account === ""
            spacing: 8

            SettingField {
                id: email
                placeholderText: "Correo"
                inputMethodHints: Qt.ImhEmailCharactersOnly
                Accessible.name: "Correo de MyJDownloader"
            }
            SettingField {
                id: password
                placeholderText: "Contraseña"
                echoMode: TextInput.Password
                Accessible.name: "Contraseña de MyJDownloader"
                onAccepted: if (signIn.enabled) signIn.click()
            }
            Button {
                id: signIn
                highlighted: true
                Layout.alignment: Qt.AlignRight
                text: "Conectar"
                enabled: !page.jd.busy && email.text.trim() !== "" && password.text !== ""
                onClicked: {
                    page.jd.connectAccount(email.text, password.text)
                    password.text = ""
                }
                Accessible.name: "Conectar MyJDownloader"
            }
        }
        BusyIndicator {
            Layout.preferredWidth: 20
            Layout.preferredHeight: 20
            running: page.jd.busy
            visible: running
        }
        Button {
            visible: page.jd.account !== ""
            text: "Desconectar"
            onClicked: page.jd.disconnectAccount()
            Accessible.name: "Desconectar MyJDownloader"
        }
    }

    SettingRow {
        visible: page.jdAccount && page.jd.devices.length > 0
        label: "Equipo"

        SettingChoice {
            textRole: "name"
            valueRole: "id"
            model: page.jd.devices
            syncedIndex: model && count > 0 ? Math.max(0, indexOfValue(page.settings.jdownloaderDevice)) : -1
            onActivated: page.settings.jdownloaderDevice = currentValue
            Accessible.name: "Equipo con JDownloader"
        }
    }

    SettingRow {
        visible: page.jdUsed
        label: "Aplicación JDownloader"
        detail: page.settings.jdExecutable ? page.nativePath(page.settings.jdExecutable) : "Sin elegir"

        Bar {
            Button {
                wanted: page.settings.jdExecutable !== ""
                text: "Abrir"
                onClicked: page.jd.launch()
                Accessible.name: "Abrir JDownloader"
            }
            Button {
                text: "Elegir…"
                onClicked: jdFile.open()
                Accessible.name: "Elegir la aplicación JDownloader"
            }
        }
    }

    Label {
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: page.jdUsed && page.jd.problem !== ""
        text: page.jd.problem
        color: Tokens.danger
        wrapMode: Text.Wrap
        Accessible.role: Accessible.AlertMessage
    }

    FolderDialog {
        id: folderDialog
        title: "Carpeta de descargas"
        // A Windows path starts with its drive, a Linux one with its "/".
        currentFolder: (Qt.platform.os === "windows" ? "file:///" : "file://") + page.settings.downloadDirectory
        onAccepted: page.app.changeDownloadFolder(page.app.localPath(selectedFolder))
    }
    FileDialog {
        id: jdFile
        title: "Elegir JDownloader"
        // On Linux JDownloader2 is a script without an extension.
        nameFilters: Qt.platform.os === "windows" ? ["Aplicaciones (*.exe)"] : []
        onAccepted: page.settings.jdExecutable = page.app.localPath(selectedFile)
    }
}
