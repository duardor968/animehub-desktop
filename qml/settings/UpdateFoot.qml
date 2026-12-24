import QtQuick
import AnimeHub
import AnimeHub.Controls

// The version that waits, at the foot of Ajustes' categories, whichever page is on view.
Column {
    id: foot

    required property UpdateView updater

    signal notesRequested()

    readonly property bool wanted: updater.available || updater.downloading || updater.ready

    spacing: 8

    Label {
        width: parent.width
        wrapMode: Text.Wrap
        text: foot.updater.ready ? "Versión " + foot.updater.targetVersion + " lista"
              : foot.updater.downloading ? "Descargando " + foot.updater.targetVersion
              : "Nueva versión " + foot.updater.targetVersion
        font.weight: Font.DemiBold
    }
    ProgressBar {
        visible: foot.updater.downloading
        width: parent.width
        value: foot.updater.progress
        Accessible.name: "Descarga de la actualización"
    }
    Button {
        visible: !foot.updater.downloading
        width: parent.width
        leftPadding: 8
        rightPadding: 8
        highlighted: true
        enabled: !foot.updater.busy
        text: foot.updater.ready ? "Actualizar y reiniciar" : "Descargar"
        Accessible.name: foot.updater.available && foot.updater.manualOnly
                         ? "Descargar la actualización manualmente" : text
        onClicked: {
            if (foot.updater.ready)
                foot.updater.requestApply()
            else if (foot.updater.manualOnly)
                foot.updater.openManualDownload()
            else
                foot.updater.downloadNow()
        }
    }
    Button {
        visible: foot.updater.notes !== ""
        x: -leftPadding
        flat: true
        text: "Novedades"
        Accessible.name: "Novedades de la versión " + foot.updater.targetVersion
        onClicked: foot.notesRequested()
    }
}
