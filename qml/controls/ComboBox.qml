pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T

T.ComboBox {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    leftPadding: mirrored ? 34 : 14
    rightPadding: mirrored ? 14 : 34
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    delegate: ItemDelegate {
        required property var model
        required property int index

        width: ListView.view.width
        text: model[control.textRole]
        highlighted: control.highlightedIndex === index
        ticked: control.currentIndex === index
        hoverEnabled: control.hoverEnabled
    }

    indicator: Icon {
        x: control.mirrored ? 14 : control.width - width - 14
        y: (control.height - height) / 2
        size: 12
        source: "image://glyph/e70d"
        color: control.enabled ? Tokens.secondary : Tokens.edge(0.25)
    }

    // A TextInput and not a Text: ComboBox measures its widest option with it.
    contentItem: TextInput {
        id: words
        clip: width < implicitWidth
        text: control.editable ? control.editText : control.displayText
        font: control.font
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.34)
        selectionColor: Tokens.accentFill
        selectedTextColor: Tokens.accentInk
        verticalAlignment: Text.AlignVCenter
        enabled: control.editable
        autoScroll: control.editable
        readOnly: control.down
        inputMethodHints: control.inputMethodHints
        validator: control.validator
        selectByMouse: control.selectTextByMouse
        T.ContextMenu.menu: written.item as T.Menu

        // Most only choose.
        Loader {
            id: written
            active: control.editable
            sourceComponent: EditMenu { editor: words }
        }
    }

    background: Rectangle {
        implicitWidth: 160
        implicitHeight: Tokens.controlHeight
        radius: Tokens.fieldRadius
        color: Tokens.layer(!control.enabled ? 0.04 : control.down ? 0.05 : control.hovered ? 0.11 : 0.07)
        border.width: Tokens.outline
        border.color: Tokens.outlineOf(control.enabled)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        FocusRing { target: control; radiusInside: parent.radius }
    }

    // Under the box, or over it where the window ends too soon.
    popup: T.Popup {
        y: control.height + 6
        width: control.width
        height: Math.min(implicitContentHeight + topPadding + bottomPadding,
                         control.Window.height - topMargin - bottomMargin)
        margins: 8
        z: 300 // as a menu
        padding: 6
        font: control.font

        enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.fast } }
        exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Tokens.fast } }

        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: control.delegateModel
            currentIndex: control.highlightedIndex
            highlightMoveDuration: 0
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
        }
        background: Surface {}
    }
}
