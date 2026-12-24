import QtQuick

// A line of a menu or of a list of options under the pointer or the arrows.
Rectangle {
    property bool lit: false
    property bool pressed: false
    // Against the panel's own corners.
    property bool first: false
    property bool last: false

    color: Tokens.layer(!enabled ? 0 : pressed ? 0.05 : lit ? 0.10 : 0)
    border.width: lit ? Tokens.outline : 0
    border.color: Tokens.outlineOf(enabled)
    topLeftRadius: first ? Tokens.overlayRadius - 1 : 0
    topRightRadius: topLeftRadius
    bottomLeftRadius: last ? Tokens.overlayRadius - 1 : 0
    bottomRightRadius: bottomLeftRadius
    antialiasing: first || last
}
