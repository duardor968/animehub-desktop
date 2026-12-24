import QtQuick
import QtQuick.Templates as T

// Its bars also show while the pointer moves over it.
T.ScrollView {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)

    // It stops at its ends, as every list of the app. Not a Binding: asking for the page before it is
    // whole leaves the bars without it.
    Component.onCompleted: (contentItem as Flickable).boundsBehavior = Flickable.StopAtBounds

    ScrollBar.vertical: ScrollBar {
        id: vertical
        parent: control
        x: control.mirrored ? 0 : control.width - width
        y: control.topPadding
        height: control.availableHeight
        active: control.ScrollBar.horizontal.active

        HoverHandler {
            parent: control
            onPointChanged: {
                vertical.show()
                horizontal.show()
            }
        }
    }
    ScrollBar.horizontal: ScrollBar {
        id: horizontal
        parent: control
        x: control.leftPadding
        y: control.height - height
        width: control.availableWidth
        active: control.ScrollBar.vertical.active
    }
}
