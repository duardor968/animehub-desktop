import QtQuick
import QtQuick.Templates as T

// A text field's right-click menu.
Menu {
    id: root

    // The TextField, TextInput or TextEdit it belongs to.
    required property Item editor

    readonly property TextInput input: editor as TextInput
    readonly property bool writable: input !== null && !input.readOnly
    readonly property bool marked: input !== null && input.selectedText !== ""
    // A password is typed, never taken out.
    readonly property bool readable: input !== null && input.echoMode === TextInput.Normal

    popupType: T.Popup.Item

    MenuItem {
        text: "Deshacer"
        enabled: root.writable && root.input.canUndo
        onTriggered: root.input.undo()
    }
    MenuItem {
        text: "Rehacer"
        enabled: root.writable && root.input.canRedo
        onTriggered: root.input.redo()
    }
    MenuSeparator {}
    MenuItem {
        text: "Cortar"
        enabled: root.writable && root.marked && root.readable
        onTriggered: root.input.cut()
    }
    MenuItem {
        text: "Copiar"
        enabled: root.marked && root.readable
        onTriggered: root.input.copy()
    }
    MenuItem {
        text: "Pegar"
        enabled: root.writable && root.input.canPaste
        onTriggered: root.input.paste()
    }
    MenuItem {
        text: "Eliminar"
        enabled: root.writable && root.marked
        onTriggered: root.input.remove(root.input.selectionStart, root.input.selectionEnd)
    }
    MenuSeparator {}
    MenuItem {
        text: "Seleccionar todo"
        enabled: root.input !== null && root.input.length > 0
        onTriggered: root.input.selectAll()
    }
}
