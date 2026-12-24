import QtQuick
import QtQuick.Layouts
import AnimeHub

// Ajustes › Biblioteca: what joins its franchises by itself, and its backup.
SettingsPage {
    id: page

    // The file of «Copia de seguridad», from Ajustes; empty while the app has none.
    property url backup

    SettingSwitch {
        label: "Spin-offs en franquicias"
        info: "Añade automáticamente los spin-offs relacionados con los animes que sigues."
        on: page.app.settings.includeSpinOffs
        onSwitched: on => page.app.settings.includeSpinOffs = on
    }

    SettingSwitch {
        label: "Versiones alternativas en franquicias"
        info: "Añade automáticamente versiones y universos alternativos relacionados con los animes que sigues."
        on: page.app.settings.includeAlternatives
        onSwitched: on => page.app.settings.includeAlternatives = on
    }

    // Told, as a page is, when it is on view.
    Loader {
        id: backupSection
        Layout.fillWidth: true
        visible: status === Loader.Ready
        Component.onCompleted: if (page.backup.toString() !== "") setSource(page.backup, { app: page.app })

        Binding {
            when: backupSection.status === Loader.Ready
            target: backupSection.item
            property: "shown"
            value: page.shown
        }
    }
}
