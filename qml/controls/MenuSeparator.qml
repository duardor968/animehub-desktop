import QtQuick
import QtQuick.Templates as T

T.MenuSeparator {
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding

    contentItem: Rectangle {
        implicitWidth: 180
        implicitHeight: 1
        color: Tokens.overlayEdge
    }
}
