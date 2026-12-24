pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Templates as T

// The rounded search box: a magnifier, and a cross while there is something to clear.
T.SearchField {
    id: control

    readonly property bool editing: activeFocus || contentItem.activeFocus

    implicitWidth: implicitBackgroundWidth + leftInset + rightInset
    implicitHeight: implicitBackgroundHeight + topInset + bottomInset
    leftPadding: mirrored ? 36 : 42
    rightPadding: mirrored ? 42 : 36
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    Accessible.name: placeholderText

    searchIndicator.indicator: Icon {
        x: control.mirrored ? control.width - width - 16 : 16
        y: (control.height - height) / 2
        size: 16
        source: "image://glyph/e721"
        color: control.enabled ? Tokens.secondary : Tokens.inkAt(0.30)
    }

    clearIndicator.indicator: Rectangle {
        implicitWidth: 28
        implicitHeight: 28
        x: control.mirrored ? 4 : control.width - width - 4
        y: (control.height - height) / 2
        visible: control.text !== ""
        radius: 14
        color: Tokens.layer(control.clearIndicator.pressed ? 0.05 : control.clearIndicator.hovered ? 0.10 : 0)
        Accessible.role: Accessible.Button
        Accessible.name: "Limpiar búsqueda"
        Accessible.onPressAction: field.clear()
        T.ToolTip.visible: control.clearIndicator.hovered && visible
        T.ToolTip.delay: Tokens.tooltipDelay
        T.ToolTip.timeout: Tokens.tooltipTimeout
        T.ToolTip.text: "Limpiar búsqueda"

        Icon {
            anchors.centerIn: parent
            size: 12
            source: "image://glyph/e711"
            color: control.clearIndicator.hovered ? Tokens.ink : Tokens.secondary
        }
    }

    contentItem: T.TextField {
        id: field
        text: control.text
        font: control.font
        color: control.enabled ? Tokens.ink : Tokens.inkAt(0.34)
        placeholderText: control.placeholderText
        selectByMouse: control.selectTextByMouse
        selectionColor: Tokens.accentFill
        selectedTextColor: Tokens.accentInk
        verticalAlignment: TextInput.AlignVCenter
        Accessible.name: control.placeholderText
        T.ContextMenu.menu: EditMenu { editor: field }

        Text {
            anchors.fill: parent
            visible: field.length === 0 && field.preeditText === ""
            text: control.placeholderText
            textFormat: Text.PlainText
            font: control.font
            color: control.enabled ? Tokens.muted : Tokens.inkAt(0.30)
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            Accessible.ignored: true
        }
    }

    background: Rectangle {
        implicitWidth: 200
        implicitHeight: Tokens.controlHeight
        radius: height / 2
        color: Tokens.layer(!control.enabled ? 0.04 : control.hovered && !control.editing ? 0.10 : 0.07)
        border.width: Tokens.contrast && control.editing ? 2 : 1
        border.color: control.editing ? (Tokens.contrast ? Tokens.accent : Qt.alpha(Tokens.accent, 0.85))
                      : Tokens.contrast ? Tokens.outlineOf(control.enabled) : "transparent"
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }
    }

    // What the field suggests, for a page that gives it a model.
    popup: T.Popup {
        y: control.height + 6
        width: control.width
        height: Math.min(implicitContentHeight + topPadding + bottomPadding,
                         control.Window.height - topMargin - bottomMargin)
        margins: 8
        padding: 6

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
    delegate: ItemDelegate {
        required property var model
        required property int index

        width: ListView.view.width
        text: model[control.textRole]
        highlighted: control.highlightedIndex === index
    }
}
