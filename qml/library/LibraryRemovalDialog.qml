import QtQuick
import AnimeHub
import AnimeHub.Controls

// Taking anime out of the library: put away in Archivo with all that is known of them, which can be
// undone, or deleted, which cannot. From Archivo, only the latter.
ModalDialog {
    id: dialog

    required property LibraryModel model
    property var slugs: []
    // Of the anime, or of the franchise they are all of; none for several chosen ones.
    property string name
    property bool archived: false
    property string downloads // what deleting them cancels
    readonly property bool several: slugs.length > 1

    signal completed()

    function show(records, title, isArchived) {
        slugs = records
        name = title
        archived = isArchived
        downloads = model.removalDownloadsText(records)
        open()
    }
    function finish(done) {
        if (!done)
            return
        // Told first: without animations it is closed, and its Loader empty, at once.
        completed()
        close()
    }

    width: 480
    title: archived ? "¿Eliminar de la biblioteca?" : "¿Quitar de la biblioteca?"
    onOpened: (archived ? cancelButton : archiveButton).forceActiveFocus(InputModality.reason)

    Column {
        width: dialog.availableWidth
        spacing: 12

        Label {
            width: parent.width
            text: !dialog.several ? dialog.name
                  : (dialog.name !== "" ? dialog.name + " · " : "") + Theme.count(dialog.slugs.length) + " animes"
            textFormat: Text.PlainText
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Label {
            visible: !dialog.archived
            width: parent.width
            text: (dialog.several ? "Archivar los guarda en Archivo" : "Archivar lo guarda en Archivo")
                  + " con lo visto, el progreso y sus avisos: puedes restaurarlo cuando quieras."
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }
        Label {
            width: parent.width
            text: "Eliminar borra también lo visto, el progreso, el favorito, la puntuación, la nota y el "
                  + "historial, y no se puede deshacer. Los vídeos siguen en el disco, pero dejan de figurar "
                  + "como descargados."
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }
        Label {
            visible: text !== ""
            width: parent.width
            text: dialog.downloads
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }
        Notice {
            visible: text !== ""
            width: parent.width
            tone: Tokens.danger
            text: dialog.model?.error ?? ""
        }
    }

    footer: DialogFoot {
        apart: Button {
            text: "Eliminar"
            onClicked: dialog.finish(dialog.model.removePersonal(dialog.slugs))
        }
        Button {
            id: archiveButton
            highlighted: true
            wanted: !dialog.archived
            text: "Archivar"
            onClicked: dialog.finish(dialog.model.archive(dialog.slugs, true))
        }
        Button {
            id: cancelButton
            text: "Cancelar"
            onClicked: dialog.reject()
        }
    }
}
