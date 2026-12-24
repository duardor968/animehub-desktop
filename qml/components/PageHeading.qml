import QtQuick
import QtQuick.Layouts
import AnimeHub.Controls

// A page's title with its count and, at the end of the line, what the page can do. Smaller, for a
// part of a page (`section`).
RowLayout {
    id: root

    property string title
    property string count
    property string detail
    property bool section: false
    default property alias tools: tools.data

    spacing: 16

    Column {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: 4

        Row {
            width: parent.width
            spacing: 12

            Label {
                width: Math.min(Math.ceil(implicitWidth),
                                parent.width - (counted.visible ? counted.implicitWidth + 12 : 0))
                text: root.title
                elide: Text.ElideRight
                font.family: Tokens.display
                font.pixelSize: root.section ? Tokens.sectionSize : Tokens.titleSize
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
            }
            Label {
                id: counted
                visible: text !== ""
                text: root.count
                color: Tokens.muted
                font.family: Tokens.display
                font.pixelSize: root.section ? Tokens.sectionSize : Tokens.titleSize
            }
        }
        Label {
            visible: text !== ""
            width: parent.width
            text: root.detail
            elide: Text.ElideRight
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
        }
    }
    Row {
        id: tools
        Layout.alignment: Qt.AlignBottom
        spacing: 10
    }
}
