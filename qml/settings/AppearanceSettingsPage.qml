import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Ajustes › Apariencia: the theme, and how a franchise shows its animes.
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
    Label {
        Layout.topMargin: 28
        Layout.bottomMargin: 14
        text: "Portadas de las franquicias"
        Accessible.ignored: true
    }
    FranchisePosterChoice {
        Layout.fillWidth: true
        settings: page.app.settings
        library: page.app.library
    }
}
