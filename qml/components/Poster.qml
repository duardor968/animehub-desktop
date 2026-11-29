import QtQuick
import AnimeHub

// A cover image with a quiet placeholder while it loads or when there is none. Square, like the
// image it waits for: an Image cannot be rounded without an offscreen layer per poster.
Rectangle {
    id: root

    property url source

    // Quantize decode dimensions into coarse buckets so resizing the window never discards and
    // re-decodes every cover in the library.
    function decodeBucket(px) {
        if (px <= 0)
            return 0
        if (px <= 64)
            return 64
        if (px <= 160)
            return 160
        if (px <= 280)
            return 280
        if (px <= 420)
            return 420
        return 640
    }

    color: Theme.raised
    clip: true
    onSourceChanged: {
        retry.stop()
        image.retries = 0
    }

    Image {
        id: image
        property int retries: 0
        anchors.fill: parent
        source: root.source
        // A transient server error should not leave an empty poster for the whole session.
        onStatusChanged: if (status === Image.Error && retries < 3) retry.start()
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        cache: true
        // Both sides: cropped, a wide image is decoded just large enough to cover, not to the width.
        sourceSize.width: root.decodeBucket(Math.ceil(root.width * Screen.devicePixelRatio))
        sourceSize.height: root.decodeBucket(Math.ceil(root.height * Screen.devicePixelRatio))
        opacity: status === Image.Ready ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 150 } }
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

    Glyph {
        anchors.centerIn: parent
        visible: image.status !== Image.Ready && image.status !== Image.Loading
        glyph: Theme.icon.video
        size: Math.max(10, Math.round(Math.min(root.width, root.height) / 4))
        color: Theme.faint
    }
}
