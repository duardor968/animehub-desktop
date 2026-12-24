import QtQuick
import QtQuick.Effects
import AnimeHub
import AnimeHub.Controls

// A card's picture, and what is drawn on it. It lifts and shows whole while the card is `lit`; on
// the light canvas it also rests on a soft shadow, so a pale picture has an edge.
Item {
    id: root

    property url source
    property real radius: Tokens.pictureRadius
    property bool lit: false
    property alias marked: picture.marked

    scale: lit && !Tokens.reducedMotion ? 1.02 : 1
    Behavior on scale { NumberAnimation { duration: Tokens.fast; easing.type: Easing.OutCubic } }

    RectangularShadow {
        anchors.fill: parent
        visible: !Tokens.dark && !Tokens.contrast && !root.lit
        radius: root.radius
        offset.y: 2
        blur: 8
        color: Tokens.restShadow
    }
    RectangularShadow {
        anchors.fill: parent
        visible: opacity > 0 && !Tokens.contrast
        radius: root.radius
        offset.y: 8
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
        shade: root.lit ? 0 : Tokens.restShade
        Behavior on shade { NumberAnimation { duration: Tokens.fast } }
    }
}
