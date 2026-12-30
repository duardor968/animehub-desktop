pragma ComponentBehavior: Bound
import QtQuick
import AnimeHub
import AnimeHub.Controls

// A page's art, dissolving into the canvas on every side it does not end with the window: the art's
// own colours as soft fields across the whole width, and over them the picture. Without a picture
// only the colours of `fallback` (a poster) stay: a small picture is never blown up. A new one
// cross-fades over the old one, once it is there to be seen, and a page that opens goes on from the
// art of the one before it: between two of them the plain canvas is never seen. With none before, it
// opens in the colours of its own, for the picture to come over them. One that cannot be had is as
// none: the poster's colours.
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

    readonly property bool hasArt: String(source) !== "" && String(source) !== String(missing)
    // The picture that could not be had, until the page is opened again.
    property url missing
    // What it shows: with a picture, that one, whatever `fallback` turns to.
    readonly property string key: hasArt ? "art " + source : String(fallback) !== "" ? "colours " + fallback : ""

    // The one on view, and the one that is made to take its place.
    property Layer front: first
    readonly property Layer back: front === first ? second : first
    // `back` takes it once it is whole.
    property bool waiting: false
    // The page has just come on view, over what the page before it had here or over nothing.
    property bool opening: false
    property bool covered: false
    property real openedAt: 0

    // What the page before had stays under the text of this one until its own is whole, so that the canvas
    // is not seen between two pictures. The window says which was on view.
    function open() {
        const shell = ApplicationWindow.window
        const last = shell?.artOnView ?? null // qmllint disable missing-property
        if (last === root && opening)
            return
        fade.complete()
        if (last !== null && last !== root && last.front.key !== "") {
            back.show(last.front.key, last.front.art, last.front.colours)
            back.opacity = 1
            front.opacity = 0
            front = back
            covered = true
        }
        if (shell)
            shell.artOnView = root // qmllint disable missing-property
        opening = true
        missing = ""
        openedAt = Date.now()
        Qt.callLater(present)
    }
    // Asked once the page that takes its place has: they change in the same turn, in any order.
    function leave() {
        const shell = ApplicationWindow.window
        if (!visible && shell?.artOnView === root) // qmllint disable missing-property
            shell.artOnView = null // qmllint disable missing-property
    }
    // Once for all that changes in a turn. One that comes while another is coming waits for its end.
    function present() {
        if (fade.running)
            return
        if (front.key === key) {
            waiting = false
            back.clear()
        } else {
            if (back.key !== key) {
                waiting = false
                back.show(key, hasArt ? source : "", hasArt ? source : fallback)
            }
            // What this page showed the last time is of another anime. Without the colours of the art
            // yet, it opens in the poster's, if they are known.
            if (opening && !covered) {
                front.clear()
                if (hasArt && String(back.field) === "" && String(AmbientPalette.wash(fallback, Tokens.dark)) !== "") {
                    front.show("colours " + fallback, "", fallback)
                    front.opacity = 1
                }
            }
            waiting = true
            settle(opening && !covered && String(back.field) !== "")
        }
        opening = false
        covered = false
    }
    // `now`: its colours are there, and its picture comes over them.
    function settle(now = false) {
        if (!waiting || !(back.ready || now))
            return
        waiting = false
        front = back
        front.z = 1
        back.z = 0
        // At once with the page that opens, for which there is nothing to come from.
        if (!visible || opening || (back.key === "" && Date.now() - openedAt < 150)) {
            front.opacity = 1
            seen()
        } else {
            front.opacity = 0
            fade.start()
        }
    }
    // Whole on view: the other one lets go of its picture.
    function seen() {
        back.clear()
        if (front.key !== key)
            Qt.callLater(present)
    }
    // Over the old one, which stays as it is until it is covered: both at half would show the canvas.
    NumberAnimation {
        id: fade
        target: root.front
        property: "opacity"
        to: 1
        duration: Tokens.slow
        easing.type: Easing.InOutQuad
        onStopped: root.seen()
    }
    onKeyChanged: Qt.callLater(present)
    onVisibleChanged: visible ? open() : Qt.callLater(leave)
    Component.onCompleted: visible ? open() : Qt.callLater(present)

    clip: true
    visible: !Tokens.contrast

    component Layer: Item {
        id: plane

        property string key
        property url art
        property url colours
        // Asked again as colours arrive.
        readonly property url field: AmbientPalette.revision >= 0 ? AmbientPalette.wash(colours, Tokens.dark) : ""
        readonly property bool colouring: AmbientPalette.revision >= 0 && String(field) === ""
                                          && AmbientPalette.pending(colours)
        readonly property bool failed: picture.status === Image.Error
        readonly property bool ready: !colouring && (String(art) === "" || picture.status === Image.Ready
                                                     || failed && String(field) !== "")
        // Neither its picture nor its colours.
        readonly property bool lost: failed && !colouring && String(field) === ""
        onLostChanged: if (lost && String(art) === String(root.source)) root.missing = art

        function show(name, picture, tones) {
            key = name
            art = picture
            colours = tones
        }
        function clear() {
            opacity = 0
            show("", "", "")
        }

        // How much of the picture there is: all of it, unless it comes with the colours on view.
        property real drawn: picture.status === Image.Ready ? 1 : 0
        Behavior on drawn {
            enabled: root.visible && root.front === plane && plane.opacity === 1
            NumberAnimation { duration: Tokens.slow; easing.type: Easing.InOutQuad }
        }

        // As it comes it is one picture, canvas and all: each part apart would let what is under it through.
        readonly property bool coming: fade.running && root.front === plane

        anchors.fill: parent
        opacity: 0
        visible: opacity > 0
        layer.enabled: coming
        onReadyChanged: root.settle()

        Rectangle {
            anchors.fill: parent
            visible: plane.coming
            color: Tokens.canvas
        }
        Image {
            id: wash
            anchors.fill: parent
            source: plane.field
            opacity: Tokens.dark ? 0.74 - 0.32 * plane.drawn : 1
        }

        Item {
            // The picture goes this far under the zones it leaves, dissolving.
            readonly property real reach: 72

            x: Math.max(0, root.leftZone - reach)
            width: root.width - x - Math.max(0, root.rightZone - reach)
            height: parent.height
            opacity: plane.drawn
            visible: opacity > 0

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

        // Behind the text at the left: on the light canvas dark text needs more of it.
        Rectangle {
            x: root.leftZone
            width: root.width - root.leftZone - root.rightZone
            height: parent.height
            visible: plane.key.startsWith("art")
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: Qt.alpha(Tokens.canvas, root.leftZone > 0 ? 0 : 0.40) }
                GradientStop { position: 0.16; color: Qt.alpha(Tokens.canvas, Tokens.dark ? 0.56 : 0.86) }
                GradientStop { position: 0.42; color: Qt.alpha(Tokens.canvas, Tokens.dark ? 0.54 : 0.80) }
                GradientStop { position: 0.76; color: Qt.alpha(Tokens.canvas, 0) }
            }
        }
    }

    Layer { id: first }
    Layer { id: second }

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
