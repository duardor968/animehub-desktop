import QtQuick
import QtQuick.Templates as T

// A panel that floats beside what opened it.
T.Popup {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight, implicitContentHeight + topPadding + bottomPadding)
    margins: 12
    padding: 16
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.fast } }
    exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Tokens.fast } }

    background: Surface {}
}
