import QtQuick
import AnimeHub
import AnimeHub.Controls

// A section's name with how many it holds, which folds it, and at the end of the line what can be
// done with all of it.
Item {
    id: root

    property string title
    property int count
    property bool folded: false
    default property alias tools: tools.data

    signal toggled()

    implicitHeight: Tokens.controlHeight

    AbstractButton {
        id: fold
        x: -8
        width: Math.min(line.implicitWidth + 16, root.width + 16)
        height: parent.height
        focusPolicy: Qt.StrongFocus
        Accessible.role: Accessible.Heading
        Accessible.name: root.title + " (" + root.count + ")"
        // QML has no expanded state: a toggle reads as one.
        Accessible.checkable: true
        Accessible.checked: !root.folded
        Accessible.onPressAction: click()
        Keys.onReturnPressed: click()
        Keys.onEnterPressed: click()
        onClicked: root.toggled()

        background: Item { FocusRing { target: fold; radiusInside: Tokens.controlRadius; inset: true } }
        contentItem: Item {
            Row {
                id: line
                x: 8
                anchors.verticalCenter: parent.verticalCenter
                spacing: 10

                Label {
                    text: root.title
                    font.family: Tokens.display
                    font.pixelSize: Tokens.sectionSize
                    font.weight: Font.DemiBold
                    Accessible.ignored: true
                }
                Label {
                    text: root.count
                    color: Tokens.muted
                    font.family: Tokens.display
                    font.pixelSize: Tokens.sectionSize
                    Accessible.ignored: true
                }
                Glyph {
                    anchors.verticalCenter: parent.verticalCenter
                    glyph: root.folded ? Theme.icon.chevronRight : Theme.icon.chevronDown
                    size: 11
                    color: fold.hovered ? Tokens.ink : Tokens.muted
                }
            }
        }
    }
    Row {
        id: tools
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: 8
    }
}
