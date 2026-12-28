import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// The version in use and the one that waits, with what can be done about it: Acerca de's first row.
SettingRow {
    id: row
    objectName: "updateSection"

    required property UpdateView updater

    // Before the first check nobody knows whether it is the last one.
    readonly property bool upToDate: updater.state === "uptodate" && updater.everChecked

    label: {
        switch (updater.state) {
        case "checking":    return "Buscando actualizaciones…"
        case "available":   return "Nueva versión " + updater.targetVersion
        case "downloading": return "Descargando " + updater.targetVersion
        case "verifying":   return "Verificando " + updater.targetVersion
        case "ready":       return "Versión " + updater.targetVersion + " lista"
        case "applying":    return "Reiniciando AnimeHub…"
        case "error":       return "No se pudo actualizar"
        default:            return upToDate ? "Estás al día" : "Versión instalada"
        }
    }
    detail: {
        switch (updater.state) {
        case "checking":
        case "applying":
            return ""
        case "available":
            if (updater.manualOnly)
                return updater.sizeText !== "" ? "Actualización manual · " + updater.sizeText
                                               : "Actualización manual"
            return updater.sizeText
        case "downloading":
        case "verifying":
            return updater.progressDetailText
        case "ready":
            return updater.readySubtitleText
        case "error":
            return updater.errorDetailText
        default:
            return updater.lastCheckedText
        }
    }
    detailColor: updater.error ? Tokens.danger : Tokens.muted
    sentence: true
    // Two long buttons leave its name no room beside them: they go under it, at the same edge.
    below: updater.error && width < 540

    Item {
        visible: row.below
        Layout.fillWidth: true
    }

    Bar {
        Button {
            wanted: row.updater.state === "uptodate" || row.updater.checking
            enabled: !row.updater.checking
            text: "Buscar actualizaciones"
            onClicked: row.updater.checkNow()
        }
        Button {
            wanted: row.updater.downloading
            enabled: row.updater.state === "downloading"
            text: "Cancelar"
            Accessible.name: "Cancelar la descarga de la actualización"
            onClicked: row.updater.cancelDownload()
        }
        Button {
            highlighted: true
            wanted: row.updater.available && !row.updater.manualOnly
            text: "Descargar"
            onClicked: row.updater.downloadNow()
        }
        Button {
            highlighted: true
            wanted: row.updater.ready
            enabled: !row.updater.busy
            text: "Actualizar y reiniciar"
            onClicked: row.updater.requestApply()
        }
        Button {
            highlighted: true
            wanted: row.updater.error
            text: "Reintentar"
            onClicked: row.updater.checkNow()
        }
        Button {
            highlighted: !row.updater.error
            flat: row.updater.error
            wanted: row.updater.error || (row.updater.available && row.updater.manualOnly)
            text: "Descargar manualmente"
            Accessible.name: "Descargar la actualización manualmente"
            onClicked: row.updater.openManualDownload()
        }
    }
}
