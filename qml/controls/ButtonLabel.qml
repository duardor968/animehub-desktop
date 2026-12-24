pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T

// The icon and the text of a button, tab or row, in one line.
Item {
    id: label

    required property T.AbstractButton target
    property color color: Tokens.ink
    property bool centered: true
    property bool trailingIcon: false

    readonly property bool iconShown: target.display !== T.AbstractButton.TextOnly
                                      && target.icon.source.toString() !== ""
    readonly property bool textShown: target.display !== T.AbstractButton.IconOnly && target.text !== ""
    readonly property real iconRoom: iconShown ? target.icon.width + (textShown ? target.spacing : 0) : 0
    // Measured apart from the text on view: that one answers by the room it is given, and a bar that
    // gives room by what its pieces ask for would go round in circles.
    readonly property real wanted: Math.ceil(metrics.advanceWidth + 0.05)
    // Its width with all there is to see, whatever is on view, and whether its text is cut.
    readonly property real whole: (target.icon.source.toString() !== "" ? target.icon.width + target.spacing : 0) + wanted
    readonly property bool cut: textShown && textRoom < wanted
    readonly property real textRoom: textShown ? Math.min(wanted, Math.max(0, width - iconRoom)) : 0
    readonly property bool iconLast: trailingIcon !== target.mirrored
    readonly property real start: centered ? Math.round((width - iconRoom - textRoom) / 2)
                                  : target.mirrored ? width - iconRoom - textRoom : 0

    implicitWidth: iconRoom + (textShown ? wanted : 0)
    implicitHeight: Math.max(iconShown ? target.icon.height : 0, textShown ? caption.implicitHeight : 0)

    TextMetrics {
        id: metrics
        font: label.target.font
        text: label.target.text
        renderType: caption.renderType
    }
    Loader {
        active: label.iconShown
        x: label.start + (label.iconLast && label.textShown ? label.textRoom + label.target.spacing : 0)
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Icon {
            source: label.target.icon.source
            size: label.target.icon.width
            color: label.target.icon.color.a > 0 ? label.target.icon.color : label.color
        }
    }
    Text {
        id: caption
        x: label.start + (label.iconLast ? 0 : label.iconRoom)
        anchors.verticalCenter: parent.verticalCenter
        width: label.textRoom
        visible: label.textShown
        text: label.target.text
        textFormat: Text.PlainText
        font: label.target.font
        color: label.color
        elide: Text.ElideRight
    }
}
