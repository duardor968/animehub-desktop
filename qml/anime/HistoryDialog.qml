pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import AnimeHub
import AnimeHub.Controls

// When this anime was watched, newest first, by days. Taking a line out changes nothing of what is
// watched, and can be undone.
ModalDialog {
    id: root

    required property AnimeView view

    width: 480
    title: "Historial"
    onOpened: lines.forceActiveFocus(InputModality.reason)

    ListView {
        id: lines
        implicitWidth: 432
        implicitHeight: Math.min(Math.max(contentHeight, 60), 420)
        model: root.view.history
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        activeFocusOnTab: true
        keyNavigationEnabled: true
        Accessible.role: Accessible.List
        Accessible.name: root.title
        ScrollBar.vertical: ScrollBar {}

        section.property: "day"
        section.delegate: Label {
            required property string section
            width: lines.width
            topPadding: 14
            bottomPadding: 4
            text: section
            color: Tokens.muted
            font.pixelSize: Tokens.metaSize
            font.weight: Font.DemiBold
            Accessible.role: Accessible.Heading
        }

        delegate: Item {
            id: line

            required property int index
            required property string text
            required property string detail
            required property string time

            width: lines.width
            height: 44
            Accessible.role: Accessible.ListItem
            Accessible.name: [text, detail, time].filter(part => part !== "").join(", ")

            ColumnLayout {
                anchors.left: parent.left
                anchors.right: hour.left
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                spacing: 1

                Label {
                    Layout.fillWidth: true
                    text: line.text
                    elide: Text.ElideRight
                    Accessible.ignored: true
                }
                Label {
                    Layout.fillWidth: true
                    visible: text !== ""
                    text: line.detail
                    color: Tokens.muted
                    font.pixelSize: Tokens.metaSize
                    elide: Text.ElideRight
                    Accessible.ignored: true
                }
            }
            Label {
                id: hour
                anchors.right: remove.left
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: line.time
                color: Tokens.muted
                font.features: ({ "tnum": 1 })
                Accessible.ignored: true
            }
            ToolButton {
                id: remove
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                icon.source: Theme.source(Theme.icon.cancel)
                icon.width: 12
                display: AbstractButton.IconOnly
                text: "Quitar del historial"
                Accessible.name: text + ": " + line.Accessible.name
                onClicked: root.view.history.remove(line.index)
            }
        }

        Label {
            visible: root.view.history.empty
            anchors.verticalCenter: parent.verticalCenter
            text: root.view.history.emptyText
            color: Tokens.muted
        }
    }

    footer: DialogButtonBox {
        Button {
            text: "Cerrar"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}
