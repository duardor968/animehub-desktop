pragma ComponentBehavior: Bound

import QtQuick

// An icon of the app's `image://glyph/<code>` provider. The icon font's own (four hex digits) are
// drawn as text, sharp at any scale and tinted for free; the vector ones as an image.
Item {
    id: icon

    property string source
    property int size: 16
    property color color: Tokens.ink

    readonly property string code: /^image:\/\/glyph\/[0-9a-fA-F]{4}$/.test(source) ? source.slice(-4) : ""

    implicitWidth: size
    implicitHeight: size
    Accessible.ignored: true

    Text {
        anchors.centerIn: parent
        text: icon.code !== "" ? String.fromCharCode(parseInt(icon.code, 16)) : ""
        textFormat: Text.PlainText
        color: icon.color
        font.family: Tokens.iconFont
        font.pixelSize: icon.size
        Accessible.ignored: true
    }
    Loader {
        anchors.fill: parent
        active: icon.source !== "" && icon.code === ""
        sourceComponent: Image {
            // The provider tints it: its query takes "rrggbb".
            source: icon.source + "?color=" + icon.color.toString().slice(-6)
            sourceSize: Qt.size(Math.ceil(icon.size * Screen.devicePixelRatio),
                                Math.ceil(icon.size * Screen.devicePixelRatio))
            opacity: icon.color.a
        }
    }
}
