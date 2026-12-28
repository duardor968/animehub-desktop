import QtQuick
import AnimeHub
import AnimeHub.Controls

// A field that opens a menu, or a panel, to choose what a list shows: the current choice and how many
// it leaves.
AbstractButton {
    id: root

    property string count
    property ActionMenu menu: null
    // In place of the menu: a Popup written in the field.
    property Popup panel: null

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(root) ?? false
    visible: wanted && !folded

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: Tokens.controlHeight
    leftPadding: 16
    rightPadding: 38
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    font.weight: Font.DemiBold
    Accessible.role: Accessible.ButtonMenu
    Accessible.onPressAction: click()
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
    Keys.onDownPressed: click()
    onClicked: {
        if (panel === null)
            menu.show(root)
        else if (panel.visible)
            panel.close()
        else
            panel.open()
    }

    background: Face {
        target: root
        over: root.hovered
        down: root.down || (root.menu?.visible ?? false) || (root.panel?.visible ?? false)

        Glyph {
            x: parent.width - width - 15
            anchors.verticalCenter: parent.verticalCenter
            glyph: Theme.icon.chevronDown
            size: 12
        }
    }
    contentItem: Item {
        // By what there is to say, not by what is on view: folded, it takes the same.
        readonly property real countRoom: root.count !== "" ? 8 + counted.implicitWidth : 0
        implicitWidth: choice.implicitWidth + countRoom

        Label {
            id: choice
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, parent.width - parent.countRoom)
            text: root.text
            font.weight: root.font.weight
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
