pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// What is set once for an anime: what happens when an episode comes out, how many of the next ones
// are always on the disk, and the audio its downloads ask for. As in Ajustes, each takes effect as
// it changes.
ModalDialog {
    id: root

    required property AnimeView view

    width: 480
    title: "Avisos y descargas"
    onAboutToShow: folder.text = view.downloadFolder

    component Choice: ComboBox {
        property int chosen: 0
        Layout.preferredWidth: 226
        currentIndex: chosen
        onChosenChanged: currentIndex = chosen
        onOpenedChanged: if (!opened) currentIndex = chosen
        readonly property bool opened: popup.visible
    }
    component Name: Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        Accessible.ignored: true
    }

    // Fixed widths: a Dialog loops when its content follows it.
    GridLayout {
        width: 432
        columns: 2
        columnSpacing: 20
        rowSpacing: 16

        Name {
            text: "Episodios nuevos"
            visible: news.visible
        }
        Choice {
            id: news
            readonly property var values: [1, 2, 0, 3]
            visible: root.view.airing && root.view.inLibrary
            model: ["Avisar", "Avisar y descargar", "No avisar", "Descargar sin avisar"]
            chosen: values.indexOf(root.view.autoDownload ? (root.view.notify ? 2 : 3) : root.view.notify ? 1 : 0)
            Accessible.name: "Episodios nuevos"
            onActivated: index => {
                const value = values[index]
                root.view.setNotify(value === 1 || value === 2)
                root.view.setAutoDownload(value >= 2)
            }
        }

        Name {
            text: root.view.keepAheadLabel
            visible: ahead.visible
        }
        Choice {
            id: ahead
            visible: !root.view.single
            model: root.view.keepAheadTexts
            chosen: root.view.keepAhead
            Accessible.name: root.view.keepAheadLabel
            onActivated: index => root.view.setKeepAhead(index)
        }

        ColumnLayout {
            Layout.columnSpan: 2
            visible: ahead.visible && root.view.keepAhead > 0
            spacing: 2

            CheckBox {
                id: bin
                Layout.leftMargin: -6
                text: root.view.binWatchedLabel
                checked: root.view.binWatched
                Accessible.description: root.view.binWatchedDetail
                onClicked: {
                    root.view.setBinWatched(checked)
                    checked = Qt.binding(() => root.view.binWatched)
                }
            }
            Label {
                Layout.leftMargin: 30
                text: root.view.binWatchedDetail
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
        }

        Name { text: "Audio" }
        Choice {
            model: root.view.audioChoices
            chosen: root.view.audio
            Accessible.name: "Audio"
            onActivated: index => root.view.setAudio(index)
        }

        ColumnLayout {
            Layout.columnSpan: 2
            spacing: 4

            Name { text: "Carpeta" }
            Label {
                id: folder
                Layout.fillWidth: true
                wrapMode: Text.WrapAnywhere
                textFormat: Text.PlainText
                color: Tokens.muted
                Accessible.name: "Carpeta: " + text
            }
        }
    }

    footer: DialogButtonBox {
        Button {
            text: "Cerrar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
