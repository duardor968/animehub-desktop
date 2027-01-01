pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T

T.ComboBox {
    id: control

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(control) ?? false
    visible: wanted && !folded

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)
    leftPadding: mirrored ? 38 : 16
    rightPadding: mirrored ? 16 : 38
    // Its text begins on a whole pixel, as that of a button: those of a bar are on one line at any scale.
    bottomPadding: Math.ceil(letters.height) % 2
    FontMetrics { id: letters; font: control.font }
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold

    delegate: ItemDelegate {
        id: option
        required property var model
        required property int index

        width: ListView.view.width
        text: model[control.textRole]
        highlighted: control.highlightedIndex === index
        ticked: control.currentIndex === index
        hoverEnabled: control.hoverEnabled
        rightPadding: 38
        font.weight: Font.Normal
        background: LineFace {
            implicitHeight: 40
            lit: option.hovered || option.highlighted
            pressed: option.down
            first: option.index === 0
            last: option.index === control.count - 1
        }

        Icon {
            visible: option.ticked
            x: option.width - width - 14
            y: (option.height - height) / 2
            size: 14
            source: "image://glyph/e73e"
        }
    }

    indicator: Icon {
        x: control.mirrored ? 15 : control.width - width - 15
        y: (control.height - height) / 2
        size: 12
        source: "image://glyph/e70d"
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.34)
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

    background: Face {
        implicitWidth: 160
        implicitHeight: Tokens.controlHeight
        target: control
        over: control.hovered
        down: control.down
        on: control.editable && control.activeFocus
        ringed: !control.editable
    }

    // Under the box, or over it where the window ends too soon.
    popup: T.Popup {
        y: control.height + 6
        width: control.width
        height: Math.min(implicitContentHeight + topPadding + bottomPadding,
                         control.Window.height - topMargin - bottomMargin)
        margins: 8
        z: 300 // as a menu
        padding: 1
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
            WheelScroll {}
        }
        background: Surface {}
    }
}
