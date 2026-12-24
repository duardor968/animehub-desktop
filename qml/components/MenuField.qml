import QtQuick
import AnimeHub
import AnimeHub.Controls

// A field that opens a menu to choose what a list shows: the current choice and how many it leaves.
AbstractButton {
    id: root

    property string count
    property ActionMenu menu: null

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: Tokens.controlHeight
    leftPadding: 14
    rightPadding: 36
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    Accessible.role: Accessible.ButtonMenu
    Accessible.onPressAction: click()
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
    Keys.onDownPressed: click()
    onClicked: menu.show(root)

    background: Rectangle {
        radius: Tokens.fieldRadius
        color: Tokens.layer(!root.enabled ? 0.04 : root.down || root.menu?.visible ? 0.05 : root.hovered ? 0.11 : 0.07)
        border.width: Tokens.outline
        border.color: Tokens.outlineOf(root.enabled)
        Behavior on color { ColorAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

        FocusRing { target: root; radiusInside: Tokens.fieldRadius }
        Glyph {
            x: parent.width - width - 14
            anchors.verticalCenter: parent.verticalCenter
            glyph: Theme.icon.chevronDown
            size: 12
        }
    }
    contentItem: Item {
        implicitWidth: choice.implicitWidth + (counted.visible ? 8 + counted.implicitWidth : 0)

        Label {
            id: choice
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, parent.width - (counted.visible ? 8 + counted.implicitWidth : 0))
            text: root.text
            elide: Text.ElideRight
            Accessible.ignored: true
        }
        Label {
            id: counted
            anchors.left: choice.right
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            visible: text !== ""
            text: root.count
            color: Tokens.muted
            Accessible.ignored: true
        }
    }
}
