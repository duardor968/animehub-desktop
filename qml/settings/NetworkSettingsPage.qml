pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Red: 3-mode proxy selector (Directo / Sistema / Manual) with OS keyring credentials,
// honest SOCKS5 aria2c limitation notice, and live connection test. Sized to fit without vertical
// scrolling at 1100x720 (even with Manual + SOCKS5 + Auth + feedback) and degrade cleanly to 820x600.
ColumnLayout {
    id: root
    objectName: "networkSettingsPage"

    required property ProxyView proxy

    readonly property bool windows: Qt.platform.os === "windows"
    readonly property bool narrow: width > 0 && width < 520
    readonly property int pairWidth: narrow ? 264 : 336
    readonly property int portWidth: narrow ? 74 : 84
    readonly property int hostWidth: pairWidth - portWidth - 16
    readonly property int userWidth: narrow ? 112 : 126
    readonly property int passWidth: pairWidth - userWidth - 8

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

    // Called by SettingsDialog each time Ajustes › Red comes into view.
    function refresh() {
        root.proxy.refreshSystemProxy()
        root.syncDraftFromProxy()
    }

    function syncDraftFromProxy() {
        root.syncing = true
        root.selectedMode = root.proxy.mode
        root.draftProtocol = root.proxy.protocol
        hostField.text = root.proxy.host
        portField.text = String(root.proxy.port)
        root.draftAuthEnabled = root.proxy.authEnabled
        authCheck.checked = root.proxy.authEnabled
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

    spacing: 0

    Component.onCompleted: root.syncDraftFromProxy()

    Connections {
        target: root.proxy
        function onConfigChanged() {
            root.syncDraftFromProxy()
        }
    }

    component Mode: SegmentButton {
        property bool equalWeight: true

        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.preferredWidth: equalWeight ? 1 : -1
        horizontalPadding: equalWeight ? 13 : 8
        ToolTip.visible: hovered && truncated
        ToolTip.delay: Theme.tooltipDelay
        ToolTip.timeout: Theme.tooltipTimeout
        ToolTip.text: text
    }

    // Compact horizontal setting row matching SettingRow's hairline grammar without extra height.
    component CompactRow: Item {
        id: rowItem

        property string label
        property string detail: ""
        property bool divider: true
        default property alias control: slot.data

        Layout.fillWidth: true
        implicitHeight: Math.max(rowItem.detail !== "" ? 48 : 42,
                                 Math.max(labelCol.implicitHeight, slot.implicitHeight) + 10)

        RowLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 12

            ColumnLayout {
                id: labelCol
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 1

                Label {
                    Layout.fillWidth: true
                    text: rowItem.label
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                }

                Label {
                    id: rowDetail
                    Layout.fillWidth: true
                    visible: rowItem.detail !== ""
                    text: rowItem.detail
                    textFormat: Text.PlainText
                    color: Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    elide: Text.ElideRight

                    HoverHandler { id: detailHover }
                    ToolTip.visible: detailHover.hovered && rowDetail.truncated
                    ToolTip.delay: Theme.tooltipDelay
                    ToolTip.timeout: Theme.tooltipTimeout
                    ToolTip.text: rowDetail.text
                }
            }

            RowLayout {
                id: slot
                Layout.alignment: Qt.AlignVCenter | Qt.AlignRight
                spacing: 8
            }
        }

        Rectangle {
            visible: rowItem.divider
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: Tokens.hairline
        }
    }

    // Inline amber notice for aria2c's lack of SOCKS5 support.
    component Socks5WarningBanner: Rectangle {
        id: banner

        Layout.fillWidth: true
        implicitHeight: warnRow.implicitHeight + 14
        radius: 10
        color: Tokens.contrast ? "transparent" : Qt.alpha(Tokens.warning, 0.11)
        border.width: 1
        border.color: Tokens.contrast ? Tokens.hairline : Qt.alpha(Tokens.warning, 0.34)
        Accessible.role: Accessible.AlertMessage
        Accessible.name: warnText.text

        RowLayout {
            id: warnRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            spacing: 8

            Glyph {
                Layout.alignment: Qt.AlignVCenter
                glyph: Theme.icon.warning
                size: 14
                color: Tokens.warning
            }

            Label {
                id: warnText
                Layout.fillWidth: true
                text: "SOCKS5 se usará para el catálogo y las portadas. Las descargas irán directas: "
                      + "su motor solo admite proxy HTTP."
                textFormat: Text.PlainText
                font.pixelSize: Tokens.metaSize
                wrapMode: Text.Wrap
                lineHeight: 1.25
                Accessible.ignored: true
            }
        }
    }

    // Live connection test feedback line shared across all three modes.
    component TestStatusLine: RowLayout {
        id: statusLine

        required property ProxyView proxy

        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: 6

        BusyIndicator {
            id: statusBusy
            Layout.preferredWidth: 16
            Layout.preferredHeight: 16
            Layout.alignment: Qt.AlignVCenter
            visible: statusLine.proxy.testing
            running: statusBusy.visible
            Accessible.ignored: true
        }

        Glyph {
            Layout.alignment: Qt.AlignVCenter
            visible: !statusLine.proxy.testing && statusLine.proxy.testState !== "idle"
            size: 13
            glyph: statusLine.proxy.testState === "ok" ? Theme.icon.check : Theme.icon.warning
            color: statusLine.proxy.testState === "ok" ? Tokens.success : Tokens.danger
        }

        Label {
            id: statusLabel
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.alignment: Qt.AlignVCenter
            visible: statusLine.proxy.testing || statusLine.proxy.testMessage !== ""
            text: statusLine.proxy.testing ? "Probando conexión…" : statusLine.proxy.testMessage
            textFormat: Text.PlainText
            color: statusLine.proxy.testing ? Tokens.accentText
                   : statusLine.proxy.testState === "ok" ? Tokens.success : Tokens.danger
            font.pixelSize: Tokens.metaSize
            font.weight: Font.Medium
            elide: Text.ElideRight
            Accessible.role: statusLine.proxy.testState === "error"
                             ? Accessible.AlertMessage : Accessible.StaticText

            HoverHandler { id: statusHover }
            ToolTip.visible: statusHover.hovered && statusLabel.truncated
            ToolTip.delay: Theme.tooltipDelay
            ToolTip.timeout: Theme.tooltipTimeout
            ToolTip.text: statusLabel.text
        }
    }

    // Top 3-way segmented mode selector.
    ColumnLayout {
        Layout.fillWidth: true
        Layout.bottomMargin: 10
        spacing: 7

        Label {
            Layout.fillWidth: true
            text: "Modo de proxy"
            textFormat: Text.PlainText
            color: Tokens.muted
            font.weight: Font.DemiBold
        }

        SegmentedControl {
            Layout.fillWidth: true
            Accessible.name: "Modo de proxy"

            Mode {
                objectName: "proxyModeNone"
                text: "Sin proxy (directo)"
                selected: root.selectedMode === ProxyView.None
                equalWeight: !root.narrow
                onClicked: root.selectMode(ProxyView.None)
            }

            Mode {
                objectName: "proxyModeSystem"
                text: "Usar proxy del sistema"
                selected: root.selectedMode === ProxyView.System
                equalWeight: !root.narrow
                onClicked: root.selectMode(ProxyView.System)
            }

            Mode {
                objectName: "proxyModeManual"
                text: "Proxy manual"
                selected: root.selectedMode === ProxyView.Manual
                equalWeight: !root.narrow
                onClicked: root.selectMode(ProxyView.Manual)
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: Tokens.hairline
    }

    // Mode 1: Sin proxy (directo)
    ColumnLayout {
        visible: root.selectedMode === ProxyView.None
        Layout.fillWidth: true
        Layout.topMargin: 12
        spacing: 10

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: noneCardRow.implicitHeight + 24
            radius: 10
            color: Tokens.layer(0.045)
            border.width: 1
            border.color: Tokens.hairline

            RowLayout {
                id: noneCardRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 12

                Rectangle {
                    Layout.preferredWidth: 9
                    Layout.preferredHeight: 9
                    Layout.alignment: Qt.AlignVCenter
                    radius: 5
                    color: Tokens.muted
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Label {
                        Layout.fillWidth: true
                        text: "Conexión directa"
                        textFormat: Text.PlainText
                        font.weight: Font.DemiBold
                    }

                    Label {
                        Layout.fillWidth: true
                        text: "El catálogo, las portadas y las descargas se conectan sin proxy."
                        textFormat: Text.PlainText
                        color: Tokens.muted
                        font.pixelSize: Tokens.metaSize
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            TestStatusLine { proxy: root.proxy }

            Button {
                objectName: "proxyNoneTestButton"
                text: "Probar conexión"
                enabled: !root.proxy.testing
                Accessible.name: "Probar conexión directa"
                onClicked: root.proxy.testConnection()
            }
        }
    }

    // Mode 2: Usar proxy del sistema
    ColumnLayout {
        visible: root.selectedMode === ProxyView.System
        Layout.fillWidth: true
        Layout.topMargin: 12
        spacing: 10

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: sysCardRow.implicitHeight + 24
            radius: 10
            color: Tokens.layer(0.045)
            border.width: 1
            border.color: Tokens.hairline

            RowLayout {
                id: sysCardRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 12

                Rectangle {
                    Layout.preferredWidth: 9
                    Layout.preferredHeight: 9
                    Layout.alignment: Qt.AlignVCenter
                    radius: 5
                    color: root.proxy.systemProxyActive ? Tokens.success : Tokens.muted
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Label {
                        Layout.fillWidth: true
                        text: root.proxy.systemProxyActive
                              ? (root.windows ? "Proxy detectado en Windows"
                                              : "Proxy detectado en el sistema")
                              : "Proxy del sistema"
                        textFormat: Text.PlainText
                        font.weight: Font.DemiBold
                    }

                    Label {
                        id: sysSummaryLabel
                        Layout.fillWidth: true
                        text: root.proxy.systemProxySummary
                        textFormat: Text.PlainText
                        color: root.proxy.systemProxyActive ? Tokens.accentText : Tokens.muted
                        elide: Text.ElideMiddle

                        HoverHandler { id: sysSummaryHover }
                        ToolTip.visible: sysSummaryHover.hovered && sysSummaryLabel.truncated
                        ToolTip.delay: Theme.tooltipDelay
                        ToolTip.timeout: Theme.tooltipTimeout
                        ToolTip.text: sysSummaryLabel.text
                    }

                    Label {
                        Layout.fillWidth: true
                        Layout.topMargin: 2
                        text: "Se aplica al catálogo, las portadas y las descargas."
                        textFormat: Text.PlainText
                        color: Tokens.muted
                        font.pixelSize: Tokens.metaSize
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        Socks5WarningBanner {
            visible: root.proxy.aria2Socks5Warning
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            TestStatusLine { proxy: root.proxy }

            Button {
                objectName: "proxySystemRefreshButton"
                text: "Actualizar"
                icon.source: Theme.source(Theme.icon.retry)
                enabled: !root.proxy.testing
                Accessible.name: "Actualizar proxy del sistema"
                onClicked: root.proxy.refreshSystemProxy()
            }

            Button {
                objectName: "proxySystemTestButton"
                text: "Probar conexión"
                enabled: !root.proxy.testing
                Accessible.name: "Probar conexión con el proxy del sistema"
                onClicked: root.proxy.testConnection()
            }
        }
    }

    // Mode 3: Proxy manual
    ColumnLayout {
        visible: root.selectedMode === ProxyView.Manual
        Layout.fillWidth: true
        spacing: 0

        CompactRow {
            label: "Protocolo"

            SegmentedControl {
                Layout.preferredWidth: 184
                Accessible.name: "Protocolo de proxy"

                Mode {
                    objectName: "proxyProtocolHttp"
                    text: "HTTP"
                    selected: root.draftProtocol === ProxyView.Http
                    onClicked: {
                        root.draftProtocol = ProxyView.Http
                        root.proxy.clearFeedback()
                    }
                }

                Mode {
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

        Socks5WarningBanner {
            objectName: "proxySocks5Warning"
            Layout.topMargin: 6
            Layout.bottomMargin: 2
            visible: root.draftProtocol === ProxyView.Socks5
        }

        CompactRow {
            label: "Servidor y puerto"

            RowLayout {
                spacing: 6

                TextField {
                    id: hostField
                    objectName: "proxyHostField"
                    Layout.preferredWidth: root.hostWidth
                    placeholderText: "proxy.ejemplo.com"
                    selectByMouse: true
                    Accessible.name: "Servidor proxy"
                    onTextEdited: if (!root.syncing) root.proxy.clearFeedback()
                    onAccepted: if (saveManualButton.enabled) root.saveManualDraft()
                }

                Label {
                    text: ":"
                    textFormat: Text.PlainText
                    color: Tokens.muted
                    Accessible.ignored: true
                }

                TextField {
                    id: portField
                    objectName: "proxyPortField"
                    Layout.preferredWidth: root.portWidth
                    placeholderText: "8080"
                    horizontalAlignment: Text.AlignRight
                    selectByMouse: true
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

        CompactRow {
            label: "Autenticación"

            CheckBox {
                id: authCheck
                objectName: "proxyAuthCheck"
                text: "Requiere autenticación"
                Accessible.name: authCheck.text
                Keys.onReturnPressed: event => {
                    event.accepted = true
                    authCheck.click()
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true
                    authCheck.click()
                }
                onToggled: {
                    root.draftAuthEnabled = authCheck.checked
                    if (!root.syncing)
                        root.proxy.clearFeedback()
                }
            }
        }

        CompactRow {
            visible: root.draftAuthEnabled
            label: "Credenciales"
            detail: root.windows ? "Administrador de credenciales de Windows"
                                 : "Llavero del sistema (Secret Service)"

            RowLayout {
                spacing: 8

                TextField {
                    id: userField
                    objectName: "proxyUserField"
                    Layout.preferredWidth: root.userWidth
                    placeholderText: "Usuario"
                    selectByMouse: true
                    Accessible.name: "Usuario del proxy"
                    onTextEdited: if (!root.syncing) root.proxy.clearFeedback()
                    onAccepted: if (saveManualButton.enabled) root.saveManualDraft()
                }

                TextField {
                    id: passField
                    objectName: "proxyPasswordField"
                    Layout.preferredWidth: root.passWidth
                    echoMode: TextInput.Password
                    selectByMouse: true
                    placeholderText: root.proxy.hasStoredPassword && root.keepExistingPassword
                                     ? "Guardada (dejar vacía para mantener)" : "Contraseña"
                    Accessible.name: "Contraseña del proxy"
                    ToolTip.visible: passField.hovered && passField.text.length === 0
                                     && root.proxy.hasStoredPassword && root.keepExistingPassword
                    ToolTip.delay: Theme.tooltipDelay
                    ToolTip.timeout: Theme.tooltipTimeout
                    ToolTip.text: "Guardada en el almacén de credenciales; déjala vacía para mantenerla."
                    onTextEdited: if (!root.syncing) root.proxy.clearFeedback()
                    onAccepted: if (saveManualButton.enabled) root.saveManualDraft()
                }
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.topMargin: 6
            visible: root.proxy.validationError !== ""
            text: root.proxy.validationError
            textFormat: Text.PlainText
            color: Tokens.danger
            font.pixelSize: Tokens.metaSize
            wrapMode: Text.Wrap
            Accessible.role: Accessible.AlertMessage
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 10
            spacing: 8

            TestStatusLine { proxy: root.proxy }

            Button {
                objectName: "proxyTestButton"
                text: "Probar conexión"
                enabled: !root.proxy.testing
                Accessible.name: "Probar conexión con el proxy manual"
                onClicked: root.runManualTest()
            }

            Button {
                id: saveManualButton
                highlighted: true
                objectName: "proxySaveButton"
                text: "Guardar"
                enabled: !root.proxy.testing && root.manualDirty && root.manualInputsPlausible
                Accessible.name: "Guardar configuración del proxy manual"
                onClicked: root.saveManualDraft()
            }
        }
    }

    // Footer loopback notice across all modes.
    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 12
        spacing: 6

        Glyph {
            Layout.alignment: Qt.AlignVCenter
            glyph: Theme.icon.info
            size: 12
            color: Tokens.muted
        }

        Label {
            Layout.fillWidth: true
            text: "Lo que no sale de este equipo, como JDownloader local, nunca usa el proxy."
            textFormat: Text.PlainText
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
            wrapMode: Text.Wrap
        }
    }
}
