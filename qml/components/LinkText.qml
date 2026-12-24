import QtQuick
import AnimeHub.Controls

// A word that takes somewhere, among others in a line: a genre, a page of the breadcrumb.
AbstractButton {
    id: root

    property color color: Tokens.secondary

    implicitWidth: implicitContentWidth
    implicitHeight: Math.max(24, implicitContentHeight)
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
    Accessible.role: Accessible.Link
    Accessible.onPressAction: click()
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()

    HoverHandler { cursorShape: Qt.PointingHandCursor }

    background: Item { FocusRing { target: root; radiusInside: 2 } }
    contentItem: Label {
        text: root.text
        font.family: root.font.family
        font.pixelSize: root.font.pixelSize
        font.weight: root.font.weight
        color: root.hovered || root.activeFocus && Tokens.keyboardInUse ? Tokens.ink : root.color
        font.underline: root.hovered
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
}
