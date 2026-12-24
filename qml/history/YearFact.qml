import QtQuick
import AnimeHub
import AnimeHub.Controls

// One thing that stood out in the year. One about a work opens it.
ItemDelegate {
    id: root

    property var fact: null
    readonly property string slug: fact?.slug ?? ""
    readonly property bool opens: slug !== ""

    signal opened(string slug)

    height: opens ? 64 : 56
    leftInset: -10
    rightInset: -10
    enabled: true
    hoverEnabled: opens
    focusPolicy: opens ? Qt.StrongFocus : Qt.NoFocus
    Accessible.role: opens ? Accessible.Button : Accessible.StaticText
    Accessible.name: [fact?.caption, fact?.value, fact?.detail].filter(part => part).join(", ")
    ToolTip.visible: hovered && value.truncated
    ToolTip.delay: Tokens.tooltipDelay
    ToolTip.timeout: Tokens.tooltipTimeout
    ToolTip.text: fact?.value ?? ""
    onClicked: if (opens) opened(slug)

    contentItem: Item {
        Picture {
            id: poster
            visible: root.opens
            anchors.verticalCenter: parent.verticalCenter
            x: -root.leftPadding
            width: 34
            height: 48
            radius: 4
            source: root.fact?.posterUrl ?? ""
            shade: root.hovered ? 0 : Tokens.restShade
        }
        Column {
            x: -root.leftPadding + (root.opens ? 48 : 0)
            width: parent.width + root.leftPadding + root.rightPadding - (root.opens ? 48 : 0) - detail.width - 16
            anchors.verticalCenter: parent.verticalCenter
            spacing: 1

            Label {
                width: parent.width
                text: root.fact?.caption ?? ""
                elide: Text.ElideRight
                color: Tokens.muted
                font.pixelSize: Tokens.metaSize
                Accessible.ignored: true
            }
            Label {
                id: value
                width: parent.width
                text: root.fact?.value ?? ""
                elide: Text.ElideRight
                font.pixelSize: Tokens.subSize
                font.weight: Font.DemiBold
                Accessible.ignored: true
            }
        }
        Label {
            id: detail
            x: parent.width + root.rightPadding - width
            anchors.verticalCenter: parent.verticalCenter
            text: root.fact?.detail ?? ""
            color: Tokens.secondary
            Accessible.ignored: true
        }
    }
}
