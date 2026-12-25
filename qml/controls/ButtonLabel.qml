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
    // Its icon alone.
    property bool bare: target.display === T.AbstractButton.IconOnly

    readonly property bool iconShown: target.display !== T.AbstractButton.TextOnly
                                      && target.icon.source.toString() !== ""
    readonly property bool textShown: !bare && target.text !== ""
    readonly property real iconRoom: iconShown ? target.icon.width + (textShown ? target.spacing : 0) : 0
    // Asked for while the text is hidden too: one that asks only when it comes back is told 0, and
    // the button does not grow.
    readonly property real wanted: caption.implicitWidth
    // Its width with all there is to see, whatever is on view, and whether its text is cut.
    readonly property real whole: (iconShown ? target.icon.width + (target.text !== "" ? target.spacing : 0) : 0) + Math.ceil(wanted)
    readonly property bool cut: textShown && textRoom < wanted
    readonly property real textRoom: textShown ? Math.min(wanted, Math.max(0, width - iconRoom)) : 0
    readonly property bool iconLast: trailingIcon !== target.mirrored
    readonly property real start: centered ? Math.round((width - iconRoom - textRoom) / 2)
                                  : target.mirrored ? width - iconRoom - textRoom : 0

    implicitWidth: iconRoom + (textShown ? Math.ceil(wanted) : 0)
    implicitHeight: Math.max(iconShown ? target.icon.height : 0, textShown ? caption.implicitHeight : 0)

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
