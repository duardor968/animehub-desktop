pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A cover, a still or any picture of the catalog, cropped to its box with rounded corners, and a
// quiet tile while it loads or when there is none. The corners are cut in the draw itself
// (shaders/picture.frag): no offscreen layer per picture. With a `corner` it is chosen by it, and it
// draws that one turned down.
Item {
    id: root

    property url source
    property real radius: Math.min(width, height) < 40 ? 3 : Math.min(width, height) < 100 ? 6 : 8
    // Black over the picture, 0..1.
    property real shade: 0
    // Of the picture itself, 0..1: what is watched steps back.
    property real strength: 1
    property SelectionMark corner
    // One by one, from the top left; and the size it is decoded for, when its box changes on its own.
    property vector4d radii: Qt.vector4d(radius, radius, radius, radius)
    property size decoded: Qt.size(width, height)
    property color edge: Tokens.pictureEdge
    // What another picture covers of its left side: it is not drawn there.
    property real covered: 0
    // Says there is no picture; not where something else is drawn on it.
    property bool marked: true
    readonly property bool ready: image.status === Image.Ready
    readonly property bool settled: image.status !== Image.Loading
    readonly property real fold: corner?.fold ?? 0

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
    // One that is there as the page comes is part of it; only one that was waited for dissolves in.
    onReadyChanged: {
        const waited = image.asked > 0 && Date.now() - image.asked > 60
        image.asked = 0
        dissolve.stop()
        if (ready && waited)
            dissolve.start()
        else
            picture.shown = ready ? 1 : 0
    }

    Rectangle {
        anchors.fill: parent
        // The sheet draws it itself while a corner of it is down.
        visible: (!root.ready || picture.shown < 1) && !(image.shaded && root.fold > 0)
        radius: root.radius
        color: Tokens.placeholder
        border.width: Tokens.outline
        border.color: Tokens.contrastFaint
    }

    Image {
        id: image

        property int retries: 0
        // When it began to load, or 0.
        property real asked: 0
        readonly property bool shaded: GraphicsInfo.api !== GraphicsInfo.Software

        anchors.fill: parent
        visible: !shaded
        opacity: root.strength
        source: root.source
        asynchronous: true
        mipmap: shaded
        fillMode: Image.PreserveAspectCrop
        // Both sides: a wide picture in a tall box is decoded just large enough to cover it.
        sourceSize: root.decoded.width > 0 && root.decoded.height > 0
                    ? Qt.size(root.bucket(Math.ceil(root.decoded.width * Screen.devicePixelRatio)),
                              root.bucket(Math.ceil(root.decoded.height * Screen.devicePixelRatio)))
                    : Qt.size(64, 64)
        // A passing server error does not leave the tile empty for the whole session.
        onStatusChanged: {
            if (status === Image.Loading)
                asked = Date.now()
            else if (status === Image.Error && retries < 3)
                retry.start()
        }
    }

    ShaderEffect {
        id: picture

        // The part of the texture that covers the box.
        readonly property real wide: image.implicitWidth * root.height
        readonly property real tall: image.implicitHeight * root.width
        readonly property vector4d whole: wide > tall ? Qt.vector4d((1 - tall / wide) / 2, 0, tall / wide, 1)
                                       : tall > 0 ? Qt.vector4d(0, (1 - wide / tall) / 2, 1, wide / tall)
                                       : Qt.vector4d(0, 0, 1, 1)
        readonly property real cut: root.covered / Math.max(1, root.width)
        readonly property vector4d crop: Qt.vector4d(whole.x + whole.z * cut, whole.y, whole.z * (1 - cut), whole.w)
        readonly property Image source: image
        readonly property real shade: root.shade
        readonly property real pixel: 1 / Screen.devicePixelRatio
        readonly property size size: Qt.size(width, height)
        readonly property vector4d radii: root.covered > 0 ? Qt.vector4d(0, root.radii.y, root.radii.z, 0) : root.radii
        readonly property color edge: root.edge
        property real shown: 0
        readonly property real strength: root.strength
        readonly property real fold: root.fold
        readonly property real bend: root.corner?.bend ?? 0
        readonly property real mark: root.corner?.mark ?? 0
        readonly property real dash: root.corner?.dash ?? 0
        readonly property color blank: fold > 0 ? Tokens.placeholder : "transparent"
        readonly property color back: root.corner?.back ?? "transparent"
        readonly property color ink: root.corner?.ink ?? "transparent"
        readonly property color rim: root.corner?.rim ?? "transparent"
        readonly property real relief: Tokens.contrast ? 0 : 1

        x: root.covered
        width: root.width - x
        height: root.height
        visible: image.shaded && (shown > 0 || fold > 0)
        fragmentShader: "qrc:/qt/qml/AnimeHub/qml/components/shaders/picture.frag.qsb"
        NumberAnimation { id: dissolve; target: picture; property: "shown"; from: 0; to: 1; duration: Tokens.fast }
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

    // Without shaders no sheet bends: a tile in its corner says as much.
    Loader {
        anchors.right: parent.right
        active: !image.shaded && root.fold > 0
        sourceComponent: Rectangle {
            width: Math.round(root.fold * 0.62)
            height: width
            color: root.corner.back

            Glyph {
                anchors.centerIn: parent
                visible: root.corner.mark > 0.5
                glyph: root.corner.dash > 0 ? Theme.icon.remove : Theme.icon.check
                size: Math.round(parent.width / 2)
                color: root.corner.ink
            }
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
