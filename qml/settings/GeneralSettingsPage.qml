import QtQuick
import QtQuick.Layouts
import AnimeHub

// Ajustes › General: how AnimeHub starts, closes and tells.
SettingsPage {
    id: page

    readonly property AppSettings settings: app.settings

    SettingSwitch {
        // A desktop without a tray (GNOME without its extension) shows the window.
        label: (page.app.tray ? "Abrir en la bandeja al iniciar " : "Abrir al iniciar ")
               + (Qt.platform.os === "windows" ? "Windows" : "sesión")
        // A profile opened with --data-dir never does.
        unavailable: page.settings.isolated ? "No disponible en un perfil de prueba" : ""
        on: page.settings.startWithWindows
        onSwitched: on => page.settings.startWithWindows = on
    }

    // Without a tray, closing the window quits.
    SettingRow {
        id: closing
        visible: page.app.tray
        label: "Al cerrar la ventana"

        SettingChoice {
            model: ["Preguntar", "Seguir en la bandeja", "Salir"]
            syncedIndex: page.settings.closeAction
            onActivated: index => page.settings.closeAction = index
            Accessible.name: closing.label
        }
    }

    SettingSwitch {
        label: "Notificaciones"
        on: page.settings.notifications
        onSwitched: on => page.settings.notifications = on
    }
    SettingSwitch {
        Layout.leftMargin: 24
        visible: page.settings.notifications
        label: "Episodios nuevos"
        on: page.settings.notifyEpisodes
        onSwitched: on => page.settings.notifyEpisodes = on
    }
    SettingSwitch {
        Layout.leftMargin: 24
        visible: page.settings.notifications
        label: "Descargas completadas"
        on: page.settings.notifyDownloads
        onSwitched: on => page.settings.notifyDownloads = on
    }
}
