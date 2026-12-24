pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A page's art, dissolving into the canvas on every side it does not end with the window: the art's
// own colours as soft fields across the whole width, and over them the picture. Without a picture
// only the colours of `fallback` (a poster) stay: a small picture is never blown up. A new one
// cross-fades over the old one, once it is there to be seen.
Item {
    id: root

    property url source
    property url fallback
    // The zones the picture leaves to its colours: a list on the left, an agenda on the right.
    property real leftZone: 0
    property real rightZone: 0
    // How much of the height stays clear before the canvas rises from the bottom.
    property real clearTop: 0.40
    // 1 the art, 0 only the canvas: for a page that scrolls over it.
    property real strength: 1

    readonly property bool hasArt: String(source) !== ""

    property Layer front: null
    property Layer incoming: null

    function present() {
        const next = front === first ? second : first
        next.art = source
        next.colours = hasArt ? source : fallback
        incoming = next
        settle()
    }
    function settle() {
        if (incoming === null || !incoming.ready)
            return
        incoming.z = 1
        incoming.opacity = 1
        if (front !== null && front !== incoming) {
            front.z = 0
            front.opacity = 0
        }
        front = incoming
        incoming = null
    }
    readonly property string key: source + "|" + fallback
    onKeyChanged: present()
    Component.onCompleted: present()

    clip: true
    visible: !Tokens.contrast

    component Layer: Item {
        id: plane

        property url art
        property url colours
        // Asked again as colours arrive.
        readonly property url field: AmbientPalette.revision >= 0 ? AmbientPalette.wash(colours, Tokens.dark) : ""
        readonly property bool colouring: AmbientPalette.revision >= 0 && String(field) === ""
                                          && AmbientPalette.pending(colours)
        readonly property bool ready: !colouring && wash.status !== Image.Loading
                                      && (String(art) === "" || picture.status === Image.Ready
                                          || picture.status === Image.Error)

        anchors.fill: parent
        opacity: 0
        visible: opacity > 0
        onReadyChanged: root.settle()
        Behavior on opacity {
            NumberAnimation { duration: Tokens.slow; easing.type: Easing.InOutQuad }
        }

        Image {
            id: wash
            anchors.fill: parent
            source: plane.field
            asynchronous: true
            // Its colours change with the theme: the old ones stay until the new are painted.
            retainWhileLoading: true
            opacity: Tokens.dark ? (picture.status === Image.Ready ? 0.42 : 0.74) : 1
        }

        Item {
            // The picture goes this far under the zones it leaves, dissolving.
            readonly property real reach: 72

            x: Math.max(0, root.leftZone - reach)
            width: root.width - x - Math.max(0, root.rightZone - reach)
            height: parent.height
            visible: picture.status === Image.Ready

            Image {
                id: picture
                readonly property bool shaded: GraphicsInfo.api !== GraphicsInfo.Software

                anchors.fill: parent
                visible: !shaded
                source: plane.art
                asynchronous: true
                mipmap: shaded
                fillMode: Image.PreserveAspectCrop
                // By steps, so that resizing the window does not decode it again at each width.
                sourceSize.width: Math.min(1920, Math.max(1, Math.ceil(root.width * Screen.devicePixelRatio / 640)) * 640)
            }
            ShaderEffect {
                readonly property Image source: picture
                readonly property real fadeLeft: root.leftZone > 0 ? 0.26 : 0
                readonly property real fadeRight: root.rightZone > 0 ? 0.20 : 0
                readonly property real wide: picture.implicitWidth * height
                readonly property real tall: picture.implicitHeight * width
                readonly property vector4d crop: wide > tall ? Qt.vector4d((1 - tall / wide) / 2, 0, tall / wide, 1)
                                               : tall > 0 ? Qt.vector4d(0, (1 - wide / tall) / 2, 1, wide / tall)
                                               : Qt.vector4d(0, 0, 1, 1)

                anchors.fill: parent
                visible: picture.shaded
                fragmentShader: "qrc:/qt/qml/AnimeHub/qml/components/shaders/backdrop.frag.qsb"
            }
        }
    }

    Layer { id: first }
    Layer { id: second }

    // Behind the text at the left: on the light canvas dark text needs more of it.
    Rectangle {
        z: 2
        x: root.leftZone
        width: root.width - root.leftZone - root.rightZone
        height: parent.height
        visible: root.hasArt
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: Qt.alpha(Tokens.canvas, root.leftZone > 0 ? 0 : 0.40) }
            GradientStop { position: 0.16; color: Qt.alpha(Tokens.canvas, Tokens.dark ? 0.56 : 0.86) }
            GradientStop { position: 0.42; color: Qt.alpha(Tokens.canvas, Tokens.dark ? 0.54 : 0.80) }
            GradientStop { position: 0.76; color: Qt.alpha(Tokens.canvas, 0) }
        }
    }
    // Under the left zone the colours only glow; the shade goes on past its edge, so none shows.
    Rectangle {
        z: 2
        width: root.leftZone + 220
        height: parent.height
        visible: root.leftZone > 0
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: Qt.alpha(Tokens.canvas, Tokens.dark ? 0.62 : 0.40) }
            GradientStop { position: 0.45; color: Qt.alpha(Tokens.canvas, Tokens.dark ? 0.58 : 0.40) }
            GradientStop { position: 1.0; color: Qt.alpha(Tokens.canvas, 0) }
        }
    }
    // The canvas rising from the bottom.
    Rectangle {
        z: 2
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.alpha(Tokens.canvas, 0.06) }
            GradientStop { position: root.clearTop; color: Qt.alpha(Tokens.canvas, 0.12) }
            GradientStop { position: root.clearTop + (1 - root.clearTop) * 0.45; color: Qt.alpha(Tokens.canvas, Tokens.dark ? 0.52 : 0.58) }
            GradientStop { position: root.clearTop + (1 - root.clearTop) * 0.78; color: Qt.alpha(Tokens.canvas, 0.88) }
            GradientStop { position: 1.0; color: Tokens.canvas }
        }
    }
    Rectangle {
        z: 3
        anchors.fill: parent
        color: Tokens.canvas
        visible: root.strength < 1
        opacity: 1 - root.strength
    }
}
