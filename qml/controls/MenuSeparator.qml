import QtQuick
import QtQuick.Templates as T

T.MenuSeparator {
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding
    verticalPadding: 4
    horizontalPadding: 8

    contentItem: Rectangle {
        implicitWidth: 180
        implicitHeight: 1
        color: Tokens.overlayEdge
    }
}
