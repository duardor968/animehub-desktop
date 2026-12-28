import QtQuick

// The shadow of a sheet with rounded corners, as Qt's RectangularShadow, which knows nothing of a corner
// turned down and would show through it. Its place is the sheet's; it draws around it. With a `reach`,
// only its right side, from that far in: of a sheet with others behind, the rest is not seen.
ShaderEffect {
    id: root

    property size size
    property real radius
    property real drop
    property real blur
    property color color
    property real fold: 0
    property real bend: 0
    property real reach: size.width + blur
    readonly property real begins: Math.max(-blur, size.width - reach)

    x: begins
    y: drop - blur
    width: size.width + blur - begins
    height: size.height + 2 * blur
    fragmentShader: "qrc:/qt/qml/AnimeHub/qml/components/shaders/shadow.frag.qsb"
}
