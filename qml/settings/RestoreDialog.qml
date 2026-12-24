pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// Which copy to go back to, and before going, what it holds beside what the library holds now.
// AnimeHub starts again to restore it.
ModalDialog {
    id: dialog

    required property BackupView backup

    signal fileAsked()

    readonly property bool restoring: backup.activity === BackupView.Restoring || leaving
    readonly property bool summed: asked.date !== undefined
    // As it was read: it stays on view while the dialog fades and while AnimeHub closes.
    property var asked: ({})
    property bool leaving: false
    property bool tried: false

    function check(file) {
        tried = true
        backup.openCopy(file)
    }
    function back() {
        backup.dismissRestore()
        asked = {}
        list.forceActiveFocus(InputModality.reason)
    }

    width: 540
    title: leaving || restoring ? "Restaurando la copia" : summed ? "¿Restaurar esta copia?" : "Restaurar una copia"
    closePolicy: restoring ? Popup.NoAutoClose : Popup.CloseOnEscape
    onAboutToShow: {
        asked = {}
        tried = false
        leaving = false
        list.currentIndex = 0
        list.positionViewAtBeginning()
    }
    onOpened: (list.count > 0 ? list : choose).forceActiveFocus(InputModality.reason)
    onClosed: {
        if (backup.activity === BackupView.Checking)
            backup.cancel()
        backup.dismissRestore()
    }

    Connections {
        target: dialog.backup
        function onRestoringChanged() {
            if (dialog.visible && dialog.backup.restoring.date !== undefined) {
                dialog.asked = dialog.backup.restoring
                accept.forceActiveFocus(InputModality.reason)
            } else if (!dialog.leaving) {
                dialog.asked = {}
            }
        }
        function onRestartNeeded() { dialog.leaving = true }
    }

    ColumnLayout {
        width: dialog.availableWidth
        spacing: 14

        ListView {
            id: list
            objectName: "copiesList"

            Layout.fillWidth: true
            // Out of the dialog's side padding: a row's text, not its fill, keeps the edge.
            Layout.leftMargin: -12
            Layout.rightMargin: -12
            Layout.preferredHeight: Math.min(contentHeight, 336,
                                             dialog.parent ? dialog.parent.height - 280 : 336)
            visible: count > 0 && !dialog.summed && !dialog.restoring
            enabled: dialog.backup.activity === BackupView.None
            clip: true
            // By number: a new copy made meanwhile keeps the rows.
            model: dialog.backup.copies.length
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: true
            activeFocusOnTab: true
            highlightMoveDuration: 0
            Accessible.role: Accessible.List
            Accessible.name: "Copias"
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOn }

            delegate: ItemDelegate {
                id: copy

                required property int index
                readonly property var row: dialog.backup.copies[index] ?? ({})

                width: list.width - (list.contentHeight > list.height ? 10 : 0)
                height: 58
                focus: ListView.isCurrentItem
                focusPolicy: Qt.ClickFocus
                Accessible.name: [row.date, row.kind, row.content, row.size].join(", ")
                onClicked: {
                    list.currentIndex = index
                    dialog.tried = true
                    dialog.backup.openCopyAt(row.path)
                }

                contentItem: RowLayout {
                    spacing: 14

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2

                        Label {
                            Layout.fillWidth: true
                            text: copy.row.date ?? ""
                            elide: Text.ElideRight
                        }
                        Label {
                            Layout.fillWidth: true
                            text: (copy.row.kind ?? "") + " · " + (copy.row.content ?? "")
                            color: Tokens.muted
                            font.pixelSize: Tokens.metaSize
                            elide: Text.ElideRight
                        }
                    }
                    Label {
                        text: copy.row.size ?? ""
                        color: Tokens.secondary
                        font.pixelSize: Tokens.metaSize
                    }
                    Glyph {
                        glyph: Theme.icon.chevronRight
                        size: 12
                        color: Tokens.muted
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: list.count === 0 && !dialog.summed && !dialog.restoring
            text: "Todavía no hay copias en este equipo."
            color: Tokens.secondary
            wrapMode: Text.Wrap
        }

        GridLayout {
            Layout.fillWidth: true
            visible: dialog.summed && !dialog.restoring
            columns: 2
            columnSpacing: 24
            rowSpacing: 14

            Label {
                Layout.alignment: Qt.AlignTop
                text: "Copia"
                color: Tokens.muted
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3

                Label {
                    Layout.fillWidth: true
                    text: dialog.asked.content ?? ""
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
                Label {
                    Layout.fillWidth: true
                    text: (dialog.asked.date ?? "") + " · " + (dialog.asked.version ?? "")
                    color: Tokens.secondary
                    wrapMode: Text.Wrap
                }
            }
            Label {
                Layout.alignment: Qt.AlignTop
                visible: now.visible
                text: "Ahora"
                color: Tokens.muted
            }
            Label {
                id: now
                Layout.fillWidth: true
                visible: text !== ""
                text: dialog.asked.current ?? ""
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
        }
        Label {
            Layout.fillWidth: true
            visible: dialog.summed && !dialog.restoring
            text: dialog.asked.note ?? ""
            color: Tokens.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }

        Working {
            Layout.fillWidth: true
            active: dialog.restoring || dialog.backup.activity === BackupView.Checking
            text: dialog.leaving ? "AnimeHub se cierra y vuelve a abrirse con ella…" : dialog.backup.activityText
        }

        Label {
            Layout.fillWidth: true
            visible: dialog.tried && text !== ""
            text: dialog.backup.problem
            color: Tokens.danger
            wrapMode: Text.Wrap
            Accessible.role: Accessible.AlertMessage
        }
    }

    footer: DialogFoot {
        Button {
            id: accept
            visible: dialog.summed && !dialog.restoring
            highlighted: true
            text: "Restaurar"
            onClicked: {
                dialog.tried = true
                dialog.backup.restore()
            }
        }
        Button {
            visible: dialog.summed && !dialog.restoring
            text: "Elegir otra copia"
            onClicked: dialog.back()
        }
        Button {
            id: choose
            visible: !dialog.summed && !dialog.restoring
            enabled: dialog.backup.activity === BackupView.None
            text: "Elegir un archivo…"
            onClicked: dialog.fileAsked()
        }
        Button {
            visible: !dialog.summed || dialog.restoring
            enabled: !dialog.leaving
            text: "Cancelar"
            onClicked: dialog.restoring ? dialog.backup.cancel() : dialog.close()
        }
    }
}
