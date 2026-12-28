import QtQuick
import AnimeHub
import AnimeHub.Controls

// The person's note about an anime: a few lines, kept as they are written.
ModalDialog {
    id: root

    required property AnimeView view

    width: 480
    title: "Nota"
    onAboutToShow: {
        editor.text = view.note
        editor.cursorPosition = editor.length
    }
    onOpened: editor.forceActiveFocus(InputModality.reason)
    onAccepted: view.setNote(editor.text)

    Rectangle {
        implicitWidth: 432
        implicitHeight: 168
        radius: Tokens.controlRadius
        color: Tokens.layer(field.hovered ? 0.10 : 0.07)
        border.width: Tokens.contrast && editor.activeFocus ? 2 : 1
        border.color: editor.activeFocus ? (Tokens.contrast ? Tokens.accent : Qt.alpha(Tokens.accent, 0.85))
                      : Tokens.contrast ? Tokens.contrastInk : Tokens.edge(0.10)

        HoverHandler {
            id: field
            cursorShape: Qt.IBeamCursor
        }
        Flickable {
            id: scroller
            anchors.fill: parent
            anchors.margins: 12
            contentWidth: width
            contentHeight: editor.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            ScrollBar.vertical: ScrollBar { rightPadding: 0 }

            TextEdit {
                id: editor
                width: scroller.width
                height: Math.max(implicitHeight, scroller.height)
                activeFocusOnTab: true
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                selectByMouse: true
                color: Tokens.ink
                selectionColor: Tokens.accentFill
                selectedTextColor: Tokens.accentInk
                font.family: Tokens.text
                font.pixelSize: Tokens.bodySize
                Accessible.name: "Nota"
                Accessible.multiLine: true
                // Tab is for moving on, as in every other field.
                KeyNavigation.priority: KeyNavigation.BeforeItem
                KeyNavigation.tab: saveButton
                onCursorRectangleChanged: {
                    if (cursorRectangle.y < scroller.contentY)
                        scroller.contentY = cursorRectangle.y
                    else if (cursorRectangle.y + cursorRectangle.height > scroller.contentY + scroller.height)
                        scroller.contentY = cursorRectangle.y + cursorRectangle.height - scroller.height
                }
            }
        }
    }

    footer: DialogButtonBox {
        defaultButton: saveButton
        Button {
            id: saveButton
            text: "Guardar"
            enabled: editor.text.trim() !== root.view.note
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
        Button {
            text: "Cancelar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
