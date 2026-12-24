pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A cover, a still or any picture of the catalog, cropped to its box with rounded corners, and a
// quiet tile while it loads or when there is none. The corners are cut in the draw itself
// (shaders/picture.frag): no offscreen layer per picture.
Item {
    id: root

    property url source
    property real radius: Math.min(width, height) < 40 ? 3 : Math.min(width, height) < 100 ? 6 : 8
    // Black over the picture, 0..1.
    property real shade: 0
    // Says there is no picture; not where something else is drawn on it.
    property bool marked: true
    readonly property bool ready: image.status === Image.Ready

    // Coarse sizes, so that resizing the window does not decode every cover again.
    function bucket(pixels) {
        for (const size of [64, 160, 280, 420, 640, 960])
            if (pixels <= size)
                return size
        return 1280
    }

    onSourceChanged: {
        retry.stop()
        image.retries = 0
    }

    Rectangle {
        anchors.fill: parent
        visible: !root.ready || picture.opacity < 1
        radius: root.radius
        color: Tokens.placeholder
        border.width: Tokens.outline
        border.color: Tokens.contrastFaint
    }

    Image {
        id: image

        property int retries: 0
        readonly property bool shaded: GraphicsInfo.api !== GraphicsInfo.Software

        anchors.fill: parent
        visible: !shaded
        source: root.source
        asynchronous: true
        mipmap: shaded
        fillMode: Image.PreserveAspectCrop
        // Both sides: a wide picture in a tall box is decoded just large enough to cover it.
        sourceSize: root.width > 0 && root.height > 0
                    ? Qt.size(root.bucket(Math.ceil(root.width * Screen.devicePixelRatio)),
                              root.bucket(Math.ceil(root.height * Screen.devicePixelRatio)))
                    : Qt.size(64, 64)
        // A passing server error does not leave the tile empty for the whole session.
        onStatusChanged: if (status === Image.Error && retries < 3) retry.start()
    }

    ShaderEffect {
        id: picture

        // The part of the texture that covers the box.
        readonly property real wide: image.implicitWidth * root.height
        readonly property real tall: image.implicitHeight * root.width
        readonly property vector4d crop: wide > tall ? Qt.vector4d((1 - tall / wide) / 2, 0, tall / wide, 1)
                                       : tall > 0 ? Qt.vector4d(0, (1 - wide / tall) / 2, 1, wide / tall)
                                       : Qt.vector4d(0, 0, 1, 1)
        readonly property Image source: image
        readonly property real shade: root.shade
        readonly property real pixel: 1 / Screen.devicePixelRatio
        readonly property size size: Qt.size(width, height)
        readonly property vector4d radii: Qt.vector4d(root.radius, root.radius, root.radius, root.radius)
        readonly property color edge: Tokens.pictureEdge

        anchors.fill: parent
        visible: image.shaded && opacity > 0
        opacity: root.ready ? 1 : 0
        fragmentShader: "qrc:/qt/qml/AnimeHub/qml/components/shaders/picture.frag.qsb"
        Behavior on opacity { NumberAnimation { duration: Tokens.fast } }
    }

    Timer {
        id: retry
        interval: 4000 * (image.retries + 1)
        onTriggered: {
            image.retries += 1
            image.source = ""
            image.source = Qt.binding(() => root.source)
        }
    }

    Loader {
        anchors.centerIn: parent
        active: root.marked && (image.status === Image.Null || image.status === Image.Error)
        sourceComponent: Glyph {
            glyph: Theme.icon.video
            size: Math.max(10, Math.round(Math.min(root.width, root.height) / 4))
            color: Tokens.muted
        }
    }
}
