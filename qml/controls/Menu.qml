import QtQuick
import QtQuick.Templates as T

// As wide as its widest entry, and never against the window's edges.
T.Menu {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: implicitContentHeight + topPadding + bottomPadding
    margins: 12
    z: 300 // over the window's notices, which are over the dialogs
    padding: 1
    overlap: 4
    font.family: Tokens.text
    font.pixelSize: Tokens.bodySize

    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Tokens.fast } }
    exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: Tokens.fast } }

    delegate: MenuItem {}

    contentItem: ListView {
        implicitWidth: {
            let widest = 0
            for (let i = 0; i < control.count; ++i)
                widest = Math.max(widest, control.itemAt(i)?.implicitWidth ?? 0)
            return widest
        }
        // Counted entry by entry: until it is laid out, the list only guesses, and a menu that opens
        // over what called it is placed by this.
        implicitHeight: {
            let height = Math.max(0, control.count - 1) * spacing
            for (let i = 0; i < control.count; ++i)
                height += control.itemAt(i)?.height ?? 0
            return height
        }
        model: control.contentModel
        currentIndex: control.currentIndex
        interactive: contentHeight > height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}
        WheelScroll {}
    }

    background: Surface { implicitWidth: 232 }
}
