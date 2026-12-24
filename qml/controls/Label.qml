import QtQuick
import QtQuick.Templates as T

T.Label {
    color: enabled ? Tokens.ink : Tokens.inkAt(0.34)
    linkColor: Tokens.accentText
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize
}
