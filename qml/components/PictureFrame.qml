import QtQuick
import AnimeHub
import AnimeHub.Controls

// A card's picture, and what is drawn on it. It lifts and shows whole while the card is `lit`; on
// the light canvas it also rests on a soft shadow, so a pale picture has an edge. What is over it
// moves with it, its corner included.
Item {
    id: root

    property url source
    property real radius: Tokens.pictureRadius
    property bool lit: false
    property alias marked: picture.marked
    property alias corner: picture.corner
    property alias radii: picture.radii
    property alias decoded: picture.decoded
    readonly property alias settled: picture.settled
    // With others behind it: it leaves its shadow on them and has a rim of light on dark, and it does
    // not grow, for they open. `back`: one of them is in front.
    property bool piled: false
    property bool back: false

    scale: lit && !piled && !Tokens.reducedMotion ? 1.02 : 1
    Behavior on scale { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

    // Qt's RectangularShadow knows nothing of a corner turned down, and would show through it.
    component SheetShadow: ShaderEffect {
        property real drop
        property real blur
        property color color
        readonly property real radius: root.radius
        readonly property real fold: picture.fold
        readonly property real bend: root.corner?.bend ?? 0
        readonly property size size: Qt.size(root.width, root.height)

        x: -blur
        y: drop - blur
        width: root.width + 2 * blur
        height: root.height + 2 * blur
        fragmentShader: "qrc:/qt/qml/AnimeHub/qml/components/shaders/shadow.frag.qsb"
    }
    SheetShadow {
        visible: !Tokens.contrast && (root.piled || (!Tokens.dark && !root.lit))
        drop: 2
        blur: root.piled ? 12 : 8
        color: !root.piled ? Tokens.restShadow : Tokens.dark ? Qt.rgba(0, 0, 0, 0.62) : Qt.rgba(0.1, 0.1, 0.16, 0.32)
    }
    SheetShadow {
        visible: opacity > 0 && !Tokens.contrast
        drop: 8
        blur: 24
        color: Tokens.liftShadow
        opacity: root.lit ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
    }
    Picture {
        id: picture
        anchors.fill: parent
        radius: root.radius
        source: root.source
        shade: root.back ? 0.40 : root.lit ? 0 : Tokens.restShade
        edge: root.piled && Tokens.dark && !Tokens.contrast ? Qt.rgba(1, 1, 1, 0.20) : Tokens.pictureEdge
        Behavior on shade { NumberAnimation { duration: Tokens.fast } }
    }
}
