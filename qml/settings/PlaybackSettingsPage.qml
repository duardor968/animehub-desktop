pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import AnimeHub
import AnimeHub.Controls

// Ajustes › Reproducción: which player opens the episodes. What each one can do is said in the
// list, beside its name, and under the setting for the one in use.
SettingsPage {
    id: page

    readonly property AppSettings settings: app.settings
    readonly property var players: settings.playerOptions
    readonly property int chosen: Math.max(0, players.findIndex(player => player.key === settings.player))
    readonly property var suggestion: settings.playerSuggestion

    // One may have been installed, removed or made the default since the last visit.
    onShownChanged: if (shown) settings.refreshPlayers()

    SettingRow {
        id: playerRow
        label: "Reproductor"
        detail: page.players[page.chosen].detail
        sentence: true
        divided: !suggested.visible

        SettingChoice {
            id: choice
            textRole: "name"
            model: page.players
            syncedIndex: page.chosen
            onActivated: index => page.settings.player = page.players[index].key
            Accessible.name: playerRow.label
            Accessible.description: playerRow.detail

            popup.x: width - popup.width
            popup.width: 360
            delegate: ItemDelegate {
                id: option

                required property var modelData
                required property int index

                width: ListView.view.width
                highlighted: choice.highlightedIndex === index
                hoverEnabled: choice.hoverEnabled
                verticalPadding: 8
                Accessible.name: modelData.name + ". " + modelData.detail

                contentItem: Column {
                    spacing: 2
                    Label {
                        width: parent.width
                        text: option.modelData.name
                        elide: Text.ElideRight
                        Accessible.ignored: true
                    }
                    Label {
                        width: parent.width
                        text: option.modelData.detail
                        color: Tokens.muted
                        font.pixelSize: Tokens.metaSize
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
        function answer(accept) {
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
