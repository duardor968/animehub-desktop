import QtQuick
import QtQuick.Templates as T

T.Label {
    id: label

    // As a piece of a Bar, which says what they are.
    property bool wanted: true
    readonly property bool folded: (parent as BarLine)?.folded.includes(label) ?? false
    visible: wanted && !folded

    color: enabled ? Tokens.ink : Tokens.inkAt(0.34)
    linkColor: Tokens.accentText
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
}
