pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import AnimeHub
import AnimeHub.Controls

// Ajustes › Reproducción: which player opens the episodes. What each one can do is said in the
// list, beside its name, and under the setting for the one in use. Supported external players
// that were not detected stay selectable so the user can link a portable or custom executable.
SettingsPage {
    id: page

    readonly property AppSettings settings: app.settings
    readonly property var players: settings.playerOptions
    readonly property int chosen: Math.max(
                                      0, players.findIndex(
                                             player => !player.header && player.key === settings.player))
    readonly property var currentPlayer: players[chosen] ?? null
    readonly property var execInfo: settings.playerExecutable
    readonly property var suggestion: settings.playerSuggestion

    // One may have been installed, removed or made the default since the last visit.
    onShownChanged: if (shown) settings.refreshPlayers()

    SettingRow {
        id: playerRow
        label: "Reproductor"
        detail: page.currentPlayer ? (page.currentPlayer.rowDetail ?? page.currentPlayer.detail ?? "") : ""
        sentence: true
        divided: !suggested.visible

        SettingChoice {
            id: choice

            property int lastSelectableHighlight: -1
            property bool skippingHeader: false

            function isHeader(idx: int): bool {
                return idx >= 0 && idx < page.players.length && page.players[idx].header === true
            }
            function nextSelectable(from: int, step: int): int {
                let i = from + step
                while (i >= 0 && i < page.players.length && isHeader(i))
                    i += step
                return i >= 0 && i < page.players.length ? i : -1
            }
            function stepHighlight(target: int) {
                skippingHeader = true
                let guard = 0
                while (highlightedIndex !== target && guard++ < count) {
                    if (target > highlightedIndex)
                        incrementCurrentIndex()
                    else
                        decrementCurrentIndex()
                }
                skippingHeader = false
                if (!isHeader(highlightedIndex) && highlightedIndex >= 0)
                    lastSelectableHighlight = highlightedIndex
            }

            textRole: "name"
            model: page.players
            syncedIndex: page.chosen
            onActivated: index => {
                const item = page.players[index]
                if (!item || item.header === true) {
                    syncCurrent()
                    return
                }
                page.settings.player = item.key
            }
            onCurrentIndexChanged: {
                if (isHeader(currentIndex))
                    Qt.callLater(syncCurrent)
            }
            onHighlightedIndexChanged: {
                if (skippingHeader)
                    return
                if (isHeader(highlightedIndex)) {
                    const step = lastSelectableHighlight >= 0
                                 && highlightedIndex < lastSelectableHighlight ? -1 : 1
                    const target = nextSelectable(highlightedIndex, step)
                    if (target >= 0)
                        stepHighlight(target)
                    return
                }
                if (highlightedIndex >= 0)
                    lastSelectableHighlight = highlightedIndex
            }
            Keys.onDownPressed: event => {
                const base = popup.visible ? highlightedIndex : currentIndex
                const next = nextSelectable(base, 1)
                event.accepted = true
                if (next < 0)
                    return
                if (popup.visible) {
                    stepHighlight(next)
                } else {
                    currentIndex = next
                    activated(next)
                }
            }
            Keys.onUpPressed: event => {
                const base = popup.visible ? highlightedIndex : currentIndex
                const prev = nextSelectable(base, -1)
                event.accepted = true
                if (prev < 0)
                    return
                if (popup.visible) {
                    stepHighlight(prev)
                } else {
                    currentIndex = prev
                    activated(prev)
                }
            }
            Keys.onPressed: event => {
                if (event.key !== Qt.Key_Home && event.key !== Qt.Key_End)
                    return
                const target = event.key === Qt.Key_Home ? nextSelectable(-1, 1)
                                                         : nextSelectable(count, -1)
                event.accepted = true
                if (target < 0)
                    return
                if (popup.visible) {
                    stepHighlight(target)
                } else {
                    currentIndex = target
                    activated(target)
                }
            }
            Accessible.name: playerRow.label
            Accessible.description: playerRow.detail

            popup.x: width - popup.width
            popup.width: 376
            popup.onOpened: lastSelectableHighlight = currentIndex
            delegate: ItemDelegate {
                id: option

                required property var modelData
                required property int index

                readonly property bool isHeader: modelData.header === true

                width: ListView.view.width
                enabled: !isHeader
                highlighted: !isHeader && choice.highlightedIndex === index
                ticked: !isHeader && choice.currentIndex === index
                hoverEnabled: choice.hoverEnabled && !isHeader
                font.weight: Font.Normal
                topPadding: isHeader ? 12 : 8
                bottomPadding: isHeader ? 4 : 8
                implicitHeight: isHeader
                                ? implicitContentHeight + topPadding + bottomPadding
                                : Math.max(implicitBackgroundHeight + topInset + bottomInset,
                                           implicitContentHeight + topPadding + bottomPadding)
                Accessible.role: isHeader ? Accessible.Grouping : Accessible.ListItem
                Accessible.name: isHeader ? (modelData.name ?? "")
                                          : (modelData.name ?? "") + ". " + (modelData.detail ?? "")

                Rectangle {
                    visible: option.isHeader && option.index > 0
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    anchors.top: parent.top
                    anchors.topMargin: 4
                    height: 1
                    color: Tokens.hairline
                }

                contentItem: Column {
                    spacing: 2
                    Label {
                        width: parent.width
                        text: option.modelData.name ?? ""
                        textFormat: Text.PlainText
                        font.pixelSize: option.isHeader ? Tokens.metaSize : Tokens.bodySize
                        font.weight: option.isHeader ? Font.DemiBold : Font.Normal
                        color: option.isHeader ? Tokens.muted
                               : option.modelData.ready === true ? Tokens.ink : Tokens.secondary
                        elide: Text.ElideRight
                        Accessible.ignored: true
                    }
                    Label {
                        visible: !option.isHeader
                        width: parent.width
                        text: option.modelData.detail ?? ""
                        textFormat: Text.PlainText
                        color: Tokens.muted
                        font.pixelSize: Tokens.metaSize
                        font.weight: Font.Normal
                        wrapMode: Text.Wrap
                        Accessible.ignored: true
                    }
                }
            }
        }
    }

    // The system's own player, when AnimeHub can follow it and does not use it.
    Item {
        id: suggested

        visible: page.suggestion.text !== undefined
        Layout.fillWidth: true
        implicitHeight: offer.implicitHeight + 14

        // The line goes with its answer: the keyboard stays with the player.
        function answer(accept: bool) {
            choice.forceActiveFocus(InputModality.reason)
            if (accept)
                page.settings.acceptPlayerSuggestion()
            else
                page.settings.dismissPlayerSuggestion()
        }

        RowLayout {
            id: offer
            width: parent.width
            spacing: 4

            Label {
                Layout.fillWidth: true
                text: page.suggestion.text ?? ""
                textFormat: Text.PlainText
                color: Tokens.secondary
                wrapMode: Text.Wrap
            }
            Bar {
                Button {
                    flat: true
                    text: page.suggestion.action ?? ""
                    onClicked: suggested.answer(true)
                }
                ToolButton {
                    display: T.AbstractButton.IconOnly
                    icon.source: Theme.source(Theme.icon.cancel)
                    icon.width: 12
                    icon.height: 12
                    text: page.suggestion.dismiss ?? ""
                    Accessible.name: text
                    onClicked: suggested.answer(false)
                }
            }
        }
        Rectangle {
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: Tokens.hairline
        }
    }

    // Dedicated executable row for the selected external supported player (never for mpv/system).
    SettingRow {
        id: execRow

        readonly property bool missing: page.execInfo.warning === true
        readonly property bool custom: page.execInfo.hasCustomPath === true
        readonly property string playerName: page.execInfo.name ?? ""
        readonly property string chooseVerb: missing ? "Elegir" : "Cambiar"

        visible: page.execInfo.key !== undefined
        label: visible ? "Ejecutable de " + playerName : ""
        detail: page.execInfo.detail ?? ""
        detailColor: missing ? Tokens.warning : Tokens.muted
        sentence: page.execInfo.state !== "manual"

        Bar {
            Button {
                id: chooseExeButton
                highlighted: execRow.missing
                text: Qt.platform.os === "windows" ? execRow.chooseVerb + " .exe…"
                                                   : execRow.chooseVerb + "…"
                Accessible.name: execRow.chooseVerb + " el ejecutable de " + execRow.playerName
                onClicked: page.settings.choosePlayerExecutable(page.execInfo.key ?? "")
            }
            Button {
                wanted: execRow.custom
                text: "Restablecer"
                Accessible.name: "Restablecer el ejecutable de " + execRow.playerName
                onClicked: {
                    chooseExeButton.forceActiveFocus(InputModality.reason)
                    page.settings.resetPlayerExecutable(page.execInfo.key ?? "")
                }
            }
        }
    }

    Label {
        id: execError
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: execRow.visible && (page.execInfo.error ?? "") !== ""
        text: page.execInfo.error ?? ""
        textFormat: Text.PlainText
        color: Tokens.danger
        wrapMode: Text.Wrap
        Accessible.role: Accessible.AlertMessage
    }

    // The system's mpv on Linux: AnimeHub's profile or the user's own setup.
    SettingRow {
        id: mpvRow
        visible: Qt.platform.os !== "windows" && page.settings.player === "mpv"
        label: "Configuración de mpv"
        info: "El perfil de AnimeHub añade atajos como los de PotPlayer y, desde mpv 0.40, controles "
              + "modernos y miniaturas al pasar por la barra de tiempo, sin cambiar ~/.config/mpv."

        SettingChoice {
            model: ["Perfil de AnimeHub", "~/.config/mpv"]
            syncedIndex: page.settings.userMpvConfig ? 1 : 0
            onActivated: index => page.settings.userMpvConfig = index === 1
            Accessible.name: mpvRow.label
        }
    }

    // In AnimeHub's mpv profile alone: with one's own setup, or in another player, nothing of it
    // is there.
    SettingRow {
        id: anime4kRow

        readonly property var presets: ["off", "fast", "quality"]

        visible: page.settings.player === "mpv" && !(mpvRow.visible && page.settings.userMpvConfig)
        label: "Mejora de imagen (Anime4K)"
        // On Windows mpv opens on the fastest card, which a laptop may have to wake up first.
        detail: "Usa más la tarjeta gráfica"
                + (Qt.platform.os === "windows" ? " y el vídeo tarda más en abrirse" : "")
        sentence: true

        SettingChoice {
            model: ["Desactivada", "Rápida", "Calidad"]
            syncedIndex: anime4kRow.presets.indexOf(page.settings.anime4k)
            onActivated: index => page.settings.anime4k = anime4kRow.presets[index]
            Accessible.name: anime4kRow.label
            Accessible.description: anime4kRow.detail
        }
    }
}
