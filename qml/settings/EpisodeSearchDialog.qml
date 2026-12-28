pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// What a folder holds of the library's episodes, before linking anything: the ones found, also of
// anime of the catalog, which join the library with them; the ones that are not there and the videos
// that are nobody's. The files are not touched.
ModalDialog {
    id: dialog

    required property BackupView backup
    // The folder downloads go to now.
    required property string downloads

    signal folderAsked()

    readonly property bool searching: backup.activity === BackupView.Searching
    readonly property bool linking: backup.activity === BackupView.Linking
    readonly property bool answered: found.summary !== undefined && !searching
    // As it was read: it stays on view while the dialog fades.
    property var found: ({})
    property var lists: []
    property int list: 0
    readonly property int longest: Math.max(0, ...lists.map(one => one.rows.length))

    function search(folder) {
        backup.searchIn(folder)
        there.checked = false
        open()
    }

    width: 560
    title: "Buscar tus episodios"
    closePolicy: linking ? Popup.NoAutoClose : Popup.CloseOnEscape
    onClosed: {
        if (searching)
            backup.cancel()
        backup.dismissSearch()
    }

    function show(now) {
        found = now
        lists = [
            { name: "Encontrados", rows: backup.foundWorks, files: false },
            { name: "No están", rows: backup.missingWorks, files: false },
            { name: "No reconocidos", rows: backup.unknownVideos, files: true }
        ].filter(one => one.rows.length > 0)
        list = 0
        view.positionViewAtBeginning()
        if (visible)
            Qt.callLater(giveKeyboard)
    }
    function giveKeyboard() {
        if (accept.visible)
            accept.forceActiveFocus(InputModality.reason)
        else
            other.forceActiveFocus(InputModality.reason)
    }
    // Cancelled: there is nothing to show, not even why.
    function leaveIfEmpty() {
        if (visible && backup.activity === BackupView.None && found.summary === undefined
                && backup.problem === "")
            close()
    }

    Connections {
        target: dialog.backup
        function onSearchChanged() {
            const now = dialog.backup.search
            if (now.summary !== undefined)
                dialog.show(now)
        }
        function onActivityChanged() {
            if (dialog.searching)
                dialog.found = {}
            else
                Qt.callLater(dialog.leaveIfEmpty)
        }
    }

    ColumnLayout {
        width: dialog.availableWidth
        spacing: 14
        // Enter works the main button from here too.
        Keys.onReturnPressed: event => {
            event.accepted = true
            if (accept.visible && accept.enabled) accept.click()
        }
        Keys.onEnterPressed: event => {
            event.accepted = true
            if (accept.visible && accept.enabled) accept.click()
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: dialog.answered
            spacing: 3

            Label {
                Layout.fillWidth: true
                text: dialog.found.summary ?? ""
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: dialog.found.folder ?? ""
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                elide: Text.ElideMiddle
            }
        }

        SegmentedControl {
            visible: dialog.answered && dialog.lists.length > 1
            Accessible.name: "Qué se muestra"

            Repeater {
                model: dialog.lists

                SegmentButton {
                    required property int index
                    required property var modelData

                    text: modelData.name
                    selected: dialog.list === index
                    onClicked: {
                        dialog.list = index
                        view.positionViewAtBeginning()
                    }
                }
            }
        }

        WorkList {
            id: view
            objectName: "searchList"
            Layout.fillWidth: true
            // One height for the three lists: that of the longest, up to where they scroll.
            Layout.preferredHeight: Math.min(dialog.longest * 60, 276,
                                             dialog.parent ? dialog.parent.height - 360 : 276)
            visible: dialog.answered && dialog.lists.length > 0
            rows: dialog.lists[dialog.list]?.rows ?? []
            pictured: !(dialog.lists[dialog.list]?.files ?? false)
            Accessible.name: dialog.lists[dialog.list]?.name ?? ""
        }

        CheckBox {
            id: there
            Layout.leftMargin: -leftPadding
            visible: dialog.answered && dialog.found.found > 0
                     && dialog.found.folder.replace(/\\/g, "/") !== dialog.downloads.replace(/\\/g, "/")
            enabled: !dialog.linking
            text: "Guardar también aquí las próximas descargas"
        }

        Working {
            Layout.fillWidth: true
            active: dialog.searching || dialog.linking
            text: dialog.backup.activityText
        }

        Label {
            Layout.fillWidth: true
            visible: text !== "" && !dialog.searching
            text: dialog.backup.problem
            color: Tokens.danger
            wrapMode: Text.Wrap
            Accessible.role: Accessible.AlertMessage
        }
    }

    footer: DialogFoot {
        Button {
            id: accept
            wanted: dialog.answered && dialog.found.found > 0
            enabled: !dialog.linking
            highlighted: true
            text: (dialog.found.added > 0 ? "Añadir " : "Enlazar ")
                  + (dialog.found.found === 1 ? "1 episodio" : Theme.count(dialog.found.found ?? 0) + " episodios")
            onClicked: dialog.backup.linkFound(there.visible && there.checked)
        }
        Button {
            id: other
            wanted: !dialog.searching && !dialog.linking
            text: "Elegir otra carpeta…"
            onClicked: dialog.folderAsked()
        }
        Button {
            text: "Cancelar"
            onClicked: dialog.searching || dialog.linking ? dialog.backup.cancel() : dialog.close()
        }
    }
}
