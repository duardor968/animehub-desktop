import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Apariencia: the theme.
SettingsPage {
    id: page

    Label {
        Layout.topMargin: 6
        Layout.bottomMargin: 14
        text: "Tema"
        Accessible.ignored: true
    }
    ThemeChoice {
        Layout.fillWidth: true
        settings: page.app.settings
    }
}
