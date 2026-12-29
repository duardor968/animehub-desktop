import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// "Descargar un rango…": the episodes from one number to another, specials in between included. It
// already shows how many and where, so it is the only question asked.
ModalDialog {
    id: dialog

    required property AnimeView view

    readonly property bool inverted: start.value > end.value
    readonly property int count: inverted ? 0 : view.missingBetween(start.value, end.value)

    width: 420
    title: Theme.downloadLabel("un rango", view.missingLater)

    onAboutToShow: {
        start.from = Math.floor(view.firstNumber)
        start.to = Math.ceil(view.lastNumber)
        end.from = start.from
        end.to = start.to
        start.value = Math.floor(view.firstMissing)
        end.value = Math.ceil(view.lastNumber)
    }
    onOpened: start.contentItem.forceActiveFocus(InputModality.reason)
    onAccepted: if (!inverted && count > 0) view.downloadRange(start.value, end.value)

    // Enter works the main button from a number too, but for one half written, as the 2 of 24 where
    // the first episode is the 13.
    function submit() {
        if (downloadButton.enabled && [start, end].every(box => box.valueFromText(box.displayText, box.locale) === box.value))
            accept()
    }

    // Fixed widths: a Dialog loops when its content follows it.
    ColumnLayout {
        width: 372
        spacing: 16
        Keys.onReturnPressed: event => {
            event.accepted = true
            dialog.submit()
        }
        Keys.onEnterPressed: event => {
            event.accepted = true
            dialog.submit()
        }

        RowLayout {
            spacing: 16

            ColumnLayout {
                spacing: 6

                Label {
                    text: "Desde"
                    color: Tokens.ink
                }

                SpinBox {
                    id: start
                    editable: true
                    live: true
                    Layout.preferredWidth: 150
                    Accessible.name: "Desde el episodio"
                }
            }

            ColumnLayout {
                spacing: 6

                Label {
                    text: "Hasta"
                    color: Tokens.ink
                }

                SpinBox {
                    id: end
                    editable: true
                    live: true
                    Layout.preferredWidth: 150
                    Accessible.name: "Hasta el episodio"
                }
            }
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: dialog.inverted ? Tokens.danger : Tokens.secondary
            lineHeight: 1.2
            text: dialog.inverted ? "El episodio inicial no puede ser mayor que el final."
                  : dialog.count === 0 ? "Ya está todo en disco o en Descargas"
                  : (dialog.count === 1 ? "1 episodio, en:" : Theme.count(dialog.count) + " episodios, en:")
        }

        // The folder on a line of its own: a path breaks anywhere, never leaving "C:" alone.
        Label {
            Layout.fillWidth: true
            Layout.topMargin: -12
            visible: !dialog.inverted && dialog.count > 0
            wrapMode: Text.WrapAnywhere
            color: Tokens.ink
            text: dialog.view.downloadFolder
        }
    }

    footer: DialogFoot {
        Button {
            id: downloadButton
            highlighted: true
            text: Theme.downloadLabel("", dialog.view.missingLater)
            enabled: !dialog.inverted && dialog.count > 0
            onClicked: dialog.accept()
        }
        Button {
            text: "Cancelar"
            onClicked: dialog.reject()
        }
    }
}
