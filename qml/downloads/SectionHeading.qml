import QtQuick
import AnimeHub
import AnimeHub.Controls

// A section's name with how many it holds, which folds it, what they come to (`details`, as the parts
// of a StateLine), and at the end of the line what can be done with all of it.
Item {
    id: root

    property string title
    property int count
    property bool folded: false
    property var details: []
    default property alias tools: tools.data

    // Beside the name, or under it where the tools leave no room.
    readonly property bool under: width < 900

    signal toggled()

    implicitHeight: Tokens.controlHeight + (facts.visible && under ? 20 : 0)

    AbstractButton {
        id: fold
        x: -8
        width: Math.min(line.implicitWidth + 16, root.width + 16)
        height: Tokens.controlHeight
        focusPolicy: Qt.StrongFocus
        Accessible.role: Accessible.Heading
        Accessible.name: [root.title + " (" + Theme.count(root.count) + ")"].concat(root.details.map(part => part[0]))
                         .filter(part => part !== "").join(", ")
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
                    text: Theme.count(root.count)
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
    StateLine {
        id: facts
        visible: text !== ""
        parts: root.details.filter(part => part[0] !== "")
        anchors.left: root.under ? parent.left : fold.right
        anchors.leftMargin: root.under ? 0 : 12
        anchors.right: root.under ? parent.right : tools.left
        anchors.rightMargin: root.under ? 0 : 16
        y: root.under ? 42 : 15
    }
    Row {
        id: tools
        anchors.right: parent.right
        anchors.verticalCenter: fold.verticalCenter
        spacing: 8
    }
}
