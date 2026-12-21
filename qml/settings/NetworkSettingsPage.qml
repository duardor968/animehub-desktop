pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import AnimeHub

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

    // Accessible segmented toggle button without `checkable: true` + `checked:` binding hazard.
    component SegmentButton: AbstractButton {
        id: seg

        property bool selected: false
        property bool equalWeight: true

        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.preferredWidth: seg.equalWeight ? 1 : -1
        implicitHeight: 28
        z: seg.activeFocus ? 2 : (seg.selected ? 1 : 0)
        leftPadding: 10
        rightPadding: 10
        topPadding: 0
        bottomPadding: 0
        checkable: false
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        activeFocusOnTab: true
        Accessible.role: Accessible.RadioButton
        Accessible.name: seg.text
        Accessible.checkable: true
        Accessible.checked: seg.selected
        Accessible.onPressAction: seg.click()
        Keys.onReturnPressed: event => {
            event.accepted = true
            seg.click()
        }
        Keys.onEnterPressed: event => {
            event.accepted = true
            seg.click()
        }
        ToolTip.visible: seg.hovered && segLabel.truncated
        ToolTip.delay: Theme.tooltipDelay
        ToolTip.timeout: Theme.tooltipTimeout
        ToolTip.text: seg.text

        background: Rectangle {
            radius: Theme.radiusSm
            color: seg.selected ? Theme.raised
                   : seg.down ? Theme.pressSubtle
                   : seg.hovered ? Theme.hoverSubtle : "transparent"
            border.width: seg.selected ? 1 : 0
            border.color: Qt.rgba(Theme.accentText.r, Theme.accentText.g, Theme.accentText.b, 0.36)

            Rectangle {
                visible: seg.selected
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.leftMargin: 1
                anchors.rightMargin: 1
                anchors.bottomMargin: 1
                height: 2
                radius: 1
                color: Theme.accent
            }
        }

        contentItem: Label {
            id: segLabel
            text: seg.text
            textFormat: Text.PlainText
            color: seg.selected || seg.hovered ? Theme.ink : Theme.muted
            font.pixelSize: Theme.caption
            font.weight: seg.selected ? Font.DemiBold : Font.Medium
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            Accessible.ignored: true
        }

        FocusFrame {
            visible: seg.activeFocus && InputModality.keyboard
            radiusInside: Theme.radiusSm
        }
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
                    color: Theme.ink
                    font.pixelSize: Theme.body
                    elide: Text.ElideRight
                }

                Label {
                    id: rowDetail
                    Layout.fillWidth: true
                    visible: rowItem.detail !== ""
                    text: rowItem.detail
                    textFormat: Text.PlainText
                    color: Theme.muted
                    font.pixelSize: Theme.micro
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
            color: Theme.stroke
        }
    }

    // Inline amber Fluent InfoBar for aria2c's lack of SOCKS5 support.
    component Socks5WarningBanner: Rectangle {
        id: banner

        Layout.fillWidth: true
        implicitHeight: warnRow.implicitHeight + 14
        radius: Theme.radius
        color: Qt.rgba(Theme.warning.r, Theme.warning.g, Theme.warning.b, 0.11)
        border.width: 1
        border.color: Qt.rgba(Theme.warning.r, Theme.warning.g, Theme.warning.b, 0.34)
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
                color: Theme.warning
            }

            Label {
                id: warnText
                Layout.fillWidth: true
                text: "aria2c solo admite proxy HTTP: SOCKS5 se usará para la API y portadas, "
                      + "pero las descargas nativas irán directas."
                textFormat: Text.PlainText
                color: "#f0d7a0"
                font.pixelSize: Theme.caption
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
            color: statusLine.proxy.testState === "ok" ? Theme.success : Theme.danger
        }

        Label {
            id: statusLabel
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.alignment: Qt.AlignVCenter
            visible: statusLine.proxy.testing || statusLine.proxy.testMessage !== ""
            text: statusLine.proxy.testing ? "Probando conexión…" : statusLine.proxy.testMessage
            textFormat: Text.PlainText
            color: statusLine.proxy.testing ? Theme.accentText
                   : statusLine.proxy.testState === "ok" ? Theme.success : Theme.danger
            font.pixelSize: Theme.caption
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
            color: Theme.muted
            font.pixelSize: Theme.small
            font.weight: Font.DemiBold
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: modeBar.implicitHeight + 6
            radius: Theme.radius
            color: Theme.canvas
            border.width: 1
            border.color: Theme.stroke
            Accessible.role: Accessible.Grouping
            Accessible.name: "Modo de proxy"

            RowLayout {
                id: modeBar
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 3
                anchors.rightMargin: 3
                spacing: 3

                SegmentButton {
                    objectName: "proxyModeNone"
                    text: "Sin proxy (directo)"
                    selected: root.selectedMode === ProxyView.None
                    equalWeight: !root.narrow
                    onClicked: root.selectMode(ProxyView.None)
                }

                SegmentButton {
                    objectName: "proxyModeSystem"
                    text: "Usar proxy del sistema"
                    selected: root.selectedMode === ProxyView.System
                    equalWeight: !root.narrow
                    onClicked: root.selectMode(ProxyView.System)
                }

                SegmentButton {
                    objectName: "proxyModeManual"
                    text: "Proxy manual"
                    selected: root.selectedMode === ProxyView.Manual
                    equalWeight: !root.narrow
                    onClicked: root.selectMode(ProxyView.Manual)
                }
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: Theme.stroke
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
            radius: Theme.radius
            color: Qt.rgba(1, 1, 1, 0.045)
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.08)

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
                    color: Theme.muted
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Label {
                        Layout.fillWidth: true
                        text: "Conexión directa"
                        textFormat: Text.PlainText
                        color: Theme.ink
                        font.pixelSize: Theme.body
                        font.weight: Font.DemiBold
                    }

                    Label {
                        Layout.fillWidth: true
                        text: "La API de AnimeHub, las portadas y aria2c se conectan directamente sin proxy."
                        textFormat: Text.PlainText
                        color: Theme.muted
                        font.pixelSize: Theme.caption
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
                id: testNoneButton
                objectName: "proxyNoneTestButton"
                text: "Probar conexión"
                enabled: !root.proxy.testing
                Accessible.name: "Probar conexión directa"
                Accessible.onPressAction: testNoneButton.click()
                Keys.onReturnPressed: event => {
                    event.accepted = true
                    testNoneButton.click()
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true
                    testNoneButton.click()
                }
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
            radius: Theme.radius
            color: Qt.rgba(1, 1, 1, 0.045)
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.08)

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
                    color: root.proxy.systemProxyActive ? Theme.success : Theme.muted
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
                        color: Theme.ink
                        font.pixelSize: Theme.body
                        font.weight: Font.DemiBold
                    }

                    Label {
                        id: sysSummaryLabel
                        Layout.fillWidth: true
                        text: root.proxy.systemProxySummary
                        textFormat: Text.PlainText
                        color: root.proxy.systemProxyActive ? Theme.accentText : Theme.muted
                        font.pixelSize: Theme.small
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
                        text: "Se aplica a la API de AnimeHub, las portadas y las descargas de aria2c."
                        textFormat: Text.PlainText
                        color: Theme.muted
                        font.pixelSize: Theme.caption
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
                id: refreshSystemButton
                objectName: "proxySystemRefreshButton"
                text: "Actualizar"
                icon.source: Theme.source(Theme.icon.retry)
                icon.width: 13
                icon.height: 13
                icon.color: refreshSystemButton.enabled ? Theme.ink : Theme.muted
                enabled: !root.proxy.testing
                Accessible.name: "Actualizar proxy del sistema"
                Accessible.onPressAction: refreshSystemButton.click()
                Keys.onReturnPressed: event => {
                    event.accepted = true
                    refreshSystemButton.click()
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true
                    refreshSystemButton.click()
                }
                onClicked: root.proxy.refreshSystemProxy()
            }

            Button {
                id: testSystemButton
                objectName: "proxySystemTestButton"
                text: "Probar conexión"
                enabled: !root.proxy.testing
                Accessible.name: "Probar conexión con el proxy del sistema"
                Accessible.onPressAction: testSystemButton.click()
                Keys.onReturnPressed: event => {
                    event.accepted = true
                    testSystemButton.click()
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true
                    testSystemButton.click()
                }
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

            Rectangle {
                Layout.preferredWidth: 184
                implicitHeight: protoBar.implicitHeight + 6
                radius: Theme.radius
                color: Theme.canvas
                border.width: 1
                border.color: Theme.stroke
                Accessible.role: Accessible.Grouping
                Accessible.name: "Protocolo de proxy"

                RowLayout {
                    id: protoBar
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 3
                    anchors.rightMargin: 3
                    spacing: 3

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
                    color: Theme.faint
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
                spacing: 8
                padding: 0
                indicator: Rectangle {
                    x: authCheck.leftPadding
                    y: authCheck.topPadding + Math.round((authCheck.availableHeight - height) / 2)
                    implicitWidth: 18
                    implicitHeight: 18
                    radius: Theme.radiusSm
                    color: authCheck.checked
                           ? (authCheck.down ? Qt.darker(Theme.accent, 1.15) : Theme.accent)
                           : (authCheck.hovered ? Theme.hover : Theme.canvas)
                    border.width: authCheck.checked ? 0 : 1
                    border.color: authCheck.hovered ? Theme.muted : Theme.stroke

                    Glyph {
                        anchors.centerIn: parent
                        visible: authCheck.checked
                        glyph: Theme.icon.check
                        size: 11
                        color: Theme.accentInk
                    }
                }
                Accessible.name: authCheck.text
                Accessible.onPressAction: authCheck.click()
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
            color: Theme.danger
            font.pixelSize: Theme.caption
            wrapMode: Text.Wrap
            Accessible.role: Accessible.AlertMessage
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 10
            spacing: 8

            TestStatusLine { proxy: root.proxy }

            Button {
                id: testManualButton
                objectName: "proxyTestButton"
                text: "Probar conexión"
                enabled: !root.proxy.testing
                Accessible.name: "Probar conexión con el proxy manual"
                Accessible.onPressAction: testManualButton.click()
                Keys.onReturnPressed: event => {
                    event.accepted = true
                    testManualButton.click()
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true
                    testManualButton.click()
                }
                onClicked: root.runManualTest()
            }

            AccentButton {
                id: saveManualButton
                objectName: "proxySaveButton"
                text: "Guardar"
                fontPixelSize: Theme.small
                implicitHeight: 32
                leftPadding: 14
                rightPadding: 14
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
            color: Theme.muted
        }

        Label {
            Layout.fillWidth: true
            text: "El tráfico local a 127.0.0.1 (aria2 y JDownloader local) siempre evita el proxy."
            textFormat: Text.PlainText
            color: Theme.muted
            font.pixelSize: Theme.micro
            wrapMode: Text.Wrap
        }
    }
}
