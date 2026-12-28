pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Red: no proxy, the system's or one of the person's own, whose password goes to the
// system's store; what a SOCKS5 one does not cover, and a test of the connection.
SettingsPage {
    id: root
    objectName: "networkSettingsPage"

    readonly property ProxyView proxy: app.proxy

    property int selectedMode: ProxyView.System
    property int draftProtocol: ProxyView.Http
    property bool draftAuthEnabled: false
    property bool keepExistingPassword: false
    property bool syncing: false

    readonly property int parsedPort: {
        const trimmed = portField.text.trim()
        if (!/^[0-9]+$/.test(trimmed))
            return 0
        const value = Number.parseInt(trimmed, 10)
        return Number.isFinite(value) ? value : 0
    }

    readonly property bool manualInputsPlausible: hostField.text.trim().length > 0
                                                  && parsedPort >= 1 && parsedPort <= 65535
                                                  && (!draftAuthEnabled || userField.text.trim().length > 0)

    readonly property bool manualDirty: proxy.mode !== ProxyView.Manual
                                        || draftProtocol !== proxy.protocol
                                        || hostField.text.trim() !== proxy.host
                                        || parsedPort !== proxy.port
                                        || draftAuthEnabled !== proxy.authEnabled
                                        || (draftAuthEnabled && userField.text.trim() !== proxy.username)
                                        || (draftAuthEnabled && passField.text.length > 0)

    function syncDraftFromProxy() {
        root.syncing = true
        root.selectedMode = root.proxy.mode
        root.draftProtocol = root.proxy.protocol
        hostField.text = root.proxy.host
        portField.text = String(root.proxy.port)
        root.draftAuthEnabled = root.proxy.authEnabled
        userField.text = root.proxy.username
        passField.text = ""
        root.keepExistingPassword = root.proxy.hasStoredPassword
        root.syncing = false
    }

    function selectMode(targetMode) {
        if (targetMode === ProxyView.None) {
            root.selectedMode = ProxyView.None
            if (root.proxy.mode === ProxyView.None) {
                root.syncDraftFromProxy()
            } else {
                root.proxy.setMode(ProxyView.None)
            }
            return
        }
        if (targetMode === ProxyView.System) {
            root.selectedMode = ProxyView.System
            root.proxy.refreshSystemProxy()
            if (root.proxy.mode === ProxyView.System) {
                root.syncDraftFromProxy()
            } else {
                root.proxy.setMode(ProxyView.System)
            }
            return
        }
        root.selectedMode = ProxyView.Manual
        if (root.proxy.hasSavedManualConfig && root.proxy.mode !== ProxyView.Manual) {
            root.proxy.setMode(ProxyView.Manual)
        } else {
            root.proxy.clearFeedback()
        }
    }

    function saveManualDraft() {
        const proto = root.draftProtocol === ProxyView.Socks5 ? ProxyView.Socks5 : ProxyView.Http
        const keep = root.draftAuthEnabled && passField.text.length === 0 && root.keepExistingPassword
        root.proxy.saveManual(proto, hostField.text, root.parsedPort, root.draftAuthEnabled,
                              userField.text, passField.text, keep)
    }

    function runManualTest() {
        const proto = root.draftProtocol === ProxyView.Socks5 ? ProxyView.Socks5 : ProxyView.Http
        const keep = root.draftAuthEnabled && passField.text.length === 0 && root.keepExistingPassword
        root.proxy.testManualConnection(proto, hostField.text, root.parsedPort,
                                        root.draftAuthEnabled, userField.text, passField.text, keep)
    }

    onShownChanged: {
        if (shown) {
            proxy.refreshSystemProxy()
            syncDraftFromProxy()
        }
    }
    Component.onCompleted: syncDraftFromProxy()

    Connections {
        target: root.proxy
        function onConfigChanged() { root.syncDraftFromProxy() }
    }

    // aria2, which brings the downloads, takes no SOCKS5.
    component Socks5Notice: Notice {
        Layout.fillWidth: true
        Layout.topMargin: 10
        Layout.bottomMargin: 4
        text: "SOCKS5 se usa para el catálogo y las portadas. Las descargas van directas: su motor solo "
              + "admite proxy HTTP."
    }

    SettingRow {
        label: "Modo de proxy"
        info: "Se aplica al catálogo, las portadas y las descargas. Lo que no sale de este equipo, como "
              + "JDownloader local, nunca lo usa."
        below: true

        SegmentedControl {
            Accessible.name: "Modo de proxy"

            SegmentButton {
                objectName: "proxyModeNone"
                text: "Sin proxy"
                selected: root.selectedMode === ProxyView.None
                onClicked: root.selectMode(ProxyView.None)
            }
            SegmentButton {
                objectName: "proxyModeSystem"
                text: "Usar proxy del sistema"
                selected: root.selectedMode === ProxyView.System
                onClicked: root.selectMode(ProxyView.System)
            }
            SegmentButton {
                objectName: "proxyModeManual"
                text: "Proxy manual"
                selected: root.selectedMode === ProxyView.Manual
                onClicked: root.selectMode(ProxyView.Manual)
            }
        }
        Item { Layout.fillWidth: true }
    }

    SettingRow {
        visible: root.selectedMode === ProxyView.System
        label: "Proxy del sistema"
        detail: root.proxy.systemProxySummary

        Button {
            objectName: "proxySystemRefreshButton"
            text: "Volver a detectar"
            enabled: !root.proxy.testing
            Accessible.name: "Volver a detectar el proxy del sistema"
            onClicked: root.proxy.refreshSystemProxy()
        }
    }
    Socks5Notice { visible: root.selectedMode === ProxyView.System && root.proxy.aria2Socks5Warning }

    SettingRow {
        visible: root.selectedMode === ProxyView.Manual
        label: "Protocolo"
        divided: !manualNotice.visible

        SegmentedControl {
            Accessible.name: "Protocolo"

            SegmentButton {
                objectName: "proxyProtocolHttp"
                text: "HTTP"
                selected: root.draftProtocol === ProxyView.Http
                onClicked: {
                    root.draftProtocol = ProxyView.Http
                    root.proxy.clearFeedback()
                }
            }
            SegmentButton {
                objectName: "proxyProtocolSocks5"
                text: "SOCKS5"
                selected: root.draftProtocol === ProxyView.Socks5
                onClicked: {
                    root.draftProtocol = ProxyView.Socks5
                    root.proxy.clearFeedback()
                }
            }
        }
    }
    Socks5Notice {
        id: manualNotice
        objectName: "proxySocks5Warning"
        visible: root.selectedMode === ProxyView.Manual && root.draftProtocol === ProxyView.Socks5
        Layout.topMargin: 0
    }

    SettingRow {
        visible: root.selectedMode === ProxyView.Manual
        label: "Servidor y puerto"

        Bar {
            TextField {
                id: hostField
                objectName: "proxyHostField"
                width: 216 // with the port, as wide as the credentials under them
                placeholderText: "proxy.ejemplo.com"
                Accessible.name: "Servidor proxy"
                onTextEdited: if (!root.syncing) root.proxy.clearFeedback()
                onAccepted: if (saveManualButton.enabled) root.saveManualDraft()
            }
            TextField {
                id: portField
                objectName: "proxyPortField"
                width: 84
                placeholderText: "8080"
                horizontalAlignment: Text.AlignHCenter
                inputMethodHints: Qt.ImhDigitsOnly
                validator: IntValidator {
                    bottom: 1
                    top: 65535
                }
                Accessible.name: "Puerto del proxy"
                onTextEdited: if (!root.syncing) root.proxy.clearFeedback()
                onAccepted: if (saveManualButton.enabled) root.saveManualDraft()
            }
        }
    }

    SettingSwitch {
        objectName: "proxyAuthSwitch"
        visible: root.selectedMode === ProxyView.Manual
        label: "Requiere autenticación"
        on: root.draftAuthEnabled
        onSwitched: on => {
            root.draftAuthEnabled = on
            root.proxy.clearFeedback()
        }
    }

    SettingRow {
        visible: root.selectedMode === ProxyView.Manual && root.draftAuthEnabled
        label: "Credenciales"
        info: Qt.platform.os === "windows" ? "Se guardan en el Administrador de credenciales de Windows."
                                           : "Se guardan en el llavero del sistema."

        Bar {
            TextField {
                id: userField
                objectName: "proxyUserField"
                width: 150
                placeholderText: "Usuario"
                Accessible.name: "Usuario del proxy"
                onTextEdited: if (!root.syncing) root.proxy.clearFeedback()
                onAccepted: if (saveManualButton.enabled) root.saveManualDraft()
            }
            TextField {
                id: passField
                objectName: "proxyPasswordField"
                readonly property bool kept: root.proxy.hasStoredPassword && root.keepExistingPassword

                width: 150
                echoMode: TextInput.Password
                placeholderText: kept ? "Guardada" : "Contraseña"
                Accessible.name: "Contraseña del proxy"
                Accessible.description: kept ? "Guardada; vacía, se mantiene" : ""
                ToolTip.visible: kept && text.length === 0
                                 && (hovered || (activeFocus && InputModality.keyboard))
                ToolTip.delay: Tokens.tooltipDelay
                ToolTip.timeout: Tokens.tooltipTimeout
                ToolTip.text: "Déjala vacía para mantener la guardada"
                onTextEdited: if (!root.syncing) root.proxy.clearFeedback()
                onAccepted: if (saveManualButton.enabled) root.saveManualDraft()
            }
        }
    }

    Label {
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: root.selectedMode === ProxyView.Manual && root.proxy.validationError !== ""
        text: root.proxy.validationError
        color: Tokens.danger
        wrapMode: Text.Wrap
        Accessible.role: Accessible.AlertMessage
    }

    // The connection as chosen above, and how the last test of it went.
    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 16
        spacing: 8

        BusyIndicator {
            Layout.preferredWidth: 16
            Layout.preferredHeight: 16
            visible: root.proxy.testing
            running: visible
            Accessible.ignored: true
        }
        Glyph {
            visible: !root.proxy.testing && root.proxy.testState !== "idle"
            size: 14
            glyph: root.proxy.testState === "ok" ? Theme.icon.check : Theme.icon.warning
            color: root.proxy.testState === "ok" ? Tokens.success : Tokens.danger
        }
        Label {
            Layout.fillWidth: true
            text: root.proxy.testing ? "Probando conexión…" : root.proxy.testMessage
            color: root.proxy.testing ? Tokens.secondary
                   : root.proxy.testState === "ok" ? Tokens.success : Tokens.danger
            wrapMode: Text.Wrap
            Accessible.role: root.proxy.testState === "error" ? Accessible.AlertMessage
                                                              : Accessible.StaticText
        }
        Bar {
            Button {
                id: saveManualButton
                wanted: root.selectedMode === ProxyView.Manual
                highlighted: true
                objectName: "proxySaveButton"
                text: "Guardar"
                enabled: !root.proxy.testing && root.manualDirty && root.manualInputsPlausible
                Accessible.name: "Guardar el proxy manual"
                onClicked: root.saveManualDraft()
            }
            Button {
                objectName: "proxyTestButton"
                text: "Probar conexión"
                enabled: !root.proxy.testing
                onClicked: root.selectedMode === ProxyView.Manual ? root.runManualTest()
                                                                  : root.proxy.testConnection()
            }
        }
    }
}
