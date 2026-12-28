import QtQuick

// What darkens the window under a modal dialog; by it a ToolTip knows what is below one.
Rectangle {
    color: Tokens.veil
    Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
}
