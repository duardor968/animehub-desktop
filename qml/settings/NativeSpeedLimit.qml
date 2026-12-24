import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The speed limit in one line, in Ajustes and in the popup of Descargas: its switch, how much and in
// which unit. Every edit applies at once.
Item {
    id: editor

    required property AppSettings settings

    property bool syncing: false
    property bool inMB: true

    function focusToggle(reason) {
        toggle.forceActiveFocus(reason !== undefined ? reason : Qt.TabFocusReason)
    }

    function resetFromSettings() {
        toggle.checked = settings.nativeLimitEnabled
        syncFromSettings(true)
    }

    function formatValue(kbps, inMB) {
        if (!inMB)
            return String(kbps)
        if (kbps % 1000 === 0)
            return String(kbps / 1000)
        return String(Math.round((kbps / 1000) * 100) / 100).replace(".", ",")
    }

    function syncFromSettings(force) {
        if (!force && valueField.activeFocus)
            return
        syncing = true
        const kbps = settings.nativeLimitKBps
        inMB = kbps >= 1000 && kbps % 10 === 0
        valueField.text = formatValue(kbps, inMB)
        syncing = false
    }

    function parseKBps() {
        const raw = valueField.text.trim().replace(",", ".")
        if (raw === "")
            return -1
        const num = Number(raw)
        if (!Number.isFinite(num) || num <= 0)
            return -1
        const kbps = inMB ? Math.round(num * 1000) : Math.round(num)
        return Math.max(1, Math.min(1000000, kbps))
    }

    // The number stays as written and counts in the other unit.
    function choose(mega) {
        inMB = mega
        commit()
    }

    function commit() {
        if (syncing)
            return
        const kbps = parseKBps()
        if (kbps < 1) {
            syncFromSettings(true)
            return
        }
        settings.nativeLimitKBps = kbps
        syncFromSettings(true)
    }

    implicitWidth: line.implicitWidth
    implicitHeight: line.implicitHeight

    Component.onCompleted: resetFromSettings()

    Connections {
        target: editor.settings
        function onSpeedLimitChanged() {
            toggle.checked = editor.settings.nativeLimitEnabled
            editor.syncFromSettings(false)
        }
    }

    RowLayout {
        id: line
        anchors.fill: parent
        spacing: 8

        Switch {
            id: toggle
            Accessible.name: "Límite de velocidad"
            onToggled: editor.settings.nativeLimitEnabled = checked
        }

        TextField {
            id: valueField
            Layout.preferredWidth: 88
            enabled: toggle.checked
            horizontalAlignment: Text.AlignRight
            selectByMouse: true
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            validator: RegularExpressionValidator {
                regularExpression: /[0-9]*([.,][0-9]{0,2})?/
            }
            Accessible.name: "Velocidad máxima"
            onEditingFinished: editor.commit()
            onAccepted: editor.commit()
        }

        SegmentedControl {
            enabled: toggle.checked
            Accessible.name: "Unidad"

            SegmentButton {
                text: "MB/s"
                selected: editor.inMB
                onClicked: editor.choose(true)
            }
            SegmentButton {
                text: "KB/s"
                selected: !editor.inMB
                onClicked: editor.choose(false)
            }
        }
    }
}
